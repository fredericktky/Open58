// kp_hdz_coded_tests: HDZero's pictures still coded (dsp/hdz/blocks.h block_rows) against decode_rows, in every mode, on
// random cells with random doubts (ctest: "hdz_coded"): the Hide ends up the same, and the words hold the cells shown.
//   kp_hdz_coded_tests [--write DIR]   DIR: the last picture of each mode, coded (MODE.kphz, as open58-host sends it) and
//                                      as decode_rows draws it (MODE.rgbx), for web/app/test/hdzBlocks.mjs
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "blocks.h"
#include "doubt.h"
#include "mode.h"

static int checks = 0, failed = 0;
static void check(bool ok, const char *what, const hdz::Mode &m, int f) {
  checks++;
  if (!ok) failed++, std::fprintf(stderr, "%s: %s differ, frame %d\n", m.name, what, f);
}

int main(int argc, char **argv) {
  const std::string dir = argc > 2 && !std::strcmp(argv[1], "--write") ? argv[2] : "";
  std::mt19937 rng(20261229);
  int nth = 0;
  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    const size_t units = size_t(m.rows) * m.units, U = size_t(m.unit.cells());
    for (const bool hiding : {false, true}) {
      hdz::HideState a, b;
      const hdz::Hide ha = a.from(m, 0), hb = b.from(m, 0);
      std::vector<uint8_t> rgbx(size_t(m.w) * m.rows * 8 * 4), cells(m.stream()), shown;
      std::vector<uint32_t> words(units * hdz::kBlockWords), strips(words.size());
      for (uint8_t &c : cells) c = uint8_t(rng() & 15);
      for (int f = 0; f < 6; f++) {
        for (uint8_t &c : cells) {
          c = (rng() & 3) ? c & 15 : uint8_t(rng() & 15);
          if (const uint32_t d = rng() % 100; f % 3 && d < 12) c |= d < 4 ? 0x50 : d < 8 ? 0xa0 : 0x40;
        }
        const size_t n = f == 4 ? cells.size() - 1033 : cells.size();  // (a stream cut short)
        hdz::decode_rows(m, cells.data(), n, rgbx.data(), 0, m.rows, nullptr, hiding ? &ha : nullptr);
        hdz::block_rows(m, cells.data(), n, words.data(), 0, m.rows, hiding ? &hb : nullptr);
        if (hiding) {
          check(!std::memcmp(ha.age, hb.age, units * 4), "ages", m, f);
          check(!std::memcmp(ha.shown, hb.shown, units * U), "cells shown", m, f);
          check(!std::memcmp(ha.damaged, hb.damaged, units), "damaged", m, f);
        } else {  // strip by strip: the same words
          for (int r = 0; r < m.rows; r += 10)
            hdz::block_rows(m, cells.data(), n, strips.data() + size_t(r) * m.units * hdz::kBlockWords, r, std::min(m.rows, r + 10));
          check(strips == words, "strips", m, f);
        }
        shown.assign(cells.begin(), cells.begin() + ptrdiff_t(n));
        shown.resize(cells.size(), 0);
        if (hiding) shown.assign(ha.shown, ha.shown + units * U);
        bool same = true;
        for (size_t u = 0; u < units; u++) {
          const uint32_t *w = &words[u * hdz::kBlockWords];
          const uint8_t *c = &shown[u * U];
          const int at[4] = {0, 4, 8, 10}, len[4] = {m.unit.luma, m.unit.luma, m.unit.chroma, m.unit.chroma};
          for (int k = 0; k < 4; c += len[k++])
            for (int i = 0; i < len[k]; i++) {
              const auto bit = [&](int p) { return int(w[at[k] + p / 32] >> (31 - p % 32) & 1); };
              const int v = bit(2 * i) | bit(2 * i + 1) << 1 | bit(2 * len[k] + 2 * i) << 2 | bit(2 * len[k] + 2 * i + 1) << 3;
              same = same && v == (c[i] & 15);
            }
        }
        check(same, "bits", m, f);
      }
      if (hiding && !dir.empty()) {
        const std::string name = dir + "/" + std::to_string(nth++);
        std::vector<uint8_t> h(24);
        std::memcpy(h.data(), "KPHZ", 4);
        const uint16_t v[4] = {uint16_t(m.w), uint16_t(m.h), 0, uint16_t(m.h)}, un = uint16_t(m.units);
        std::memcpy(&h[4], v, 8), std::memcpy(&h[22], &un, 2);
        h[20] = uint8_t(m.unit.luma), h[21] = uint8_t(m.unit.chroma);
        FILE *o = std::fopen((name + ".kphz").c_str(), "wb"), *p = std::fopen((name + ".rgbx").c_str(), "wb");
        if (!o || !p) return 2;
        std::fwrite(h.data(), 1, 24, o), std::fwrite(words.data(), 4, words.size(), o), std::fclose(o);
        std::fwrite(rgbx.data(), 4, size_t(m.w) * m.h, p), std::fclose(p);
      }
    }
  }
  std::printf("%d checks, %d failed\n", checks, failed);
  return failed != 0;
}
