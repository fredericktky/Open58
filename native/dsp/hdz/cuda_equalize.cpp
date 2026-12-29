#include "cuda_equalize.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "tables.h"

namespace hdz::cuda {

namespace {

constexpr int kB0 = -444 + 513;  // bin(-444) = 69
constexpr int kGainEvery = 4;

struct FreshMeta {
  float dc;
  float noise0;
  float noise1;
  int32_t slot;
};

struct SymMeta {
  uint64_t sym;
  int32_t gain_slot;
  int32_t fresh_idx;
  uint8_t ph;
  uint8_t pad[3];
};

struct PersistState {
  double pow_avg;
  float signal[2];
  float pad[2];
};

static_assert(sizeof(EqSymbolOut) == 64 || sizeof(EqSymbolOut) == 15 * 4);

}  // namespace

Equalizer::Equalizer(int ants, Band band) : ants_(ants == 2 ? 2 : 1), band_(band) {}

bool Equalizer::init() {
  if (ready_) return enabled();
  rt_ = Runtime::get();
  if (!rt_) return false;
  if (!stream_.init(rt_)) {
    rt_ = nullptr;
    return false;
  }

  // Build static carrier tables matching frontend.cpp Layout exactly.
  std::vector<float> scale_f(kNB, 0.0f), all_data_f(kNB, 0.0f);
  std::vector<uint8_t> gx(4 * kNB, 0);
  n_scale_ = 0;
  n_all_data_ = 0;
  for (int i = 0; i < kNB; i++) {
    const int j = kB0 + i;
    const int k = j - 513;
    const bool is_pil = std::find(PILOTS.begin(), PILOTS.end(), k) != PILOTS.end();
    const bool is_data = std::abs(k) >= 12 && !is_pil;
    const bool is_scale = is_data && (((k % 8) + 8) % 8 != 4);
    const uint8_t is_all = DATA_CELL[0][j] & DATA_CELL[1][j] & DATA_CELL[2][j] & DATA_CELL[3][j];
    scale_f[i] = is_scale ? 1.0f : 0.0f;
    all_data_f[i] = is_all ? 1.0f : 0.0f;
    n_scale_ += is_scale;
    n_all_data_ += is_all;
    for (int ph = 0; ph < 4; ph++) {
      const int fi = XOR_PATTERN[ph][j] >> 2, fq = XOR_PATTERN[ph][j] & 3;
      gx[ph * kNB + i] = uint8_t((fi >= 2) | (fq >= 2) << 1 | (fi == 0 || fi == 3) << 2 | (fq == 0 || fq == 3) << 3);
    }
  }

  if (!d_scale_f_.ensure(rt_, scale_f.size() * sizeof(float)) ||
      !d_all_data_f_.ensure(rt_, all_data_f.size() * sizeof(float)) ||
      !d_gx_.ensure(rt_, gx.size()) ||
      !d_persist_.ensure(rt_, sizeof(PersistState)) ||
      !h_persist_out_.ensure(rt_, sizeof(PersistState))) {
    stream_.reset();
    rt_ = nullptr;
    return false;
  }
  if (!rt_->htod_async(d_scale_f_.get(), scale_f.data(), scale_f.size() * sizeof(float), stream_.get()) ||
      !rt_->htod_async(d_all_data_f_.get(), all_data_f.data(), all_data_f.size() * sizeof(float), stream_.get()) ||
      !rt_->htod_async(d_gx_.get(), gx.data(), gx.size(), stream_.get()) ||
      !rt_->memset_d8_async(d_persist_.get(), 0, sizeof(PersistState), stream_.get()) ||
      !ensure_batch(64, 20) ||
      !rt_->stream_sync(stream_.get())) {
    stream_.reset();
    rt_ = nullptr;
    return false;
  }
  ready_ = true;
  return true;
}

void Equalizer::reset(bool reset_signal) {
  gain_ok_ = false;
  if (reset_signal) reset_signal_pending_ = true;
}

bool Equalizer::ensure_batch(int M, int n_fresh) {
  const int need_slots = n_fresh + 1;  // slot 0 holds carried-over gain from previous batch
  if (M <= max_M_ && need_slots <= max_slots_) return true;

  // Save slot 0 gain if we already have valid carryover state and are growing d_g_re_/d_g_im_/etc.
  const bool had_slot0 = max_slots_ > 0 && gain_ok_;
  std::vector<float> s_gr, s_gi, s_s2, s_mw, s_dli;
  if (had_slot0) {
    s_gr.resize(size_t(ants_) * kGainStride);
    s_gi.resize(size_t(ants_) * kGainStride);
    s_dli.resize(size_t(ants_) * 3u);
    rt_->dtoh_async(s_gr.data(), d_g_re_.get(), s_gr.size() * sizeof(float), stream_.get());
    rt_->dtoh_async(s_gi.data(), d_g_im_.get(), s_gi.size() * sizeof(float), stream_.get());
    rt_->dtoh_async(s_dli.data(), d_dl_info_.get(), s_dli.size() * sizeof(float), stream_.get());
    if (ants_ == 2) {
      s_s2.resize(kGainStride);
      s_mw.resize(2);
      rt_->dtoh_async(s_s2.data(), d_sum2_.get(), s_s2.size() * sizeof(float), stream_.get());
      rt_->dtoh_async(s_mw.data(), d_mrc_w_.get(), s_mw.size() * sizeof(float), stream_.get());
    }
    if (!rt_->stream_sync(stream_.get())) return false;
  }

  const int new_M = std::max(M, max_M_ ? max_M_ * 2 : 64);
  const int new_slots = std::max(need_slots, max_slots_ ? max_slots_ * 2 : 20);
  const size_t band_bytes = size_t(new_M) * size_t(ants_) * kGainStride * 2u * sizeof(float);
  const size_t gain_bytes = size_t(new_slots) * size_t(ants_) * kGainStride * sizeof(float);

  if (!h_bands_.ensure(rt_, band_bytes, 6u) || !d_bands_.ensure(rt_, band_bytes) ||
      !h_h2r_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 112u * sizeof(float), 6u) ||
      !d_h2r_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 112u * sizeof(float)) ||
      !h_h2i_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 112u * sizeof(float), 6u) ||
      !d_h2i_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 112u * sizeof(float)) ||
      !h_cnt_.ensure(rt_, size_t(new_slots) * 112u * sizeof(float), 6u) ||
      !d_cnt_.ensure(rt_, size_t(new_slots) * 112u * sizeof(float)) ||
      !h_fresh_meta_.ensure(rt_, size_t(new_slots) * sizeof(FreshMeta), 6u) ||
      !d_fresh_meta_.ensure(rt_, size_t(new_slots) * sizeof(FreshMeta)) ||
      !h_sym_meta_.ensure(rt_, size_t(new_M) * sizeof(SymMeta), 6u) ||
      !d_sym_meta_.ensure(rt_, size_t(new_M) * sizeof(SymMeta)) ||
      !d_g_re_.ensure(rt_, gain_bytes) || !d_g_im_.ensure(rt_, gain_bytes) ||
      !h_g_re_out_.ensure(rt_, gain_bytes) || !h_g_im_out_.ensure(rt_, gain_bytes) ||
      !d_dl_info_.ensure(rt_, size_t(new_slots) * size_t(ants_) * 3u * sizeof(float)) ||
      !d_sig_p_.ensure(rt_, size_t(new_slots) * size_t(ants_) * sizeof(float)) ||
      !d_eq_.ensure(rt_, size_t(new_M) * kGainStride * 2u * sizeof(float)) ||
      !d_sym_pw_.ensure(rt_, size_t(new_M) * sizeof(float)) ||
      !d_sym_vote_.ensure(rt_, size_t(new_M) * 2u * sizeof(int32_t)) ||
      !d_sym_dl_.ensure(rt_, size_t(new_M) * 6u * sizeof(float)) ||
      !d_sym_agree_.ensure(rt_, size_t(new_M) * 2u * sizeof(float)) ||
      !h_sym_out_.ensure(rt_, size_t(new_M) * sizeof(EqSymbolOut)) ||
      !d_sym_out_.ensure(rt_, size_t(new_M) * sizeof(EqSymbolOut)) ||
      !h_cells_out_.ensure(rt_, size_t(new_M) * kGainStride) ||
      !d_cells_out_.ensure(rt_, size_t(new_M) * kGainStride))
    return false;

  if (ants_ == 2) {
    if (!d_a2_.ensure(rt_, gain_bytes) ||
        !d_sum2_.ensure(rt_, size_t(new_slots) * kGainStride * sizeof(float)) ||
        !d_mrc_w_.ensure(rt_, size_t(new_slots) * 2u * sizeof(float)))
      return false;
  }

  if (had_slot0) {
    rt_->htod_async(d_g_re_.get(), s_gr.data(), s_gr.size() * sizeof(float), stream_.get());
    rt_->htod_async(d_g_im_.get(), s_gi.data(), s_gi.size() * sizeof(float), stream_.get());
    rt_->htod_async(d_dl_info_.get(), s_dli.data(), s_dli.size() * sizeof(float), stream_.get());
    if (ants_ == 2) {
      rt_->htod_async(d_sum2_.get(), s_s2.data(), s_s2.size() * sizeof(float), stream_.get());
      rt_->htod_async(d_mrc_w_.get(), s_mw.data(), s_mw.size() * sizeof(float), stream_.get());
    }
  }

  max_M_ = new_M;
  max_slots_ = new_slots;
  return true;
}

