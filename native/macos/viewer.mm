// SPDX-License-Identifier: GPL-2.0-only
// Open58's HDZero decoder, fed by a 40 MS/s IQ pipe or the TX20 receiver.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include "hdz.h"
#include <csignal>
#include <poll.h>
#include "input.h"
#include <semaphore>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;
struct Options {
  bool cs16=false, headless=false, swap=false;
  double offset=0;
  int channel=0;
  int seconds=0;
};
constexpr size_t kBlock=8192;

std::atomic<bool> stop{false};
static_assert(std::atomic<bool>::is_always_lock_free);
void requestStop(int) { stop.store(true,std::memory_order_relaxed); }
std::thread decodeWorker;
void shutdownDecoder() {
  stop.store(true);
  if(decodeWorker.joinable())decodeWorker.join();
}

// One USB producer, one DSP consumer. A full ring drops the new bank
// without stalling USB. The next accepted sequence gap resets the DSP.
class BankQueue {
  static constexpr size_t capacity=256; // 16 MiB of IQ, 52.43 ms at 40 MS/s.
  struct Bank { std::array<uint8_t,kBlock*8> raw; uint64_t seq; };
  std::unique_ptr<Bank[]> ring{new Bank[capacity]};
  alignas(128) std::atomic<uint64_t> head{0};
  alignas(128) std::atomic<uint64_t> tail{0};
  std::counting_semaphore<capacity> available{0};
  uint64_t expected=0;
public:
  std::atomic<uint64_t> received{0}, dropped{0}, gaps{0};
  std::atomic<bool> finished{false}, badInput{false};
  bool push(const uint8_t* src,uint64_t seq) {
    if(stop.load(std::memory_order_relaxed))return false;
    if(!src) {badInput=true;return false;}
    if(received.fetch_add(1,std::memory_order_relaxed) && seq!=expected)
      gaps.fetch_add(1,std::memory_order_relaxed);
    expected=seq+1;
    auto h=head.load(std::memory_order_relaxed);
    if(h-tail.load(std::memory_order_acquire)==capacity) {
      dropped.fetch_add(1,std::memory_order_relaxed);
      return true;
    }
    Bank &b=ring[h%capacity];
    b.seq=seq;
    std::memcpy(b.raw.data(),src,b.raw.size());
    head.store(h+1,std::memory_order_release);
    available.release();
    return true;
  }
  bool pop(uint8_t* out,uint64_t& seq) {
    if(!available.try_acquire_for(std::chrono::milliseconds(20)))return false;
    auto t=tail.load(std::memory_order_relaxed);
    auto& b=ring[t%capacity];
    seq=b.seq;
    std::memcpy(out,b.raw.data(),b.raw.size());
    tail.store(t+1,std::memory_order_release);
    return true;
  }
  bool complete() const {
    return finished.load(std::memory_order_acquire) && head.load()==tail.load();
  }
};

void unpack(const uint8_t* src, int16_t* dst, size_t n) {
  // Native Open58 path A, signed 12-bit I and Q scaled by 16 to CS16.
  for (size_t i=0;i<n;++i) {
    uint32_t v;
    std::memcpy(&v, src+i*8, 4);
    dst[2*i]=int16_t((v & 4095u)<<4);
    dst[2*i+1]=int16_t(((v>>12)&4095u)<<4);
  }
}

struct Frame {
  std::vector<uint8_t> rgbx;
  int width=0, height=0;
  bool wide=false;
  std::string mode;
  Clock::time_point stamp;
};
struct Display {
  // Keep the latest complete frame only, never accumulate display latency.
  std::mutex mutex;
  std::shared_ptr<Frame> frame;
  uint64_t pairs=0, frames=0, lost=0;
  bool locked=false, ended=false, invalid=false;
  double inputRate=0;
};
Display display;

