#include "cuda_split80.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "cuda_scheduler.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace hdz::cuda {

namespace {
constexpr int kHalf = 14;
constexpr int kTaps = 4 * kHalf - 1;  // 55
constexpr int kHave = kTaps - 1;      // 54
constexpr int kMid = 2 * kHalf - 1;   // 27

double bessel_i0(double x) {
  double s = 1.0, t = 1.0;
  for (int k = 1; k < 40; k++) t *= (x / (2 * k)) * (x / (2 * k)), s += t;
  return s;
}

uint64_t rad_to_u64(double rad) {
  double cyc = rad / (2.0 * M_PI);
  cyc -= std::floor(cyc);
  const double sc = cyc * 4294967296.0;
  const double hi = std::floor(sc);
  if (hi >= 4294967296.0) return 0ull;
  const double lo = std::floor((sc - hi) * 4294967296.0);
  return (uint64_t(uint32_t(hi)) << 32) | uint64_t(uint32_t(lo < 4294967296.0 ? lo : 4294967295.0));
}
}  // namespace

Split80::Split80() = default;

bool Split80::init() {
  if (ready_) return enabled();
  rt_ = Runtime::get();
  if (!rt_ || !Scheduler::get()) {
    rt_ = nullptr;
    return false;
  }

  // Exact same Kaiser(beta=6.0) half-band taps as native/radio/split80.h, reversed for FIR kernel.
  double h_tmp[2 * kHalf];
  double sum = 0.0;
  for (int i = 0; i < 2 * kHalf; i++) {
    const double n = 2 * i - kMid, w = n / (kMid + 1.0);
    h_tmp[i] = std::sin(M_PI * n / 2.0) / (M_PI * n) * bessel_i0(6.0 * std::sqrt(std::max(0.0, 1.0 - w * w))) /
               bessel_i0(6.0);
    sum += h_tmp[i];
  }
  float h_rev[2 * kHalf];
  for (int i = 0; i < 2 * kHalf; i++) {
    const float v = float(h_tmp[i] * 0.5 / sum * ((i & 1) ? -1.0 : 1.0));
    h_rev[2 * kHalf - 1 - i] = v;
  }

  if (!d_h_.ensure(rt_, sizeof(h_rev)) || !ensure_capacity(65536)) {
    rt_ = nullptr;
    return false;
  }
  const bool ok = Scheduler::get()->run(
      [&](const Runtime *rt, CUstream s) {
        return rt->htod_async(d_h_.get(), h_rev, sizeof(h_rev), s) &&
               rt->memset_d8_async(d_buf_i_.get(), 0, kHave * sizeof(float), s) &&
               rt->memset_d8_async(d_buf_q_.get(), 0, kHave * sizeof(float), s);
      },
      reinterpret_cast<uint64_t>(this));
  if (!ok) {
    rt_ = nullptr;
    return false;
  }
  ready_ = true;
  return true;
}

void Split80::reset() {
  odd_ = false;
  reset_pending_ = true;
}

void Split80::set_offset(int side, double hz) {
  if (side == 0 || side == 1) hz_[side] = hz;
}

bool Split80::ensure_capacity(size_t n) {
  if (n <= max_n_) return true;
  const size_t new_n = std::max<size_t>(n, max_n_ ? max_n_ * 2 : 65536);
  const size_t out_n = new_n / 2;

  // Preserve 54-sample history if growing buffers after init
  float old_i[kHave] = {}, old_q[kHave] = {};
  const bool keep = max_n_ > 0 && !reset_pending_;
  if (keep) {
    if (!Scheduler::get()->run(
            [&](const Runtime *rt, CUstream s) {
              return rt->dtoh_async(old_i, d_buf_i_.get(), sizeof(old_i), s) &&
                     rt->dtoh_async(old_q, d_buf_q_.get(), sizeof(old_q), s);
            },
            reinterpret_cast<uint64_t>(this)))
      return false;
  }

  if (!h_in_.ensure(rt_, new_n * sizeof(uint32_t), 6u) ||
      !d_in_.ensure(rt_, new_n * sizeof(uint32_t)) ||
      !d_buf_i_.ensure(rt_, (kHave + new_n) * sizeof(float)) ||
      !d_buf_q_.ensure(rt_, (kHave + new_n) * sizeof(float)) ||
      !d_lo_.ensure(rt_, out_n * sizeof(uint32_t)) ||
      !d_hi_.ensure(rt_, out_n * sizeof(uint32_t)) ||
      !h_lo_.ensure(rt_, out_n * sizeof(uint32_t), 2u) ||
      !h_hi_.ensure(rt_, out_n * sizeof(uint32_t), 2u))
    return false;

  if (keep) {
    if (!Scheduler::get()->run(
            [&](const Runtime *rt, CUstream s) {
              return rt->htod_async(d_buf_i_.get(), old_i, sizeof(old_i), s) &&
                     rt->htod_async(d_buf_q_.get(), old_q, sizeof(old_q), s);
            },
            reinterpret_cast<uint64_t>(this)))
      return false;
  } else {
    reset_pending_ = true;
  }
  max_n_ = new_n;
  return true;
}

