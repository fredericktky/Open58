#include "cuda_symbols.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "channel.h"
#include "mrc.h"
#include "resample.h"
#include "sequences.h"

namespace hdz2::cuda {

namespace {

struct Resample {  // cuda_kernels.cu H2Resample
  uint64_t phase, step, ny;
  uint32_t groups, in_stride, mix_stride;
  int32_t up, ants, mixes;
  float gather, fade;
};
struct Tables {  // H2Tables
  float tw_r[3 * 340], tw_i[3 * 340];
  int16_t pilot_bin[24], hole_bin[16], empty_bin[112];
  int32_t n_hole, n_empty;
  float fit[8][8][8];
  float pilot_sign[112];
  float fill[896], turned[896];
  float all_data[896];
  uint8_t gx[4][896], cell[4][896];
  float n_all_data;
};

constexpr size_t kRing = 1 << 19, kBlocks = Symbols::kMostPairs / 320 + 2, kIn = Symbols::kMostPairs + 320, kDcBytes = 32;

Tables tables() {
  Tables t{};
  int at = 0;
  for (int n = 1024; n >= 16; n /= 4)
    for (int p = 0; p < n / 4; p++, at++)
      for (int k = 0; k < 3; k++) {
        const double a = -2 * M_PI * (k + 1) * p / n;
        t.tw_r[k * 340 + at] = float(std::cos(a)), t.tw_i[k * 340 + at] = float(std::sin(a));
      }
  for (size_t i = 0; i < 24; i++) t.pilot_bin[i] = int16_t(fft_bin(PILOTS[i]));
  for (int k = -8; k <= 3; k++)
    if (k != 0) t.hole_bin[t.n_hole++] = int16_t(fft_bin(k));
  for (const int b : SharedNoiseMeter::bins()) t.empty_bin[t.n_empty++] = int16_t(b);
  std::memcpy(t.fit, channel_fit(), sizeof t.fit);
  for (size_t n = 0; n < 112; n++) t.pilot_sign[n] = kPilotSign[8 * n];
  const SequenceSigns s = sequence_tables();
  std::copy_n(s.fill, 896, t.fill), std::copy_n(s.turned, 896, t.turned);
  for (int c = 0; c < kBand; c++) {
    const int j = table_bin(c - kEdge);
    t.all_data[c] = always_a_cell(j), t.n_all_data += always_a_cell(j);
    for (int ph = 0; ph < 4; ph++) {
      const int fi = XOR_PATTERN[ph][j] >> 2, fq = XOR_PATTERN[ph][j] & 3;
      t.gx[ph][c] = uint8_t((fi >= 2) | (fq >= 2) << 1 | (fi == 0 || fi == 3) << 2 | (fq == 0 || fq == 3) << 3);
      t.cell[ph][c] = DATA_CELL[ph][j];
    }
  }
  return t;
}

// `turns` (whole ones do not count) in 2^-64 turns
uint64_t fixed_turns(double turns) {
  turns -= std::floor(turns);
  const double hi = std::floor(turns * 4294967296.0), lo = std::floor((turns * 4294967296.0 - hi) * 4294967296.0);
  return (uint64_t(hi) << 32) + uint64_t(lo);
}

}  // namespace

bool Symbols::init(double offset_hz, int antennas, hdz2::Band band, double dc_corner_hz) {
  k_ = kernels();
  Runtime *const rt = k_ ? Runtime::get() : nullptr;
  if (!rt) return false;
  up_ = msps(band), ants_ = antennas == 2 ? 2 : 1, cycles_ = -offset_hz / 40e6;
  // (resample.cpp Lanes: DC_KEPT)
  constexpr double KEPT = 3e3;
  gather_ = dc_corner_hz > 0 ? float(2 * M_PI * (dc_corner_hz - KEPT) / 40e6) : 0;
  fade_ = float(std::exp(-2 * M_PI * KEPT * Resampler::DOWN / 40e6));
  for (auto &c : carry_) c.assign(2 * 320, 0);
  const size_t A = size_t(ants_), S = size_t(kMost), f2 = 2 * sizeof(float), band_bytes = 2 * size_t(kStride) * f2;
  const auto pinned = [&](PinnedBuf &b, size_t n, unsigned flags = 2) { return b.ensure(rt, n, flags); };
  const auto device = [&](DeviceBuf &b, size_t n) { return b.ensure(rt, n); };
  if (!pinned(h_carry_, A * 320 * 4) || !pinned(h_lost_, kBlocks) || !pinned(h_spec_, S * sizeof(Spec)) || !pinned(h_seen_, S * sizeof(Seen)) ||
      !pinned(h_extra_, S * sizeof(Extra)) ||
      !pinned(h_args_, S * (sizeof(Band) + sizeof(Window) + sizeof(Symbol) + sizeof(Measure))) || !pinned(h_power_, S * f2) ||
      !pinned(h_told_, S * sizeof(Told)) || !pinned(h_cells_, S * size_t(kStride) + 64) ||
      !device(d_in_, A * kIn * 4) || !device(d_sums_, A * kBlocks * 8 * 8) || !device(d_groups_, A * kBlocks * 8 * 16) ||
      !device(d_dc_, A * kDcBytes) || !device(d_mix_, A * (kIn + 64) * f2) || !device(d_taps_, size_t(up_) * Resampler::TAPS * 4) ||
      !device(d_ring_, A * kRing * f2) || !device(d_lost_, kBlocks) || !device(d_tables_, sizeof(Tables)) ||
      !device(d_spec_, S * sizeof(Spec)) || !device(d_raw_, S * band_bytes) || !device(d_seen_, S * sizeof(Seen)) ||
      !device(d_extra_, S * sizeof(Extra)) || !device(d_args_, h_args_.capacity()) || !device(d_bands_, size_t(kBands) * band_bytes) ||
      !device(d_gains_, size_t(kGains) * band_bytes) || !device(d_shares_, size_t(kGains) * size_t(kStride) * 4) ||
      !device(d_power_, S * f2) || !device(d_told_, S * sizeof(Told)) || !device(d_cells_, S * size_t(kStride)) ||
      !device(d_worse_, size_t(kStride) * 4))
    return false;
  std::vector<float> taps, ones(size_t(kStride), 1.0f);
  for (const double t : taps_of(up_, band)) taps.push_back(float(t));
  const Tables t = tables();
  const bool ok = Scheduler::get()->run(
      [&](const Runtime *r, CUstream s) {
        return r->htod_async(d_taps_.get(), taps.data(), taps.size() * 4, s) && r->htod_async(d_tables_.get(), &t, sizeof t, s) &&
               r->htod_async(d_worse_.get(), ones.data(), ones.size() * 4, s) &&
               r->memset_d8_async(d_dc_.get(), 0, A * kDcBytes, s) && r->memset_d8_async(d_mix_.get(), 0, A * (kIn + 64) * f2, s) &&
               r->memset_d8_async(d_ring_.get(), 0, A * kRing * f2, s) && r->memset_d8_async(d_bands_.get(), 0, size_t(kBands) * band_bytes, s) &&
               r->memset_d8_async(d_gains_.get(), 0, size_t(kGains) * band_bytes, s) &&
               r->memset_d8_async(d_shares_.get(), 0, size_t(kGains) * size_t(kStride) * 4, s);
      },
      reinterpret_cast<uint64_t>(this));
  if (ok) rt_ = rt;
  return ok;
}

bool Symbols::take(std::span<const hdz::IqPart> parts, bool pinned, std::span<const LostSpan> lost, std::span<const Spec> spec,
                   int extras, float turn) {
  size_t pairs = 0;
  for (const hdz::IqPart &p : parts) pairs += p.pairs;
  if (pairs > kMostPairs || spec.size() > size_t(kMost)) return false;
  const size_t A = size_t(ants_), all = carry_n_ + pairs, blocks = all / 320, used = blocks * 320, before = carry_n_;
  if (pairs && !pinned) {  // into memory the GPU reads, one antenna after the other
    if (!h_in_.ensure(rt_, A * kIn * 4, 6)) return false;
    size_t at = 0;
    for (const hdz::IqPart &p : parts) {
      std::memcpy(h_in_.as<int16_t>() + 2 * at, p.a, 4 * p.pairs);
      if (A == 2) std::memcpy(h_in_.as<int16_t>() + 2 * (kIn + at), p.b, 4 * p.pairs);
      at += p.pairs;
    }
  }
  for (size_t x = 0; x < A; x++) std::memcpy(h_carry_.as<int16_t>() + 640 * x, carry_[x].data(), 4 * before);
  // which blocks have placeholders; and what is short of a block, for the next call
  uint8_t *const flags = h_lost_.as<uint8_t>();
  if (blocks) std::memset(flags, 0, blocks), flags[0] = carry_lost_;
  bool rest_lost = blocks == 0 && carry_lost_;
  for (const LostSpan &l : lost) {
    if (l.from < n_mixed_ || !l.n) continue;
    const size_t from = l.from - n_mixed_, to = from + l.n;
    for (size_t b = from / 320; b <= (to - 1) / 320; b++) {
      if (b < blocks) flags[b] = 1;
      else rest_lost = true;
    }
  }
  if (pairs) {
    size_t at = before;  // (place of the part's first among carry and parts)
    if (used == 0) at = before;
    const size_t keep_from = used;
    std::vector<int16_t> rest[2];
    for (size_t x = 0; x < A; x++) {
      rest[x].assign(640, 0);
      for (size_t i = keep_from; i < before; i++) std::memcpy(&rest[x][2 * (i - keep_from)], &carry_[x][2 * i], 4);
    }
    for (const hdz::IqPart &p : parts) {
      const size_t from = std::max(at, keep_from), to = at + p.pairs;
      for (size_t x = 0; x < A && from < to; x++)
        std::memcpy(&rest[x][2 * (from - keep_from)], (x ? p.b : p.a) + 2 * (from - at), 4 * (to - from));
      at = to;
    }
    for (size_t x = 0; x < A; x++) carry_[x].swap(rest[x]);
  }
  if (!spec.empty()) std::memcpy(h_spec_.get(), spec.data(), spec.size_bytes());

  const Resample a{fixed_turns(cycles_ * double(n_mixed_)), fixed_turns(cycles_), ny_, uint32_t(blocks * 8), uint32_t(2 * kIn), uint32_t(kIn + 64),
                   up_, ants_, cycles_ != 0, gather_, fade_};
  const size_t outputs = blocks * 8 * size_t(up_), n = spec.size();
  const bool ok = Scheduler::get()->run_3phase(
      [&](const Runtime *rt, CUstream s) {
        if (blocks) {
          for (size_t x = 0; x < A; x++) {
            const CUdeviceptr in = d_in_.get() + x * kIn * 4;
            if (before && !rt->htod_async(in, h_carry_.as<int16_t>() + 640 * x, 4 * before, s)) return false;
            if (!pinned) {
              if (!rt->htod_async(in + 4 * before, h_in_.as<int16_t>() + 2 * kIn * x, 4 * pairs, s)) return false;
              continue;
            }
            size_t at = before;
            for (const hdz::IqPart &p : parts) {
              if (p.pairs && !rt->htod_async(in + 4 * at, x ? p.b : p.a, 4 * p.pairs, s)) return false;
              at += p.pairs;
            }
          }
          if (!rt->htod_async(d_lost_.get(), h_lost_.get(), blocks, s)) return false;
        }
        return n == 0 || rt->htod_async(d_spec_.get(), h_spec_.get(), n * sizeof(Spec), s);
      },
      [&](const Runtime *rt, CUstream s) {
        if (blocks) {
          const size_t groups = (blocks * 8 + 127) / 128, f2 = 2 * sizeof(float);
          if (!launch(rt, s, k_->sums, groups, A, 128, a, d_in_.get(), d_sums_.get()) ||
              !launch(rt, s, k_->offsets, A, 1, 32, a, d_sums_.get(), d_lost_.get(), d_dc_.get(), d_groups_.get()) ||
              !launch(rt, s, k_->mix, groups, A, 128, a, d_in_.get(), d_groups_.get(), d_mix_.get()) ||
              !launch(rt, s, k_->fir, (outputs + 255) / 256, A, 256, a, d_taps_.get(), d_mix_.get(), d_ring_.get()))
            return false;
          for (size_t x = 0; x < A; x++) {  // the filter's reach into the next call's
            const CUdeviceptr m = d_mix_.get() + x * (kIn + 64) * f2;
            if (!rt->dtod_async(m, m + used * f2, 23 * f2, s)) return false;
          }
        }
        return n == 0 || launch(rt, s, k_->fft, n, A, 256, int(n), turn, d_tables_.get(), d_spec_.get(), d_ring_.get(), d_raw_.get(),
                                d_seen_.get(), d_extra_.get());
      },
      [&](const Runtime *rt, CUstream s) {
        return n == 0 || (rt->dtoh_async(h_seen_.get(), d_seen_.get(), n * sizeof(Seen), s) &&
                          (extras == 0 || rt->dtoh_async(h_extra_.get(), d_extra_.get(), size_t(extras) * sizeof(Extra), s)));
      },
      reinterpret_cast<uint64_t>(this));
  n_in_ += pairs, n_mixed_ += used, ny_ += outputs;
  carry_n_ = all - used, carry_lost_ = rest_lost;
  return ok;
}

bool Symbols::cells(std::span<const Band> bands, std::span<const Window> windows, std::span<const Symbol> symbols, bool doubt,
                    std::span<const Measure> measures) {
  if (std::max({bands.size(), windows.size(), symbols.size(), measures.size()}) > size_t(kMost)) return false;
  // (Window first: its members ask for the largest alignment, which all have in common: 4 bytes)
  uint8_t *const h = h_args_.as<uint8_t>();
  size_t at = 0;
  const auto put = [&](auto list) {
    const size_t from = at;
    if (!list.empty()) std::memcpy(h + at, list.data(), list.size_bytes());
    at += list.size_bytes();
    return d_args_.get() + from;
  };
  const CUdeviceptr w = put(windows), b = put(bands), y = put(symbols), m = put(measures);
  const size_t n = symbols.size();
  return Scheduler::get()->run_3phase(
      [&](const Runtime *rt, CUstream s) { return at == 0 || rt->htod_async(d_args_.get(), h, at, s); },
      [&](const Runtime *rt, CUstream s) {
        const CUdeviceptr t = d_tables_.get(), ring = d_bands_.get(), g = d_gains_.get(), sh = d_shares_.get(), worse = d_worse_.get();
        return (measures.empty() || launch(rt, s, k_->noise, 4, 1, 224, int(measures.size()), ants_, t, m, ring, g, sh, worse)) &&
               (bands.empty() || launch(rt, s, k_->band, bands.size(), size_t(ants_), 128, int(bands.size()), b, d_raw_.get(), ring)) &&
               (windows.empty() || launch(rt, s, k_->channel, windows.size(), 1, 128, int(windows.size()), ants_, t, w, ring, g, sh, d_power_.get())) &&
               (n == 0 || launch(rt, s, k_->cells, n, 1, 256, int(n), ants_, int(doubt), t, y, ring, g, sh, worse, d_told_.get(), d_cells_.get()));
      },
      [&](const Runtime *rt, CUstream s) {
        return (windows.empty() || rt->dtoh_async(h_power_.get(), d_power_.get(), windows.size() * 8, s)) &&
               (n == 0 || (rt->dtoh_async(h_told_.get(), d_told_.get(), n * sizeof(Told), s) &&
                           rt->dtoh_async(h_cells_.get(), d_cells_.get(), n * size_t(kStride), s)));
      },
      reinterpret_cast<uint64_t>(this));
}

bool Symbols::samples_at(uint64_t from, size_t n, const std::complex<float> *&out) {
  const size_t A = size_t(ants_), bytes = A * n * 8;
  if (n > kRing || !h_samples_.ensure(rt_, bytes) || !d_samples_.ensure(rt_, bytes)) return false;
  const bool ok = Scheduler::get()->run_3phase(
      nullptr,
      [&](const Runtime *rt, CUstream s) {
        return launch(rt, s, k_->unring, (n + 255) / 256, A, 256, d_ring_.get(), from, uint32_t(n), d_samples_.get());
      },
      [&](const Runtime *rt, CUstream s) { return rt->dtoh_async(h_samples_.get(), d_samples_.get(), bytes, s); },
      reinterpret_cast<uint64_t>(this));
  out = h_samples_.as<std::complex<float>>();
  return ok;
}

}  // namespace hdz2::cuda
