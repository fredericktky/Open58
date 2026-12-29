#include "cuda_frontend.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "cuda_scheduler.h"
#include "tables.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace hdz::cuda {

namespace {

constexpr int kDown = 40;
constexpr int kTaps = 24;
constexpr int kHist = kTaps - 1;
constexpr int kBlock = 4096;
constexpr int kB0 = -444 + 513;  // 69
constexpr int kNB = 889;
constexpr int kGainStride = Equalizer::kGainStride;  // 896
constexpr uint64_t kRing = 1ull << 19;               // 524288
constexpr size_t kBandRing = 512;

struct DcState {
  int32_t sum_i;
  int32_t sum_q;
  int32_t dc_blocks;
  int32_t pad;
  double mean_i;
  double mean_q;
};

struct EqFreshMeta {
  float dc;
  float noise0;
  float noise1;
  int32_t slot;
};

struct EqSymMeta {
  uint64_t sym;
  int32_t gain_slot;
  int32_t fresh_idx;
  uint8_t ph;
  uint8_t flags;
  uint16_t band_slot;
};

struct EqPersistState {
  double pow_avg;
  float signal[2];
  float pad[2];
};

struct GpuFeTables {
  float tw_r[3 * 340];
  float tw_i[3 * 340];
  int16_t pilots[24];
  int16_t pil_bin[24];
  int16_t comb_off[112];
  int16_t hole_off[16];
  int16_t hole_k[16];
  int16_t occ_k[896];
  int32_t n_hole;
  int32_t n_occupied;
};

struct GpuFeState {
  uint64_t ny;
  uint64_t acq_from;
  uint64_t sym_in;
  uint64_t last_frame_sym;
  uint64_t seen_frames;
  uint64_t band_seq;
  double fs;
  double sp;
  double offset_hz;
  double sym_t;
  double drift;
  double cfo;
  double nco_phase;
  double nco_at;
  double last_c;
  double last_w;
  int32_t locked;
  int32_t have_ref;
  int32_t bad;
  int32_t ants;
  int32_t avg;
  int32_t look;
  int32_t eq_gain_ok;
  int32_t eq_reset_sig;
  uint32_t moves;
  uint32_t lock_moves;
  uint32_t asks_seen;
  int32_t h2_dirty;
  float noise[2];
  float ph_votes[4];
  float pref_r[2][24];
  float pref_i[2][24];
  uint16_t band_slot_ring[512];
  uint8_t win_ph_ring[512];
  uint8_t win_ph[64];
  float sq_r[2][64 * 28];
  float sq_i[2][64 * 28];
  double h2_sum_r[2][112];
  double h2_sum_i[2][112];
  int32_t h2_cnt[112];
  uint64_t kept_at;
  double kept_power;
  int32_t kept_syms;
  int32_t pad1;
  float kept_re[1056];
  float kept_im[1056];
  double pow_bins[1024];
};

struct GpuSpecRamp {
  float A_f;
  float B_f;
  float dc;
  uint16_t bslot;
  uint8_t good;
  uint8_t pad;
  uint64_t sym_in;
};

struct GpuFeBatchHdr {
  int32_t n_events;
  int32_t n_eq;
  int32_t n_fresh;
  int32_t last_gain_slot;
  int32_t has_more;
  int32_t locked;
  double cfo;
  double drift;
  float noise[2];
  float out_signal[2];
  double out_pow_avg;
  int32_t any_carrier_bad;
  int32_t pad_hdr;
};

uint64_t cyc_to_u64(double cyc) {
  cyc -= std::floor(cyc);
  const double sc = cyc * 4294967296.0;
  const double hi = std::floor(sc);
  if (hi >= 4294967296.0) return 0ull;
  const double lo = std::floor((sc - hi) * 4294967296.0);
  return (uint64_t(uint32_t(hi)) << 32) | uint64_t(uint32_t(lo < 4294967296.0 ? lo : 4294967295.0));
}

// cuda_kernels.cu GpuFeChunkArgs: what changes from batch to batch, so that the kernels themselves never do (a graph's
// arguments are fixed when it is recorded).
struct ChunkArgs {
  uint64_t n0;
  int64_t t0;
  uint64_t ny0, ny_new, ph0, dph, fb_frames;
  uint32_t pairs, ant_stride, n_out;
  int32_t num_segs, do_mix, do_doubt;
  uint32_t fb_prefix_asks, fb_moves_read;
};
constexpr size_t kOffFeedback = 128, kArgBytes = kOffFeedback + sizeof(FeFeedback);  // (hdz_fe_step takes its FeFeedback apart)
static_assert(sizeof(ChunkArgs) <= kOffFeedback);

double bessel_i0(double x) {
  double s = 1.0, t = 1.0;
  for (int k = 1; k < 40; k++) t *= (x / (2 * k)) * (x / (2 * k)), s += t;
  return s;
}

void build_twiddles(float tw_r[3 * 340], float tw_i[3 * 340]) {
  int at = 0;
  for (int n = 1024; n >= 16; n /= 4) {
    for (int p = 0; p < n / 4; p++, at++) {
      for (int k = 0; k < 3; k++) {
        const double a = -2.0 * M_PI * double((k + 1) * p) / double(n);
        tw_r[k * 340 + at] = float(std::cos(a));
        tw_i[k * 340 + at] = float(std::sin(a));
      }
    }
  }
}

}  // namespace

