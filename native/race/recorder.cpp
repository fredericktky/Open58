#include "recorder.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <initguid.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#endif

namespace kp {

int64_t steady_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

namespace {
struct Matrix {
  int yr, yg, yb, ur, ug, ub, vr, vg, vb;
};
constexpr Matrix k709{47, 157, 16, -26, -86, 112, 112, -102, -10};
constexpr Matrix k601{66, 129, 25, -38, -74, 112, 112, -94, -18};

void convert_rows(const uint8_t *a, const uint8_t *b, uint8_t *ya, uint8_t *yb, uint8_t *uv, int w, const Matrix &m) {
  for (int row = 0; row < 2; row++) {
    const uint8_t *s = row ? b : a;
    uint8_t *y = row ? yb : ya;
    for (int x = 0; x < w; x++)
      y[x] = static_cast<uint8_t>(((m.yr * s[4 * x] + m.yg * s[4 * x + 1] + m.yb * s[4 * x + 2] + 128) >> 8) + 16);
  }
  for (int x = 0; x < w / 2; x++) {
    const int i = 8 * x;
    const int r = a[i] + a[i + 4] + b[i] + b[i + 4];
    const int g = a[i + 1] + a[i + 5] + b[i + 1] + b[i + 5];
    const int bl = a[i + 2] + a[i + 6] + b[i + 2] + b[i + 6];
    uv[2 * x] = static_cast<uint8_t>(((m.ur * r + m.ug * g + m.ub * bl + 512) >> 10) + 128);
    uv[2 * x + 1] = static_cast<uint8_t>(((m.vr * r + m.vg * g + m.vb * bl + 512) >> 10) + 128);
  }
}
}  // namespace

void rgbx_to_nv12(const uint8_t *rgbx, int sw, int sh, uint8_t *nv12, int dw, int dh) {
  const Matrix &m = dh >= 720 ? k709 : k601;
  uint8_t *uv = nv12 + static_cast<size_t>(dw) * dh;
  const bool same = sw == dw && sh == dh;
  std::vector<uint8_t> line;
  std::vector<int> col;
  if (!same) {
    line.resize(static_cast<size_t>(dw) * 8);
    col.resize(dw);
    for (int x = 0; x < dw; x++) col[x] = static_cast<int>(static_cast<int64_t>(x) * sw / dw);
  }
  for (int y = 0; y + 1 < dh; y += 2) {
    const uint8_t *rows[2];
    for (int k = 0; k < 2; k++) {
      if (same) {
        rows[k] = rgbx + static_cast<size_t>(y + k) * sw * 4;
      } else {
        const uint8_t *s = rgbx + static_cast<size_t>(static_cast<int64_t>(y + k) * sh / dh) * sw * 4;
        uint8_t *d = line.data() + static_cast<size_t>(k) * dw * 4;
        for (int x = 0; x < dw; x++) std::memcpy(d + 4 * x, s + 4 * col[x], 4);
        rows[k] = d;
      }
    }
    convert_rows(rows[0], rows[1], nv12 + static_cast<size_t>(y) * dw, nv12 + static_cast<size_t>(y + 1) * dw,
                 uv + static_cast<size_t>(y / 2) * dw, dw, m);
  }
}

int nominal_fps(const std::vector<int64_t> &t_us) {
  if (t_us.size() < 3) return 60;
  std::vector<int64_t> d;
  for (size_t i = 1; i < t_us.size(); i++) d.push_back(std::max<int64_t>(1, t_us[i] - t_us[i - 1]));
  std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
  const double fps = 1e6 / static_cast<double>(d[d.size() / 2]);
  int best = 60;
  for (int f : {25, 30, 50, 60, 90})
    if (std::abs(f - fps) < std::abs(best - fps)) best = f;
  return best;
}

#ifdef _WIN32
namespace {

// Media Foundation, loaded at run time: Windows "N" editions come without it, and must still run the rest of the app.
struct Mf {
  HRESULT(WINAPI *startup)(ULONG, DWORD) = nullptr;
  HRESULT(WINAPI *media_type)(IMFMediaType **) = nullptr;
  HRESULT(WINAPI *attributes)(IMFAttributes **, UINT32) = nullptr;
  HRESULT(WINAPI *sample)(IMFSample **) = nullptr;
  HRESULT(WINAPI *buffer)(DWORD, IMFMediaBuffer **) = nullptr;
  HRESULT(WINAPI *writer)(LPCWSTR, IMFByteStream *, IMFAttributes *, IMFSinkWriter **) = nullptr;
  bool ok = false;

