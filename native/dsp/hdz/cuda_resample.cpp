#include "cuda_resample.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace hdz::cuda {

namespace {
constexpr int kDown = 40;
constexpr int kTaps = 24;
constexpr int kHist = kTaps - 1;
constexpr int kBlock = 4096;

struct DcState {
  int32_t sum_i;
  int32_t sum_q;
  int32_t dc_blocks;
  int32_t pad;
  double mean_i;
  double mean_q;
};

double bessel_i0(double x) {
  double s = 1, t = 1;
  for (int k = 1; k < 40; k++) t *= (x / (2 * k)) * (x / (2 * k)), s += t;
  return s;
}

uint64_t cyc_to_u64(double cyc) {
  cyc -= std::floor(cyc);
  const double sc = cyc * 4294967296.0;
  const double hi = std::floor(sc);
  if (hi >= 4294967296.0) return 0ull;
  const double lo = std::floor((sc - hi) * 4294967296.0);
  return (uint64_t(uint32_t(hi)) << 32) | uint64_t(uint32_t(lo < 4294967296.0 ? lo : 4294967295.0));
}
}  // namespace

Resampler::Resampler(double offset_hz, Band band, int ants)
    : offset_hz_(offset_hz),
      band_(band),
      up_(msps(band)),
      ants_(ants == 2 ? 2 : 1),
      cycles_per_sample_(-offset_hz / 40e6),
      t_(int64_t(up_) * kHist) {}

bool Resampler::init() {
  if (ready_) return enabled();
  rt_ = Runtime::get();
  if (!rt_) return false;
  if (!stream_.init(rt_)) {
    rt_ = nullptr;
    return false;
  }

  // Exact same Kaiser-windowed sinc prototype taps as native/dsp/hdz/resample.cpp
  const int len = up_ * kTaps;
  const double fs = 40e6 * up_;
  const double fc = (band_ == Band::Narrow ? 8.12e6 : 12.9e6) / fs;
  const double beta = 4.0;
  const double mid = (len - 1) / 2.0;
  std::vector<double> p(len);
  double sum = 0;
  for (int j = 0; j < len; j++) {
    const double t = j - mid, r = t / mid;
    p[j] = (t == 0 ? 2 * fc : std::sin(2 * M_PI * fc * t) / (M_PI * t)) *
           bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
    sum += p[j];
  }
  std::vector<float> h(static_cast<size_t>(len));
  for (int ph = 0; ph < up_; ph++)
    for (int k = 0; k < kTaps; k++)
      h[size_t(ph) * kTaps + (kTaps - 1 - k)] = float(p[ph + up_ * k] * up_ / sum / 32768.0);

  if (!d_h_.ensure(rt_, h.size() * sizeof(float)) ||
      !d_dc_state_.ensure(rt_, size_t(ants_) * sizeof(DcState))) {
    stream_.reset();
    rt_ = nullptr;
    return false;
  }
  if (!rt_->htod_async(d_h_.get(), h.data(), h.size() * sizeof(float), stream_.get()) ||
      !rt_->memset_d8_async(d_dc_state_.get(), 0, size_t(ants_) * sizeof(DcState), stream_.get()) ||
      !ensure_capacity(65536) ||
      !rt_->stream_sync(stream_.get())) {
    stream_.reset();
    rt_ = nullptr;
    return false;
  }
  ready_ = true;
  return true;
}