GpuFrontEnd::GpuFrontEnd(double offset_hz, int avg_cycles, int ants, Band band)
    : offset_hz_(offset_hz),
      band_(band),
      up_(msps(band)),
      ants_(ants == 2 ? 2 : 1),
      avg_(4 * std::max(1, avg_cycles)),
      look_(avg_ / 2 - 1),
      fs_(double(up_) * 1e6),
      sp_(fs_ / 1024.0),
      cycles_per_sample_(-offset_hz / 40e6),
      rs_t_(int64_t(up_) * kHist) {}

bool GpuFrontEnd::init() {
  if (ready_) return enabled();
  if (avg_ > 64) return false;
  rt_ = Runtime::get();
  if (!rt_ || !Scheduler::get()) {
    rt_ = nullptr;
    return false;
  }

  // 1. Resampler Kaiser prototype taps
  const int len = up_ * kTaps;
  const double fs = 40e6 * up_;
  const double fc = (band_ == Band::Narrow ? 8.12e6 : 12.9e6) / fs;
  const double beta = 4.0;
  const double mid = (len - 1) / 2.0;
  std::vector<double> p(static_cast<size_t>(len));
  double sum = 0.0;
  for (int j = 0; j < len; j++) {
    const double t = j - mid, r = t / mid;
    p[size_t(j)] = (t == 0.0 ? 2.0 * fc : std::sin(2.0 * M_PI * fc * t) / (M_PI * t)) *
                   bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel_i0(beta);
    sum += p[size_t(j)];
  }
  std::vector<float> h_taps(static_cast<size_t>(len));
  for (int ph = 0; ph < up_; ph++)
    for (int k = 0; k < kTaps; k++)
      h_taps[size_t(ph) * kTaps + (kTaps - 1 - k)] = float(p[size_t(ph + up_ * k)] * up_ / sum / 32768.0);

  // 2. FrontEnd & Equalizer constant tables
  GpuFeTables tab{};
  build_twiddles(tab.tw_r, tab.tw_i);
  for (int i = 0; i < 24; i++) {
    tab.pilots[i] = int16_t(PILOTS[size_t(i)]);
    tab.pil_bin[i] = int16_t(PILOTS[size_t(i)] + 513);
  }
  int n_comb = 0, n_hole = 0, n_occ = 0;
  std::vector<float> scale_f(kNB, 0.0f), all_data_f(kNB, 0.0f);
  std::vector<uint8_t> gx(4 * kNB, 0), data_cell(4 * kNB, 0);
  n_scale_ = 0;
  n_all_data_ = 0;
  for (int j = 0; j < 1024; j++) {
    const int k = j - 513;
    const bool in_band = std::abs(k) <= 444;
    if (in_band && (((k % 8) + 8) % 8 == 4)) tab.comb_off[n_comb++] = int16_t(j - kB0);
    if (in_band && !(k >= -8 && k <= 3)) tab.occ_k[n_occ++] = int16_t(k);
    if (k >= -8 && k <= 3 && k != 0) {
      tab.hole_k[n_hole] = int16_t(k);
      tab.hole_off[n_hole] = int16_t(j - kB0);
      n_hole++;
    }
  }
  tab.n_hole = n_hole;
  tab.n_occupied = n_occ;

  for (int i = 0; i < kNB; i++) {
    const int j = kB0 + i;
    const int k = j - 513;
    const bool is_pil = std::find(PILOTS.begin(), PILOTS.end(), k) != PILOTS.end();
    const bool is_data = std::abs(k) >= 12 && !is_pil;
    const bool is_scale = is_data && (((k % 8) + 8) % 8 != 4);
    const uint8_t is_all = DATA_CELL[0][j] & DATA_CELL[1][j] & DATA_CELL[2][j] & DATA_CELL[3][j];
    scale_f[size_t(i)] = is_scale ? 1.0f : 0.0f;
    all_data_f[size_t(i)] = is_all ? 1.0f : 0.0f;
    n_scale_ += is_scale;
    n_all_data_ += is_all;
    for (int ph = 0; ph < 4; ph++) {
      const int fi = XOR_PATTERN[ph][j] >> 2, fq = XOR_PATTERN[ph][j] & 3;
      gx[size_t(ph * kNB + i)] =
          uint8_t((fi >= 2) | (fq >= 2) << 1 | (fi == 0 || fi == 3) << 2 | (fq == 0 || fq == 3) << 3);
      data_cell[size_t(ph * kNB + i)] = DATA_CELL[ph][j];
    }
  }

  // 3. Initial persistent GpuFeState
  GpuFeState st{};
  st.fs = fs_;
  st.sp = sp_;
  st.offset_hz = offset_hz_;
  st.ants = ants_;
  st.avg = avg_;
  st.look = look_;
  st.noise[0] = st.noise[1] = -1.0f;
  st.kept_at = ~0ull;

  std::vector<float> init_ce(kNB, 1.0f);

  // Allocate persistent VRAM & pinned buffers
  if (!d_h_.ensure(rt_, h_taps.size() * sizeof(float)) ||
      !d_dc_state_.ensure(rt_, size_t(ants_) * sizeof(DcState)) ||
      !d_ring_.ensure(rt_, size_t(ants_) * size_t(kRing) * 2u * sizeof(float)) ||
      !d_band_ring_.ensure(rt_, kBandRing * size_t(ants_) * kGainStride * 2u * sizeof(float)) ||
      !d_tables_.ensure(rt_, sizeof(GpuFeTables)) ||
      !d_fe_state_.ensure(rt_, sizeof(GpuFeState)) ||
      !d_args_.ensure(rt_, kArgBytes) || !h_args_.ensure(rt_, kArgBytes, 2u) ||
      !d_scale_f_.ensure(rt_, scale_f.size() * sizeof(float)) ||
      !d_all_data_f_.ensure(rt_, all_data_f.size() * sizeof(float)) ||
      !d_gx_.ensure(rt_, gx.size()) ||
      !d_data_cell_.ensure(rt_, data_cell.size()) ||
      !d_eq_persist_.ensure(rt_, sizeof(EqPersistState)) ||
      !d_carrier_err_.ensure(rt_, init_ce.size() * sizeof(float)) ||
      !d_carrier_tick_.ensure(rt_, sizeof(uint32_t)) ||
      !ensure_iq_capacity(204800) ||
      !ensure_batch_capacity(224, 192, 64)) {
    rt_ = nullptr;
    return false;
  }

  const bool ok = Scheduler::get()->run(
      [&](const Runtime *rt, CUstream s) {
        return rt->htod_async(d_h_.get(), h_taps.data(), h_taps.size() * sizeof(float), s) &&
               rt->memset_d8_async(d_dc_state_.get(), 0, size_t(ants_) * sizeof(DcState), s) &&
               rt->memset_d8_async(d_ring_.get(), 0, size_t(ants_) * size_t(kRing) * 2u * sizeof(float), s) &&
               rt->htod_async(d_tables_.get(), &tab, sizeof(tab), s) &&
               rt->htod_async(d_fe_state_.get(), &st, sizeof(st), s) &&
               rt->htod_async(d_scale_f_.get(), scale_f.data(), scale_f.size() * sizeof(float), s) &&
               rt->htod_async(d_all_data_f_.get(), all_data_f.data(), all_data_f.size() * sizeof(float), s) &&
               rt->htod_async(d_gx_.get(), gx.data(), gx.size(), s) &&
               rt->htod_async(d_data_cell_.get(), data_cell.data(), data_cell.size(), s) &&
               rt->memset_d8_async(d_eq_persist_.get(), 0, sizeof(EqPersistState), s) &&
               rt->htod_async(d_carrier_err_.get(), init_ce.data(), init_ce.size() * sizeof(float), s) &&
               rt->memset_d8_async(d_carrier_tick_.get(), 0, sizeof(uint32_t), s);
      },
      reinterpret_cast<uint64_t>(this));
  if (!ok) {
    rt_ = nullptr;
    return false;
  }
  ready_ = true;
  return true;
}