int decode(const Options& cfg) {
  if(cfg.channel)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE,0);
  const size_t stride=cfg.cs16 ? 4 : 8;
  std::array<uint8_t,kBlock*8> raw{};
  std::array<int16_t,kBlock*2> iq{};
  auto make=[&](hdz::Band band) {
    hdz::Decoder::Options o{};
    o.offset_hz=cfg.offset; o.band=band;
    if(cfg.channel)o.hide=hdz::kHideLimit;
    return std::make_unique<hdz::Decoder>(o);
  };
  auto band=hdz::Band::Wide;
  auto decoder=make(band);
  hdz::BandProbe probe;
  uint64_t count=0,frames=0,priorDropped=0;
  auto restart=[&](hdz::Band next) {
    priorDropped+=decoder->status().dropped;
    band=next; decoder=make(band); probe=hdz::BandProbe{};
  };
  bool invalid=false;
  auto start=Clock::now(), previous=start;
  uint64_t last=0;
  hdz::Decoder::FrameFn onFrame=[&](const uint8_t* px,const hdz::Mode& m) {
    ++frames;
    if (cfg.headless) return;
    auto f=std::make_shared<Frame>();
    f->width=m.w; f->height=m.h; f->mode=m.name;
    auto ratio=hdz::picture_aspect(m,decoder->osd());
    f->wide=ratio && !std::strcmp(ratio,"16:9");
    f->rgbx.assign(px,px+size_t(m.w)*m.h*4);
    f->stamp=Clock::now();
    std::lock_guard lock(display.mutex);
    display.frame=std::move(f);
  };
  std::unique_ptr<BankQueue> queue;
  std::thread producer;
  int liveResult=0;
  uint64_t expectedSeq=0,resets=0,lastBanks=0,lastProcessed=0;
  auto lastLog=Clock::now();
  auto deadline=Clock::time_point::max();
  if (cfg.channel) {
    queue=std::make_unique<BankQueue>();
    start=previous=lastLog=Clock::now();
    if(cfg.seconds) deadline=start+std::chrono::seconds(cfg.seconds);
    producer=std::thread([&]{
      liveResult=tx20_stream(cfg.channel,stop,[&](const uint8_t* data,uint64_t seq){
        return queue->push(data,seq);
      });
      queue->finished.store(true,std::memory_order_release);
    });
  }
  auto logLive=[&](bool final, Clock::time_point now){
    // At shutdown report the complete sample interval, excluding USB teardown.
    auto dt=std::chrono::duration<double>(now-(final ? start : lastLog)).count();
    if(!final && dt<1)return;
    if(final)lastBanks=lastProcessed=0;
    const auto banks=queue->received.load();
    const auto st=decoder->status();
    std::fprintf(stderr,
      "OPEN58_STATUS input_MSps=%.2f processed_MSps=%.2f queue_drops=%llu hw_gaps=%llu resets=%llu frames=%llu locked=%d dropped=%llu mode=%s final=%d\n",
      (banks-lastBanks)*kBlock/std::max(dt,1.e-9)/1.e6,(count-lastProcessed)/std::max(dt,1.e-9)/1.e6,
      (unsigned long long)queue->dropped.load(),(unsigned long long)queue->gaps.load(),
      (unsigned long long)resets,(unsigned long long)frames,st.locked,
      (unsigned long long)(priorDropped+st.dropped),st.mode->name,final);
    lastLog=now;lastBanks=banks;lastProcessed=count;
  };
  while(!stop.load(std::memory_order_relaxed)) {
    size_t have=0;
    if(queue){
      auto now=Clock::now();
      if(now>=deadline) {stop.store(true);break;}
      logLive(false,now);
      if(queue->complete())break;
      uint64_t seq=0;
      if(!queue->pop(raw.data(),seq))continue;
      if(count && seq!=expectedSeq) {
        ++resets;
        restart(band);
        std::lock_guard lock(display.mutex);
        display.locked=false;
        display.frame.reset();
      }
      expectedSeq=seq+1;
      have=kBlock*stride;
    } else
    while (have<kBlock*stride && !stop.load(std::memory_order_relaxed)) {
      struct pollfd fd{STDIN_FILENO,POLLIN,0};
      int ready=::poll(&fd,1,100);
      if(!ready || (ready<0 && errno==EINTR))continue;
      if(ready<0) {std::perror("IQ poll"); invalid=true; break;}
      auto n=::read(STDIN_FILENO,raw.data()+have,kBlock*stride-have);
      if (n<0 && errno==EINTR) continue;
      if (n<0) {std::perror("IQ input"); invalid=true; break;}
      if (!n) break;
      have+=size_t(n);
    }
    if (invalid || !have || stop.load()) break;
    if (have%stride || (count==0 && have>=4 && !std::memcmp(raw.data(),"DVLA",4)
                        && !queue
                        )) {
      std::fprintf(stderr,"Incomplete input pair or single-shot DVLA file, expected continuous IQ.\n");
      invalid=true; break;
    }
    size_t pairs=have/stride;
    if (!count) {start=previous=Clock::now();}
    if(cfg.cs16) std::memcpy(iq.data(),raw.data(),have);
    else unpack(raw.data(),iq.data(),pairs);
    if(cfg.swap) for(size_t i=0;i<pairs;++i) std::swap(iq[2*i],iq[2*i+1]);
    if(decoder->status().locked) probe.locked();
    else {
      auto next=probe.push(band,iq.data(),nullptr,pairs);
      if(next!=band) restart(next);
    }
    decoder->push(iq.data(),pairs,onFrame);
    count+=pairs;
    auto now=Clock::now();
    auto dt=std::chrono::duration<double>(now-previous).count();
    if (dt>=0.25) {
      auto st=decoder->status();
      std::lock_guard lock(display.mutex);
      display.locked=st.locked; display.pairs=count; display.frames=frames; display.lost=priorDropped+st.dropped;
      display.inputRate=(count-last)/dt/1.e6;
      last=count; previous=now;
    }
    if(have<kBlock*stride) break;
  }
  auto end=Clock::now();
  if(queue) {
    stop.store(true);
    producer.join();
    logLive(true,end);
    if(liveResult!=0 || queue->badInput.load() || !count) {
      std::fprintf(stderr,"TX20 ended rc=%d banks=%llu\n",liveResult,(unsigned long long)queue->received.load());
      invalid=true;
    }
  }
  auto st=decoder->status();
  auto elapsed=std::chrono::duration<double>(end-start).count();
  std::fprintf(stderr,"pairs=%llu frames=%llu locked=%d dropped=%llu mode=%s elapsed_s=%.4f processed_MSps=%.2f invalid=%d\n",
                 (unsigned long long)count,(unsigned long long)frames,st.locked,(unsigned long long)(priorDropped+st.dropped),
                 st.mode->name,elapsed,count/(1e6*std::max(elapsed,1e-8)),invalid);
  std::lock_guard lock(display.mutex);
  display.ended=true; display.invalid=invalid;
  return invalid?2:(frames?0:1);
}