  template <class F>
  static void get(F &f, HMODULE m, const char *name) {
    f = m ? reinterpret_cast<F>(reinterpret_cast<void *>(GetProcAddress(m, name))) : nullptr;
  }
  Mf() {
    HMODULE plat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    get(startup, plat, "MFStartup");
    get(media_type, plat, "MFCreateMediaType");
    get(attributes, plat, "MFCreateAttributes");
    get(sample, plat, "MFCreateSample");
    get(buffer, plat, "MFCreateMemoryBuffer");
    get(writer, rw, "MFCreateSinkWriterFromURL");
    ok = startup && media_type && attributes && sample && buffer && writer && SUCCEEDED(startup(MF_VERSION, 0));
  }
};
Mf &mf() {
  static Mf m;
  return m;
}

template <class T>
struct Com {
  T *p = nullptr;
  Com() = default;
  Com(const Com &) = delete;
  Com &operator=(const Com &) = delete;
  ~Com() { reset(); }
  void reset() {
    if (p) p->Release();
    p = nullptr;
  }
  T *operator->() const { return p; }
  T **operator&() { return &p; }
};

HRESULT set_pair(IMFMediaType *t, const GUID &k, UINT32 a, UINT32 b) {
  return t->SetUINT64(k, (static_cast<UINT64>(a) << 32) | b);
}

class Mp4Writer {
public:
  bool open(const std::filesystem::path &file, int w, int h, int fps, double quality, bool gpu, std::string &err) {
    if (!mf().ok) {
      err = "Windows' video encoder (Media Foundation) is missing. On Windows N, install the Media Feature Pack.";
      return false;
    }
    HRESULT hr = S_OK;
    const auto step = [&](HRESULT r, const char *what) {
      if (FAILED(r) && SUCCEEDED(hr)) {
        hr = r;
        char b[128];
        std::snprintf(b, sizeof b, "%s failed (0x%08lx)", what, static_cast<unsigned long>(r));
        err = b;
      }
      return SUCCEEDED(hr);
    };
    const UINT32 bitrate = static_cast<UINT32>(std::clamp(quality * w * h * fps, 1.5e6, 40e6));
    Com<IMFAttributes> at, enc;
    Com<IMFMediaType> out, in;
    if (!step(mf().attributes(&at, 5), "MFCreateAttributes")) return false;
    at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, gpu);
    // (without this the writer makes WriteSample wait, down to some 25 frames a second here)
    at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    at->SetUINT32(MF_LOW_LATENCY, TRUE);
    at->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);
    if (!step(mf().writer(file.wstring().c_str(), nullptr, at.p, &_wr), "creating the file")) return false;
    if (!step(mf().media_type(&out), "MFCreateMediaType")) return false;
    const auto common = [&](IMFMediaType *t) {
      t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
      t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
      set_pair(t, MF_MT_FRAME_SIZE, w, h);
      set_pair(t, MF_MT_FRAME_RATE, fps, 1);
      set_pair(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
      t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
      t->SetUINT32(MF_MT_YUV_MATRIX, h >= 720 ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601);
    };
    common(out.p);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    if (!step(_wr->AddStream(out.p, &_stream), "adding the H.264 stream")) return false;
    if (!step(mf().media_type(&in), "MFCreateMediaType")) return false;
    common(in.p);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    in->SetUINT32(MF_MT_DEFAULT_STRIDE, w);
    if (!step(mf().attributes(&enc, 4), "MFCreateAttributes")) return false;
    enc->SetUINT32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    enc->SetUINT32(CODECAPI_AVEncCommonMeanBitRate, bitrate);
    enc->SetUINT32(CODECAPI_AVEncMPVGOPSize, fps / 2);  // a key frame each half second: quick seeking and stepping
    enc->SetUINT32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    HRESULT r = _wr->SetInputMediaType(_stream, in.p, enc.p);
    if (FAILED(r)) r = _wr->SetInputMediaType(_stream, in.p, nullptr);  // an encoder that refuses the settings
    if (!step(r, "starting the H.264 encoder")) return false;
    return step(_wr->BeginWriting(), "BeginWriting");
  }