bool GpuFrontEnd::ensure_iq_capacity(size_t pairs) {
  if (pairs <= max_pairs_) return true;
  const size_t new_pairs = std::max<size_t>(pairs, max_pairs_ ? max_pairs_ * 2 : 204800);
  const size_t new_mix_stride = (kHist + new_pairs + 255u) & ~size_t(255u);
  const int new_segs = int(new_pairs / kBlock) + 3;

  // Preserve 23-sample resampler history if growing after init
  std::vector<float> old_r, old_i;
  if (max_pairs_ > 0) {
    old_r.resize(size_t(ants_) * kHist);
    old_i.resize(size_t(ants_) * kHist);
    const bool ok = Scheduler::get()->run(
        [&](const Runtime *rt, CUstream s) {
          for (int a = 0; a < ants_; a++) {
            if (!rt->dtoh_async(old_r.data() + a * kHist, d_mix_r_.get() + size_t(a) * mix_stride_ * sizeof(float),
                                kHist * sizeof(float), s) ||
                !rt->dtoh_async(old_i.data() + a * kHist, d_mix_i_.get() + size_t(a) * mix_stride_ * sizeof(float),
                                kHist * sizeof(float), s))
              return false;
          }
          return true;
        },
        reinterpret_cast<uint64_t>(this));
    if (!ok) return false;
  }

  reset_graph();
  if (!h_in_.ensure(rt_, size_t(ants_) * new_pairs * 2u * sizeof(int16_t), 6u) ||
      !d_in_.ensure(rt_, size_t(ants_) * new_pairs * 2u * sizeof(int16_t)) ||
      !d_mix_r_.ensure(rt_, size_t(ants_) * new_mix_stride * sizeof(float)) ||
      !d_mix_i_.ensure(rt_, size_t(ants_) * new_mix_stride * sizeof(float)) ||
      !d_seg_sum_i_.ensure(rt_, size_t(ants_) * size_t(new_segs) * sizeof(int32_t)) ||
      !d_seg_sum_q_.ensure(rt_, size_t(ants_) * size_t(new_segs) * sizeof(int32_t)) ||
      !d_seg_mean_i_.ensure(rt_, size_t(ants_) * size_t(new_segs) * sizeof(float)) ||
      !d_seg_mean_q_.ensure(rt_, size_t(ants_) * size_t(new_segs) * sizeof(float)))
    return false;

  const bool restore_ok = Scheduler::get()->run(
      [&](const Runtime *rt, CUstream s) {
        if (max_pairs_ > 0) {
          for (int a = 0; a < ants_; a++) {
            if (!rt->htod_async(d_mix_r_.get() + size_t(a) * new_mix_stride * sizeof(float), old_r.data() + a * kHist,
                                kHist * sizeof(float), s) ||
                !rt->htod_async(d_mix_i_.get() + size_t(a) * new_mix_stride * sizeof(float), old_i.data() + a * kHist,
                                kHist * sizeof(float), s))
              return false;
          }
        } else {
          for (int a = 0; a < ants_; a++) {
            if (!rt->memset_d8_async(d_mix_r_.get() + size_t(a) * new_mix_stride * sizeof(float), 0,
                                     kHist * sizeof(float), s) ||
                !rt->memset_d8_async(d_mix_i_.get() + size_t(a) * new_mix_stride * sizeof(float), 0,
                                     kHist * sizeof(float), s))
              return false;
          }
        }
        return true;
      },
      reinterpret_cast<uint64_t>(this));
  if (!restore_ok) return false;

  max_pairs_ = new_pairs;
  mix_stride_ = new_mix_stride;
  max_segs_ = new_segs;
  return true;
}

