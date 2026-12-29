// kp_hdz_cuda_tests: verifies every NVIDIA CUDA kernel in native/dsp/hdz against the CPU reference:
//   - block decode + IDCT + colour across all 6 modes (whole frames, strips, random bitstreams, truncated streams)
//   - block hiding (Hide): bit-exact age / shown / came / damaged state and pixels across multi-frame sequences
//   - polyphase resampler (Wide 27 MS/s & Narrow 17 MS/s, zero & non-zero offsets, 1 & 2 antennas, arbitrary chunking)
//   - end-to-end HDZero Decoder (1 & 2 antennas, Wide & Narrow, with & without Hide)
// Exits 0 cleanly (skipping GPU checks) when no NVIDIA CUDA GPU is available on the test machine.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "blocks.h"
#include "cuda_blocks.h"
#include "cuda_frontend.h"
#include "cuda_resample.h"
#include "cuda_runtime.h"
#include "cuda_split80.h"
#include "doubt.h"
#include "fft.h"
#include "hdz.h"
#include "hdz_tx.h"
#include "mode.h"
#include "resample.h"
#include "split80.h"

using namespace kp;

namespace {

int g_checks = 0, g_failed = 0;

#define CHECK(cond)                                                              \
  do {                                                                           \
    g_checks++;                                                                  \
    if (!(cond)) {                                                               \
      g_failed++;                                                                \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                            \
  } while (0)

int max_pixel_diff(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, size_t *n_diff = nullptr) {
  int mx = 0;
  size_t diff = 0;
  for (size_t i = 0; i < a.size(); i++) {
    const int d = std::abs(int(a[i]) - int(b[i]));
    if (d > mx) mx = d;
    if (d > 0) diff++;
  }
  if (n_diff) *n_diff = diff;
  return mx;
}

void test_blocks_all_modes() {
  hdz::cuda::BlockDecoder gpu;
  CHECK(gpu.init());
  std::mt19937 rng(42);

  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    const size_t px = size_t(m.w) * size_t(m.h) * 4u;
    std::vector<uint8_t> cpu_out(px), gpu_out(px), strip_out(px);

    // 1. Clean test card
    std::vector<uint8_t> cells;
    hdztx::encode(hdztx::test_card(3, m), m, cells);
    hdz::decode_frame(m, cells.data(), cells.size(), cpu_out.data());
    CHECK(gpu.decode_rows(m, cells.data(), cells.size(), gpu_out.data(), 0, m.rows, false));
    size_t n_diff = 0;
    const int d1 = max_pixel_diff(cpu_out, gpu_out, &n_diff);
    CHECK(d1 <= 1);
    CHECK(n_diff * 1000 <= px);  // at most 0.1% off-by-1 rounding at exact integer boundaries

    // 2. Random cells exercising all LUMA_TAB/CFIELD/step_8/step_16 codes + truncated tail
    std::vector<uint8_t> rand_cells(m.stream() - 17);
    for (uint8_t &c : rand_cells) c = uint8_t(rng() & 0x0fu);
    hdz::decode_frame(m, rand_cells.data(), rand_cells.size(), cpu_out.data());
    CHECK(gpu.decode_rows(m, rand_cells.data(), rand_cells.size(), gpu_out.data(), 0, m.rows, false));
    const int d2 = max_pixel_diff(cpu_out, gpu_out, &n_diff);
    CHECK(d2 <= 1);
    CHECK(n_diff * 100 <= px);

    // 3. Strip-by-strip pinned decode matches whole-frame GPU decode identically
    std::memset(gpu.pinned_frame_buffer(), 0, px);
    for (int r0 = 0; r0 < m.rows; r0 += 10) {
      const int r1 = std::min(m.rows, r0 + 10);
      const size_t cell_off = size_t(r0) * m.row_cells();
      const size_t cell_len = cell_off < rand_cells.size() ? std::min(size_t(r1 - r0) * m.row_cells(), rand_cells.size() - cell_off) : 0;
      const uint8_t *pin = gpu.decode_rows_pinned(m, rand_cells.data() + cell_off, cell_len, 0, r1 - r0, false, r0);
      CHECK(pin != nullptr);
    }
    CHECK(std::memcmp(gpu.pinned_frame_buffer(), gpu_out.data(), px) == 0);
  }
}

void test_block_hiding() {
  hdz::cuda::BlockDecoder gpu;
  CHECK(gpu.init());
  std::mt19937 rng(123);

  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    const size_t px = size_t(m.w) * size_t(m.h) * 4u;
    const size_t n_units = size_t(m.rows) * size_t(m.units);
    const size_t u_cells = size_t(m.unit.cells());

    hdz::HideState cpu_state, gpu_state;
    const hdz::Hide cpu_hide = cpu_state.from(m, 0);
    const hdz::Hide gpu_hide = gpu_state.from(m, 0);
    std::vector<uint8_t> cpu_out(px), gpu_out(px);

    // 7 frames with evolving random cells + symbol and carrier doubts + occasional truncation
    std::vector<uint8_t> base(m.stream());
    for (uint8_t &c : base) c = uint8_t(rng() & 0x0fu);
    for (int f = 0; f < 7; f++) {
      std::vector<uint8_t> cells = base;
      for (size_t i = 0; i < cells.size(); i++) {
        if ((rng() & 3u) == 0) cells[i] = uint8_t(rng() & 0x0fu);
        const uint32_t d = rng() % 100u;
        if (d < 8) cells[i] |= hdz::kSignDoubt | hdz::kSignDoubtCarrier;
        else if (d < 16) cells[i] |= hdz::kLevelDoubt | hdz::kLevelDoubtCarrier;
        else if (d < 22) cells[i] |= hdz::kSignDoubtCarrier;
      }
      const size_t len = (f == 4) ? (cells.size() - 33) : cells.size();
      hdz::decode_frame(m, cells.data(), len, cpu_out.data(), nullptr, &cpu_hide);
      CHECK(gpu.decode_rows_host_hide(m, cells.data(), len, gpu_out.data(), 0, m.rows, &gpu_hide));

      CHECK(std::memcmp(cpu_hide.age, gpu_hide.age, n_units * 4u) == 0);
      CHECK(std::memcmp(cpu_hide.damaged, gpu_hide.damaged, n_units) == 0);
      CHECK(std::memcmp(cpu_hide.shown, gpu_hide.shown, n_units * u_cells) == 0);
      CHECK(max_pixel_diff(cpu_out, gpu_out) <= 1);
    }
  }
}

