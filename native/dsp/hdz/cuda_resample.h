// NVIDIA CUDA polyphase resampler for HDZero (resample.h): 40 MS/s int16 IQ -> 27/17 MS/s complex<float>
// for 1 or 2 antennas in one GPU submission.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>

#include "band.h"
#include "cuda_runtime.h"

namespace hdz::cuda {

class Resampler {
 public:
  Resampler(double offset_hz, Band band, int ants = 1);
  ~Resampler() { discard_async(); }
  Resampler(const Resampler &) = delete;
  Resampler &operator=(const Resampler &) = delete;

  bool init();
  bool ready() const { return ready_; }
  int ants() const { return ants_; }
  size_t capacity(size_t pairs) const { return pairs * size_t(up_) / 40u + 2u; }

  // Processes `pairs` int16 I,Q pairs for antenna A (and antenna B when ants == 2) synchronously.
  // Returns number of output complex<float> samples written per antenna, or SIZE_MAX on CUDA error.
  size_t process(const int16_t *iq_a, size_t pairs, std::complex<float> *out_a,
                 const int16_t *iq_b = nullptr, std::complex<float> *out_b = nullptr);

  // Asynchronous pipelined API for live streaming (watch_hdz):
  //   submit_async() queues upload + kernels + download onto the CUDA stream and returns immediately (~20 us).
  //   collect_async() waits for the in-flight batch (already complete if called after next batch arrives) and copies
  //   output samples into out_a (and out_b when ants == 2).
  //   discard_async() synchronizes and drops any in-flight batch (safe before destruction or retune).
  bool submit_async(const int16_t *iq_a, size_t pairs, const int16_t *iq_b = nullptr);
  size_t collect_async(std::complex<float> *out_a, std::complex<float> *out_b = nullptr);
  void discard_async();
  bool has_pending() const { return pending_; }
  size_t pending_output_count() const { return pending_nout_; }

 private:
  bool ensure_capacity(size_t pairs);

  double offset_hz_;
  Band band_;
  int up_;
  int ants_;
  double cycles_per_sample_;
  uint64_t n_ = 0;
  int64_t t_ = 0;

  Runtime *rt_ = nullptr;
  Stream stream_;
  bool ready_ = false;
  bool pending_ = false;
  size_t pending_nout_ = 0;
  size_t max_pairs_ = 0;
  size_t mix_stride_ = 0;
  size_t out_stride_f32_ = 0;
  int max_segs_ = 0;

  PinnedBuf h_in_, h_out_;
  DeviceBuf d_h_, d_dc_state_, d_in_, d_mix_r_, d_mix_i_, d_out_;
  DeviceBuf d_seg_sum_i_, d_seg_sum_q_, d_seg_mean_i_, d_seg_mean_q_;
};

}  // namespace hdz::cuda
