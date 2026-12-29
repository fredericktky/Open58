// NVIDIA CUDA Driver API runtime (nvcuda.dll on Windows, libcuda.so.1 on Linux), loaded dynamically at run time
// with zero CUDA Toolkit build or runtime dependency. Compiles to clean no-op stubs on Android / Emscripten / macOS.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace hdz::cuda {

struct Info {
  bool available = false;
  bool enabled = true;
  std::string device_name;
  int sm_major = 0;
  int sm_minor = 0;
  int sms = 0;
};

// Which decoder stages may run on CUDA (bitmask).
// Default: the whole HDZero front end (resampler, sync, FFT, equalizer, demapper, doubts) and the block decoder, all through
// one shared scheduler. Not the MT7921AU's splitter: its samples go to the GPU and back, twice the traffic it saves the CPU
// (three adapters on a Ryzen 7 5800H with an RTX 3050: 1.24 cores for 1.40, but the PC's memory left with 6.9 GB/s of copying
// instead of 13.3, and 94 % of real time). KEPYUR_CUDA_STAGES=split,full,block turns it on.
enum Stage : unsigned {
  kStageBlocks = 1u << 0,
  kStageResample = 1u << 1,
  kStageEqualize = 1u << 2,
  kStageAsyncResample = 1u << 3,
  kStageFullGpu = 1u << 4,
  kStageSplit80 = 1u << 5,
  kStageDefault = kStageBlocks | kStageAsyncResample | kStageFullGpu,
  kStageAll = kStageBlocks | kStageResample | kStageEqualize | kStageAsyncResample | kStageFullGpu | kStageSplit80,
};

// Whether CUDA acceleration is enabled (respects KEPYUR_NO_CUDA=1 and set_enabled()).
bool enabled();
// Enable or disable CUDA acceleration at run time (for --no-cuda and CPU-vs-GPU tests).
void set_enabled(bool on);
// Which stages are enabled (respects KEPYUR_CUDA_STAGES=blocks|resample|equalize|all and set_stages()).
unsigned stages();
void set_stages(unsigned mask);
inline bool stage_enabled(Stage s) { return enabled() && (stages() & unsigned(s)) != 0; }
// True when enabled() and an NVIDIA CUDA GPU (>= sm_50) initialized its PTX module cleanly.
bool available();
inline bool available(Stage s) { return stage_enabled(s) && available(); }
// Device details for logging and /api/info.
Info info();

// ---- Internal CUDA Driver API wrappers (desktop only) ----
using CUresult = int;
using CUdevice = int;
using CUcontext = void *;
using CUmodule = void *;
using CUfunction = void *;
using CUstream = void *;
using CUevent = void *;
using CUgraph = void *;
using CUgraphExec = void *;
using CUdeviceptr = uint64_t;

struct Kernels {
  CUfunction decode_blocks = nullptr;
  CUfunction resample_dc = nullptr;
  CUfunction resample_dc_scan = nullptr;
  CUfunction resample_mix = nullptr;
  CUfunction resample_fir = nullptr;
  CUfunction resample_fir_ring = nullptr;
  CUfunction resample_copy_hist = nullptr;
  CUfunction resample_dc_fe = nullptr;
  CUfunction resample_dc_scan_fe = nullptr;
  CUfunction resample_mix_fe = nullptr;
  CUfunction resample_fir_ring_fe = nullptr;
  CUfunction resample_copy_hist_fe = nullptr;
  CUfunction eq_channel_gain = nullptr;
  CUfunction eq_mrc_weigh = nullptr;
  CUfunction eq_combine = nullptr;
  CUfunction eq_pow_scan = nullptr;
  CUfunction eq_demap = nullptr;
  CUfunction split80_unpack = nullptr;
  CUfunction split80_fir = nullptr;
  CUfunction split80_copy_hist = nullptr;
  CUfunction test_fft1024 = nullptr;
  CUfunction fe_step = nullptr;
  CUfunction spec_fft_pilots = nullptr;
  CUfunction spec_pll_scan = nullptr;
  CUfunction spec_band_ramp = nullptr;
  CUfunction spec_meta_scan = nullptr;
  CUfunction eq_channel_gain_fe = nullptr;
  CUfunction eq_mrc_weigh_fe = nullptr;
  CUfunction eq_combine_fe = nullptr;
  CUfunction eq_pow_scan_fe = nullptr;
  CUfunction eq_demap_fe = nullptr;
  CUfunction eq_carrier_err_fe = nullptr;
  CUfunction eq_carrier_apply_fe = nullptr;
  CUfunction eq_carry_slot0_fe = nullptr;
};

