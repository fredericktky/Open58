// NVIDIA CUDA block decoder for HDZero (blocks.h): unit bit-parse, persistent GPU HideState, 2D IDCT, YCbCr -> RGBX.
#pragma once
#include <cstddef>
#include <cstdint>

#include "blocks.h"
#include "cuda_runtime.h"
#include "mode.h"

namespace hdz::cuda {

class BlockDecoder {
 public:
  BlockDecoder() = default;
  ~BlockDecoder() = default;
  BlockDecoder(const BlockDecoder &) = delete;
  BlockDecoder &operator=(const BlockDecoder &) = delete;

  // Initializes stream and buffers on the NVIDIA GPU. Returns false if CUDA is unavailable/disabled.
  bool init();
  bool ready() const { return rt_ != nullptr && stream_.get() != nullptr; }

  // Clears persistent GPU HideState (next frame keeps nothing, matching HideState::clear()).
  void clear_hide();

  // Decodes rows [row0, row1) into `rgbx` (at offset row0 * 8 * mode.w * 4), using persistent GPU HideState when
  // `use_hide` is true (offset by `hide_row_offset` rows in the frame). Returns false on CUDA error (caller falls back
  // to CPU). If `damaged_share_out` is non-null and `use_hide` is true, writes the frame's damaged 8x8 half share.
  bool decode_rows(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1,
                   bool use_hide, int hide_row_offset = 0, float hide_limit = kHideLimit,
                   float hide_colour = kHideColour, float *damaged_share_out = nullptr);

  // Same as decode_rows(), but copies the decoded frame into a persistent pinned host buffer and returns its pointer
  // (avoids an extra host-to-host memcpy of the RGBX frame; pointer stays valid until the next call).
  const uint8_t *decode_rows_pinned(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0, int row1,
                                    bool use_hide, int hide_row_offset = 0, float hide_limit = kHideLimit,
                                    float hide_colour = kHideColour, float *damaged_share_out = nullptr);

  // Returns the persistent pinned full-frame RGBX buffer (MAX_W * MAX_H * 4 bytes), cleared on demand.
  uint8_t *pinned_frame_buffer();

  // Test helper: runs decode_rows with a caller-owned host Hide struct, syncing age/shown/came/damaged to and from GPU.
  bool decode_rows_host_hide(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1,
                             const Hide *hide);

 private:
  bool ensure_hide_buffers();
  bool launch_decode(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0, int row1, bool use_hide,
                     int hide_row_offset, float hide_limit, float hide_colour, float *damaged_share_out,
                     bool copy_into_full_frame);

  Runtime *rt_ = nullptr;
  Stream stream_;
  PinnedBuf h_cells_, h_rgbx_, h_damaged_;
  DeviceBuf d_cells_, d_rgbx_;
  DeviceBuf d_age_, d_shown_, d_came_, d_damaged_;
  const Mode *hide_mode_ = nullptr;
  bool hide_cleared_ = false;
};

}  // namespace hdz::cuda