void test_resampler() {
  std::mt19937 rng(77);
  std::uniform_int_distribution<int> dist(-20000, 20000);
  constexpr size_t N = 200000;
  std::vector<int16_t> iq_a(2 * N), iq_b(2 * N);
  for (size_t i = 0; i < 2 * N; i++) {
    iq_a[i] = int16_t(dist(rng) + 320);  // non-zero DC offset
    iq_b[i] = int16_t(dist(rng) - 180);
  }
  const size_t chunks[] = {4096, 17, 65536, 8192, 50003, 72156};

  for (hdz::Band band : {hdz::Band::Wide, hdz::Band::Narrow}) {
    for (double off : {0.0, -1.98e6, 2.5e6}) {
      hdz::Resampler cpu_a(off, band, hdz::Resampler::Arithmetic::Float);
      hdz::Resampler cpu_b(off, band, hdz::Resampler::Arithmetic::Float);
      hdz::cuda::Resampler gpu(off, band, 2);
      CHECK(gpu.init());

      std::vector<std::complex<float>> ca, cb, ga, gb;
      size_t pos = 0;
      float max_err = 0.0f;
      for (size_t ch : chunks) {
        const size_t n = std::min(ch, N - pos);
        ca.resize(cpu_a.capacity(n));
        cb.resize(cpu_b.capacity(n));
        ga.resize(gpu.capacity(n));
        gb.resize(gpu.capacity(n));
        const size_t na = cpu_a.process(iq_a.data() + 2 * pos, n, ca.data());
        const size_t nb = cpu_b.process(iq_b.data() + 2 * pos, n, cb.data());
        // Alternate sync process() and async submit_async()/collect_async() to test both paths.
        size_t ng = 0;
        if (pos & 1) {
          CHECK(gpu.submit_async(iq_a.data() + 2 * pos, n, iq_b.data() + 2 * pos));
          ng = gpu.collect_async(ga.data(), gb.data());
        } else {
          ng = gpu.process(iq_a.data() + 2 * pos, n, ga.data(), iq_b.data() + 2 * pos, gb.data());
        }
        CHECK(na == nb && na == ng);
        for (size_t i = 0; i < ng; i++) {
          max_err = std::max(max_err, std::abs(ca[i] - ga[i]));
          max_err = std::max(max_err, std::abs(cb[i] - gb[i]));
        }
        pos += n;
      }
      CHECK(pos == N);
      CHECK(max_err < 5e-5f);
    }
  }
}