  bool write(const std::vector<uint8_t> &nv12, int64_t t_us, int64_t dur_us, std::string &err) {
    Com<IMFMediaBuffer> buf;
    Com<IMFSample> s;
    BYTE *p = nullptr;
    HRESULT hr = mf().buffer(static_cast<DWORD>(nv12.size()), &buf);
    if (SUCCEEDED(hr)) hr = buf->Lock(&p, nullptr, nullptr);
    if (SUCCEEDED(hr)) {
      std::memcpy(p, nv12.data(), nv12.size());
      buf->Unlock();
      buf->SetCurrentLength(static_cast<DWORD>(nv12.size()));
      hr = mf().sample(&s);
    }
    if (SUCCEEDED(hr)) hr = s->AddBuffer(buf.p);
    if (SUCCEEDED(hr)) {
      s->SetSampleTime(t_us * 10);
      s->SetSampleDuration(dur_us * 10);  // the file's times are these, added up
      hr = _wr->WriteSample(_stream, s.p);
    }
    if (FAILED(hr)) {
      char b[96];
      std::snprintf(b, sizeof b, "writing the recording failed (0x%08lx)", static_cast<unsigned long>(hr));
      err = b;
      return false;
    }
    return true;
  }

  // The time (us) up to which pictures have come out of the encoder, -1 if it does not say
  int64_t encoded() const {
    MF_SINK_WRITER_STATISTICS st{};
    st.cb = sizeof st;
    if (!_wr.p || FAILED(_wr->GetStatistics(_stream, &st))) return -1;
    return st.llLastTimestampProcessed / 10;
  }

  void close() {
    if (_wr.p) _wr->Finalize();
    _wr.reset();
  }

private:
  Com<IMFSinkWriter> _wr;
  DWORD _stream = 0;
};

struct ComThread {
  ComThread() { CoInitializeEx(nullptr, COINIT_MULTITHREADED); }
  ~ComThread() { CoUninitialize(); }
};
}  // namespace
#else
namespace {
class Mp4Writer {
public:
  bool open(const std::filesystem::path &, int, int, int, double, bool, std::string &err) {
    err = "recording needs Windows";
    return false;
  }
  bool write(const std::vector<uint8_t> &, int64_t, int64_t, std::string &) { return false; }
  int64_t encoded() const { return -1; }
  void close() {}
};
struct ComThread {};
}  // namespace
#endif

namespace {
constexpr size_t kMaxQueue = 20;                // frames waiting to be converted: about a third of a second
constexpr size_t kProbeFrames = 8;              // frames looked at for the frame rate before the encoder starts
constexpr size_t kMaxWaitingBytes = 220u << 20; // pictures waiting for the encoder: some 4 s
constexpr int64_t kHoldUs = 1000000;            // no picture: the last one again this often, so the file goes on in real time
constexpr int64_t kOpenLimitUs = 12000000;      // the encoder counts as stuck when it takes longer than this to start,
constexpr int64_t kStuckUs = 2500000;           // ... to take a picture, or to give any out, ...
constexpr int64_t kCloseLimitUs = 6000000;      // ... or to close the file
constexpr int kMaxParts = 4;

using Picture = std::shared_ptr<std::vector<uint8_t>>;  // NV12
struct Shown {
  Picture px;
  int64_t t, dur;
};

// One file, and the only thread that calls Windows' encoder for it. Rarely, a driver never comes back from a call: then
// the thread is left behind with all it holds (hence shared), and the recording goes on in another file. What the
// stuck one had written stays playable.
struct Part {
  std::filesystem::path file;
  int w, h, fps;
  double quality;
  bool gpu;

  std::mutex m;
  std::condition_variable cv;
  std::deque<Shown> q;
  bool end = false, done = false, abandoned = false;
  std::string err;
  std::atomic<int64_t> since{0};  // when the call going on began (steady_us; 0: none)
  std::atomic<int64_t> limit{0};
  int stall_test = 0;  // KP_REC_STALL: hang after this many pictures (tests)