NSImage *render(const Frame &f) {
  CFDataRef data=CFDataCreate(nullptr,f.rgbx.data(),f.rgbx.size());
  CGDataProviderRef provider=CGDataProviderCreateWithCFData(data);
  CGColorSpaceRef cs=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGImageRef image=CGImageCreate(f.width,f.height,8,32,size_t(f.width)*4,cs,
                    CGBitmapInfo(kCGBitmapByteOrder32Big) | CGBitmapInfo(kCGImageAlphaNoneSkipLast),provider,nullptr,false,kCGRenderingIntentDefault);
  NSImage *out=[[NSImage alloc] initWithCGImage:image size:NSMakeSize(f.height*(f.wide?16./9:4./3),f.height)];
  CGImageRelease(image); CGColorSpaceRelease(cs); CGDataProviderRelease(provider); CFRelease(data);
  return out;
}
} // namespace

@interface Open58Controller : NSObject<NSApplicationDelegate>
@property(strong) id activity;
@property(strong) NSWindow *window;
@property(strong) NSImageView *picture;
@property(strong) NSTextField *statusLine;
@property(strong) NSTimer *timer;
@end
@implementation Open58Controller
-(void)applicationWillTerminate:(NSNotification*)note { shutdownDecoder(); }
-(BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app {return YES;}
-(void)applicationDidFinishLaunching:(NSNotification*)note {
  self.activity=[NSProcessInfo.processInfo beginActivityWithOptions:(NSActivityUserInitiated|NSActivityLatencyCritical) reason:@"Real-time HDZero reception"];
  self.window=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,1024,640)
      styleMask:(NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskResizable|NSWindowStyleMaskMiniaturizable)
      backing:NSBackingStoreBuffered defer:NO];
  self.window.title=@"Open58  ·  HDZero";
  self.window.backgroundColor=NSColor.blackColor;
  self.window.releasedWhenClosed=NO;
  self.window.minSize=NSMakeSize(600,380);
  self.picture=[[NSImageView alloc] initWithFrame:NSMakeRect(0,34,1024,606)];
  self.picture.imageScaling=NSImageScaleProportionallyUpOrDown;
  self.picture.autoresizingMask=NSViewWidthSizable|NSViewHeightSizable;
  [self.window.contentView addSubview:self.picture];
  self.statusLine=[NSTextField labelWithString:@"Waiting for 40 MS/s IQ"];
  self.statusLine.frame=NSMakeRect(14,8,996,20);
  self.statusLine.autoresizingMask=NSViewWidthSizable;
  self.statusLine.font=[NSFont monospacedDigitSystemFontOfSize:14 weight:NSFontWeightRegular];
  self.statusLine.textColor=NSColor.whiteColor;
  [self.window.contentView addSubview:self.statusLine];
  [self.window center];
  [self.window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  self.timer=[NSTimer timerWithTimeInterval:1./100 target:self selector:@selector(refresh:) userInfo:nil repeats:YES];
  [[NSRunLoop mainRunLoop] addTimer:self.timer forMode:NSRunLoopCommonModes];
}
-(void)refresh:(NSTimer*)timer {
  if(stop.load()) { [NSApp terminate:nil];return; }
  static auto last=Clock::time_point{};
  static auto refreshed=Clock::time_point{};
  std::shared_ptr<Frame> f;
  bool locked,ended,invalid;
  uint64_t frames,lost;
  double rate;
  {
    std::lock_guard lock(display.mutex);
    f=std::move(display.frame); locked=display.locked; ended=display.ended; invalid=display.invalid;
    frames=display.frames; lost=display.lost; rate=display.inputRate;
  }
  auto now=Clock::now();
  if (f) {
    self.picture.image=render(*f);
    self.window.title=[NSString stringWithFormat:@"Open58  ·  HDZero  ·  %s",f->mode.c_str()];
    last=f->stamp;
  }
  if(now-refreshed<std::chrono::milliseconds(200))return;
  refreshed=now;
  bool fresh=last!=Clock::time_point{} && now-last<std::chrono::milliseconds(500);
  if(!fresh)self.picture.image=nil;
  NSString *state=invalid ? @"Receiver error. See stderr" : ended ? @"Stream ended" :
    fresh && locked ? @"HDZero" : frames ? @"Signal lost" : @"Waiting for HDZero";
  self.statusLine.stringValue=[NSString stringWithFormat:@"%@   ·   %.2f MS/s   ·   %llu frames   ·   %llu dropped",state,rate,
                                (unsigned long long)frames,(unsigned long long)lost];
}
@end