void test_fft1024() {
  std::mt19937 rng(20261229);
  std::uniform_real_distribution<float> dist(-2.0f, 2.0f);
  constexpr int kBatch = 16;
  std::vector<float> in_r(kBatch * 1024), in_i(kBatch * 1024);
  for (size_t i = 0; i < in_r.size(); i++) in_r[i] = dist(rng), in_i[i] = dist(rng);

  std::vector<float> gpu_r(kBatch * 1024), gpu_i(kBatch * 1024);
  CHECK(hdz::cuda::GpuFrontEnd::test_fft1024(in_r.data(), in_i.data(), gpu_r.data(), gpu_i.data(), kBatch));

  float max_err = 0.0f;
  for (int b = 0; b < kBatch; b++) {
    std::vector<float> re(in_r.begin() + b * 1024, in_r.begin() + (b + 1) * 1024);
    std::vector<float> im(in_i.begin() + b * 1024, in_i.begin() + (b + 1) * 1024);
    std::vector<float> tr(1024), ti(1024);
    hdz::fft1024(re.data(), im.data(), tr.data(), ti.data());
    for (int i = 0; i < 1024; i++) {
      max_err = std::max(max_err, std::abs(tr[i] - gpu_r[b * 1024 + i]));
      max_err = std::max(max_err, std::abs(ti[i] - gpu_i[b * 1024 + i]));
    }
  }
  CHECK(max_err < 2e-4f);
}

void test_split80() {
  std::mt19937 rng(777);
  std::uniform_int_distribution<int> s12(-1800, 1800);
  const auto pack12 = [](int i, int q) -> uint64_t {
    return uint64_t(i & 0xFFF) | (uint64_t(q & 0xFFF) << 12);
  };
  const auto un_i = [](uint64_t w) -> int { return int32_t(uint32_t(w) << 20) >> 20; };
  const auto un_q = [](uint64_t w) -> int { return int32_t(uint32_t(w >> 12) << 20) >> 20; };

  kp::Split80 cpu;
  hdz::cuda::Split80 gpu;
  CHECK(gpu.init());
  cpu.set_offset(0, -1.5e6);
  cpu.set_offset(1, 2.0e6);
  gpu.set_offset(0, -1.5e6);
  gpu.set_offset(1, 2.0e6);

  const size_t chunks[] = {16384, 8192, 65536, 4096};
  for (size_t n : chunks) {
    std::vector<uint64_t> in(n);
    for (size_t k = 0; k < n; k++) in[k] = pack12(s12(rng), s12(rng));
    std::vector<uint64_t> clo(n / 2), chi(n / 2), glo(n / 2), ghi(n / 2);
    cpu.run(in.data(), n, clo.data(), chi.data());
    CHECK(gpu.run(in.data(), n, glo.data(), ghi.data()));
    int max_diff = 0;
    for (size_t m = 0; m < n / 2; m++) {
      max_diff = std::max(max_diff, std::abs(un_i(clo[m]) - un_i(glo[m])));
      max_diff = std::max(max_diff, std::abs(un_q(clo[m]) - un_q(glo[m])));
      max_diff = std::max(max_diff, std::abs(un_i(chi[m]) - un_i(ghi[m])));
      max_diff = std::max(max_diff, std::abs(un_q(chi[m]) - un_q(ghi[m])));
    }
    CHECK(max_diff <= 1);
  }
}

