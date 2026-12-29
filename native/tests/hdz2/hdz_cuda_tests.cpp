// kp_hdz2_cuda_tests: the newer HDZero decoder on an NVIDIA GPU (dsp/hdz2/cuda_*) against the CPU's, on the synthetic
// transmitter (hdz_tx.h). Skipped where there is no such GPU.
//   blocks      pictures from cells, doubted at random: whole and in strips, their pixels, and still coded as the web page
//               draws them; and what a Hide remembers from picture to picture
//   pictures    the whole decoder, in every mode, one antenna and two, clean and noisy, samples lost on the way
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../../dsp/hdz/blocks.h"
#include "blocks.h"
#include "cuda_blocks.h"
#include "doubt.h"
#include "hdz.h"
#include "hdz_tests.h"
#include "hdz_tx.h"

namespace {

struct Apart {
  int most = 0;         // levels
  double share = 0;     // of the values, more than two apart
};
Apart apart(const uint8_t *a, const uint8_t *b, size_t n) {
  Apart r;
  size_t off = 0;
  for (size_t i = 0; i < n; i++) {
    const int d = std::abs(int(a[i]) - int(b[i]));
    r.most = std::max(r.most, d), off += d > 2;
  }
  r.share = double(off) / double(n);
  return r;
}

// Pictures with doubts and wrong bits, many in a row, so that blocks are kept, turned and let go. A choice between two
// readings that fit all but alike may fall either way (floats added up in another order): of 12 000 blocks one or two.
void blocks() {
  std::mt19937 rng(3);
  for (const hdz2::Mode *mp : hdz2::kModes) {
    const hdz2::Mode &m = *mp;
    for (const bool strips : {false, true}) {
      hdz2::cuda::BlockDecoder gpu, coded;
      hdz2::HideState state;
      hdz2::HideCount count, gpu_count;
      std::vector<uint8_t> px(size_t(m.w) * m.h * 4), cells;
      std::vector<uint32_t> words(size_t(m.rows) * m.units * 12), gpu_words(words);
      for (int f = 0; f < 8; f++) {
        hdztx::encode(hdztx::test_card(f, m), m, cells);
        for (uint8_t &c : cells) {
          const uint32_t r = rng() % 1000;
          if (r < 20) c |= uint8_t((1 + rng() % 15) << hdz2::kDoubtShift);          // a doubt, for nothing ...
          if (r < 4) c ^= uint8_t(c >> hdz2::kDoubtShift);                          // ... or not
        }
        if (f == 3) std::fill(cells.begin() + long(cells.size() / 2), cells.end(), hdz2::kAllDoubts);  // lost symbols
        const size_t n = f == 5 ? cells.size() * 2 / 3 : cells.size();              // a stream cut short
        const int step = strips ? 10 : m.rows;
        for (int r0 = 0; r0 < m.rows; r0 += step) {
          if (strips && f == 4 && r0 >= 30) break;  // (a picture given up partway: its strips leave the memory as it was)
          const int r1 = std::min(r0 + step, m.rows);
          const size_t from = size_t(r0) * m.row_cells(), to = std::max(from, std::min(n, size_t(r1) * m.row_cells()));
          hdz2::Hide hide = state.from(m, r0, r1);
          hide.count = &count;
          hdz2::decode_rows(m, cells.data() + from, to - from, px.data() + size_t(r0) * 8 * m.w * 4, 0, r1 - r0, nullptr, &hide);
          hdz::block_rows(*[&] {
            for (const hdz::Mode *k : hdz::kModes) if (std::string(k->name) == m.name) return k;
            return &hdz::k720p60;
          }(), hide.shown, size_t(r1 - r0) * m.row_cells(), words.data() + size_t(r0) * m.units * 12, 0, r1 - r0, nullptr);
          const uint8_t *const g = gpu.decode(m, cells.data() + from, to - from, r0, r1, true, &gpu_count);
          CHECK(g != nullptr);
          if (!g) return;
          const size_t at = size_t(r0) * 8 * m.w * 4, len = size_t(r1 - r0) * 8 * m.w * 4;
          const Apart d = apart(px.data() + at, g + at, len);
          CHECK(d.share < 0.002);
          if (d.share > 0 || g_verbose) std::printf("%s picture %d rows %d: %d levels at the most, %.4f %% apart\n", m.name, f, r0, d.most, 100 * d.share);
          CHECK(coded.pack(m, cells.data() + from, to - from, gpu_words.data() + size_t(r0) * m.units * 12, r0, r1, true));
          size_t differ = 0;
          for (size_t i = size_t(r0) * m.units * 12; i < size_t(r1) * m.units * 12; i++) differ += words[i] != gpu_words[i];
          CHECK(differ <= size_t(r1 - r0) * m.units * 12 / 500);
        }
      }
      const double cpu_bad = double(count.bad), gpu_bad = double(gpu_count.bad);
      CHECK(count.blocks == gpu_count.blocks && cpu_bad > 0 && std::abs(cpu_bad - gpu_bad) <= 2 + cpu_bad / 500);
    }
  }
}

struct Pictures {
  std::vector<std::vector<uint8_t>> all;
  hdz2::Status st{};
};

void pictures() {
  struct Case {
    const hdz2::Mode *mode;
    double offset;
    int ants;
    double snr, dc;
    bool lose;
  };
  std::vector<Case> cases;
  for (const hdz2::Mode *m : hdz2::kModes) cases.push_back({m, -1.98e6, 1, 26, 0, false}), cases.push_back({m, 2e6, 2, 20, 0, false});
  cases.push_back({&hdz2::k720p60, 0, 1, 14, 0, false});
  cases.push_back({&hdz2::k720p60, 1.37e6, 1, 26, hdz2::kDcCornerHz, true});   // (an oscillator that is new in every block)
  cases.push_back({&hdz2::k540p90crop, 3e6, 2, 22, hdz2::kDcCornerHz, true});
  // the signals, made side by side: they are most of the work
  constexpr size_t bank = 8192;
  std::vector<std::vector<int16_t>> as(cases.size()), bs(cases.size());
  std::vector<std::thread> makers;
  for (size_t i = 0; i < cases.size(); i++) {
    // (960x720p60 is told from 720p60 by the VTX's status alone: until that came there is no picture)
    const size_t banks = size_t((cases[i].mode == &hdz2::k960x720p60 ? 0.4 : 0.25) * 40e6) / bank;
    as[i].resize(2 * bank * banks), bs[i].resize(cases[i].ants == 2 ? as[i].size() : 0);
    makers.emplace_back([&, i, banks] {
      const Case &c = cases[i];
      hdztx::Options o;
      o.mode = c.mode, o.status = hdztx::vtx_byte(*c.mode), o.dc_notch_hz = c.dc, o.offset_hz = c.offset, o.snr_db = c.snr, o.leak_a = {-9, 4}, o.leak_b = {4.5, 3};
      hdztx::Transmitter(o).next(as[i].data(), c.ants == 2 ? bs[i].data() : nullptr, bank * banks);
    });
  }
  for (std::thread &t : makers) t.join();
  for (size_t i = 0; i < cases.size(); i++) {
    const Case &c = cases[i];
    const hdz2::Mode &m = *c.mode;
    const std::vector<int16_t> &a = as[i], &b = bs[i];
    const size_t banks = a.size() / (2 * bank);
    const auto run = [&](bool gpu, size_t chunk) {
      hdz::cuda::set_enabled(gpu);
      Pictures p;
      hdz2::Decoder dec({c.offset, c.ants, m.band, true, c.dc});
      const hdz2::Decoder::FrameFn on = [&](const uint8_t *px, const hdz2::Mode &fm) { p.all.emplace_back(px, px + size_t(fm.w) * fm.h * 4); };
      for (size_t k = 0; k < banks;) {
        if (c.lose && k % 37 == 36) {
          dec.lost(bank, on), k++;
          continue;
        }
        size_t n = 1;
        while (n < chunk && k + n < banks && !(c.lose && (k + n) % 37 == 36)) n++;
        dec.push(&a[2 * bank * k], n * bank, on, c.ants == 2 ? &b[2 * bank * k] : nullptr);
        k += n;
      }
      p.st = dec.status();
      return p;
    };
    const Pictures cpu = run(false, 8);
    for (const size_t chunk : {24u, 5u}) {
      const Pictures gpu = run(true, chunk);
      CHECK(cpu.st.locked && gpu.st.locked && gpu.st.mode == cpu.st.mode);
      // (the sync side has the equalizer's word on a break up to a batch later: a picture more or less there)
      CHECK(cpu.all.size() >= 3 && gpu.all.size() + c.lose >= cpu.all.size() && gpu.all.size() <= cpu.all.size() + c.lose);
      CHECK(std::abs(cpu.st.evm_db - gpu.st.evm_db) < 0.3 && std::abs(cpu.st.carrier_hz - gpu.st.carrier_hz) < 20);
      double worst = 0, sum = 0;
      const size_t n = std::min(cpu.all.size(), gpu.all.size());
      for (size_t f = 0; f < n; f++) {
        const std::vector<uint8_t> &x = cpu.all[cpu.all.size() - 1 - f], &y = gpu.all[gpu.all.size() - 1 - f];  // from the last
        CHECK(x.size() == y.size());
        const double d = apart(x.data(), y.data(), std::min(x.size(), y.size())).share;
        worst = std::max(worst, d), sum += d;
      }
      // (a cell on the line between two readings may go either way: many are in noise)
      const double most = c.snr >= 20 ? 0.004 : 0.03;
      CHECK(n && sum / double(n) < most);
      std::printf("%-12s %+.2f MHz, %d antenna%s, %2.0f dB%s, %2zu banks at a time: %zu pictures, %.4f %% of the values apart, %.4f %% at the most\n",
                  m.name, c.offset / 1e6, c.ants, c.ants == 2 ? "s" : " ", c.snr, c.lose ? ", samples lost" : "", chunk, n, n ? 100 * sum / double(n) : 0, 100 * worst);
    }
  }
}

}  // namespace

int main(int argc, char **argv) {
  g_verbose = argc > 1 && std::string(argv[1]) == "-v";
  if (!hdz2::cuda::kernels()) {
    std::printf("kp_hdz2_cuda_tests: no NVIDIA GPU, skipped\n");
    return 0;
  }
  blocks();
  pictures();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  std::fflush(nullptr);
  std::_Exit(g_failed != 0);
}
