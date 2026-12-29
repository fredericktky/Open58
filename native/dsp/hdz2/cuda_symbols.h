// The front end's work on samples and symbols on an NVIDIA GPU (cuda_kernels.cu, its parts 2 and 3), for
// FrontEnd::push_gpu (cuda_push.inc), which keeps every decision: samples in and their symbols' carriers out (take), then
// what the CPU made of those in and the symbols' cells out (cells).
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "../hdz/iq_part.h"
#include "band.h"
#include "cuda_module.h"
#include "lost_runs.h"
#include "samples.h"
#include "tables.h"

namespace hdz2::cuda {

// As cuda_kernels.cu has them (H2Spec, H2Seen, ...)
struct Spec {
  uint32_t at;
  float phase;
  int32_t extra;
};
struct Seen {
  float pilot[2][24][2], hole[2][16], power[2];
};
struct Extra {
  float comb[2][112], empty[2][112][2];
};
struct Band {
  int32_t from, slot;
  float a, b;
};
struct Window {
  int32_t slot[16];
  uint8_t ph[16], heard[16];
  int32_t to;
  float dc, noise[2], mid[2], slope[2], turn;
};
struct Symbol {
  int32_t slot, gain, ph;
};
struct Told {
  float err, inner, axes, own, fill, sync, link[3][2];
};
struct Measure {
  int32_t slot, gain, ph;
  float err;
};

class Symbols {
 public:
  static constexpr size_t kMostPairs = 262144;  // in one take()
  static constexpr int kMost = 224;             // symbols in one take() or cells()
  static constexpr int kBands = 512, kGains = 128;  // bands and gains kept: slots
  static constexpr int kStride = 896;           // a symbol's cells lie so far apart, from its highest carrier down

  // As FrontEnd's constructor has them. False: no GPU to use.
  bool init(double offset_hz, int antennas, hdz2::Band band, double dc_corner_hz);
  // How many samples the band has once `pairs` more are in.
  uint64_t samples_after(size_t pairs) const { return (carry_n_ + pairs) / 320 * 8 * size_t(up_) + ny_; }
  uint64_t samples() const { return ny_; }
  uint64_t pairs() const { return n_in_; }  // taken so far
  // Samples in (at most kMostPairs), into the band's ring; lost: which of them are placeholders, counted as pairs() counts.
  // pinned: they lie where the GPU reads them itself (hdz::cuda::IqBatch). Then the symbols of `spec` (at most kMost;
  // extras: how many have an extra), whose samples are in the ring by then: turn: the carrier's, radians a sample.
  bool take(std::span<const hdz::IqPart> parts, bool pinned, std::span<const LostSpan> lost, std::span<const Spec> spec, int extras, float turn);
  bool transform(std::span<const Spec> spec, int extras, float turn) { return take({}, false, {}, spec, extras, turn); }
  const Seen *seen() const { return h_seen_.as<Seen>(); }
  const Extra *extra() const { return h_extra_.as<Extra>(); }
  // Symbols of the last take() or transform() taken in: their bands kept (bands), channels worked out (windows; power:
  // each antenna's, two a window), and symbols equalized (at most kMost of each). measures: of symbols before.
  bool cells(std::span<const Band> bands, std::span<const Window> windows, std::span<const Symbol> symbols, bool doubt,
             std::span<const Measure> measures);
  const float *power() const { return h_power_.as<float>(); }
  const Told *told() const { return h_told_.as<Told>(); }
  const uint8_t *cells_of(size_t symbol) const { return h_cells_.as<uint8_t>() + symbol * kStride; }
  // `n` samples of each antenna from `from` on, out of the ring, into `out`: antenna b's after antenna a's
  bool samples_at(uint64_t from, size_t n, const std::complex<float> *&out);

 private:
  Runtime *rt_ = nullptr;
  const Kernels *k_ = nullptr;
  int up_ = 27, ants_ = 1;
  double cycles_ = 0;
  float gather_ = 0, fade_ = 0;
  uint64_t n_in_ = 0, n_mixed_ = 0, ny_ = 0;  // inputs taken, and of those the ones through the resampler; its outputs
  std::vector<int16_t> carry_[2];             // the inputs that are short of a block of 320
  size_t carry_n_ = 0;
  bool carry_lost_ = false;                   // placeholders among them
  PinnedBuf h_in_, h_carry_, h_lost_, h_spec_, h_seen_, h_extra_, h_args_, h_power_, h_told_, h_cells_, h_samples_;
  DeviceBuf d_in_, d_sums_, d_groups_, d_dc_, d_mix_, d_taps_, d_ring_, d_lost_, d_tables_;
  DeviceBuf d_spec_, d_raw_, d_seen_, d_extra_, d_args_, d_bands_, d_gains_, d_shares_, d_power_, d_told_, d_cells_, d_worse_;
  DeviceBuf d_samples_;
};

}  // namespace hdz2::cuda