bool Equalizer::run_batch(const EqSymbolIn *syms, int M, bool do_doubt, EqSymbolOut *outs, uint8_t *cells_out,
                          int *gain_slot_of_sym, const float **g_re_slots_out, const float **g_im_slots_out,
                          float signal_out[2], double *pow_avg_out) {
  if (M <= 0) return true;
  if (!ready_ && !init()) return false;

  // Count fresh gain calculations in this batch.
  int n_fresh = 0;
  bool g_ok = gain_ok_;
  for (int k = 0; k < M; k++) {
    if (!g_ok || (syms[k].sym % kGainEvery) == 0) {
      n_fresh++;
      g_ok = true;
    }
  }
  if (!ensure_batch(M, n_fresh)) return false;

  if (reset_signal_pending_) {
    // Zero signal_[0..1] in PersistState (bytes 8..15); pow_avg will be overwritten on sym == 0.
    if (!rt_->memset_d8_async(d_persist_.get() + sizeof(double), 0, 2 * sizeof(float), stream_.get())) return false;
    reset_signal_pending_ = false;
  }

  // Pack host pinned buffers.
  float *const pin_bands = h_bands_.as<float>();
  float *const pin_h2r = h_h2r_.as<float>();
  float *const pin_h2i = h_h2i_.as<float>();
  float *const pin_cnt = h_cnt_.as<float>();
  FreshMeta *const pin_fm = h_fresh_meta_.as<FreshMeta>();
  SymMeta *const pin_sm = h_sym_meta_.as<SymMeta>();

  int cur_slot = 0;  // slot 0 holds carried-over gain from previous batch
  int fi = 0;
  g_ok = gain_ok_;
  for (int k = 0; k < M; k++) {
    const EqSymbolIn &in = syms[k];
    float *const dst0 = pin_bands + size_t(k * ants_) * kGainStride * 2u;
    std::memcpy(dst0, in.band, kNB * sizeof(std::complex<float>));
    if (ants_ == 2) {
      float *const dst1 = dst0 + kGainStride * 2u;
      std::memcpy(dst1, in.band_b, kNB * sizeof(std::complex<float>));
    }
    const bool fresh = !g_ok || (in.sym % kGainEvery) == 0;
    int this_fi = -1;
    if (fresh) {
      cur_slot = fi + 1;  // fresh gains occupy slots 1 .. n_fresh; slot 0 stays intact for early symbols
      this_fi = fi;
      pin_fm[fi] = {in.dc, in.noise[0], in.noise[1], cur_slot};
      std::memcpy(pin_h2r + size_t(fi * ants_) * 112u, in.h2r, 112u * sizeof(float));
      std::memcpy(pin_h2i + size_t(fi * ants_) * 112u, in.h2i, 112u * sizeof(float));
      std::memcpy(pin_cnt + size_t(fi) * 112u, in.cnt, 112u * sizeof(float));
      if (ants_ == 2) {
        std::memcpy(pin_h2r + size_t(fi * 2 + 1) * 112u, in.h2r_b, 112u * sizeof(float));
        std::memcpy(pin_h2i + size_t(fi * 2 + 1) * 112u, in.h2i_b, 112u * sizeof(float));
      }
      fi++;
      g_ok = true;
    }
    pin_sm[k] = {in.sym, cur_slot, this_fi, in.ph, {0, 0, 0}};
    if (gain_slot_of_sym) gain_slot_of_sym[k] = cur_slot;
  }

  // Upload inputs
  const size_t band_bytes = size_t(M) * size_t(ants_) * kGainStride * 2u * sizeof(float);
  if (!rt_->htod_async(d_bands_.get(), pin_bands, band_bytes, stream_.get()) ||
      !rt_->htod_async(d_sym_meta_.get(), pin_sm, size_t(M) * sizeof(SymMeta), stream_.get()))
    return false;
  if (n_fresh > 0) {
    if (!rt_->htod_async(d_h2r_.get(), pin_h2r, size_t(n_fresh * ants_) * 112u * sizeof(float), stream_.get()) ||
        !rt_->htod_async(d_h2i_.get(), pin_h2i, size_t(n_fresh * ants_) * 112u * sizeof(float), stream_.get()) ||
        !rt_->htod_async(d_cnt_.get(), pin_cnt, size_t(n_fresh) * 112u * sizeof(float), stream_.get()) ||
        !rt_->htod_async(d_fresh_meta_.get(), pin_fm, size_t(n_fresh) * sizeof(FreshMeta), stream_.get()))
      return false;

    // 1. Channel gain per fresh slot
    CUdeviceptr p_h2r = d_h2r_.get(), p_h2i = d_h2i_.get(), p_cnt = d_cnt_.get(), p_fm = d_fresh_meta_.get();
    int p_nf = n_fresh, p_ants = ants_, p_narrow = band_ == Band::Narrow ? 1 : 0;
    CUdeviceptr p_gr = d_g_re_.get(), p_gi = d_g_im_.get(), p_a2 = d_a2_.get();
    CUdeviceptr p_dli = d_dl_info_.get(), p_sigp = d_sig_p_.get();
    void *cg_params[] = {&p_h2r, &p_h2i, &p_cnt, &p_fm, &p_nf, &p_ants, &p_narrow,
                         &p_gr, &p_gi, &p_a2, &p_dli, &p_sigp};
    if (!rt_->launch(rt_->kernels().eq_channel_gain, unsigned(n_fresh), unsigned(ants_), 1, 128, 1, 1, 0,
                     stream_.get(), cg_params))
      return false;

    // 1b. Two-antenna MRC weights
    if (ants_ == 2) {
      CUdeviceptr p_s2 = d_sum2_.get(), p_mw = d_mrc_w_.get();
      void *mrc_params[] = {&p_fm, &p_gr, &p_gi, &p_a2, &p_s2, &p_mw};
      if (!rt_->launch(rt_->kernels().eq_mrc_weigh, unsigned(n_fresh), 1, 1, 256, 1, 1, 0, stream_.get(), mrc_params))
        return false;
    }
  }

  // 2. Equalize + MRC combine + power + pilot votes + dl[0..2]
  {
    CUdeviceptr p_bands = d_bands_.get(), p_sm = d_sym_meta_.get(), p_sf = d_scale_f_.get();
    CUdeviceptr p_gr = d_g_re_.get(), p_gi = d_g_im_.get(), p_s2 = d_sum2_.get();
    CUdeviceptr p_mw = d_mrc_w_.get(), p_dli = d_dl_info_.get();
    int p_ants = ants_, p_nscale = n_scale_;
    CUdeviceptr p_eq = d_eq_.get(), p_pw = d_sym_pw_.get(), p_vote = d_sym_vote_.get();
    CUdeviceptr p_dl = d_sym_dl_.get(), p_ag = d_sym_agree_.get();
    void *cb_params[] = {&p_bands, &p_sm, &p_sf, &p_gr, &p_gi, &p_s2, &p_mw, &p_dli,
                         &p_ants, &p_nscale, &p_eq, &p_pw, &p_vote, &p_dl, &p_ag};
    if (!rt_->launch(rt_->kernels().eq_combine, unsigned(M), 1, 1, 256, 1, 1, 0, stream_.get(), cb_params))
      return false;
  }

  // 3. Running pow_avg & signal_[2] scan + scale[2] & t_own & dl scaling
  {
    CUdeviceptr p_st = d_persist_.get(), p_sm = d_sym_meta_.get(), p_pw = d_sym_pw_.get();
    CUdeviceptr p_vote = d_sym_vote_.get(), p_sigp = d_sig_p_.get(), p_dl = d_sym_dl_.get();
    CUdeviceptr p_ag = d_sym_agree_.get(), p_out = d_sym_out_.get();
    int p_M = M, p_ants = ants_;
    void *ps_params[] = {&p_st, &p_sm, &p_pw, &p_vote, &p_sigp, &p_dl, &p_ag, &p_M, &p_ants, &p_out};
    if (!rt_->launch(rt_->kernels().eq_pow_scan, 1, 1, 1, 1, 1, 1, 0, stream_.get(), ps_params)) return false;
  }

  // 4. Stats + 16QAM demap + XOR + optional symbol doubts
  {
    CUdeviceptr p_eq = d_eq_.get(), p_sm = d_sym_meta_.get(), p_ad = d_all_data_f_.get();
    CUdeviceptr p_gx = d_gx_.get(), p_out = d_sym_out_.get(), p_cout = d_cells_out_.get();
    int p_nad = n_all_data_, p_doubt = do_doubt ? 1 : 0;
    void *dm_params[] = {&p_eq, &p_sm, &p_ad, &p_gx, &p_nad, &p_doubt, &p_out, &p_cout};
    if (!rt_->launch(rt_->kernels().eq_demap, unsigned(M), 1, 1, 256, 1, 1, 0, stream_.get(), dm_params))
      return false;
  }

  // Download outputs
  if (!rt_->dtoh_async(h_sym_out_.get(), d_sym_out_.get(), size_t(M) * sizeof(EqSymbolOut), stream_.get()) ||
      !rt_->dtoh_async(h_cells_out_.get(), d_cells_out_.get(), size_t(M) * kGainStride, stream_.get()) ||
      !rt_->dtoh_async(h_persist_out_.get(), d_persist_.get(), sizeof(PersistState), stream_.get()))
    return false;

  const int total_slots = n_fresh + 1;
  if (do_doubt && g_re_slots_out && g_im_slots_out) {
    const size_t g_bytes = size_t(total_slots) * size_t(ants_) * kGainStride * sizeof(float);
    if (!rt_->dtoh_async(h_g_re_out_.get(), d_g_re_.get(), g_bytes, stream_.get()) ||
        !rt_->dtoh_async(h_g_im_out_.get(), d_g_im_.get(), g_bytes, stream_.get()))
      return false;
  }

  // Carry the last used gain slot into slot 0 for the next batch.
  if (cur_slot > 0) {
    const size_t one_slot_g = size_t(ants_) * kGainStride * sizeof(float);
    const size_t one_slot_dli = size_t(ants_) * 3u * sizeof(float);
    if (!rt_->dtod_async(d_g_re_.get(), d_g_re_.get() + size_t(cur_slot) * one_slot_g, one_slot_g, stream_.get()) ||
        !rt_->dtod_async(d_g_im_.get(), d_g_im_.get() + size_t(cur_slot) * one_slot_g, one_slot_g, stream_.get()) ||
        !rt_->dtod_async(d_dl_info_.get(), d_dl_info_.get() + size_t(cur_slot) * one_slot_dli, one_slot_dli,
                         stream_.get()))
      return false;
    if (ants_ == 2) {
      const size_t one_slot_s2 = kGainStride * sizeof(float);
      const size_t one_slot_mw = 2u * sizeof(float);
      if (!rt_->dtod_async(d_sum2_.get(), d_sum2_.get() + size_t(cur_slot) * one_slot_s2, one_slot_s2, stream_.get()) ||
          !rt_->dtod_async(d_mrc_w_.get(), d_mrc_w_.get() + size_t(cur_slot) * one_slot_mw, one_slot_mw, stream_.get()))
        return false;
    }
  }

  if (!rt_->stream_sync(stream_.get())) return false;

  std::memcpy(outs, h_sym_out_.get(), size_t(M) * sizeof(EqSymbolOut));
  std::memcpy(cells_out, h_cells_out_.get(), size_t(M) * kGainStride);
  const PersistState *ps = h_persist_out_.as<PersistState>();
  if (signal_out) signal_out[0] = ps->signal[0], signal_out[1] = ps->signal[1];
  if (pow_avg_out) *pow_avg_out = ps->pow_avg;
  if (do_doubt && g_re_slots_out && g_im_slots_out) {
    *g_re_slots_out = h_g_re_out_.as<float>();
    *g_im_slots_out = h_g_im_out_.as<float>();
  }
  gain_ok_ = g_ok;
  return true;
}

}  // namespace hdz::cuda
