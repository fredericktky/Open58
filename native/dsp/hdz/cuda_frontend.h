// Fused Full-GPU HDZero FrontEnd (Resample -> Ring -> Acquire/Track/1024-pt FFT/PLL -> Equalizer/MRC/Demap/Doubt).
// Keeps all intermediate IQ samples, FFT bins, channel estimates, and CarrierNoise state 100% resident in VRAM,
// downloading only compact 1-byte cells + 64-byte EqSymbolOut + tiny status events through the shared GPU Scheduler.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "band.h"
#include "cuda_equalize.h"
#include "cuda_runtime.h"
#include "iq_part.h"

namespace hdz::cuda {

struct FeEvent {
  uint8_t kind;   // 0=Symbol, 1=Lock, 2=Unlock, 3=Moved
  uint8_t ph;     // pilot phase of equalized symbol (s = sym - look)
  uint8_t is_eq;  // 1 if equalized in this batch (has entry in eq_outs[eq_idx])
  uint8_t pad;
  int32_t eq_idx;
  uint64_t sym;
  float band_power;
  float pad2;
};

struct FeFeedback {
  uint64_t frames = 0;
  uint32_t prefix_asks = 0;
  uint32_t moves_read = 0;
};

struct FeBatchResult {
  std::vector<FeEvent> events;
  std::vector<EqSymbolOut> eq_outs;
  std::vector<uint8_t> cells;  // eq_outs.size() * Equalizer::kGainStride (896)
  bool locked = false;
  double cfo = 0.0;
  double drift = 0.0;
  float noise[2] = {-1.0f, -1.0f};
  float signal[2] = {0.0f, 0.0f};
  double pow_avg = 0.0;
};

class GpuFrontEnd {
 public:
  static constexpr size_t kMaxChunkPairs = 262144;  // 6.55 ms @ 40 MS/s -> 177k resampled samples (< RING/2)

  GpuFrontEnd(double offset_hz, int avg_cycles, int ants, Band band);
  ~GpuFrontEnd();
  GpuFrontEnd(const GpuFrontEnd &) = delete;
  GpuFrontEnd &operator=(const GpuFrontEnd &) = delete;

  bool init();
  bool ready() const { return ready_; }

  // Processes `pairs` 40 MS/s int16 I,Q pairs (for antenna A, and antenna B when ants == 2) entirely on GPU,
  // filling `out` with events, EqSymbolOut, and demapped 1-byte cells (with symbol + carrier doubts when do_doubt).
  bool process(const int16_t *iq_a, size_t pairs, const int16_t *iq_b, const FeFeedback &fb, bool do_doubt,
               FeBatchResult &out);
  // Samples that follow on from each other in memory the GPU reads itself (cuda_runtime.h IqBatch), which they do not leave
  // until this returns: one batch, kMaxChunkPairs in all at the most.
  bool process(const IqPart *parts, size_t n, const FeFeedback &fb, bool do_doubt, FeBatchResult &out);

  // Unit-test helper: runs the GPU in-shared-memory 1024-pt Radix-4 FFT kernel on `batch` complex signals.
  static bool test_fft1024(const float *in_r, const float *in_i, float *out_r, float *out_i, int batch);

 private:
  bool ensure_iq_capacity(size_t pairs);
  bool ensure_batch_capacity(int max_events, int max_eq, int max_fresh);
  void reset_graph();
  bool run_chunk(const IqPart *parts, size_t n, const FeFeedback &fb, bool do_doubt, FeBatchResult &out);

  double offset_hz_;
  Band band_;
  int up_;
  int ants_;
  int avg_;
  int look_;
  double fs_;
  double sp_;
  double cycles_per_sample_;

  uint64_t rs_n_ = 0;
  int64_t rs_t_ = 0;
  uint64_t ny_ = 0;
  int n_scale_ = 0;
  int n_all_data_ = 0;

  Runtime *rt_ = nullptr;
  bool ready_ = false;
  bool last_locked_ = false;
  size_t max_pairs_ = 0;
  size_t mix_stride_ = 0;
  int max_segs_ = 0;
  int max_events_ = 0;
  int max_eq_ = 0;
  int max_slots_ = 0;

  // One batch's results lie together (header, events, symbols, cells), so that one copy brings them all: where each starts
  static constexpr size_t kOffEvents = 256;
  size_t off_so_ = 0, off_cells_ = 0;

  // The steady state's kernels recorded once as a CUDA graph: one launch a batch in place of 15 (each a trip through the
  // Windows driver). One for each size of batch that comes again and again (pairs * 2, + 1 with the doubts), the last few.
  struct Graph {
    size_t key;
    CUgraphExec exec;
  };
  std::vector<Graph> graphs_;
  bool graph_failed_ = false;
  size_t last_key_ = 0;

  // Resampler & chunk-arg buffers
  PinnedBuf h_in_, h_args_, h_fb_, h_out_;
  DeviceBuf d_h_, d_dc_state_, d_in_, d_args_, d_mix_r_, d_mix_i_;
  DeviceBuf d_seg_sum_i_, d_seg_sum_q_, d_seg_mean_i_, d_seg_mean_q_;

  // Persistent FrontEnd + Equalizer VRAM state
  DeviceBuf d_ring_, d_band_ring_, d_tables_, d_fe_state_, d_fb_;
  DeviceBuf d_scale_f_, d_all_data_f_, d_gx_, d_data_cell_;
  DeviceBuf d_eq_persist_, d_carrier_err_, d_carrier_tick_;

  // Per-batch VRAM buffers (sized to max_events_ / max_eq_ / max_slots_)
  DeviceBuf d_out_;  // header | events | EqSymbolOut | cells
  DeviceBuf d_sym_meta_, d_fresh_meta_, d_fresh_sym_end_;
  DeviceBuf d_spec_fft_, d_spec_pil_, d_spec_wph_, d_spec_i0_;
  DeviceBuf d_spec_ramp_, d_spec_bpw_, d_spec_hole_, d_spec_meas_, d_spec_acc_;
  DeviceBuf d_h2r_, d_h2i_, d_cnt_;
  DeviceBuf d_g_re_, d_g_im_, d_a2_, d_sum2_, d_mrc_w_, d_dl_info_, d_sig_p_;
  DeviceBuf d_eq_, d_sym_pw_, d_sym_vote_, d_sym_dl_, d_sym_agree_;
  DeviceBuf d_ce_snaps_, d_sym_ce_slot_;
};

}  // namespace hdz::cuda
