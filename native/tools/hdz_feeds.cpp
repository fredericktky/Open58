// hdz_feeds: N HDZero feeds at once, each a front end and a block decoder on threads of its own as the radio has them,
// fed a recording in real time. Prints the pictures each got, how late the work ran, and the CPU it took.
//   hdz_feeds REC.cs16 [--feeds N] [--offset HZ] [--seconds S] [--banks N] [--no-cuda] [--stages MASK] [--hide 0|1] [--free]
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <random>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>
#include "cuda_runtime.h"
#include "hdz.h"
#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
// Cycles, not GetProcessTimes: that one is counted in ticks of 15.6 ms and misses work done in short bursts.
static double cpu_s() {
  static const double hz = [] {
    const auto t = std::chrono::steady_clock::now(); const uint64_t c = __builtin_ia32_rdtsc();
    Sleep(50);
    return double(__builtin_ia32_rdtsc() - c) / std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
  }();
  ULONG64 c = 0; QueryProcessCycleTime(GetCurrentProcess(), &c);
  return double(c) / hz;
}
static void sleep_to(std::chrono::steady_clock::time_point t) {
  thread_local HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, 2 /* high resolution */, TIMER_ALL_ACCESS);
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t - std::chrono::steady_clock::now()).count();
  if (ns <= 0) return;
  LARGE_INTEGER d; d.QuadPart = -(ns / 100);
  SetWaitableTimer(h, &d, 0, nullptr, nullptr, FALSE); WaitForSingleObject(h, INFINITE);
}
#else
#include <ctime>
static double cpu_s() { return double(std::clock()) / CLOCKS_PER_SEC; }
static void sleep_to(std::chrono::steady_clock::time_point t) { std::this_thread::sleep_until(t); }
#endif
using Clock = std::chrono::steady_clock;
int main(int argc, char **argv) {
  int feeds = 6, banks = 24; double offset = 0, seconds = 6; float snr = 99; bool free_run = false, look = false, show = false; float hide = 64;
  for (int i = 2; i < argc; i++) {
    const auto is = [&](const char *n) { return !std::strcmp(argv[i], n); };
    if (is("--look")) look = true;
    else if (is("--show")) look = show = true;
    else if (is("--no-cuda")) hdz::cuda::set_enabled(false);
    else if (is("--free")) free_run = true;
    else if (i + 1 < argc && is("--snr")) snr = float(std::atof(argv[++i]));
    else if (i + 1 < argc && is("--feeds")) feeds = std::atoi(argv[++i]);
    else if (i + 1 < argc && is("--offset")) offset = std::atof(argv[++i]);
    else if (i + 1 < argc && is("--seconds")) seconds = std::atof(argv[++i]);
    else if (i + 1 < argc && is("--banks")) banks = std::atoi(argv[++i]);
    else if (i + 1 < argc && is("--stages")) hdz::cuda::set_stages(unsigned(std::strtoul(argv[++i], nullptr, 0)));
    else if (i + 1 < argc && is("--hide")) hide = std::atoi(argv[++i]) ? 64.f : 0.f;
    else { std::fprintf(stderr, "unknown argument %s\n", argv[i]); return 2; }
  }
  FILE *f = argc > 1 ? std::fopen(argv[1], "rb") : nullptr;
  if (!f) { std::fprintf(stderr, "cannot open the recording\n"); return 2; }
  std::vector<int16_t> iq(size_t(3 * 40e6) * 2);
  iq.resize(std::fread(iq.data(), 4, iq.size() / 2, f) * 2);
  std::fclose(f);
  if (snr < 90) {  // white noise over the whole 40 MHz, that many dB under the recording
    double p = 0;
    for (size_t i = 0; i < 1000000; i++) p += double(iq[i]) * iq[i];
    std::mt19937 rng(1);
    std::normal_distribution<float> nd(0, float(std::sqrt(p / 1e6 / std::pow(10, snr / 10))));
    std::vector<float> n(1 << 20);
    for (float &x : n) x = nd(rng);
    for (size_t i = 0; i < iq.size(); i++) iq[i] = int16_t(std::clamp(float(iq[i]) + n[(i * 7 + i / n.size() * 12345) & (n.size() - 1)], -32000.f, 32000.f));
  }
  const size_t chunk = size_t(banks) * 8192, chunks_in = iq.size() / 2 / chunk;
  const auto ci = hdz::cuda::info();
#ifdef _WIN32
  timeBeginPeriod(1);
#endif
  struct Out { uint64_t frames = 0, noise = 0; std::vector<float> took, late; bool locked = false; double evm = 0; };
  std::vector<Out> out(static_cast<size_t>(feeds));
  std::atomic<int> ready{0}; std::atomic<bool> go{false}; Clock::time_point t0;
  std::vector<std::thread> th;
  const size_t total = size_t(seconds * 40e6 / double(chunk));
  for (int n = 0; n < feeds; n++) th.emplace_back([&, n] {
    hdz::Decoder dec({offset, 8, 1, hdz::Band::Wide, hide, hdz::kHideColour});
    Out &o = out[size_t(n)];
    uint64_t sink = 0;
    const hdz::Decoder::FrameFn on = [&](const uint8_t *p, const hdz::Mode &m) {
      o.frames++, sink += p[0];
      if (!look) return;
      // noise instead of a picture: neighbouring pixels far apart nearly everywhere
      uint64_t d = 0; size_t c = 0;
      for (int y = 4; y < m.h; y += 16) for (int x = 0; x + 1 < m.w; x += 3, c++) d += uint64_t(std::abs(p[(size_t(y) * m.w + x) * 4 + 1] - p[(size_t(y) * m.w + x + 1) * 4 + 1]));
      const bool bad = double(d) / double(c) > 20;
      if (bad) o.noise++;
      if (show) std::printf("%c", bad ? 'X' : '.');
    };
    dec.push(iq.data(), 4096, on);
    ready++;
    while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    // (each feed starts elsewhere in the recording and in the batch, as adapters do)
    const size_t from = size_t(n) * 37 % chunks_in;
    const double skew = double(n) / feeds;
    for (size_t k = 0; k < total; k++) {
      const auto due = t0 + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>((double(k + 1) + skew) * double(chunk) / 40e6));
      if (!free_run) sleep_to(due);
      const auto a = Clock::now();
      dec.push(&iq[(from + k) % chunks_in * chunk * 2], chunk, on);
      const auto b = Clock::now();
      o.took.push_back(std::chrono::duration<float, std::milli>(b - a).count());
      o.late.push_back(std::chrono::duration<float, std::milli>(b - due).count());
    }
    o.locked = dec.status().locked, o.evm = dec.status().evm_db;
  });
  while (ready < feeds) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  cpu_s(); const double c0 = cpu_s(); t0 = Clock::now(); go = true;
  for (auto &t : th) t.join();
  const double wall = std::chrono::duration<double>(Clock::now() - t0).count(), cpu = cpu_s() - c0;
  std::vector<float> took, late; uint64_t frames = 0, noise = 0; double least = 1e9; bool all = true; double evm = -99;
  for (auto &o : out) {
    took.insert(took.end(), o.took.begin(), o.took.end()), late.insert(late.end(), o.late.begin(), o.late.end());
    frames += o.frames, noise += o.noise, least = std::min(least, double(o.frames) / wall), all = all && o.locked, evm = std::max(evm, o.evm);
  }
  std::sort(took.begin(), took.end()), std::sort(late.begin(), late.end());
  const auto q = [](const std::vector<float> &v, double p) { return double(v[size_t(p * double(v.size() - 1))]); };
  std::printf("%-4s feeds %d banks %d | %.2f x real time | slowest feed %.1f fps | locked %d evm %.1f | cpu %.2f cores | batch %.2f ms: took p50 %.2f p99 %.2f max %.2f, done after due p50 %.2f p99 %.2f max %.2f\n",
              ci.available ? "CUDA" : "CPU", feeds, banks, seconds / wall, least, int(all), evm, cpu / wall,
              double(chunk) / 40e3, q(took, .5), q(took, .99), q(took, 1), q(late, .5), q(late, .99), q(late, 1));
  if (look) std::printf("     %llu of %llu pictures are noise\n", (unsigned long long)noise, (unsigned long long)frames);
  std::fflush(nullptr);
  return 0;
}
