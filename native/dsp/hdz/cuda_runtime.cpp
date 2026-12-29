#include "cuda_runtime.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
#define HDZ_CUDA_SUPPORTED 1
#include "cuda_kernels_ptx.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define HDZ_CUDA_CALL __stdcall
#else
#include <dlfcn.h>
#define HDZ_CUDA_CALL
#endif
#else
#define HDZ_CUDA_SUPPORTED 0
#endif

namespace hdz::cuda {

namespace {

std::atomic<int> g_enabled{-1};    // -1: check env, 0: off, 1: on
std::atomic<unsigned> g_stages{0};  // 0: check env / default

bool env_disabled() {
  const char *v = std::getenv("KEPYUR_NO_CUDA");
  return v != nullptr && v[0] != '\0' && !(v[0] == '0' && v[1] == '\0');
}

unsigned env_stages() {
  const char *v = std::getenv("KEPYUR_CUDA_STAGES");
  if (!v || !*v) return kStageDefault;
  unsigned m = 0;
  if (std::strstr(v, "all")) m |= kStageAll;
  if (std::strstr(v, "block")) m |= kStageBlocks;
  if (std::strstr(v, "resample")) m |= kStageResample | kStageAsyncResample;
  if (std::strstr(v, "eq")) m |= kStageEqualize;
  if (std::strstr(v, "full")) m |= kStageFullGpu;
  if (std::strstr(v, "split")) m |= kStageSplit80;
  return m ? m : kStageDefault;
}

}  // namespace

bool enabled() {
  const int v = g_enabled.load(std::memory_order_relaxed);
  if (v >= 0) return v != 0;
  return !env_disabled();
}

void set_enabled(bool on) { g_enabled.store(on ? 1 : 0, std::memory_order_relaxed); }

unsigned stages() {
  const unsigned v = g_stages.load(std::memory_order_relaxed);
  return v ? v : env_stages();
}

void set_stages(unsigned mask) { g_stages.store(mask, std::memory_order_relaxed); }

#if !HDZ_CUDA_SUPPORTED

bool available() { return false; }
Info info() { return {false, enabled(), {}, 0, 0, 0}; }
Runtime *Runtime::get() { return nullptr; }
bool Runtime::ensure_ctx() const { return false; }
CUmodule Runtime::module(const char *) const { return nullptr; }
CUfunction Runtime::function(CUmodule, const char *) const { return nullptr; }
void Runtime::name_thread(const char *) const {}
bool Runtime::alloc(CUdeviceptr &, size_t) const { return false; }
void Runtime::free(CUdeviceptr &) const {}
bool Runtime::alloc_host(void *&, size_t, unsigned int) const { return false; }
void Runtime::free_host(void *&) const {}
bool Runtime::stream_create(CUstream &) const { return false; }
void Runtime::stream_destroy(CUstream &) const {}
bool Runtime::stream_sync(CUstream) const { return false; }
bool Runtime::event_create(CUevent &) const { return false; }
void Runtime::event_destroy(CUevent &) const {}
bool Runtime::event_record(CUevent, CUstream) const { return false; }
bool Runtime::event_sync(CUevent) const { return false; }
bool Runtime::stream_wait_event(CUstream, CUevent) const { return false; }
bool Runtime::htod_async(CUdeviceptr, const void *, size_t, CUstream) const { return false; }
bool Runtime::dtoh_async(void *, CUdeviceptr, size_t, CUstream) const { return false; }
bool Runtime::dtod_async(CUdeviceptr, CUdeviceptr, size_t, CUstream) const { return false; }
bool Runtime::memset_d8_async(CUdeviceptr, uint8_t, size_t, CUstream) const { return false; }
bool Runtime::launch(CUfunction, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, CUstream,
                     void **) const {
  return false;
}
bool Runtime::graphs_supported() const { return false; }
bool Runtime::stream_begin_capture(CUstream) const { return false; }
bool Runtime::stream_end_capture(CUstream, CUgraph &) const { return false; }
bool Runtime::graph_instantiate(CUgraphExec &, CUgraph) const { return false; }
void Runtime::graph_destroy(CUgraph) const {}
void Runtime::graph_exec_destroy(CUgraphExec) const {}
bool Runtime::graph_launch(CUgraphExec, CUstream) const { return false; }

#else

struct Runtime::Api {
  using fn_cuInit = CUresult(HDZ_CUDA_CALL *)(unsigned int);
  using fn_cuDeviceGetCount = CUresult(HDZ_CUDA_CALL *)(int *);
  using fn_cuDeviceGet = CUresult(HDZ_CUDA_CALL *)(CUdevice *, int);
  using fn_cuDeviceGetName = CUresult(HDZ_CUDA_CALL *)(char *, int, CUdevice);
  using fn_cuDeviceGetAttribute = CUresult(HDZ_CUDA_CALL *)(int *, int, CUdevice);
  using fn_cuDevicePrimaryCtxSetFlags = CUresult(HDZ_CUDA_CALL *)(CUdevice, unsigned int);
  using fn_cuDevicePrimaryCtxRetain = CUresult(HDZ_CUDA_CALL *)(CUcontext *, CUdevice);
  using fn_cuCtxSetCurrent = CUresult(HDZ_CUDA_CALL *)(CUcontext);
  using fn_cuModuleLoadDataEx = CUresult(HDZ_CUDA_CALL *)(CUmodule *, const void *, unsigned int, int *, void **);
  using fn_cuModuleLoadData = CUresult(HDZ_CUDA_CALL *)(CUmodule *, const void *);
  using fn_cuModuleGetFunction = CUresult(HDZ_CUDA_CALL *)(CUfunction *, CUmodule, const char *);
  using fn_cuMemAlloc = CUresult(HDZ_CUDA_CALL *)(CUdeviceptr *, size_t);
  using fn_cuMemFree = CUresult(HDZ_CUDA_CALL *)(CUdeviceptr);
  using fn_cuMemHostAlloc = CUresult(HDZ_CUDA_CALL *)(void **, size_t, unsigned int);
  using fn_cuMemFreeHost = CUresult(HDZ_CUDA_CALL *)(void *);
  using fn_cuStreamCreate = CUresult(HDZ_CUDA_CALL *)(CUstream *, unsigned int);
  using fn_cuStreamDestroy = CUresult(HDZ_CUDA_CALL *)(CUstream);
  using fn_cuStreamSynchronize = CUresult(HDZ_CUDA_CALL *)(CUstream);
  using fn_cuEventCreate = CUresult(HDZ_CUDA_CALL *)(CUevent *, unsigned int);
  using fn_cuEventDestroy = CUresult(HDZ_CUDA_CALL *)(CUevent);
  using fn_cuEventRecord = CUresult(HDZ_CUDA_CALL *)(CUevent, CUstream);
  using fn_cuEventSynchronize = CUresult(HDZ_CUDA_CALL *)(CUevent);
  using fn_cuStreamWaitEvent = CUresult(HDZ_CUDA_CALL *)(CUstream, CUevent, unsigned int);
  using fn_cuMemcpyHtoDAsync = CUresult(HDZ_CUDA_CALL *)(CUdeviceptr, const void *, size_t, CUstream);
  using fn_cuMemcpyDtoHAsync = CUresult(HDZ_CUDA_CALL *)(void *, CUdeviceptr, size_t, CUstream);
  using fn_cuMemcpyDtoDAsync = CUresult(HDZ_CUDA_CALL *)(CUdeviceptr, CUdeviceptr, size_t, CUstream);
  using fn_cuMemsetD8Async = CUresult(HDZ_CUDA_CALL *)(CUdeviceptr, uint8_t, size_t, CUstream);
  using fn_cuLaunchKernel = CUresult(HDZ_CUDA_CALL *)(CUfunction, unsigned, unsigned, unsigned, unsigned, unsigned,
                                                      unsigned, unsigned, CUstream, void **, void **);
  using fn_cuStreamBeginCapture = CUresult(HDZ_CUDA_CALL *)(CUstream, int);
  using fn_cuStreamEndCapture = CUresult(HDZ_CUDA_CALL *)(CUstream, CUgraph *);
  using fn_cuGraphInstantiateWithFlags = CUresult(HDZ_CUDA_CALL *)(CUgraphExec *, CUgraph, uint64_t);
  using fn_cuGraphDestroy = CUresult(HDZ_CUDA_CALL *)(CUgraph);
  using fn_cuGraphExecDestroy = CUresult(HDZ_CUDA_CALL *)(CUgraphExec);
  using fn_cuGraphLaunch = CUresult(HDZ_CUDA_CALL *)(CUgraphExec, CUstream);
  using fn_cuGetErrorString = CUresult(HDZ_CUDA_CALL *)(CUresult, const char **);