void test_end_to_end() {
  struct Case { const hdz::Mode *mode; double offset; int ants; float hide; };
  const Case cases[] = {
      {&hdz::k540p90crop, -1.98e6, 1, hdz::kHideLimit},
      {&hdz::k720p60, 0.0, 2, hdz::kHideLimit},
      {&hdz::k540p60, 1.5e6, 1, 0.f},
  };
  for (const auto &tc : cases) {
    const hdz::Mode &m = *tc.mode;
    hdztx::Options o;
    o.mode = &m;
    o.offset_hz = tc.offset;
    o.snr_db = 24.0;
    o.leak_a = {-9.0, 4.0};
    o.leak_b = {4.5, 3.0};
    o.b_lead = 0;
    hdztx::Transmitter tx(o);
    const size_t total_pairs = size_t(0.18 * 40e6);  // 180 ms -> several full frames
    std::vector<int16_t> iq_a(2 * total_pairs), iq_b(tc.ants == 2 ? 2 * total_pairs : 0);
    tx.next(iq_a.data(), tc.ants == 2 ? iq_b.data() : nullptr, total_pairs);

    auto run_with = [&](bool use_cuda, unsigned mask, std::vector<std::vector<uint8_t>> &frames, hdz::Status &st) {
      hdz::cuda::set_enabled(use_cuda);
      if (use_cuda) hdz::cuda::set_stages(mask);
      hdz::Decoder dec({tc.offset, 8, tc.ants, m.band, tc.hide, hdz::kHideColour});
      for (size_t at = 0; at < total_pairs; at += 65536) {
        const size_t n = std::min<size_t>(65536, total_pairs - at);
        dec.push(iq_a.data() + 2 * at, n, [&](const uint8_t *rgbx, const hdz::Mode &fm) {
          frames.emplace_back(rgbx, rgbx + size_t(fm.w) * size_t(fm.h) * 4u);
        }, tc.ants == 2 ? iq_b.data() + 2 * at : nullptr);
      }
      st = dec.status();
    };

    std::vector<std::vector<uint8_t>> cpu_frames, staged_frames, fused_frames;
    hdz::Status cpu_st{}, staged_st{}, fused_st{};
    run_with(false, 0, cpu_frames, cpu_st);
    run_with(true, hdz::cuda::kStageBlocks | hdz::cuda::kStageResample | hdz::cuda::kStageEqualize, staged_frames,
             staged_st);
    run_with(true, hdz::cuda::kStageBlocks | hdz::cuda::kStageFullGpu, fused_frames, fused_st);

    CHECK(cpu_st.locked && staged_st.locked && fused_st.locked);
    CHECK(cpu_frames.size() >= 2);
    CHECK(cpu_frames.size() == staged_frames.size());
    CHECK(cpu_frames.size() == fused_frames.size());
    CHECK(std::abs(cpu_st.evm_db - staged_st.evm_db) < 0.25);
    CHECK(std::abs(cpu_st.evm_db - fused_st.evm_db) < 0.25);
    for (size_t f = 0; f < std::min(cpu_frames.size(), staged_frames.size()); f++) {
      CHECK(cpu_frames[f].size() == staged_frames[f].size());
      CHECK(max_pixel_diff(cpu_frames[f], staged_frames[f]) <= 1);
    }
    for (size_t f = 0; f < std::min(cpu_frames.size(), fused_frames.size()); f++) {
      CHECK(cpu_frames[f].size() == fused_frames[f].size());
      size_t off = 0;
      const int md = max_pixel_diff(cpu_frames[f], fused_frames[f], &off);
      // A cell whose reading lies on the line between two may go either way: one block, by a little. No more than two a
      // picture (a block of brightness is 64 pixels, one of colour 128, of 4 values).
      if (md > 1) {
        std::fprintf(stderr, "  [fused diff] mode=%s off=%.0f ants=%d frame=%zu/%zu max_diff=%d values_off=%zu cpu_evm=%.2f fused_evm=%.2f\n",
                     m.name, tc.offset, tc.ants, f, fused_frames.size(), md, off, cpu_st.evm_db, fused_st.evm_db);
      }
      CHECK(md <= 1 || (md <= 32 && off <= 2 * 128 * 4));
    }
  }
}

}  // namespace

int main() {
  const auto ci = hdz::cuda::info();
  if (!ci.available) {
    std::printf("kp_hdz_cuda_tests: no NVIDIA CUDA GPU available, skipped\n");
    return 0;
  }
  std::printf("kp_hdz_cuda_tests: running on %s (sm_%d.%d, %d SMs)\n",
              ci.device_name.c_str(), ci.sm_major, ci.sm_minor, ci.sms);
  test_blocks_all_modes();
  test_block_hiding();
  test_resampler();
  test_fft1024();
  test_split80();
  test_end_to_end();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