  // Its thread. Only this touches wr, so nothing but the Part has to outlive it.
  static void run(std::shared_ptr<Part> p) {
    [[maybe_unused]] ComThread com;
    Mp4Writer wr;
    std::string e;
    const auto call = [&](int64_t limit, auto &&f) {
      p->limit = limit;
      p->since = steady_us();
      f();
      p->since = 0;
    };
    bool ok = false;
    call(kOpenLimitUs, [&] { ok = wr.open(p->file, p->w, p->h, p->fps, p->quality, p->gpu, e); });
    int64_t out = -1, moved = steady_us();
    for (int n = 0; ok; n++) {
      Shown s;
      {
        std::unique_lock<std::mutex> l(p->m);
        p->cv.wait(l, [&] { return p->end || !p->q.empty(); });
        if (p->abandoned || p->q.empty()) break;
        s = std::move(p->q.front());
        p->q.pop_front();
      }
      call(kStuckUs, [&] {
        ok = wr.write(*s.px, s.t, s.dur, e);
        while (p->stall_test && n >= p->stall_test) std::this_thread::sleep_for(std::chrono::seconds(1));
      });
      // Pictures go in without waiting for any to come out, so a stuck encoder shows only in what it gives out.
      if (n % 30 == 29) {
        const int64_t now = steady_us(), enc = wr.encoded();
        if (enc < 0 || enc != out || s.t - enc < kStuckUs) out = enc, moved = now;
        else if (now - moved > kStuckUs) p->limit = 0, p->since = now, std::this_thread::sleep_for(std::chrono::hours(1));
      }
    }
    call(kCloseLimitUs, [&] { wr.close(); });
    std::lock_guard<std::mutex> l(p->m);
    if (!ok) p->err = e.empty() ? "recording failed" : e;
    p->done = true;
    p->cv.notify_all();
  }

  bool stuck() const {
    const int64_t s = since;
    return s && steady_us() - s > limit;
  }
};
}  // namespace

VideoRecorder::VideoRecorder(std::filesystem::path file, int64_t t0_us, double quality)
    : _file(std::move(file)), _t0(t0_us), _quality(quality), _th([this] { run(); }) {}

VideoRecorder::~VideoRecorder() { finish(steady_us()); }

void VideoRecorder::push(std::shared_ptr<const void> keep, const uint8_t *rgbx, int w, int h, int64_t t_us) {
  {
    std::lock_guard<std::mutex> l(_m);
    if (_stop || !_st.error.empty() || t_us < _t0) return;
    if (_q.size() >= kMaxQueue) {
      _st.dropped++;
      return;
    }
    _q.push_back({std::move(keep), rgbx, w, h, t_us});
  }
  _cv.notify_one();
}

void VideoRecorder::finish(int64_t t_end_us) {
  {
    std::lock_guard<std::mutex> l(_m);
    if (!_stop) _t_end = t_end_us;
    _stop = true;
  }
  _cv.notify_one();
  if (_th.joinable()) _th.join();
}

RecStats VideoRecorder::stats() const {
  std::lock_guard<std::mutex> l(_m);
  return _st;
}