bool Split80::run(const uint64_t *w, size_t n, uint64_t *lo, uint64_t *hi) {
  if (n == 0) return true;
  if (!ready_ && !init()) return false;
  if (!ensure_capacity(n)) return false;

  const size_t out_n = n / 2;
  uint32_t *const pin_in = h_in_.as<uint32_t>();
  for (size_t k = 0; k < n; k++) pin_in[k] = uint32_t(w[k]);

  const double ph0_lo = ph_[0];
  const double ph0_hi = ph_[1];
  const double dph_lo = -2.0 * M_PI * hz_[0] / 40e6;
  const double dph_hi = -2.0 * M_PI * hz_[1] / 40e6;
  const int odd = odd_ ? 1 : 0;
  const bool do_reset = reset_pending_;
  reset_pending_ = false;

  const bool ok = Scheduler::get()->run_3phase(
      // Phase 1: H2D
      [&](const Runtime *rt, CUstream s) {
        if (do_reset) {
          if (!rt->memset_d8_async(d_buf_i_.get(), 0, kHave * sizeof(float), s) ||
              !rt->memset_d8_async(d_buf_q_.get(), 0, kHave * sizeof(float), s))
            return false;
        }
        return rt->htod_async(d_in_.get(), pin_in, n * sizeof(uint32_t), s);
      },
      // Phase 2: Compute
      [&](const Runtime *rt, CUstream s) {
        CUdeviceptr p_in = d_in_.get();
        uint32_t p_n = uint32_t(n);
        CUdeviceptr p_bi = d_buf_i_.get(), p_bq = d_buf_q_.get();
        void *u_params[] = {&p_in, &p_n, &p_bi, &p_bq};
        if (!rt->launch(rt->kernels().split80_unpack, unsigned((n + 255u) / 256u), 1, 1, 256, 1, 1, 0, s, u_params))
          return false;

        CUdeviceptr p_h = d_h_.get(), p_lo = d_lo_.get(), p_hi = d_hi_.get();
        uint32_t p_out = uint32_t(out_n);
        int p_odd = odd;
        int p_mlo = (dph_lo != 0.0 || ph0_lo != 0.0) ? 1 : 0;
        int p_mhi = (dph_hi != 0.0 || ph0_hi != 0.0) ? 1 : 0;
        uint64_t p_p0l = p_mlo ? rad_to_u64(ph0_lo) : 0ull, p_dpl = p_mlo ? rad_to_u64(dph_lo) : 0ull;
        uint64_t p_p0h = p_mhi ? rad_to_u64(ph0_hi) : 0ull, p_dph = p_mhi ? rad_to_u64(dph_hi) : 0ull;
        void *f_params[] = {&p_h, &p_bi, &p_bq, &p_out, &p_odd,
                            &p_p0l, &p_dpl, &p_mlo, &p_p0h, &p_dph, &p_mhi, &p_lo, &p_hi};
        if (!rt->launch(rt->kernels().split80_fir, unsigned((out_n + 255u) / 256u), 1, 1, 256, 1, 1, 0, s, f_params))
          return false;

        void *c_params[] = {&p_bi, &p_bq, &p_n};
        return rt->launch(rt->kernels().split80_copy_hist, 1, 1, 1, 64, 1, 1, 0, s, c_params);
      },
      // Phase 3: D2H
      [&](const Runtime *rt, CUstream s) {
        return rt->dtoh_async(h_lo_.get(), d_lo_.get(), out_n * sizeof(uint32_t), s) &&
               rt->dtoh_async(h_hi_.get(), d_hi_.get(), out_n * sizeof(uint32_t), s);
      },
      reinterpret_cast<uint64_t>(this));
  if (!ok) return false;

  const uint32_t *const plo = h_lo_.as<uint32_t>();
  const uint32_t *const phi = h_hi_.as<uint32_t>();
  for (size_t m = 0; m < out_n; m++) {
    lo[m] = uint64_t(plo[m]);
    hi[m] = uint64_t(phi[m]);
  }
  odd_ = odd_ != ((out_n & 1u) != 0u);
  ph_[0] = std::remainder(ph_[0] + dph_lo * double(out_n), 2.0 * M_PI);
  ph_[1] = std::remainder(ph_[1] + dph_hi * double(out_n), 2.0 * M_PI);
  return true;
}

}  // namespace hdz::cuda
