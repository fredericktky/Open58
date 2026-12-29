// NVIDIA CUDA GPU-accelerated Split80 (native/radio/split80.h):
// splits an 80 MS/s MT7921AU stream into two 40 MS/s streams (+-20 MHz) via 28-tap half-band FIR + dual NCO.
#pragma once
#include <cstddef>
#include <cstdint>

#include "cuda_runtime.h"

namespace hdz::cuda {

class Split80 {
 public:
  Split80();
  ~Split80() = default;
  Split80(const Split80 &) = delete;
  Split80 &operator=(const Split80 &) = delete;

  bool init();
  bool ready() const { return ready_; }
  void reset();
  void set_offset(int side, double hz);

  // Processes `n` (even) 64-bit radio words (low 24 bits = signed 12-bit I, Q), writing n/2 words to `lo` and `hi`.
  // Returns false on CUDA error (caller falls back to CPU Split80).
  bool run(const uint64_t *w, size_t n, uint64_t *lo, uint64_t *hi);

 private:
  bool ensure_capacity(size_t n);

  Runtime *rt_ = nullptr;
  bool ready_ = false;
  bool reset_pending_ = false;
  bool odd_ = false;
  double hz_[2] = {0.0, 0.0};
  double ph_[2] = {0.0, 0.0};
  size_t max_n_ = 0;

  PinnedBuf h_in_, h_lo_, h_hi_;
  DeviceBuf d_h_, d_in_, d_buf_i_, d_buf_q_, d_lo_, d_hi_;
};

}  // namespace hdz::cuda