bool GpuFrontEnd::ensure_batch_capacity(int max_events, int max_eq, int max_fresh) {
  const int need_slots = max_fresh + 1;
  if (max_events <= max_events_ && max_eq <= max_eq_ && need_slots <= max_slots_) return true;

  // Save carried-over slot 0 gains if growing after init
  std::vector<float> s_gr, s_gi, s_dli, s_s2, s_mw;
  const bool keep_slot0 = max_slots_ > 0;
  if (keep_slot0) {
    s_gr.resize(size_t(ants_) * kGainStride);
    s_gi.resize(size_t(ants_) * kGainStride);
    s_dli.resize(size_t(ants_) * 3u);
    if (ants_ == 2) s_s2.resize(kGainStride), s_mw.resize(2);
    const bool ok = Scheduler::get()->run(
        [&](const Runtime *rt, CUstream s) {
          if (!rt->dtoh_async(s_gr.data(), d_g_re_.get(), s_gr.size() * sizeof(float), s) ||
              !rt->dtoh_async(s_gi.data(), d_g_im_.get(), s_gi.size() * sizeof(float), s) ||
              !rt->dtoh_async(s_dli.data(), d_dl_info_.get(), s_dli.size() * sizeof(float), s))
            return false;
          if (ants_ == 2) {
            if (!rt->dtoh_async(s_s2.data(), d_sum2_.get(), s_s2.size() * sizeof(float), s) ||
                !rt->dtoh_async(s_mw.data(), d_mrc_w_.get(), s_mw.size() * sizeof(float), s))
              return false;
          }
          return true;
        },
        reinterpret_cast<uint64_t>(this));
    if (!ok) return false;
  }

  const int new_ev = std::max(max_events, max_events_ ? max_events_ * 2 : 224);
  const int new_eq = std::max(max_eq, max_eq_ ? max_eq_ * 2 : 192);
  const int new_slots = std::max(need_slots, max_slots_ ? max_slots_ * 2 : 65);
  const size_t gain_bytes = size_t(new_slots) * size_t(ants_) * kGainStride * sizeof(float);

  reset_graph();  // (it has the old buffers' addresses in it)
  const size_t so = (kOffEvents + size_t(new_ev) * sizeof(FeEvent) + 255u) & ~size_t(255u);
  const size_t cells = (so + size_t(new_eq) * sizeof(EqSymbolOut) + 255u) & ~size_t(255u);
  const size_t out_bytes = cells + size_t(new_eq) * kGainStride;
  static_assert(sizeof(GpuFeBatchHdr) <= kOffEvents);
  if (!d_out_.ensure(rt_, out_bytes) || !h_out_.ensure(rt_, out_bytes, 2u) ||
      !d_sym_meta_.ensure(rt_, size_t(new_eq) * sizeof(EqSymMeta)) ||
      !d_fresh_meta_.ensure(rt_, size_t(new_slots) * sizeof(EqFreshMeta)) ||
      !d_fresh_sym_end_.ensure(rt_, size_t(new_slots) * sizeof(uint64_t)) ||
      !d_spec_fft_.ensure(rt_, size_t(new_eq) * size_t(ants_) * kGainStride * 2u * sizeof(float)) ||
      !d_spec_pil_.ensure(rt_, size_t(new_eq) * size_t(ants_) * 24u * 2u * sizeof(float)) ||
      !d_spec_wph_.ensure(rt_, size_t(new_eq) * sizeof(double)) ||
      !d_spec_i0_.ensure(rt_, size_t(new_eq) * sizeof(uint64_t)) ||
      !d_spec_ramp_.ensure(rt_, size_t(new_eq) * sizeof(GpuSpecRamp)) ||
      !d_spec_bpw_.ensure(rt_, size_t(new_eq) * sizeof(float)) ||
      !d_spec_hole_.ensure(rt_, size_t(new_eq) * 2u * sizeof(float)) ||
      !d_spec_meas_.ensure(rt_, size_t(new_eq) * sizeof(int32_t)) ||
      !d_spec_acc_.ensure(rt_, sizeof(int32_t)) ||
      !d_h2r_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 112u * sizeof(float)) ||
      !d_h2i_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 112u * sizeof(float)) ||
      !d_cnt_.ensure(rt_, size_t(new_slots) * 112u * sizeof(float)) ||
      !d_g_re_.ensure(rt_, gain_bytes) ||
      !d_g_im_.ensure(rt_, gain_bytes) ||
      !d_dl_info_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 3u * sizeof(float)) ||
      !d_sig_p_.ensure(rt_, size_t(new_slots) * size_t(ants_) * sizeof(float)) ||
      !d_eq_.ensure(rt_, size_t(new_eq) * kGainStride * 2u * sizeof(float)) ||
      !d_sym_pw_.ensure(rt_, size_t(new_eq) * sizeof(float)) ||
      !d_sym_vote_.ensure(rt_, size_t(new_eq) * 2u * sizeof(int32_t)) ||
      !d_sym_dl_.ensure(rt_, size_t(new_eq) * 6u * sizeof(float)) ||
      !d_sym_agree_.ensure(rt_, size_t(new_eq) * 2u * sizeof(float)) ||
      !d_ce_snaps_.ensure(rt_, 32u * kGainStride * sizeof(float)) ||
      !d_sym_ce_slot_.ensure(rt_, size_t(new_eq) * sizeof(int16_t)))
    return false;

  if (ants_ == 2) {
    if (!d_a2_.ensure(rt_, gain_bytes) ||
        !d_sum2_.ensure(rt_, size_t(new_slots) * kGainStride * sizeof(float)) ||
        !d_mrc_w_.ensure(rt_, size_t(new_slots) * 2u * sizeof(float)))
      return false;
  }

  if (keep_slot0) {
    const bool ok = Scheduler::get()->run(
        [&](const Runtime *rt, CUstream s) {
          if (!rt->htod_async(d_g_re_.get(), s_gr.data(), s_gr.size() * sizeof(float), s) ||
              !rt->htod_async(d_g_im_.get(), s_gi.data(), s_gi.size() * sizeof(float), s) ||
              !rt->htod_async(d_dl_info_.get(), s_dli.data(), s_dli.size() * sizeof(float), s))
            return false;
          if (ants_ == 2) {
            if (!rt->htod_async(d_sum2_.get(), s_s2.data(), s_s2.size() * sizeof(float), s) ||
                !rt->htod_async(d_mrc_w_.get(), s_mw.data(), s_mw.size() * sizeof(float), s))
              return false;
          }
          return true;
        },
        reinterpret_cast<uint64_t>(this));
    if (!ok) return false;
  }

  off_so_ = so, off_cells_ = cells;
  max_events_ = new_ev;
  max_eq_ = new_eq;
  max_slots_ = new_slots;
  return true;
}

