// hdz_compare: the two HDZero decoders over the same recording, each on the CPU and on an NVIDIA GPU: Open58's own
// (dsp/hdz) and fpvDROID's newer one (dsp/hdz2).
//   hdz_compare REC.cs16 [--b REC-b.cs16] [--offset HZ] [--start S] [--seconds S] [--banks N] [--snr DB] [--no-hide]
//               [--dc HZ] [--lose EVERY] [--only old|new|old-cpu|new-cpu|old-gpu|new-gpu] [--shot FRAME PREFIX] [--each]
// For each: its pictures, how soon the first came, the blocks that stand out from all eight around them in the typical
// (median) picture and in the 90th of 100, those that flash (stand out from the picture before and after, which agree),
// and the time and CPU a second of video took. Of the newer one, the GPU's pictures against the CPU's: how many pixels differ.
// --lose EVERY: a bank of 8192 pairs in every EVERY is lost. --fill EVERY: the same, but the newer decoder is told of it,
// as the radio does (the older one gets zeros). --shot: picture FRAME of each as PREFIX-<decoder>.ppm.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "cuda_runtime.h"
#include "hdz.h"
#include "hdz2/hdz.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;
double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
double cpu_s() {  // the program's CPU time so far, every thread's
#ifdef _WIN32
  static const double hz = [] {  // (cycles: GetProcessTimes counts in ticks of 15.6 ms)
    const auto t = Clock::now();
    const uint64_t c = __builtin_ia32_rdtsc();
    Sleep(50);
    return double(__builtin_ia32_rdtsc() - c) / since(t);
  }();
  ULONG64 c = 0;
  QueryProcessCycleTime(GetCurrentProcess(), &c);
  return double(c) / hz;
#else
  return double(std::clock()) / CLOCKS_PER_SEC;
#endif
}

struct Args {
  std::string rec, b, only, shot;
  double offset = 0, start = 0, seconds = 3, snr = 99, dc = hdz2::kDcCornerHz;
  int banks = 24, lose = 0, fill = 0;
  long frame = 0;
  bool hide = true, each = false;
};

struct Judge {  // the blocks that stand out
  int w = 0, h = 0;
  std::vector<std::vector<float>> last;
  std::vector<double> stray, flash;
  void picture(const uint8_t *px, int pw, int ph) {
    if (pw != w || ph != h) last.clear(), w = pw, h = ph;
    const int bw = w / 8, bh = h / 8;
    std::vector<float> m(size_t(bw) * bh);
    for (int y = 0; y < bh; y++)
      for (int x = 0; x < bw; x++) {
        int s = 0;
        for (int j = 0; j < 8; j++)
          for (int i = 0; i < 8; i++) {
            const uint8_t *p = px + (size_t(y * 8 + j) * w + x * 8 + i) * 4;
            s += 77 * p[0] + 150 * p[1] + 29 * p[2];
          }
        m[size_t(y) * bw + x] = float(s) / 256 / 64;
      }
    int n = 0;
    for (int y = 1; y < bh - 1; y++)
      for (int x = 1; x < bw - 1; x++) {
        float d = 1e9f;
        bool up = true, down = true;
        for (int j = -1; j < 2; j++)
          for (int i = -1; i < 2; i++) {
            if (!i && !j) continue;
            const float e = m[size_t(y) * bw + x] - m[size_t(y + j) * bw + x + i];
            d = std::min(d, std::fabs(e)), up &= e > 0, down &= e < 0;
          }
        n += (up || down) && d > 24;
      }
    stray.push_back(n);
    last.push_back(std::move(m));
    if (last.size() < 3) return;
    n = 0;
    for (size_t k = 0; k < last[0].size(); k++) {
      const float a = last[0][k], q = last[1][k], z = last[2][k];
      n += std::fabs(a - z) < 6 && std::fabs(q - a) > 18 && std::fabs(q - z) > 18;
    }
    flash.push_back(n);
    last.erase(last.begin());
  }
};
double at(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[size_t(p * double(v.size() - 1))];
}

struct Run {
  Judge judge;
  std::vector<double> times;                  // when each picture came, in the recording
  std::vector<std::vector<uint8_t>> pictures;  // (kept for the newer one's CPU run, to hold the GPU's against)
  double took = 0;
  std::string end;
};