class Runtime {
 public:
  // Returns the initialized singleton, or nullptr if unavailable / disabled.
  static Runtime *get();

  bool ensure_ctx() const;
  // Another decoder's kernels, from their PTX, and one of them by its name; null: they do not load.
  CUmodule module(const char *ptx) const;
  CUfunction function(CUmodule m, const char *name) const;
  void name_thread(const char *name) const;  // the calling thread's, for profilers
  const Info &info() const { return info_; }
  const Kernels &kernels() const { return fn_; }

  bool alloc(CUdeviceptr &p, size_t bytes) const;
  void free(CUdeviceptr &p) const;
  bool alloc_host(void *&p, size_t bytes, unsigned int flags = 2) const;  // 2 = CU_MEMHOSTALLOC_PORTABLE
  void free_host(void *&p) const;
  bool stream_create(CUstream &s) const;
  void stream_destroy(CUstream &s) const;
  bool stream_sync(CUstream s) const;
  bool event_create(CUevent &e) const;
  void event_destroy(CUevent &e) const;
  bool event_record(CUevent e, CUstream s) const;
  bool event_sync(CUevent e) const;
  bool stream_wait_event(CUstream s, CUevent e) const;
  bool htod_async(CUdeviceptr dst, const void *src, size_t bytes, CUstream s) const;
  bool dtoh_async(void *dst, CUdeviceptr src, size_t bytes, CUstream s) const;
  bool dtod_async(CUdeviceptr dst, CUdeviceptr src, size_t bytes, CUstream s) const;
  bool memset_d8_async(CUdeviceptr dst, uint8_t val, size_t bytes, CUstream s) const;
  bool launch(CUfunction fn, unsigned gx, unsigned gy, unsigned gz, unsigned bx, unsigned by, unsigned bz,
              unsigned shared_bytes, CUstream s, void **params) const;
  bool graphs_supported() const;
  bool stream_begin_capture(CUstream s) const;
  bool stream_end_capture(CUstream s, CUgraph &g) const;
  bool graph_instantiate(CUgraphExec &exec, CUgraph g) const;
  void graph_destroy(CUgraph g) const;
  void graph_exec_destroy(CUgraphExec exec) const;
  bool graph_launch(CUgraphExec exec, CUstream s) const;

 private:
  friend Runtime *init_runtime_once();
  Runtime() = default;

  Info info_{};
  CUdevice dev_ = 0;
  CUcontext ctx_ = nullptr;
  CUmodule mod_ = nullptr;
  Kernels fn_{};

  struct Api;
  Api *api_ = nullptr;
};

// RAII wrappers that bind the CUDA context before allocating/freeing.
class DeviceBuf {
 public:
  DeviceBuf() = default;
  ~DeviceBuf() { reset(); }
  DeviceBuf(const DeviceBuf &) = delete;
  DeviceBuf &operator=(const DeviceBuf &) = delete;

  bool ensure(const Runtime *rt, size_t bytes) {
    if (bytes <= cap_ && ptr_ != 0) return true;
    reset();
    if (!rt || bytes == 0) return true;
    const size_t alloc_bytes = (bytes + 4095) & ~size_t(4095);
    if (!rt->alloc(ptr_, alloc_bytes)) return false;
    rt_ = rt;
    cap_ = alloc_bytes;
    return true;
  }
  void reset() {
    if (ptr_ && rt_) rt_->free(ptr_);
    ptr_ = 0;
    cap_ = 0;
    rt_ = nullptr;
  }
  CUdeviceptr get() const { return ptr_; }
  CUdeviceptr *ptr_addr() { return &ptr_; }
  size_t capacity() const { return cap_; }

