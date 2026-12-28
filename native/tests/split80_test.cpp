#include <chrono>
#include <complex>
#include <cstdio>
#include <vector>
#include "split80.h"
using cd = std::complex<double>;
int main() {
  bool ok = true;
  const auto pw = [](const std::vector<uint64_t> &v, double f) {  // power at f (MHz, of 40)
    cd s = 0; size_t n = v.size() - 512;
    for (size_t k = 0; k < n; k++) { const double i = int32_t(uint32_t(v[k + 512]) << 20) >> 20, q = int32_t(uint32_t(v[k + 512] >> 12) << 20) >> 20; s += cd(i, q) * std::polar(1.0, -2 * M_PI * f / 40 * double(k)); }
    return 10 * std::log10(std::norm(s / double(n)) + 1e-9);
  };
  for (double f : {-33.0, -20.0, -18.5, -5.0, 5.0, 12.0, 18.5, 32.0}) {
    std::vector<uint64_t> in(65536), lo(32768), hi(32768);
    for (size_t k = 0; k < in.size(); k++) { const cd x = std::polar(1000.0, 2 * M_PI * f / 80 * double(k)); in[k] = (uint64_t(int(std::lround(x.real()))) & 0xFFF) | (uint64_t(int(std::lround(x.imag()))) & 0xFFF) << 12; }
    kp::Split80 s;
    for (size_t o = 0; o < in.size(); o += 8192) s.run(&in[o], 8192, &lo[o / 2], &hi[o / 2]);
    const auto wrap = [](double v) { while (v >= 20) v -= 40; while (v < -20) v += 40; return v; };
    const double l = pw(lo, wrap(f + 20)) - 60, h = pw(hi, wrap(f - 20)) - 60;
    std::printf("%6.1f MHz: low %.1f dB, high %.1f dB\n", f, l, h);
    const bool in_lo = std::abs(f + 20) <= 17, in_hi = std::abs(f - 20) <= 17;
    if (in_lo && (std::abs(l) > 0.2 || h > -55)) ok = false;
    if (in_hi && (std::abs(h) > 0.2 || l > -55)) ok = false;
  }
  {  // R1 and R2 around 5676.5: each to 0 Hz of its own stream
    std::vector<uint64_t> in(65536), lo(32768), hi(32768);
    for (size_t k = 0; k < in.size(); k++) { const cd x = std::polar(700.0, -2 * M_PI * 18.5 / 80 * double(k)) + std::polar(500.0, 2 * M_PI * 18.5 / 80 * double(k)); in[k] = (uint64_t(int(std::lround(x.real()))) & 0xFFF) | (uint64_t(int(std::lround(x.imag()))) & 0xFFF) << 12; }
    kp::Split80 s; s.set_offset(0, 1.5e6), s.set_offset(1, -1.5e6);
    for (size_t o = 0; o < in.size(); o += 8192) s.run(&in[o], 8192, &lo[o / 2], &hi[o / 2]);
    const double l = pw(lo, 0) - 20 * std::log10(700), h = pw(hi, 0) - 20 * std::log10(500);
    std::printf("R1 + R2: low %.2f dB, high %.2f dB\n", l, h);
    if (std::abs(l) > 0.2 || std::abs(h) > 0.2) ok = false;
  }
  std::vector<uint64_t> in(8192, 0x123456), lo(4096), hi(4096); kp::Split80 s;
  const auto t = std::chrono::steady_clock::now(); for (int k = 0; k < 9766; k++) s.run(in.data(), 8192, lo.data(), hi.data());
  std::printf("1 s of 80 MS/s in %.3f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count());
  std::puts(ok ? "split80: ok" : "split80: FAILED"); return !ok;
}