bool Resampler::ensure_capacity(size_t pairs) {
  if (pairs <= max_pairs_) return true;
  const size_t cap = std::max(pairs, max_pairs_ ? max_pairs_ * 2 : size_t(65536));
  const size_t new_mix_stride = (cap + kHist + 63u) & ~size_t(63u);
  const size_t max_out = capacity(cap);
  const size_t new_out_stride_f32 = ((max_out * 2u) + 63u) & ~size_t(63u);
  const int new_max_segs = int(cap / kBlock) + 4;

  // Preserve the 23-sample history if we are growing an already-active resampler.
  float saved_r[2][kHist] = {}, saved_i[2][kHist] = {};
  const bool had_hist = max_pairs_ > 0 && d_mix_r_.get() != 0;
  if (had_hist) {
    for (int a = 0; a < ants_; a++) {
      rt_->dtoh_async(saved_r[a], d_mix_r_.get() + size_t(a) * mix_stride_ * sizeof(float), kHist * sizeof(float),
                      stream_.get());
      rt_->dtoh_async(saved_i[a], d_mix_i_.get() + size_t(a) * mix_stride_ * sizeof(float), kHist * sizeof(float),
                      stream_.get());
    }
    if (!rt_->stream_sync(stream_.get())) return false;
  }

  if (!h_in_.ensure(rt_, size_t(ants_) * cap * 2u * sizeof(int16_t), 6u) ||
      !d_in_.ensure(rt_, size_t(ants_) * cap * 2u * sizeof(int16_t)) ||
      !h_out_.ensure(rt_, size_t(ants_) * new_out_stride_f32 * sizeof(float), 2u) ||
      !d_out_.ensure(rt_, size_t(ants_) * new_out_stride_f32 * sizeof(float)) ||
      !d_mix_r_.ensure(rt_, size_t(ants_) * new_mix_stride * sizeof(float)) ||
      !d_mix_i_.ensure(rt_, size_t(ants_) * new_mix_stride * sizeof(float)) ||
      !d_seg_sum_i_.ensure(rt_, size_t(ants_ * new_max_segs) * sizeof(int32_t)) ||
      !d_seg_sum_q_.ensure(rt_, size_t(ants_ * new_max_segs) * sizeof(int32_t)) ||
      !d_seg_mean_i_.ensure(rt_, size_t(ants_ * new_max_segs) * sizeof(float)) ||
      !d_seg_mean_q_.ensure(rt_, size_t(ants_ * new_max_segs) * sizeof(float)))
    return false;

  if (had_hist) {
    for (int a = 0; a < ants_; a++) {
      rt_->htod_async(d_mix_r_.get() + size_t(a) * new_mix_stride * sizeof(float), saved_r[a], kHist * sizeof(float),
                      stream_.get());
      rt_->htod_async(d_mix_i_.get() + size_t(a) * new_mix_stride * sizeof(float), saved_i[a], kHist * sizeof(float),
                      stream_.get());
    }
  } else {
    rt_->memset_d8_async(d_mix_r_.get(), 0, size_t(ants_) * new_mix_stride * sizeof(float), stream_.get());
    rt_->memset_d8_async(d_mix_i_.get(), 0, size_t(ants_) * new_mix_stride * sizeof(float), stream_.get());
  }

  max_pairs_ = cap;
  mix_stride_ = new_mix_stride;
  out_stride_f32_ = new_out_stride_f32;
  max_segs_ = new_max_segs;
  return true;
}

