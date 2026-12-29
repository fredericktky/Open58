// NVIDIA CUDA batched OFDM equalizer + MRC + 16QAM demapper + symbol doubts for HDZero (frontend.h).
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>

#include "band.h"
#include "cuda_runtime.h"

namespace hdz::cuda {

struct EqSymbolIn {
  uint64_t sym;
  uint8_t ph;
  float dc;
  const std::complex<float> *band;
  const std::complex<float> *band_b;  // nullptr for 1 antenna
  const float *h2r;
  const float *h2i;
  const float *cnt;
  const float *h2r_b;
  const float *h2i_b;
  float noise[2];
};

struct EqSymbolOut {
  float scale[2];
  float err;
  float inner_share;
  float axes_share;
  float t_own;
  float own_share;
  float dl[6];     // 3 complex floats (re, im)
  float agree[2];  // 2-antenna MRC half signs
};

class Equalizer {
 public:
  static constexpr int kNB = 889;
  static constexpr int kGainStride = 896;

  Equalizer(int ants, Band band);
  ~Equalizer() = default;
  Equalizer(const Equalizer &) = delete;
  Equalizer &operator=(const Equalizer &) = delete;

  bool init();
  bool ready() const { return ready_; }

  // Resets channel/gain validity (called on Lock, Unlock, Moved). Resets signal_ only on Lock.
  void reset(bool reset_signal);

  // Equalizes and demaps a contiguous run of M symbols in one GPU submission.
  // - outs: [M] summary outputs (scale, err, shares, own_share, dl, agree)
  // - cells_out: [M * 896] demapped bytes (carrier j at [888 - j]) with optional symbol doubts
  // - gain_slot_of_sym: [M] output index in [0 .. n_slots-1] into returned gain arrays (when do_doubt is true)
  // - Returns pointers to pinned host gain arrays (g_re, g_im: [n_slots * ants * 896]) when do_doubt is true, valid
  //   until the next run_batch() call, so CPU CarrierNoise can inspect only its few worse_ carriers.
  bool run_batch(const EqSymbolIn *syms, int M, bool do_doubt, EqSymbolOut *outs, uint8_t *cells_out,
                 int *gain_slot_of_sym, const float **g_re_slots_out, const float **g_im_slots_out,
                 float signal_out[2], double *pow_avg_out);

 private:
  bool ensure_batch(int M, int n_fresh);

  int ants_;
  Band band_;
  Runtime *rt_ = nullptr;
  Stream stream_;
  bool ready_ = false;
  bool gain_ok_ = false;
  bool reset_signal_pending_ = true;
  int max_M_ = 0;
  int max_slots_ = 0;
  int n_scale_ = 0;
  int n_all_data_ = 0;

  // Static constant tables on GPU
  DeviceBuf d_scale_f_, d_all_data_f_, d_gx_;
  // Persistent state on GPU (pow_avg, signal[2]) and slot 0 carryover gain
  DeviceBuf d_persist_;
  // Per-batch buffers
  PinnedBuf h_bands_, h_h2r_, h_h2i_, h_cnt_, h_fresh_meta_, h_sym_meta_;
  PinnedBuf h_sym_out_, h_cells_out_, h_persist_out_, h_g_re_out_, h_g_im_out_;
  DeviceBuf d_bands_, d_h2r_, d_h2i_, d_cnt_, d_fresh_meta_, d_sym_meta_;
  DeviceBuf d_g_re_, d_g_im_, d_a2_, d_sum2_, d_mrc_w_, d_dl_info_, d_sig_p_;
  DeviceBuf d_eq_, d_sym_pw_, d_sym_vote_, d_sym_dl_, d_sym_agree_, d_sym_out_, d_cells_out_;
};

}  // namespace hdz::cuda