void VideoRecorder::run() {
  std::shared_ptr<Part> part;
  int parts = 0, w = 0, h = 0, fps = 60;
  Picture held;  // the picture at `last`: handed on when the next one says how long it was shown
  int64_t last = -1;
  std::string err;
  std::deque<Shown> recent;  // handed on in the last seconds: what a stuck encoder may have swallowed

  const auto begin_part = [&](bool gpu) {
    part = std::make_shared<Part>();
    std::filesystem::path f = _file;
    if (parts) f.replace_filename(_file.stem().string() + "_" + std::to_string(parts + 1) + _file.extension().string());
    part->file = f;
    part->w = w;
    part->h = h;
    part->fps = fps;
    part->quality = _quality;
    part->gpu = gpu;
    if (const char *st = parts ? nullptr : std::getenv("KP_REC_STALL")) part->stall_test = std::atoi(st);
    parts++;
    std::thread(Part::run, part).detach();
  };
  const auto hand = [&](const Shown &s) {
    std::lock_guard<std::mutex> l(part->m);
    if (part->q.size() > 1 && part->q.size() * s.px->size() >= kMaxWaitingBytes) {
      part->q.back().dur += s.dur;  // not kept: the one before stays on
      std::lock_guard<std::mutex> ls(_m);
      _st.dropped++;
    } else {
      part->q.push_back(s);
    }
    part->cv.notify_one();
  };
  const auto black = [&] {
    auto b = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(w) * h * 3 / 2, 16);
    std::fill(b->begin() + static_cast<size_t>(w) * h, b->end(), 128);
    return b;
  };
  // The encoder is stuck: on in another file, by the CPU's encoder. It has the same time line (black before), so a
  // player only changes files.
  const auto next_part = [&] {
    if (parts >= kMaxParts) return err = "the video encoder stops working on this PC", false;
    {
      std::lock_guard<std::mutex> l(part->m);
      part->abandoned = part->end = true;
      part->q.clear();
      part->cv.notify_all();
    }
    begin_part(false);
    const int64_t from = recent.empty() ? std::max<int64_t>(last, 0) : recent.front().t;
    const Picture b = black();
    for (int64_t t = 0; t < from; t += kHoldUs) hand({b, t, std::min(kHoldUs, from - t)});
    for (const Shown &s : recent) hand(s);
    std::lock_guard<std::mutex> l(_m);
    _st.parts.push_back({part->file.filename().string(), from / 1000});
    return true;
  };
  const auto check = [&] {  // the part's own trouble, or it being stuck
    if (!part) return true;
    {
      std::lock_guard<std::mutex> l(part->m);
      if (part->done && !part->err.empty()) return err = part->err, false;
    }
    return !part->stuck() || next_part();
  };
  // the held picture is shown until t
  const auto until = [&](int64_t t) {
    if (t <= last) return;
    if (held) {
      const Shown s{held, last, t - last};
      hand(s);
      recent.push_back(s);
      while (recent.size() > 1 && (t - recent.front().t > 2 * kStuckUs || recent.size() * held->size() > kMaxWaitingBytes / 2)) recent.pop_front();
    }
    last = t;
    std::lock_guard<std::mutex> l(_m);
    _st.duration_ms = t / 1000;
  };

  bool ok = true;
  while (ok) {
    Item it{};
    bool have = false, stopping = false;
    int64_t t_end = 0;
    {
      std::unique_lock<std::mutex> l(_m);
      if (!part)
        _cv.wait(l, [&] { return _stop || _q.size() >= kProbeFrames; });
      else
        _cv.wait_for(l, std::chrono::milliseconds(250), [&] { return _stop || !_q.empty(); });
      stopping = _stop;
      t_end = _t_end;
      if (!part) {
        std::vector<int64_t> ts;
        for (const Item &q : _q) ts.push_back(q.t_us);
        fps = nominal_fps(ts);
      }
      if (!_q.empty()) {
        it = std::move(_q.front());
        _q.pop_front();
        have = true;
      }
    }
    if (have) {
      const int64_t t = it.t_us - _t0;
      if (!part) {
        w = it.w & ~1;
        h = it.h & ~1;
        begin_part(true);
        held = black();
        {
          std::lock_guard<std::mutex> l(_m);
          _st.width = w;
          _st.height = h;
          _st.fps = fps;
          _st.first_ms = t / 1000;
        }
        for (int64_t b = 0; b < t; b += kHoldUs) until(b);  // black until the first picture
      }
      if (t > last) {  // (not one that waited behind a held picture)
        until(t);
        held = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(w) * h * 3 / 2);
        rgbx_to_nv12(it.rgbx, it.w, it.h, held->data(), w, h);
      }
      it.keep.reset();
      std::lock_guard<std::mutex> l(_m);
      _st.frames++;
    } else if (stopping) {
      if (part) until(std::max(t_end - _t0, last + 16667));  // the last picture
      break;
    } else if (part && steady_us() - _t0 > last + kHoldUs) {
      until(steady_us() - _t0);
    }
    ok = check();
  }
  // Close the file; should the encoder get stuck now, a part by the CPU takes the last seconds.
  while (ok && part) {
    std::unique_lock<std::mutex> l(part->m);
    part->end = true;
    part->cv.notify_all();
    if (part->cv.wait_for(l, std::chrono::milliseconds(100), [&] { return part->done; })) {
      err = part->err;
      ok = err.empty();
      break;
    }
    l.unlock();
    ok = check();
  }
  if (!ok) {
    std::lock_guard<std::mutex> l(_m);
    _st.error = err.empty() ? "recording failed" : err;
    _q.clear();
  }
}

}  // namespace kp