 private:
  const Runtime *rt_ = nullptr;
  CUdeviceptr ptr_ = 0;
  size_t cap_ = 0;
};

class PinnedBuf {
 public:
  PinnedBuf() = default;
  ~PinnedBuf() { reset(); }
  PinnedBuf(const PinnedBuf &) = delete;
  PinnedBuf &operator=(const PinnedBuf &) = delete;

  bool ensure(const Runtime *rt, size_t bytes, unsigned int flags = 2) {
    if (bytes <= cap_ && ptr_ != nullptr) return true;
    reset();
    if (!rt || bytes == 0) return true;
    const size_t alloc_bytes = (bytes + 4095) & ~size_t(4095);
    if (!rt->alloc_host(ptr_, alloc_bytes, flags)) return false;
    rt_ = rt;
    cap_ = alloc_bytes;
    return true;
  }
  void reset() {
    if (ptr_ && rt_) rt_->free_host(ptr_);
    ptr_ = nullptr;
    cap_ = 0;
    rt_ = nullptr;
  }
  void *get() const { return ptr_; }
  template <class T> T *as() const { return static_cast<T *>(ptr_); }
  size_t capacity() const { return cap_; }

 private:
  const Runtime *rt_ = nullptr;
  void *ptr_ = nullptr;
  size_t cap_ = 0;
};

// One antenna's samples (int16 I, Q) in memory the GPU reads by itself: filled once, by whoever has the samples, and
// taken from there by GpuFrontEnd::process(..., pinned), with no copy between. Ordinary memory where there is no CUDA.
class IqBatch {
 public:
  bool reserve(size_t values) {
    if (values <= cap_) return true;
    const Runtime *rt = Runtime::get();
    if (n_ || !rt || !pin_.ensure(rt, values * sizeof(int16_t))) return false;
    cap_ = values;
    return true;
  }
  bool add(const int16_t *v, size_t values) {
    if (n_ + values > cap_) return false;
    // Past the cache, where the machine can (the GPU reads it from memory, and nothing here reads it again): a plain copy
    // first reads the memory it writes over, half as much traffic again.
    int16_t *d = pin_.as<int16_t>() + n_;
    size_t i = 0;
#if defined(__SSE2__)
    if ((reinterpret_cast<uintptr_t>(d) & 15) == 0) {
      for (; i + 32 <= values; i += 32)
        for (size_t k = 0; k < 32; k += 8)
          _mm_stream_si128(reinterpret_cast<__m128i *>(d + i + k), _mm_loadu_si128(reinterpret_cast<const __m128i *>(v + i + k)));
      _mm_sfence();
    }
#endif
    std::memcpy(d + i, v + i, (values - i) * sizeof(int16_t));
    n_ += values;
    return true;
  }
  int16_t *data() const { return pin_.as<int16_t>(); }
  size_t size() const { return n_; }
  void clear() { n_ = 0; }

 private:
  PinnedBuf pin_;
  size_t n_ = 0, cap_ = 0;
};

class Stream {
 public:
  Stream() = default;
  ~Stream() { reset(); }
  Stream(const Stream &) = delete;
  Stream &operator=(const Stream &) = delete;

  bool init(const Runtime *rt) {
    if (s_) return true;
    if (!rt || !rt->stream_create(s_)) return false;
    rt_ = rt;
    return true;
  }
  void reset() {
    if (s_ && rt_) rt_->stream_destroy(s_);
    s_ = nullptr;
    rt_ = nullptr;
  }
  CUstream get() const { return s_; }

 private:
  const Runtime *rt_ = nullptr;
  CUstream s_ = nullptr;
};

}  // namespace hdz::cuda