bool GpuFrontEnd::process(const int16_t *iq_a, size_t pairs, const int16_t *iq_b, const FeFeedback &fb, bool do_doubt,
                          FeBatchResult &out) {
  out.events.clear();
  out.eq_outs.clear();
  out.cells.clear();
  if (pairs == 0) return true;
  if (!ready_ && !init()) return false;

  while (pairs > 0) {
    const size_t n = std::min<size_t>(pairs, kMaxChunkPairs);
    if (!ensure_iq_capacity(n)) return false;
    int16_t *const pin = h_in_.as<int16_t>();
    std::memcpy(pin, iq_a, 2 * n * sizeof(int16_t));
    if (ants_ == 2) std::memcpy(pin + 2 * n, iq_b, 2 * n * sizeof(int16_t));
    const IqPart part{pin, pin + 2 * n, n};
    if (!run_chunk(&part, 1, fb, do_doubt, out)) return false;
    iq_a += 2 * n;
    if (iq_b) iq_b += 2 * n;
    pairs -= n;
  }
  return true;
}

bool GpuFrontEnd::process(const IqPart *parts, size_t n, const FeFeedback &fb, bool do_doubt, FeBatchResult &out) {
  out.events.clear();
  out.eq_outs.clear();
  out.cells.clear();
  return (ready_ || init()) && run_chunk(parts, n, fb, do_doubt, out);
}

