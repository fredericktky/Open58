// blocks.h decode_rows and its Hide on an NVIDIA GPU: the same rule (block_repair.h), every block of a picture at once.
#pragma once
#include <cstddef>
#include <cstdint>

#include "blocks.h"
#include "cuda_module.h"

namespace hdz2::cuda {

class BlockDecoder {
 public:
  bool init();  // false: no GPU to use
  // Rows row0 <= r < row1 of a picture of `mode`, from their own cells (cells[0]: row0's first). hide: blocks received
  // badly are hidden, from the memory this keeps (HideState's rules: strips and whole pictures give the same).
  // The picture so far, all of it, on this decoder's own storage until the next call; null: the GPU failed.
  const uint8_t *decode(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0, int row1, bool hide,
                        HideCount *count = nullptr);
  // The same rows still coded, as the first decoder's block_rows has them (../hdz/blocks.h: 12 words a unit)
  bool pack(const Mode &mode, const uint8_t *cells, size_t n_cells, uint32_t *out, int row0, int row1, bool hide,
            HideCount *count = nullptr);
  uint8_t *picture() { return h_rgbx_.as<uint8_t>(); }  // (to blank it)
  void clear() { cleared_ = false; }                    // HideState::clear

 private:
  bool run(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0, int row1, bool hide, bool pixels, HideCount *count);
  const Kernels *k_ = nullptr;
  Runtime *rt_ = nullptr;
  PinnedBuf h_cells_, h_rgbx_, h_words_, h_count_;
  DeviceBuf d_cells_, d_px_, d_out_, d_look_, d_misfits_, d_count_, d_age_, d_shown_, d_age_before_, d_shown_before_;
  const Mode *mode_ = nullptr;
  bool cleared_ = false;
  int from_ = 0, to_ = 0;  // the rows of the picture under way given so far, in strips (HideState)
};

}  // namespace hdz2::cuda
