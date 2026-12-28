// 80 MS/s into two 40 MS/s streams, their centres 20 MHz below and above the input's: a half-band filter, whose taps are
// real on one phase (A) and a single one on the other (B). Shifting by a quarter of the rate turns that one by +-90
// degrees, so both streams come from the same sums: (-1)^m (A -+ jB). Flat to +-17 MHz, 60 dB down from 23 on (what would
// fold into +-17).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace kp {

class Split80 {
public:
  static constexpr int kHalf = 14, kTaps = 4 * kHalf - 1, kMid = 2 * kHalf - 1;  // non-zero: k = kMid and every even k
  Split80() {
    const auto bessel = [](double x) { double s = 1, t = 1; for (int k = 1; k < 40; k++) t *= x / (2 * k) * (x / (2 * k)), s += t; return s; };
    double sum = 0;
    for (int i = 0; i < 2 * kHalf; i++) {
      const double n = 2 * i - kMid, w = n / (kMid + 1.0);
      _h[i] = float(std::sin(M_PI * n / 2) / (M_PI * n) * bessel(6.0 * std::sqrt(1 - w * w)) / bessel(6.0));
      sum += _h[i];
    }
    for (int i = 0; i < 2 * kHalf; i++) _h[i] = float(_h[i] * 0.5 / sum * (i & 1 ? -1 : 1));  // (the shift's sign: k = 2 i)
    set_offset(0, 0), set_offset(1, 0);
    reset();
  }
  void reset() { _i.assign(kTaps - 1, 0), _q.assign(kTaps - 1, 0), _odd = false; }

  // What lies hz above a stream's centre is brought to 0 Hz (0: low, 1: high).
  void set_offset(int side, double hz) {
    if (hz == _hz[side]) return;
    _hz[side] = hz;
    for (int k = 0; k < kRot; k++) {
      const double a = -2 * M_PI * hz / 40e6 * k;
      _rc[side][k] = float(std::cos(a)), _rs[side][k] = float(std::sin(a));
    }
  }

  // n words (the radio's: I and Q of 12 bits), n even. Adds n / 2 words to lo and to hi.
  void run(const uint64_t *w, size_t n, uint64_t *lo, uint64_t *hi) {
    const size_t have = kTaps - 1, out = n / 2;
    _i.resize(have + n), _q.resize(have + n);
    for (size_t k = 0; k < n; k++) {
      _i[have + k] = float(int32_t(uint32_t(w[k]) << 20) >> 20);
      _q[have + k] = float(int32_t(uint32_t(w[k] >> 12) << 20) >> 20);
    }
    // the even and the odd input samples apart, so that the sums run over neighbours
    const size_t half = (have + n) / 2;
    _ei.resize(half), _eq.resize(half), _ai.assign(out, 0), _aq.assign(out, 0);
    for (size_t k = 0; k < half; k++) _ei[k] = _i[2 * k], _eq[k] = _q[2 * k];
    for (int t = 0; t < 2 * kHalf; t++) {
      const float h = _h[2 * kHalf - 1 - t];
      const float *ei = _ei.data() + t, *eq = _eq.data() + t;
      float *ai = _ai.data(), *aq = _aq.data();
      for (size_t m = 0; m < out; m++) ai[m] += h * ei[m], aq[m] += h * eq[m];
    }
    // y+-[m] = (-1)^m (A +- j^kMid B), B = x[2 m + kMid] / 2, j^kMid = -j (kMid = 27 = 3 mod 4)
    static_assert(kMid % 4 == 3);
    _oi.resize(out), _oq.resize(out);
    for (int side = 0; side < 2; side++) {
      const float t = side ? 1.f : -1.f;
      for (size_t m = 0; m < out; m++) {
        const float s = (m & 1) != _odd ? -1.f : 1.f;
        _oi[m] = s * (_ai[m] + t * 0.5f * _q[2 * m + kMid]), _oq[m] = s * (_aq[m] - t * 0.5f * _i[2 * m + kMid]);
      }
      uint64_t *o = side ? hi : lo;
      const float *rc = _rc[side], *rs = _rs[side];
      for (size_t m = 0; m < out; m += kRot) {
        const float c = float(std::cos(_ph[side])), d = float(std::sin(_ph[side]));
        const size_t e = std::min<size_t>(kRot, out - m);
        for (size_t k = 0; k < e; k++) {
          const float wc = c * rc[k] - d * rs[k], ws = c * rs[k] + d * rc[k];
          o[m + k] = word(_oi[m + k] * wc - _oq[m + k] * ws, _oi[m + k] * ws + _oq[m + k] * wc);
        }
        _ph[side] = std::remainder(_ph[side] - 2 * M_PI * _hz[side] / 40e6 * double(e), 2 * M_PI);
      }
    }
    _odd = _odd != ((out & 1) != 0);
    std::memmove(_i.data(), _i.data() + n, have * sizeof(float));
    std::memmove(_q.data(), _q.data() + n, have * sizeof(float));
  }

private:
  static uint64_t word(float i, float q) {
    const auto s12 = [](float v) {
      const int r = int(v + 4096.5f) - 4096;
      return uint64_t((r < -2048 ? -2048 : r > 2047 ? 2047 : r) & 0xFFF);
    };
    return s12(i) | s12(q) << 12;
  }
  float _h[2 * kHalf];
  static constexpr int kRot = 128;
  double _hz[2] = {1, 1}, _ph[2] = {0, 0};  // (1: not set yet)
  float _rc[2][kRot], _rs[2][kRot];
  std::vector<float> _i, _q, _ei, _eq, _ai, _aq, _oi, _oq;
  bool _odd = false;
};

}  // namespace kp
