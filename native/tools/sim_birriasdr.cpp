// A made-up MT7921AU for open58-sim (KP_SIM_SPLIT of them): BirriaSDR's calls, answered with KP_SIM_FILE on two
// channels at once, R1 and R2 (5658 and 5695 MHz), as the adapter hears them at 80 MS/s from halfway between. The app's own
// split and everything after it runs as with the real one. Tuned anywhere else, or at another rate, it hears nothing.
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#include "birriasdr.h"
#ifdef _WIN32
#include <windows.h>
#endif

struct birriasdr_dev {
  std::atomic<bool> cancel{false};
  std::atomic<uint64_t> hz{0};
  std::atomic<uint32_t> rate{0};
};

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr size_t kLoop = 80000000;  // 1 s; the 18.5 MHz shift is whole cycles in it
constexpr size_t kCount = 16256;    // samples a call
std::vector<int16_t> g_air;
std::mutex g_m;

// the recording (40 MS/s) at 80 MS/s, once 18.5 MHz down and once, from a later start, 18.5 MHz up
void make_air() {
  std::lock_guard<std::mutex> l(g_m);
  if (!g_air.empty()) return;
  const char *f = std::getenv("KP_SIM_FILE");
  FILE *fp = f ? std::fopen(f, "rb") : nullptr;
  const size_t later = 20000000 / 3, need = kLoop / 2 + later + 64;
  std::vector<int16_t> r(2 * need);
  if (!fp || std::fread(r.data(), 4, need, fp) != need) std::fprintf(stderr, "sim: KP_SIM_FILE is too short for the MT7921AU\n");
  if (fp) std::fclose(fp);
  constexpr int T = 12;  // a half-band filter: the samples between the recording's
  float h[T];
  for (int i = 0; i < T; i++) {
    const double x = i + 0.5;
    h[i] = float(std::sin(kPi * x) / (kPi * x) * (0.54 + 0.46 * std::cos(kPi * x / T)));
  }
  std::vector<std::complex<float>> lo(160);
  for (int i = 0; i < 160; i++) lo[i] = std::polar(1.f, float(2 * kPi * 18.5 / 80 * i));
  std::vector<int16_t> air(2 * kLoop);
  std::vector<std::thread> t;
  for (size_t p = 0; p < 4; p++)
    t.emplace_back([&, p] {
      const auto at = [&](size_t start, size_t n) {
        const int16_t *x = r.data() + 2 * (start + T + n / 2);
        if (n % 2 == 0) return std::complex<float>(x[0], x[1]);
        float re = 0, im = 0;
        for (int i = 0; i < T; i++) re += h[i] * (x[-2 * i] + x[2 * i + 2]), im += h[i] * (x[-2 * i + 1] + x[2 * i + 3]);
        return std::complex<float>(re, im);
      };
      for (size_t n = kLoop / 4 * p; n < kLoop / 4 * (p + 1); n++) {
        const auto y = (at(0, n) * std::conj(lo[n % 160]) + at(later, n) * lo[n % 160]) * 0.125f;  // 14 bits, half each
        air[2 * n] = int16_t(std::lround(y.real())), air[2 * n + 1] = int16_t(std::lround(y.imag()));
      }
    });
  for (auto &x : t) x.join();
  g_air = std::move(air);
}
void sleep_to(std::chrono::steady_clock::time_point t) {
#ifdef _WIN32
  thread_local HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, 2 /* high resolution */, TIMER_ALL_ACCESS);
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t - std::chrono::steady_clock::now()).count();
  if (ns <= 0) return;
  LARGE_INTEGER d;
  d.QuadPart = -(ns / 100);
  SetWaitableTimer(h, &d, 0, nullptr, nullptr, FALSE);
  WaitForSingleObject(h, INFINITE);
#else
  std::this_thread::sleep_until(t);
#endif
}
}  // namespace

extern "C" {
const char *birriasdr_strerror(int) { return "simulated"; }
int birriasdr_get_device_count(void) { return 1; }
int birriasdr_get_device_info(uint32_t, birriasdr_device_info *) { return BIRRIASDR_ERROR_NO_DEVICE; }
int birriasdr_open(birriasdr_dev_t **d, uint32_t) { make_air(); *d = new birriasdr_dev; return 0; }
int birriasdr_open_fd(birriasdr_dev_t **d, int) { return birriasdr_open(d, 0); }
int birriasdr_close(birriasdr_dev_t *d) { delete d; return 0; }
int birriasdr_set_center_freq(birriasdr_dev_t *d, uint64_t hz) { d->hz = hz; return 0; }
int birriasdr_set_sample_rate(birriasdr_dev_t *d, uint32_t r) { d->rate = r; return 0; }
int birriasdr_set_tuner_gain_mode(birriasdr_dev_t *, int) { return 0; }
int birriasdr_set_gain_codes(birriasdr_dev_t *, const birriasdr_gain *) { return 0; }
int birriasdr_set_recovery(birriasdr_dev_t *, uint32_t, birriasdr_recovery_cb_t, void *) { return 0; }
int birriasdr_cancel_async(birriasdr_dev_t *d) { d->cancel = true; return 0; }
int birriasdr_read_async(birriasdr_dev_t *d, birriasdr_read_async_cb_t cb, void *ctx, uint32_t, uint32_t) {
  d->cancel = false;
  std::vector<int16_t> quiet(2 * kCount);
  for (size_t i = 0; i < quiet.size(); i++) quiet[i] = int16_t((i * 2654435761u >> 28) % 13) - 6;
  const auto t0 = std::chrono::steady_clock::now();
  for (uint64_t n = 0; !d->cancel; n += kCount) {
    const bool hears = std::llabs(int64_t(d->hz) - 5676500000) < 1000 && d->rate == 80000000;
    const size_t at = n % (kLoop / kCount * kCount);
    cb(hears ? g_air.data() + 2 * at : quiet.data(), kCount, n, ctx);
    sleep_to(t0 + std::chrono::nanoseconds(int64_t(double(n + kCount) / d->rate * 1e9)));
  }
  return 0;
}
}