template <class Decoder, class Mode>
Run run(const Args &a, const std::vector<int16_t> &iq, const std::vector<int16_t> &iq_b, Decoder &dec, const char *name, bool keep,
        const Run *against) {
  Run r;
  const size_t chunk = size_t(a.banks) * 8192, pairs = iq.size() / 2;
  double skip = 0, skip_cpu = 0, now = 0;
  size_t n = 0, differ = 0, wide = 0, seen = 0, total = 0;
  const typename Decoder::FrameFn on = [&](const uint8_t *px, const Mode &m) {
    const auto t = Clock::now();
    const double c = cpu_s();
    r.times.push_back(now);
    r.judge.picture(px, m.w, m.h);
    const size_t bytes = size_t(m.w) * m.h * 4;
    if (keep) r.pictures.emplace_back(px, px + bytes);
    if (against && n < against->pictures.size() && against->pictures[n].size() == bytes) {
      size_t d = 0;
      for (size_t i = 0; i < bytes; i++) {
        const int e = std::abs(px[i] - against->pictures[n][i]);
        d += e > 2, wide += e > 24;
      }
      differ += d > 0, seen++, total += bytes;
      if (a.each) std::printf("  picture %zu at %.3f / %.3f s: %zu values off by more than 2\n", n, now, against->times[n], d);
    }
    if (!a.shot.empty() && long(n) == a.frame) {
      if (FILE *f = std::fopen((a.shot + "-" + name + ".ppm").c_str(), "wb")) {
        std::fprintf(f, "P6 %d %d 255\n", m.w, m.h);
        for (size_t i = 0; i < bytes; i += 4) std::fwrite(px + i, 1, 3, f);
        std::fclose(f);
      }
    }
    n++;
    skip += since(t), skip_cpu += cpu_s() - c;
  };
  const double c0 = cpu_s();
  const auto t0 = Clock::now();
  for (size_t p = 0; p < pairs; p += chunk) {
    const size_t m = std::min(chunk, pairs - p);
    now = double(p + m) / 40e6;
    if (!a.fill) {
      dec.push(&iq[2 * p], m, on, iq_b.empty() ? nullptr : &iq_b[2 * p]);
      continue;
    }
    for (size_t q = p; q < p + m; q += 8192) {
      const bool lost = (q / 8192 + 1) % size_t(a.fill) == 0;
      if constexpr (std::is_same_v<Decoder, hdz2::Decoder>) {
        if (lost) {
          dec.lost(8192, on);
          continue;
        }
      }
      const std::vector<int16_t> zeros(lost ? 2 * 8192 : 0);
      dec.push(lost ? zeros.data() : &iq[2 * q], std::min<size_t>(8192, p + m - q), on,
               iq_b.empty() ? nullptr : lost ? zeros.data() : &iq_b[2 * q]);
    }
  }
  r.took = since(t0) - skip;
  const double cpu = cpu_s() - c0 - skip_cpu;
  const auto st = dec.status();
  const double secs = double(pairs) / 40e6;
  std::printf("%-8s %4zu pictures, first at %.3f s | stand out: median %3.0f, 90th %3.0f | flash: median %3.0f, 90th %3.0f | took %.3f, CPU %.3f s a second | "
              "%s evm %.1f snr %.1f/%.1f dropped %llu\n", name, n, r.times.empty() ? -1 : r.times[0], at(r.judge.stray, .5), at(r.judge.stray, .9),
              at(r.judge.flash, .5), at(r.judge.flash, .9), r.took / secs, cpu / secs, st.mode->name, st.evm_db, double(st.ant_snr_db[0]), double(st.ant_snr_db[1]),
              (unsigned long long)st.dropped);
  if (seen) std::printf("         of %zu pictures %zu are not the CPU's to 2 levels; %.4f %% of the values off by more than 24\n", seen, differ, 100.0 * double(wide) / double(total));
  std::fflush(stdout);
  return r;
}

std::vector<int16_t> load(const std::string &name, double start, double seconds) {
  FILE *f = std::fopen(name.c_str(), "rb");
  if (!f) std::fprintf(stderr, "cannot open %s\n", name.c_str()), std::exit(2);
  std::vector<int16_t> iq(size_t(seconds * 40e6) * 2);
#ifdef _WIN32
  _fseeki64(f, int64_t(start * 40e6) * 4, SEEK_SET);
#else
  fseeko(f, int64_t(start * 40e6) * 4, SEEK_SET);
#endif
  iq.resize(std::fread(iq.data(), 4, iq.size() / 2, f) * 2);
  std::fclose(f);
  return iq;
}

}  // namespace