GpuFrontEnd::~GpuFrontEnd() { reset_graph(); }

void GpuFrontEnd::reset_graph() {
  for (const Graph &g : graphs_) rt_->graph_exec_destroy(g.exec);
  graphs_.clear();
}

bool GpuFrontEnd::run_chunk(const IqPart *parts, size_t n_parts, const FeFeedback &fb, bool do_doubt, FeBatchResult &out) {
  size_t pairs = 0;
  for (size_t i = 0; i < n_parts; i++) pairs += parts[i].pairs;
  if (pairs == 0) return true;
  if (!ensure_iq_capacity(pairs)) return false;

  // Tight upper bounds on symbols produced in this pass
  const size_t est_rs = (pairs * size_t(up_)) / kDown + 4u;
  const int pass_max_eq = std::min(224, std::max(24, int(est_rs / 1056u) + 12));
  const int pass_max_ev = pass_max_eq + 32;
  const int pass_max_fresh = (pass_max_eq / 4) + 12;
  if (!ensure_batch_capacity(pass_max_ev, pass_max_eq, pass_max_fresh)) return false;

  const size_t ant_values = pairs * 2u;

  // The resampler's output count, exactly as resample.cpp's
  const uint64_t n0 = rs_n_;
  const int64_t t0 = rs_t_;
  const int64_t limit = int64_t(up_) * (int64_t(pairs) + kHist);
  const uint32_t n_out = t0 < limit ? uint32_t((limit - 1 - t0) / kDown + 1) : 0u;
  const uint64_t ny_new = ny_ + uint64_t(n_out);
  const bool mix = cycles_per_sample_ != 0.0;
  const ChunkArgs args{n0, t0, ny_, ny_new, mix ? cyc_to_u64(cycles_per_sample_ * double(n0)) : 0ull,
                       mix ? cyc_to_u64(cycles_per_sample_) : 0ull, fb.frames, uint32_t(pairs), uint32_t(ant_values), n_out,
                       int32_t(((n0 + uint64_t(pairs) - 1ull) >> 12) - (n0 >> 12) + 1ull), mix ? 1 : 0, do_doubt ? 1 : 0,
                       fb.prefix_asks, fb.moves_read};
  std::memcpy(h_args_.get(), &args, sizeof args);
  std::memcpy(h_args_.as<uint8_t>() + kOffFeedback, &fb, sizeof fb);

  const size_t key = pairs * 2 + (do_doubt ? 1 : 0);
  const bool settled = key == last_key_;  // (a graph is for one size of batch: recorded once it has come twice)
  last_key_ = key;
  bool resample = true, full_step = !last_locked_;
  for (;;) {
    const int max_ev = resample ? pass_max_ev : 224, max_eq = resample ? pass_max_eq : 192;
    const int max_fresh = resample ? pass_max_fresh : 64;
    if (!ensure_batch_capacity(max_ev, max_eq, max_fresh)) return false;

    const auto kernels = [&](const Runtime *rt, CUstream s) {
      const Kernels &k = rt->kernels();
      const auto run = [&](CUfunction f, unsigned gx, unsigned gy, unsigned block, auto... a) {
        void *params[] = {&a...};
        return rt->launch(f, gx, gy, 1, block, 1, 1, 0, s, params);
      };
      const unsigned ants = unsigned(ants_), n_eq = unsigned(max_eq), n_fresh = unsigned(max_fresh);
      const uint32_t stride = uint32_t(mix_stride_);
      const CUdeviceptr arg = d_args_.get(), hdr = d_out_.get(), ev = hdr + kOffEvents, so = hdr + off_so_;
      const CUdeviceptr cells = hdr + off_cells_, tab = d_tables_.get(), st = d_fe_state_.get(), ring = d_ring_.get();
      const CUdeviceptr mr = d_mix_r_.get(), mi = d_mix_i_.get(), band = d_band_ring_.get(), sm = d_sym_meta_.get();
      const CUdeviceptr fm = d_fresh_meta_.get(), gr = d_g_re_.get(), gi = d_g_im_.get(), a2 = d_a2_.get();
      const CUdeviceptr s2 = d_sum2_.get(), mw = d_mrc_w_.get(), dli = d_dl_info_.get(), sig = d_sig_p_.get();
      const CUdeviceptr eq = d_eq_.get(), pw = d_sym_pw_.get(), vote = d_sym_vote_.get(), dl = d_sym_dl_.get();
      const CUdeviceptr agree = d_sym_agree_.get(), h2r = d_h2r_.get(), h2i = d_h2i_.get(), cnt = d_cnt_.get();
      const CUdeviceptr fse = d_fresh_sym_end_.get();

      // 1. 40 MS/s samples -> the band's, into the ring. (Grids for the most there can be: the kernels stop at args' counts.)
      if (resample) {
        const unsigned segs = unsigned(pairs / kBlock + 2), in_blocks = unsigned((pairs + 255u) / 256u);
        const unsigned out_blocks = unsigned((est_rs + 255u) / 256u);
        const CUdeviceptr in = d_in_.get(), si = d_seg_sum_i_.get(), sq = d_seg_sum_q_.get();
        const CUdeviceptr ai = d_seg_mean_i_.get(), aq = d_seg_mean_q_.get();
        if (!run(k.resample_dc_fe, segs, ants, 256, in, arg, si, sq) ||
            !run(k.resample_dc_scan_fe, ants, 1, 128, d_dc_state_.get(), si, sq, ai, aq, arg) ||
            !run(k.resample_mix_fe, in_blocks, ants, 256, in, ai, aq, arg, mr, mi, stride) ||
            !run(k.resample_fir_ring_fe, out_blocks, ants, 256, d_h_.get(), mr, mi, stride, ring, arg, up_) ||
            !run(k.resample_copy_hist_fe, ants, 1, 32, mr, mi, stride, arg))
          return false;
      }

      // 2. Symbols: all at once where the last ones say they are (locked), else one by one from the search on
      if (!full_step) {
        const CUdeviceptr fft = d_spec_fft_.get(), pil = d_spec_pil_.get(), wph = d_spec_wph_.get(), i0 = d_spec_i0_.get();
        const CUdeviceptr ramp = d_spec_ramp_.get(), bpw = d_spec_bpw_.get(), hole = d_spec_hole_.get();
        const CUdeviceptr meas = d_spec_meas_.get(), acc = d_spec_acc_.get();
        if (!run(k.spec_fft_pilots, n_eq, ants, 256, ring, tab, st, arg, max_eq, fft, pil, wph, i0) ||
            !run(k.spec_pll_scan, 1, 1, 256, tab, st, arg, max_eq, max_ev, max_eq, max_fresh, pil, wph, i0, ramp, acc, hdr) ||
            !run(k.spec_band_ramp, n_eq, 1, 256, tab, acc, ants_, fft, ramp, band, bpw, hole, meas) ||
            !run(k.spec_meta_scan, 1, 1, 256, st, arg, acc, ramp, bpw, hole, meas, ev, sm, fm, fse, hdr))
          return false;
      } else if (!run(k.fe_step, 1, 1, 256, ring, tab, st, arg + kOffFeedback, ny_new, max_ev, max_eq, max_fresh, band, ev,
                      sm, fm, h2r, h2i, cnt, hdr)) {
        return false;
      }

      // 3. The channel, the symbols equalized by it, their levels, and the cells with their doubts
      const int narrow = band_ == Band::Narrow ? 1 : 0, from_ring = full_step ? 0 : 1;
      if (!run(k.eq_channel_gain_fe, n_fresh, ants, 128, hdr, tab, st, band, fse, from_ring, h2r, h2i, cnt, fm, ants_, narrow,
               gr, gi, a2, dli, sig))
        return false;
      if (ants_ == 2 && !run(k.eq_mrc_weigh_fe, n_fresh, 1, 256, hdr, fm, gr, gi, a2, s2, mw)) return false;
      if (!run(k.eq_combine_fe, n_eq, 1, 256, hdr, band, sm, d_scale_f_.get(), gr, gi, s2, mw, dli, ants_, n_scale_, eq, pw,
               vote, dl, agree) ||
          !run(k.eq_pow_scan_fe, 1, 1, 256, hdr, d_eq_persist_.get(), sm, pw, vote, sig, dl, agree, ants_, so) ||
          !run(k.eq_demap_fe, n_eq, 1, 256, hdr, eq, sm, d_all_data_f_.get(), d_gx_.get(), n_all_data_, arg, so, cells))
        return false;
      if (do_doubt) {
        const CUdeviceptr snaps = d_ce_snaps_.get(), slot = d_sym_ce_slot_.get();
        if (!run(k.eq_carrier_err_fe, 1, 1, 256, hdr, eq, sm, so, d_data_cell_.get(), n_all_data_, arg, d_carrier_err_.get(),
                 d_carrier_tick_.get(), snaps, slot) ||
            !run(k.eq_carrier_apply_fe, n_eq, 1, 256, hdr, eq, so, snaps, slot, n_all_data_, cells))
          return false;
      }
      return run(k.eq_carry_slot0_fe, 1, 1, 256, hdr, ants_, gr, gi, dli, s2, mw);
    };

    const bool steady = resample && !full_step && !graph_failed_;
    const bool ok = Scheduler::get()->run_3phase(
        [&](const Runtime *rt, CUstream s) {
          if (!resample) return true;
          size_t at = 0;
          for (size_t i = 0; i < n_parts; i++) {
            const size_t bytes = parts[i].pairs * 2 * sizeof(int16_t);
            if (!rt->htod_async(d_in_.get() + at, parts[i].a, bytes, s)) return false;
            if (ants_ == 2 && !rt->htod_async(d_in_.get() + ant_values * sizeof(int16_t) + at, parts[i].b, bytes, s))
              return false;
            at += bytes;
          }
          return rt->htod_async(d_args_.get(), h_args_.get(), kArgBytes, s);
        },
        [&](const Runtime *rt, CUstream s) {
          if (!steady || !rt->graphs_supported()) return kernels(rt, s);
          for (const Graph &g : graphs_)
            if (g.key == key) return rt->graph_launch(g.exec, s);
          if (!settled) return kernels(rt, s);
          CUgraph g = nullptr;
          CUgraphExec exec = nullptr;
          bool made = rt->stream_begin_capture(s);
          if (made) {
            const bool all = kernels(rt, s);
            made = rt->stream_end_capture(s, g) && all && rt->graph_instantiate(exec, g);
            if (g) rt->graph_destroy(g);
          }
          if (!made) {  // (an old driver: as without graphs from here on)
            graph_failed_ = true;
            return kernels(rt, s);
          }
          if (graphs_.size() >= 4) rt->graph_exec_destroy(graphs_.front().exec), graphs_.erase(graphs_.begin());
          graphs_.push_back({key, exec});
          return rt->graph_launch(exec, s);
        },
        [&](const Runtime *rt, CUstream s) {
          return rt->dtoh_async(h_out_.get(), d_out_.get(), off_cells_ + size_t(max_eq) * kGainStride, s);
        },
        reinterpret_cast<uint64_t>(this));
    if (!ok) return false;

    if (resample) {
      rs_n_ = n0 + uint64_t(pairs);
      rs_t_ = t0 + int64_t(n_out) * kDown - int64_t(up_) * int64_t(pairs);
      ny_ = ny_new;
      resample = false;
    }

    const uint8_t *const got = h_out_.as<uint8_t>();
    const GpuFeBatchHdr &hdr = *reinterpret_cast<const GpuFeBatchHdr *>(got);
    const int eq_base = int(out.eq_outs.size());
    const FeEvent *const ev = reinterpret_cast<const FeEvent *>(got + kOffEvents);
    for (int i = 0; i < hdr.n_events; i++) {
      out.events.push_back(ev[i]);
      if (FeEvent &e = out.events.back(); e.is_eq && e.eq_idx >= 0) e.eq_idx += eq_base;
    }
    const EqSymbolOut *const so = reinterpret_cast<const EqSymbolOut *>(got + off_so_);
    out.eq_outs.insert(out.eq_outs.end(), so, so + hdr.n_eq);
    out.cells.insert(out.cells.end(), got + off_cells_, got + off_cells_ + size_t(hdr.n_eq) * kGainStride);
    out.locked = last_locked_ = hdr.locked != 0;
    out.cfo = hdr.cfo, out.drift = hdr.drift;
    for (int x = 0; x < 2; x++) out.noise[x] = hdr.noise[x], out.signal[x] = hdr.out_signal[x];
    out.pow_avg = hdr.out_pow_avg;

    if (!hdr.has_more) break;
    full_step = true;  // the parallel tracker stopped early (a move, an unlock): the one that knows them takes over
  }
  return true;
}

