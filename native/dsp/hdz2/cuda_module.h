// fpvDROID's HDZero decoder on an NVIDIA GPU: its kernels (cuda_kernels.cu), loaded once. The GPU itself, its memory and the
// order its work is done in are the first decoder's (../hdz/cuda_runtime.h, cuda_scheduler.h), which both share.
#pragma once
#include "../hdz/cuda_runtime.h"
#include "../hdz/cuda_scheduler.h"

namespace hdz2::cuda {

using hdz::cuda::CUdeviceptr;
using hdz::cuda::CUfunction;
using hdz::cuda::CUstream;
using hdz::cuda::DeviceBuf;
using hdz::cuda::PinnedBuf;
using hdz::cuda::Runtime;
using hdz::cuda::Scheduler;

struct Kernels {
  CUfunction draw, fit, judge, redraw, colour, pack;       // the picture
  CUfunction sums, offsets, mix, fir, unring;              // the resampler
  CUfunction fft, band, channel, cells, noise;             // the symbols
};
// Null without an NVIDIA GPU, with CUDA off (hdz::cuda::set_enabled), or where the kernels do not load.
const Kernels *kernels();

// f over a grid of gx x gy blocks of `block` threads, its arguments by value
template <class... A>
bool launch(const Runtime *rt, CUstream s, CUfunction f, size_t gx, size_t gy, unsigned block, A... a) {
  void *params[] = {&a...};
  return rt->launch(f, unsigned(gx), unsigned(gy), 1, block, 1, 1, 0, s, params);
}

}  // namespace hdz2::cuda