  fn_cuInit cuInit = nullptr;
  fn_cuDeviceGetCount cuDeviceGetCount = nullptr;
  fn_cuDeviceGet cuDeviceGet = nullptr;
  fn_cuDeviceGetName cuDeviceGetName = nullptr;
  fn_cuDeviceGetAttribute cuDeviceGetAttribute = nullptr;
  fn_cuDevicePrimaryCtxSetFlags cuDevicePrimaryCtxSetFlags = nullptr;
  fn_cuDevicePrimaryCtxRetain cuDevicePrimaryCtxRetain = nullptr;
  fn_cuCtxSetCurrent cuCtxSetCurrent = nullptr;
  fn_cuModuleLoadDataEx cuModuleLoadDataEx = nullptr;
  fn_cuModuleLoadData cuModuleLoadData = nullptr;
  fn_cuModuleGetFunction cuModuleGetFunction = nullptr;
  fn_cuMemAlloc cuMemAlloc = nullptr;
  fn_cuMemFree cuMemFree = nullptr;
  fn_cuMemHostAlloc cuMemHostAlloc = nullptr;
  fn_cuMemFreeHost cuMemFreeHost = nullptr;
  fn_cuStreamCreate cuStreamCreate = nullptr;
  fn_cuStreamDestroy cuStreamDestroy = nullptr;
  fn_cuStreamSynchronize cuStreamSynchronize = nullptr;
  fn_cuEventCreate cuEventCreate = nullptr;
  fn_cuEventDestroy cuEventDestroy = nullptr;
  fn_cuEventRecord cuEventRecord = nullptr;
  fn_cuEventSynchronize cuEventSynchronize = nullptr;
  fn_cuStreamWaitEvent cuStreamWaitEvent = nullptr;
  fn_cuMemcpyHtoDAsync cuMemcpyHtoDAsync = nullptr;
  fn_cuMemcpyDtoHAsync cuMemcpyDtoHAsync = nullptr;
  fn_cuMemcpyDtoDAsync cuMemcpyDtoDAsync = nullptr;
  fn_cuMemsetD8Async cuMemsetD8Async = nullptr;
  fn_cuLaunchKernel cuLaunchKernel = nullptr;
  fn_cuStreamBeginCapture cuStreamBeginCapture = nullptr;
  fn_cuStreamEndCapture cuStreamEndCapture = nullptr;
  fn_cuGraphInstantiateWithFlags cuGraphInstantiateWithFlags = nullptr;
  fn_cuGraphDestroy cuGraphDestroy = nullptr;
  fn_cuGraphExecDestroy cuGraphExecDestroy = nullptr;
  fn_cuGraphLaunch cuGraphLaunch = nullptr;
  fn_cuGetErrorString cuGetErrorString = nullptr;
};

namespace {

void *sym(void *lib, const char *a, const char *b = nullptr) {
#ifdef _WIN32
  void *p = reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(lib), a));
  if (!p && b) p = reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(lib), b));
  return p;
