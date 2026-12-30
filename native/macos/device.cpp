// SPDX-License-Identifier: GPL-2.0-only
// Only the Archer TX20U Plus. No driver detach or reset, no writes while identifying it.
#include "input.h"
#include "vendor/ax8852a.h"
#include <cstdio>
#include <chrono>
#include <memory>
#include <thread>
#include <algorithm>
#include <pthread.h>
using namespace std::chrono_literals;
namespace {
using Error=std::runtime_error;
using Clock=std::chrono::steady_clock;
void check(int n,const char *op){
  if(n<0) throw Error(std::string(op)+" "+libusb_error_name(n));
}
uint32_t readReg(libusb_device_handle *h,unsigned a,int len=4){
  uint32_t v=0;
  int rc=libusb_control_transfer(h,0xc0,5,a&0xffff,a>>16,reinterpret_cast<unsigned char*>(&v),len,600);
  check(rc,"read");
  if(rc!=len)throw Error("Short register read");
  return v;
}
// Read the board type only. The address selector never sets the eFuse
// write/program bit. Skip other words without even reading their contents.
// Based on AX chip.py / tbl.py and Linux rtw89 rtw8852a_efuse.
unsigned readBoard(libusb_device_handle *h) {
  const auto selector=readReg(h,0x38);
  if(selector&0x300u)throw Error("Unexpected board parameter bank.");
  auto byte=[&](unsigned addr){
    if(addr>=1212)throw Error("Board type missing.");
    uint32_t req=addr<<16;
    int rc=libusb_control_transfer(h,0x40,5,0x30,0,reinterpret_cast<unsigned char*>(&req),4,500);
    check(rc,"Board type read address");
    if(rc!=4)throw Error("Short address transfer.");
    const auto end=Clock::now()+150ms;
    do {
      uint32_t r=readReg(h,0x30);
      if(r==0xffffffff||r==0xeaeaeaea||r==0xdeadbeef)throw Error("Invalid board type read.");
      if(r&(1u<<29))return r&255;
    }while(Clock::now()<end);
    throw Error("Board type read timed out.");
  };
  unsigned rfe=255;
  for(unsigned i=4;i<1212;){
    unsigned hi=byte(i++);
    if(hi==255)break;
    unsigned lo=byte(i++);
    if(lo==255)break;
    unsigned block=((hi&15)<<4)|(lo>>4);
    for(unsigned w=0;w<4;w++)if(!(lo&(1u<<w))){
      if(i+2>1212)throw Error("Truncated board type record.");
      if(block*8+2*w==0x2ca)rfe=byte(i);
      i+=2;
    }
  }
  fprintf(stderr,"Board RFE %u\n",rfe);
  return rfe;
}
struct Info {
  int speed,packet;
  unsigned id,sys,pad,host;
  bool super()const{return speed>=LIBUSB_SPEED_SUPER;}
  unsigned cv()const{return (sys>>12)&15;}
  void validate()const {
    if(id!=0x50||cv()!=2||sys==0xeaeaeaea||sys==0xdeadbeef||!pad||pad==0xffffffff||pad==0xeaeaeaea||pad==0xdeadbeef)
      throw Error("Expected RTL8852A cut C. Stopping before initialization.");
    if((super()&&packet!=1024)||(!super()&&(speed!=LIBUSB_SPEED_HIGH||packet!=512)))
      throw Error("Unexpected USB endpoint or speed.");
  }
};
Info identify(libusb_device_handle *h){
  auto *dev=libusb_get_device(h);
  libusb_config_descriptor *cfg=nullptr;
  check(libusb_get_active_config_descriptor(dev,&cfg),"USB configuration");
  std::unique_ptr<libusb_config_descriptor,decltype(&libusb_free_config_descriptor)> g(cfg,libusb_free_config_descriptor);
  int pkt=0;
  for(int i=0;i<cfg->bNumInterfaces;i++){
    auto &intf=cfg->interface[i];
    for(int j=0;j<intf.num_altsetting;j++){
      auto &d=intf.altsetting[j];
      if(d.bInterfaceNumber||d.bAlternateSetting||d.bInterfaceClass!=0xff)continue;
      for(int k=0;k<d.bNumEndpoints;k++){
        auto &ep=d.endpoint[k];
        if(ep.bEndpointAddress==0x84&&(ep.bmAttributes&3)==LIBUSB_TRANSFER_TYPE_BULK)pkt=ep.wMaxPacketSize;
      }
    }
  }
  Info info{libusb_get_device_speed(dev),pkt,readReg(h,0xfc,1),readReg(h,0xf0),readReg(h,0xc4),readReg(h,0x1078)};
  fprintf(stderr,"TX20U Plus 2357:013f  ·  USB %d  ·  EP 84 / %d  ·  ID %02x  ·  CV %u\nSYS %08x   PAD %08x   HOST %08x\n",info.super()?3:2,pkt,info.id,info.cv(),info.sys,info.pad,info.host);
  if(readReg(h,0xfc,1)!=info.id||readReg(h,0xf0)!=info.sys)throw Error("Inconsistent device identity");
  return info;
}
}
namespace wsdr {
libusb_device_handle *open_adapter(libusb_context *ctx,const OpenOpts&){
  libusb_device **devices=nullptr;
  auto n=libusb_get_device_list(ctx,&devices);
  check(int(n),"USB device list");
  std::unique_ptr<libusb_device*,void(*)(libusb_device**)> guard(devices,[](libusb_device**p){libusb_free_device_list(p,1);});
  libusb_device *target=nullptr;
  bool disk=false;
  for(int i=0;i<n;++i){
    libusb_device_descriptor d{};
    if(libusb_get_device_descriptor(devices[i],&d)!=0)continue;
    if(d.idVendor==0x0bda&&d.idProduct==0x1a2b)disk=true;
    if(d.idVendor==0x2357&&d.idProduct==0x013f){
      if(target)throw Error("Connect only one Archer TX20U Plus.");
      target=devices[i];
    }
  }
  if(!target)throw Error(disk?"Eject the TP-Link installer volume in Finder and leave the device connected.":"No TP-Link TX20U Plus 2357:013f found.");
  libusb_device_handle *h=nullptr;
  check(libusb_open(target,&h),"USB open");
  return h;
}
}
int tx20_check(bool switchMode){
  try{
    {
      wsdr::Ax8852a dev({});
      auto *h=dev.handle();
      auto info=identify(h);
      info.validate();
      if(info.super()||!switchMode)return 0;
      if(info.host==0xeaeaeaea||info.host==0xdeadbeef||info.host&(1u<<13))throw Error("Forced USB 2 or invalid mode register.");
      // Port of upstream tools/ax8852a/u3.py. Write the switch once, then discard the handle.
      uint32_t v=(info.pad&0xff0000ffu)|0x000b0f00u;
      fprintf(stderr,"Requesting USB 3 (%08x). Waiting for re-enumeration.\n",v);
      int rc=libusb_control_transfer(h,0x40,5,0xc4,0,reinterpret_cast<unsigned char*>(&v),4,600);
      if(rc!=4)fprintf(stderr,"USB control result during re-enumeration %d\n",rc);
    }
    std::string error;
    for(int i=0;i<28;i++){
      std::this_thread::sleep_for(500ms);
      try{
        wsdr::Ax8852a again({});
        if(!again.superspeed()&&i<26)continue;
        auto info=identify(again.handle());
        info.validate();
        if(info.super())return 0;
        error="Still at USB 2 speed.";
      }catch(const std::exception&e){error=e.what();}
    }
    throw Error(error);
  }catch(const std::exception&e){fprintf(stderr,"Error: %s\n",e.what());return 2;}
}
int tx20_stream(int ch,const std::atomic<bool>& stop,const std::function<bool(const uint8_t*,uint64_t)>& bank){
  try{
    if(ch<120||ch>190||!bank)throw Error("Invalid frequency or reader.");
    wsdr::Ax8852a dev({});
    auto info=identify(dev.handle());
    info.validate();
    if(!info.super())throw Error("Use --usb3 first.");
    if(readBoard(dev.handle())!=1)throw Error("Expected RFE 1. Stopping before initialization.");
    if(stop)return 0;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE,0);
    wsdr::StreamCfg cfg;
    cfg.live_igi=&cfg.la.igi;
    fprintf(stderr,"40 MS/s  ·  %d MHz  ·  starting RTL8852A RX\n",5000+5*ch);
    auto stats=dev.run(ch,cfg,[&](const uint8_t*b,const wsdr::BankInfo&bi){
      return bank(b,bi.seq);
    },&stop);
    fprintf(stderr,"banks %llu   gaps %llu   strays %llu   depth %u\n",stats.banks,stats.mid_drops,stats.strays,stats.depth);
    return 0;
  }catch(const std::exception &e){fprintf(stderr,"Error: %s\n",e.what());return 2;}
}
