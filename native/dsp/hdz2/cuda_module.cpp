#include "cuda_module.h"

#include <cstdio>

// (the kernels only where there can be such a GPU: ../hdz/cuda_runtime.cpp)
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
#include "cuda_kernels_ptx.h"
#else
namespace hdz2::cuda {
constexpr char kHdzCudaPtx[] = "";
}
#endif

namespace hdz2::cuda {

const Kernels *kernels() {
  if (!hdz::cuda::available()) return nullptr;  // (off now: not a reason never to load them)
  static Kernels k{};
  static const bool loaded = [] {
    const Runtime *const rt = Runtime::get();
    if (!rt || !Scheduler::get()) return false;
    const hdz::cuda::CUmodule m = rt->module(kHdzCudaPtx);
    if (!m) return false;
    const auto get = [&](CUfunction &f, const char *name) {
      f = rt->function(m, name);
      if (!f) std::fprintf(stderr, "hdz2 cuda: no kernel %s\n", name);
      return f != nullptr;
    };
    return get(k.draw, "h2_draw") && get(k.fit, "h2_fit") && get(k.judge, "h2_judge") && get(k.redraw, "h2_redraw") &&
           get(k.colour, "h2_colour") && get(k.pack, "h2_pack") && get(k.sums, "h2_sums") && get(k.offsets, "h2_offsets") &&
           get(k.mix, "h2_mix") && get(k.fir, "h2_fir") && get(k.unring, "h2_unring") && get(k.fft, "h2_fft") &&
           get(k.band, "h2_band") && get(k.channel, "h2_channel") && get(k.cells, "h2_cells") && get(k.noise, "h2_noise");
  }();
  return loaded ? &k : nullptr;
}

}  // namespace hdz2::cuda