#else
  void *p = dlsym(lib, a);
  if (!p && b) p = dlsym(lib, b);
  return p;
#endif
}

template <class Fn>
bool load_sym(void *lib, Fn &out, const char *a, const char *b = nullptr) {
  out = reinterpret_cast<Fn>(sym(lib, a, b));
  return out != nullptr;
}

}  // namespace

Runtime *init_runtime_once() {
  // Intentionally heap-allocated and kept alive until process exit so OS reclaims CUDA state cleanly without
  // hitting Windows WDDM static-destructor teardown races inside nvcuda.dll.
  static std::once_flag once;
  static Runtime *rt = nullptr;
  std::call_once(once, [] {
#ifdef _WIN32
    void *lib = static_cast<void *>(LoadLibraryA("nvcuda.dll"));
#else
    void *lib = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) lib = dlopen("libcuda.so", RTLD_LAZY | RTLD_LOCAL);
#endif
    if (!lib) return;

    auto *api = new Runtime::Api();
    const bool ok =
        load_sym(lib, api->cuInit, "cuInit") &&
        load_sym(lib, api->cuDeviceGetCount, "cuDeviceGetCount") &&
        load_sym(lib, api->cuDeviceGet, "cuDeviceGet") &&
        load_sym(lib, api->cuDeviceGetName, "cuDeviceGetName") &&
        load_sym(lib, api->cuDeviceGetAttribute, "cuDeviceGetAttribute") &&
        load_sym(lib, api->cuDevicePrimaryCtxRetain, "cuDevicePrimaryCtxRetain") &&
        load_sym(lib, api->cuCtxSetCurrent, "cuCtxSetCurrent") &&
        load_sym(lib, api->cuModuleGetFunction, "cuModuleGetFunction") &&
        load_sym(lib, api->cuMemAlloc, "cuMemAlloc_v2", "cuMemAlloc") &&
        load_sym(lib, api->cuMemFree, "cuMemFree_v2", "cuMemFree") &&
        load_sym(lib, api->cuMemHostAlloc, "cuMemHostAlloc") &&
        load_sym(lib, api->cuMemFreeHost, "cuMemFreeHost") &&
        load_sym(lib, api->cuStreamCreate, "cuStreamCreate") &&
        load_sym(lib, api->cuStreamDestroy, "cuStreamDestroy_v2", "cuStreamDestroy") &&
        load_sym(lib, api->cuStreamSynchronize, "cuStreamSynchronize") &&
        load_sym(lib, api->cuEventCreate, "cuEventCreate") &&
        load_sym(lib, api->cuEventDestroy, "cuEventDestroy_v2", "cuEventDestroy") &&
        load_sym(lib, api->cuEventRecord, "cuEventRecord") &&
        load_sym(lib, api->cuEventSynchronize, "cuEventSynchronize") &&
        load_sym(lib, api->cuStreamWaitEvent, "cuStreamWaitEvent") &&
        load_sym(lib, api->cuMemcpyHtoDAsync, "cuMemcpyHtoDAsync_v2", "cuMemcpyHtoDAsync") &&
        load_sym(lib, api->cuMemcpyDtoHAsync, "cuMemcpyDtoHAsync_v2", "cuMemcpyDtoHAsync") &&
        load_sym(lib, api->cuMemcpyDtoDAsync, "cuMemcpyDtoDAsync_v2", "cuMemcpyDtoDAsync") &&
        load_sym(lib, api->cuMemsetD8Async, "cuMemsetD8Async") &&
        load_sym(lib, api->cuLaunchKernel, "cuLaunchKernel");
    load_sym(lib, api->cuDevicePrimaryCtxSetFlags, "cuDevicePrimaryCtxSetFlags_v2", "cuDevicePrimaryCtxSetFlags");
    load_sym(lib, api->cuModuleLoadDataEx, "cuModuleLoadDataEx");
    load_sym(lib, api->cuModuleLoadData, "cuModuleLoadData");
    load_sym(lib, api->cuStreamBeginCapture, "cuStreamBeginCapture_v2", "cuStreamBeginCapture");
    load_sym(lib, api->cuStreamEndCapture, "cuStreamEndCapture");
    load_sym(lib, api->cuGraphInstantiateWithFlags, "cuGraphInstantiateWithFlags");
    load_sym(lib, api->cuGraphDestroy, "cuGraphDestroy");
    load_sym(lib, api->cuGraphExecDestroy, "cuGraphExecDestroy");
    load_sym(lib, api->cuGraphLaunch, "cuGraphLaunch");
    load_sym(lib, api->cuGetErrorString, "cuGetErrorString");
    if (!ok || (!api->cuModuleLoadDataEx && !api->cuModuleLoadData)) {
      delete api;
      return;
    }

    if (api->cuInit(0) != 0) {
      delete api;
      return;
    }
    int count = 0;
    if (api->cuDeviceGetCount(&count) != 0 || count <= 0) {
      delete api;
      return;
    }
    int dev_idx = 0;
    if (const char *env_dev = std::getenv("KEPYUR_CUDA_DEVICE")) {
      const int v = std::atoi(env_dev);
      if (v >= 0 && v < count) dev_idx = v;
    }
    CUdevice dev = 0;
    if (api->cuDeviceGet(&dev, dev_idx) != 0) {
      delete api;
      return;
    }
    int maj = 0, min = 0, sms = 0;
    api->cuDeviceGetAttribute(&maj, 75, dev);  // CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR
    api->cuDeviceGetAttribute(&min, 76, dev);  // CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR
    api->cuDeviceGetAttribute(&sms, 16, dev);  // CU_DEVICE_ATTRIBUTE_MULTIPROCESSOR_COUNT
    if (maj < 5) {
      std::fprintf(stderr, "hdz cuda: device compute capability %d.%d < 5.0, falling back to CPU\n", maj, min);
      delete api;
      return;
    }
    char name[256] = {};
    api->cuDeviceGetName(name, sizeof name, dev);

    // CU_CTX_SCHED_BLOCKING_SYNC (0x04): wait threads sleep instead of busy-spinning CPU cores.
    if (api->cuDevicePrimaryCtxSetFlags) api->cuDevicePrimaryCtxSetFlags(dev, 4u);
    CUcontext ctx = nullptr;
    if (api->cuDevicePrimaryCtxRetain(&ctx, dev) != 0 || !ctx) {
      delete api;
      return;
    }
    if (api->cuCtxSetCurrent(ctx) != 0) {
      delete api;
      return;
    }

    CUmodule mod = nullptr;
    CUresult rc = 0;
    char err_log[4096] = {};
    if (api->cuModuleLoadDataEx) {
      // CU_JIT_ERROR_LOG_BUFFER = 5, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES = 6
      int opts[2] = {5, 6};
      void *vals[2] = {err_log, reinterpret_cast<void *>(sizeof err_log)};
      rc = api->cuModuleLoadDataEx(&mod, kHdzCudaPtx, 2, opts, vals);
    } else {
      rc = api->cuModuleLoadData(&mod, kHdzCudaPtx);
    }
    if (rc != 0 || !mod) {
      const char *err_s = "unknown";
      if (api->cuGetErrorString) api->cuGetErrorString(rc, &err_s);
      std::fprintf(stderr, "hdz cuda: PTX load failed (%s, rc=%d): %s\n", err_s, rc, err_log);
      delete api;
      return;
    }

    Kernels fn{};
    const auto get_fn = [&](CUfunction &out, const char *sym_name) -> bool {
      if (api->cuModuleGetFunction(&out, mod, sym_name) != 0 || !out) {
        std::fprintf(stderr, "hdz cuda: missing kernel %s\n", sym_name);
        return false;
      }
      return true;
    };
    const bool all_fn =
        get_fn(fn.decode_blocks, "hdz_decode_blocks") &&
        get_fn(fn.resample_dc, "hdz_resample_dc") &&
        get_fn(fn.resample_dc_scan, "hdz_resample_dc_scan") &&
        get_fn(fn.resample_mix, "hdz_resample_mix") &&
        get_fn(fn.resample_fir, "hdz_resample_fir") &&
        get_fn(fn.resample_fir_ring, "hdz_resample_fir_ring") &&
        get_fn(fn.resample_copy_hist, "hdz_resample_copy_hist") &&
        get_fn(fn.resample_dc_fe, "hdz_resample_dc_fe") &&
        get_fn(fn.resample_dc_scan_fe, "hdz_resample_dc_scan_fe") &&
        get_fn(fn.resample_mix_fe, "hdz_resample_mix_fe") &&
        get_fn(fn.resample_fir_ring_fe, "hdz_resample_fir_ring_fe") &&
        get_fn(fn.resample_copy_hist_fe, "hdz_resample_copy_hist_fe") &&
        get_fn(fn.eq_channel_gain, "hdz_eq_channel_gain") &&
        get_fn(fn.eq_mrc_weigh, "hdz_eq_mrc_weigh") &&
        get_fn(fn.eq_combine, "hdz_eq_combine") &&
        get_fn(fn.eq_pow_scan, "hdz_eq_pow_scan") &&
        get_fn(fn.eq_demap, "hdz_eq_demap") &&
        get_fn(fn.split80_unpack, "hdz_split80_unpack") &&
        get_fn(fn.split80_fir, "hdz_split80_fir") &&
        get_fn(fn.split80_copy_hist, "hdz_split80_copy_hist") &&
        get_fn(fn.test_fft1024, "hdz_test_fft1024") &&
        get_fn(fn.fe_step, "hdz_fe_step") &&
        get_fn(fn.spec_fft_pilots, "hdz_spec_fft_pilots") &&
        get_fn(fn.spec_pll_scan, "hdz_spec_pll_scan") &&
        get_fn(fn.spec_band_ramp, "hdz_spec_band_ramp") &&
        get_fn(fn.spec_meta_scan, "hdz_spec_meta_scan") &&
        get_fn(fn.eq_channel_gain_fe, "hdz_eq_channel_gain_fe") &&
        get_fn(fn.eq_mrc_weigh_fe, "hdz_eq_mrc_weigh_fe") &&
        get_fn(fn.eq_combine_fe, "hdz_eq_combine_fe") &&
        get_fn(fn.eq_pow_scan_fe, "hdz_eq_pow_scan_fe") &&
        get_fn(fn.eq_demap_fe, "hdz_eq_demap_fe") &&
        get_fn(fn.eq_carrier_err_fe, "hdz_eq_carrier_err_fe") &&
        get_fn(fn.eq_carrier_apply_fe, "hdz_eq_carrier_apply_fe") &&
        get_fn(fn.eq_carry_slot0_fe, "hdz_eq_carry_slot0_fe");
    if (!all_fn) {
      delete api;
      return;
    }

    auto *r = new Runtime();
    r->dev_ = dev;
    r->ctx_ = ctx;
    r->mod_ = mod;
    r->fn_ = fn;
    r->api_ = api;
    r->info_ = {true, true, name, maj, min, sms};
    rt = r;
  });
  return rt;
}