bool Resampler::submit_async(const int16_t *iq_a, size_t pairs, const int16_t *iq_b) {
  if (pairs == 0) {
    pending_ = true;
    pending_nout_ = 0;
    return true;
  }
  if (!ready_ && !init()) return false;
  if (pending_) discard_async();
  if (!ensure_capacity(pairs)) return false;

  const uint32_t ant_stride_i16 = uint32_t(pairs * 2u);
  int16_t *const pin_in = h_in_.as<int16_t>();
  std::memcpy(pin_in, iq_a, pairs * 2u * sizeof(int16_t));
  if (ants_ == 2) std::memcpy(pin_in + ant_stride_i16, iq_b, pairs * 2u * sizeof(int16_t));

  const size_t in_bytes = size_t(ants_) * pairs * 2u * sizeof(int16_t);
  if (!rt_->htod_async(d_in_.get(), pin_in, in_bytes, stream_.get())) return false;

  const uint64_t first_blk = n_ / kBlock;
  const uint64_t last_blk = (n_ + pairs - 1u) / kBlock;
  const int num_segs = int(last_blk - first_blk + 1u);

  const int64_t fill = int64_t(kHist) + int64_t(pairs);
  const int64_t t_end = int64_t(up_) * fill;
  const uint32_t n_out = t_ < t_end ? uint32_t((t_end - 1 - t_) / kDown + 1) : 0u;

  CUdeviceptr p_in = d_in_.get();
  uint32_t p_pairs = uint32_t(pairs);
  uint32_t p_ant_stride = ant_stride_i16;
  uint64_t p_n0 = n_;
  CUdeviceptr p_sum_i = d_seg_sum_i_.get();
  CUdeviceptr p_sum_q = d_seg_sum_q_.get();
  int p_segs = num_segs;

  // 1. Segment sums
  void *dc_params[] = {&p_in, &p_pairs, &p_ant_stride, &p_n0, &p_sum_i, &p_sum_q, &p_segs};
  if (!rt_->launch(rt_->kernels().resample_dc, unsigned(num_segs), unsigned(ants_), 1, 256, 1, 1, 0, stream_.get(),
                   dc_params))
    return false;

  // 2. Running DC block mean scan
  CUdeviceptr p_dc_state = d_dc_state_.get();
  CUdeviceptr p_mean_i = d_seg_mean_i_.get();
  CUdeviceptr p_mean_q = d_seg_mean_q_.get();
  void *scan_params[] = {&p_dc_state, &p_sum_i, &p_sum_q, &p_mean_i, &p_mean_q, &p_n0, &p_segs};
  if (!rt_->launch(rt_->kernels().resample_dc_scan, unsigned(ants_), 1, 1, 1, 1, 1, 0, stream_.get(), scan_params))
    return false;

  // 3. DC remove + 64-bit DDS NCO mix (zero FP64 on GPU!)
  int p_domix = cycles_per_sample_ != 0.0 ? 1 : 0;
  uint64_t p_ph0 = p_domix ? cyc_to_u64(cycles_per_sample_ * double(n_)) : 0ull;
  uint64_t p_dph = p_domix ? cyc_to_u64(cycles_per_sample_) : 0ull;
  CUdeviceptr p_mix_r = d_mix_r_.get();
  CUdeviceptr p_mix_i = d_mix_i_.get();
  uint32_t p_mix_stride = uint32_t(mix_stride_);
  void *mix_params[] = {&p_in, &p_pairs, &p_ant_stride, &p_mean_i, &p_mean_q, &p_segs,
                        &p_n0, &p_ph0, &p_dph, &p_domix, &p_mix_r, &p_mix_i, &p_mix_stride};
  if (!rt_->launch(rt_->kernels().resample_mix, (p_pairs + 255u) / 256u, unsigned(ants_), 1, 256, 1, 1, 0,
                   stream_.get(), mix_params))
    return false;

  // 4. Polyphase 24-tap FIR
  if (n_out > 0) {
    CUdeviceptr p_h = d_h_.get();
    CUdeviceptr p_out = d_out_.get();
    uint32_t p_out_stride = uint32_t(out_stride_f32_);
    uint32_t p_nout = n_out;
    int64_t p_t0 = t_;
    int p_up = up_;
    void *fir_params[] = {&p_h, &p_mix_r, &p_mix_i, &p_mix_stride, &p_out, &p_out_stride, &p_nout, &p_t0, &p_up};
    if (!rt_->launch(rt_->kernels().resample_fir, (n_out + 255u) / 256u, unsigned(ants_), 1, 256, 1, 1, 0,
                     stream_.get(), fir_params))
      return false;
  }

  // 5. Carry last 23 mixed samples to [0..22] for next call
  void *hist_params[] = {&p_mix_r, &p_mix_i, &p_mix_stride, &p_pairs};
  if (!rt_->launch(rt_->kernels().resample_copy_hist, unsigned(ants_), 1, 1, 32, 1, 1, 0, stream_.get(), hist_params))
    return false;

  // 6. Queue async download into pinned host buffer
  if (n_out > 0) {
    const size_t out_bytes_one = size_t(n_out) * sizeof(std::complex<float>);
    if (!rt_->dtoh_async(h_out_.get(), d_out_.get(), out_bytes_one, stream_.get())) return false;
    if (ants_ == 2) {
      const size_t off_b = out_stride_f32_ * sizeof(float);
      if (!rt_->dtoh_async(h_out_.as<uint8_t>() + off_b, d_out_.get() + off_b, out_bytes_one, stream_.get()))
        return false;
    }
  }

  n_ += pairs;
  t_ = t_ + int64_t(n_out) * kDown - int64_t(up_) * int64_t(pairs);
  pending_ = true;
  pending_nout_ = n_out;
  return true;
}

size_t Resampler::collect_async(std::complex<float> *out_a, std::complex<float> *out_b) {
  if (!pending_) return 0;
  pending_ = false;
  const size_t n_out = pending_nout_;
  pending_nout_ = 0;
  if (!rt_->stream_sync(stream_.get())) return SIZE_MAX;
  if (n_out > 0) {
    const size_t out_bytes_one = n_out * sizeof(std::complex<float>);
    std::memcpy(out_a, h_out_.get(), out_bytes_one);
    if (ants_ == 2 && out_b) {
      std::memcpy(out_b, h_out_.as<uint8_t>() + out_stride_f32_ * sizeof(float), out_bytes_one);
    }
  }
  return n_out;
}

void Resampler::discard_async() {
  if (!pending_) return;
  pending_ = false;
  pending_nout_ = 0;
  if (rt_ && stream_.get()) rt_->stream_sync(stream_.get());
}

size_t Resampler::process(const int16_t *iq_a, size_t pairs, std::complex<float> *out_a,
                          const int16_t *iq_b, std::complex<float> *out_b) {
  if (pairs == 0) return 0;
  if (!submit_async(iq_a, pairs, iq_b)) return SIZE_MAX;
  return collect_async(out_a, out_b);
}

}  // namespace hdz::cuda
