// SPDX-License-Identifier: GPL-2.0-only
// Small streaming IQ DSP blocks for the front ends: DC removal, NCO frequency shift, arbitrary-ratio
// polyphase resampling (windowed sinc) and rtl_tcp-style u8 packing. Complex float throughout.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace wsdr {

// n words of the 8812BU's raw ADC (LA dma 11: per path two int8 samples, I and Q; path A in bytes 0-3, B in 4-7, the
// earlier sample in bytes 2-3 / 6-7) as 2 n words of the usual layout (dma 4: 12 bits each, A's I and Q from bit 0 and
// 12, B's from 24 and 36). x 7: the level the usual tap shows at the same gain (MEASURED x 6.3 to 7.1).
inline void unpack_raw8(const uint8_t *in, uint8_t *out, size_t n) {
  const auto w12 = [](uint8_t v) { return static_cast<uint64_t>(static_cast<int8_t>(v) * 7) & 0xFFF; };
  for (size_t i = 0; i < n; i++, in += 8, out += 16)
    for (int k = 0; k < 2; k++) {
      const uint8_t *p = in + (k ? 0 : 2);
      const uint64_t w = w12(p[0]) | w12(p[1]) << 12 | w12(p[4]) << 24 | w12(p[5]) << 36;
      for (int b = 0; b < 8; b++)
        out[8 * k + b] = static_cast<uint8_t>(w >> (8 * b));
    }
}

using cf = std::complex<float>;

// Subtracts a slowly tracked DC estimate (one IIR step per block).
class DcBlock {
public:
  explicit DcBlock(float alpha = 0.05f) : _a(alpha) {}
  void process(cf *x, size_t n);
  void reset() { _dc = 0; _init = false; }

private:
  float _a;
  cf _dc = 0;
  bool _init = false;
};

// Multiplies by exp(-j 2 pi f t): content at +f moves to 0 Hz.
class Nco {
public:
  void set(double f_hz, double fs);
  void process(cf *x, size_t n);

private:
  std::complex<double> _ph = 1, _rot = 1;
  bool _on = false;
};

// Arbitrary-ratio resampler: output sample k sits at input time k * in/out. Blackman-windowed sinc,
// cut off at 0.45 * min(in, out), 128 phases, 40 taps scaled up when decimating. Flat (< 0.2 dB) to
// about 0.4 * min(in, out), i.e. ~80 % of the output Nyquist band.
class Resampler {
public:
  void configure(double in_rate, double out_rate);
  bool passthrough() const { return _pass; }
  void process(const cf *x, size_t n, std::vector<cf> &out); // appends to out

private:
  bool _pass = true;
  double _step = 1;
  int _taps = 0;
  static constexpr int kPhases = 128;
  std::vector<float> _h;   // (kPhases + 1) x _taps
  std::vector<cf> _buf;    // history + pending input
  double _t = 0;           // next output position in _buf
};

// value * scale + 127.5, clipped to [0, 255]; returns the number of clipped components.
size_t to_u8(const cf *x, size_t n, float scale, uint8_t *out);

} // namespace wsdr