Runtime *Runtime::get() {
  if (!enabled()) return nullptr;
  return init_runtime_once();
}

bool available() { return Runtime::get() != nullptr; }

Info info() {
  if (!enabled()) return {false, false, {}, 0, 0, 0};
  const Runtime *rt = init_runtime_once();
  if (!rt) return {false, true, {}, 0, 0, 0};
  return rt->info();
}

void Runtime::name_thread(const char *name) const {
#ifdef _WIN32
  using Describe = HRESULT(WINAPI *)(HANDLE, PCWSTR);
  if (const auto describe = reinterpret_cast<Describe>(
          reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"))))
    describe(GetCurrentThread(), std::wstring(name, name + std::strlen(name)).c_str());
#else
  (void)name;
#endif
}

bool Runtime::ensure_ctx() const {
  thread_local CUcontext bound = nullptr;
  if (bound == ctx_) return true;
  if (api_->cuCtxSetCurrent(ctx_) != 0) return false;
  bound = ctx_;
  return true;
}

CUmodule Runtime::module(const char *ptx) const {
  if (!ensure_ctx()) return nullptr;
  CUmodule m = nullptr;
  char err[4096] = {};
  int opts[2] = {5, 6};  // CU_JIT_ERROR_LOG_BUFFER, and its size
  void *vals[2] = {err, reinterpret_cast<void *>(sizeof err)};
  const CUresult rc = api_->cuModuleLoadDataEx ? api_->cuModuleLoadDataEx(&m, ptx, 2, opts, vals) : api_->cuModuleLoadData(&m, ptx);
  if (rc != 0) std::fprintf(stderr, "hdz cuda: PTX load failed (rc=%d): %s\n", rc, err);
  return rc == 0 ? m : nullptr;
}

CUfunction Runtime::function(CUmodule m, const char *name) const {
  CUfunction f = nullptr;
  return ensure_ctx() && api_->cuModuleGetFunction(&f, m, name) == 0 ? f : nullptr;
}

bool Runtime::alloc(CUdeviceptr &p, size_t bytes) const {
  if (!ensure_ctx()) return false;
  return api_->cuMemAlloc(&p, bytes) == 0;
}

void Runtime::free(CUdeviceptr &p) const {
  if (!p) return;
  if (ensure_ctx()) api_->cuMemFree(p);
  p = 0;
}

bool Runtime::alloc_host(void *&p, size_t bytes, unsigned int flags) const {
  if (!ensure_ctx()) return false;
  return api_->cuMemHostAlloc(&p, bytes, flags) == 0;
}

void Runtime::free_host(void *&p) const {
  if (!p) return;
  if (ensure_ctx()) api_->cuMemFreeHost(p);
  p = nullptr;
}

bool Runtime::stream_create(CUstream &s) const {
  if (!ensure_ctx()) return false;
  return api_->cuStreamCreate(&s, 1u) == 0;  // 1 = CU_STREAM_NON_BLOCKING
}

void Runtime::stream_destroy(CUstream &s) const {
  if (!s) return;
  if (ensure_ctx()) api_->cuStreamDestroy(s);
  s = nullptr;
}

bool Runtime::stream_sync(CUstream s) const {
  if (!ensure_ctx()) return false;
  return api_->cuStreamSynchronize(s) == 0;
}

bool Runtime::event_create(CUevent &e) const {
  if (!ensure_ctx()) return false;
  return api_->cuEventCreate(&e, 2u) == 0;  // 2 = CU_EVENT_DISABLE_TIMING
}

void Runtime::event_destroy(CUevent &e) const {
  if (!e) return;
  if (ensure_ctx()) api_->cuEventDestroy(e);
  e = nullptr;
}

bool Runtime::event_record(CUevent e, CUstream s) const {
  if (!ensure_ctx()) return false;
  return api_->cuEventRecord(e, s) == 0;
}

bool Runtime::event_sync(CUevent e) const {
  if (!ensure_ctx()) return false;
  return api_->cuEventSynchronize(e) == 0;
}

bool Runtime::stream_wait_event(CUstream s, CUevent e) const {
  if (!ensure_ctx()) return false;
  return api_->cuStreamWaitEvent(s, e, 0u) == 0;
}

bool Runtime::htod_async(CUdeviceptr dst, const void *src, size_t bytes, CUstream s) const {
  if (!ensure_ctx()) return false;
  return api_->cuMemcpyHtoDAsync(dst, src, bytes, s) == 0;
}

bool Runtime::dtoh_async(void *dst, CUdeviceptr src, size_t bytes, CUstream s) const {
  if (!ensure_ctx()) return false;
  return api_->cuMemcpyDtoHAsync(dst, src, bytes, s) == 0;
}

bool Runtime::dtod_async(CUdeviceptr dst, CUdeviceptr src, size_t bytes, CUstream s) const {
  if (!ensure_ctx()) return false;
  return api_->cuMemcpyDtoDAsync(dst, src, bytes, s) == 0;
}

bool Runtime::memset_d8_async(CUdeviceptr dst, uint8_t val, size_t bytes, CUstream s) const {
  if (!ensure_ctx()) return false;
  return api_->cuMemsetD8Async(dst, val, bytes, s) == 0;
}

bool Runtime::launch(CUfunction fn, unsigned gx, unsigned gy, unsigned gz, unsigned bx, unsigned by, unsigned bz,
                     unsigned shared_bytes, CUstream s, void **params) const {
  if (!ensure_ctx()) return false;
  return api_->cuLaunchKernel(fn, gx, gy, gz, bx, by, bz, shared_bytes, s, params, nullptr) == 0;
}

bool Runtime::graphs_supported() const {
  return api_ && api_->cuStreamBeginCapture && api_->cuStreamEndCapture && api_->cuGraphInstantiateWithFlags &&
         api_->cuGraphDestroy && api_->cuGraphExecDestroy && api_->cuGraphLaunch;
}

bool Runtime::stream_begin_capture(CUstream s) const {
  if (!graphs_supported() || !ensure_ctx()) return false;
  return api_->cuStreamBeginCapture(s, 1) == 0;  // 1 = CU_STREAM_CAPTURE_MODE_THREAD_LOCAL
}

bool Runtime::stream_end_capture(CUstream s, CUgraph &g) const {
  if (!graphs_supported() || !ensure_ctx()) return false;
  return api_->cuStreamEndCapture(s, &g) == 0 && g != nullptr;
}

bool Runtime::graph_instantiate(CUgraphExec &exec, CUgraph g) const {
  if (!graphs_supported() || !ensure_ctx()) return false;
  return api_->cuGraphInstantiateWithFlags(&exec, g, 0ull) == 0 && exec != nullptr;
}

void Runtime::graph_destroy(CUgraph g) const {
  if (!g || !graphs_supported()) return;
  if (ensure_ctx()) api_->cuGraphDestroy(g);
}

void Runtime::graph_exec_destroy(CUgraphExec exec) const {
  if (!exec || !graphs_supported()) return;
  if (ensure_ctx()) api_->cuGraphExecDestroy(exec);
}

bool Runtime::graph_launch(CUgraphExec exec, CUstream s) const {
  if (!exec || !graphs_supported() || !ensure_ctx()) return false;
  return api_->cuGraphLaunch(exec, s) == 0;
}

#endif  // HDZ_CUDA_SUPPORTED

}  // namespace hdz::cuda