int main(int argc,char **argv){
  if(argc==2 && !std::strcmp(argv[1],"--check"))return tx20_check(false);
  if(argc==2 && !std::strcmp(argv[1],"--usb3"))return tx20_check(true);
  Options opts;
  bool hasOffset=false;
  for(int i=1;i<argc;++i) {
    if(!std::strcmp(argv[i],"--offset") && i+1<argc){
      char *end=nullptr;
      const char* text=argv[++i];
      opts.offset=std::strtod(text,&end);
      hasOffset=true;
      if(end==text||*end||!std::isfinite(opts.offset)||std::abs(opts.offset)>15e6)return 2;
    }else if(!std::strcmp(argv[i],"--cs16")) opts.cs16=true;
    else if(!std::strcmp(argv[i],"--swap-iq"))opts.swap=true;
    else if(!std::strcmp(argv[i],"--headless"))opts.headless=true;
    else if(!std::strcmp(argv[i],"--tx20") && i+1<argc){
      const char* text=argv[++i];
      if(opts.channel || std::strlen(text)!=4 || std::strspn(text,"0123456789")!=4)return 2;
      int mhz=std::atoi(text);
      if(mhz<5600 || mhz>5950)return 2;
      opts.channel=(mhz-5000+2)/5;
      opts.offset=(mhz-5000-5*opts.channel)*1.e6;
    }
    else if(!std::strcmp(argv[i],"--seconds") && i+1<argc) {
      const char* text=argv[++i]; char *end=nullptr;
      long seconds=std::strtol(text,&end,10);
      if(end==text || *end || seconds<1 || seconds>86400 || opts.seconds)return 2;
      opts.seconds=int(seconds);
    }
    else {
      std::fprintf(stderr,"usage: open58-tx20 --check | --usb3\n       open58-tx20 [--headless] [--cs16] [--swap-iq] [--offset HZ] < continuous-IQ\n"
                          "       open58-tx20 --tx20 MHZ [--swap-iq] [--headless [--seconds N]]\n"
                  );
      return 2;
    }
  }
  if((opts.channel && (opts.cs16 || hasOffset)) || (opts.seconds && (!opts.channel || !opts.headless)))return 2;
  if(opts.channel)std::fprintf(stderr,"TX20 channel=%d offset_hz=%.0f\n",opts.channel,opts.offset);
  std::signal(SIGTERM,requestStop);
  std::signal(SIGINT,requestStop);
  if(opts.headless) return decode(opts);
  @autoreleasepool {
    NSApplication *app=NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    Open58Controller *controller=[Open58Controller new];
    app.delegate=controller;
    NSMenu *bar=[NSMenu new];
    NSMenuItem *appItem=[bar addItemWithTitle:@"Open58" action:nil keyEquivalent:@""];
    NSMenu *sub=[NSMenu new];
    [sub addItemWithTitle:@"Quit Open58" action:@selector(terminate:) keyEquivalent:@"q"];
    appItem.submenu=sub; app.mainMenu=bar;
    decodeWorker=std::thread([opts](){decode(opts);});
    [app run];
    shutdownDecoder();
  }
}