int main(int argc, char **argv) {
  Args a;
  for (int i = 1; i < argc; i++) {
    const std::string s = argv[i];
    const auto next = [&] { return i + 1 < argc ? argv[++i] : (std::fprintf(stderr, "%s wants a value\n", s.c_str()), std::exit(2), ""); };
    if (s == "--b") a.b = next();
    else if (s == "--offset") a.offset = std::atof(next());
    else if (s == "--start") a.start = std::atof(next());
    else if (s == "--seconds") a.seconds = std::atof(next());
    else if (s == "--banks") a.banks = std::max(1, std::atoi(next()));
    else if (s == "--snr") a.snr = std::atof(next());
    else if (s == "--dc") a.dc = std::atof(next());
    else if (s == "--lose") a.lose = std::atoi(next());
    else if (s == "--fill") a.fill = std::atoi(next());
    else if (s == "--only") a.only = next();
    else if (s == "--no-hide") a.hide = false;
    else if (s == "--each") a.each = true;
    else if (s == "--shot") a.frame = std::atol(next()), a.shot = next();
    else if (s[0] != '-' && a.rec.empty()) a.rec = s;
    else return std::fprintf(stderr, "unknown argument %s\n", s.c_str()), 2;
  }
  if (a.rec.empty()) return std::fprintf(stderr, "usage: hdz_compare REC.cs16 ... (tools/hdz_compare.cpp)\n"), 2;
  std::vector<int16_t> iq = load(a.rec, a.start, a.seconds), iq_b;
  if (!a.b.empty()) iq_b = load(a.b, a.start, a.seconds), iq_b.resize(iq.size());
  if (a.snr < 90) {
    std::mt19937 rng(1);
    for (std::vector<int16_t> *v : {&iq, &iq_b}) {
      if (v->empty()) continue;
      double p = 0;
      for (size_t i = 0; i < 1000000 && i < v->size(); i++) p += double((*v)[i]) * (*v)[i];
      std::normal_distribution<float> gauss(0, float(std::sqrt(p / 1e6 / std::pow(10, a.snr / 10))));
      for (int16_t &x : *v) x = int16_t(std::clamp(float(x) + gauss(rng), -32000.f, 32000.f));
    }
  }
  if (a.lose > 0) {
    std::vector<int16_t> left, left_b;
    for (size_t p = 0, k = 1; p + 16384 <= iq.size(); p += 16384, k++) {
      if (k % size_t(a.lose) == 0) continue;
      left.insert(left.end(), &iq[p], &iq[p] + 16384);
      if (!iq_b.empty()) left_b.insert(left_b.end(), &iq_b[p], &iq_b[p] + 16384);
    }
    iq.swap(left), iq_b.swap(left_b);
  }
  const auto wanted = [&](const char *which, const char *where) {
    return a.only.empty() || a.only == which || a.only == std::string(which) + "-" + where;
  };
  const int ants = iq_b.empty() ? 1 : 2;
  const auto ci = hdz::cuda::info();
  std::vector<int16_t> old_b = iq_b;  // (the first decoder wants antenna B lined up)
  if (ants == 2) hdz::AntennaPrep().process(old_b.data(), old_b.size() / 2);
  Run cpu;
  for (const bool gpu : {false, true}) {
    if (gpu && !ci.available) break;
    hdz::cuda::set_enabled(gpu);
    if (gpu) {  // (what a first start costs is not the decoding's)
      const std::vector<int16_t> quiet(2 * 65536);
      hdz::Decoder({0, 8, 1, hdz::Band::Wide, 64, 20}).push(quiet.data(), 65536, [](const uint8_t *, const hdz::Mode &) {});
      if (!hdz2::cuda::kernels()) std::printf("the newer decoder's kernels do not load\n");
    }
    if (wanted("old", gpu ? "gpu" : "cpu")) {
      hdz::Decoder dec({a.offset, 8, ants, hdz::Band::Wide, a.hide ? hdz::kHideLimit : 0.f, hdz::kHideColour});
      run<hdz::Decoder, hdz::Mode>(a, iq, old_b, dec, gpu ? "old-gpu" : "old-cpu", false, nullptr);
    }
    if (wanted("new", gpu ? "gpu" : "cpu")) {
      auto dec = std::make_unique<hdz2::Decoder>(hdz2::DecoderOptions{a.offset, ants, hdz2::Band::Wide, a.hide, a.dc});
      Run r = run<hdz2::Decoder, hdz2::Mode>(a, iq, iq_b, *dec, gpu ? "new-gpu" : "new-cpu", !gpu, gpu ? &cpu : nullptr);
      if (!gpu) cpu = std::move(r);
    }
  }
  std::fflush(nullptr);
  std::_Exit(0);  // (the GPU's threads end with the program)
}