bool GpuFrontEnd::test_fft1024(const float *in_r, const float *in_i, float *out_r, float *out_i, int batch) {
  Runtime *rt = Runtime::get();
  if (!rt || !Scheduler::get() || batch <= 0) return false;
  float tw_r[3 * 340], tw_i[3 * 340];
  build_twiddles(tw_r, tw_i);

  const size_t bytes = size_t(batch) * 1024u * sizeof(float);
  DeviceBuf d_ir, d_ii, d_tr, d_ti, d_or, d_oi;
  if (!d_ir.ensure(rt, bytes) || !d_ii.ensure(rt, bytes) || !d_tr.ensure(rt, sizeof(tw_r)) ||
      !d_ti.ensure(rt, sizeof(tw_i)) || !d_or.ensure(rt, bytes) || !d_oi.ensure(rt, bytes))
    return false;

  return Scheduler::get()->run([&](const Runtime *r, CUstream s) {
    if (!r->htod_async(d_ir.get(), in_r, bytes, s) || !r->htod_async(d_ii.get(), in_i, bytes, s) ||
        !r->htod_async(d_tr.get(), tw_r, sizeof(tw_r), s) || !r->htod_async(d_ti.get(), tw_i, sizeof(tw_i), s))
      return false;
    CUdeviceptr p_ir = d_ir.get(), p_ii = d_ii.get(), p_tr = d_tr.get(), p_ti = d_ti.get();
    CUdeviceptr p_or = d_or.get(), p_oi = d_oi.get();
    void *params[] = {&p_ir, &p_ii, &p_tr, &p_ti, &p_or, &p_oi};
    if (!r->launch(r->kernels().test_fft1024, unsigned(batch), 1, 1, 256, 1, 1, 0, s, params)) return false;
    return r->dtoh_async(out_r, d_or.get(), bytes, s) && r->dtoh_async(out_i, d_oi.get(), bytes, s);
  });
}

}  // namespace hdz::cuda
