#include "hdz.h"

#include <chrono>

#include "blocks.h"
#include "cuda_blocks.h"
#include "cuda_runtime.h"

namespace hdz {

Decoder::~Decoder() = default;

Decoder::Decoder(Options o)
    : fe_(o.offset_hz, o.avg_cycles, o.antennas, o.band),
      rgbx_(size_t(MAX_W) * MAX_H * 4),
      hidden_(o.hide > 0 ? std::optional<HideState>(std::in_place) : std::nullopt),
      hide_(o.hide),
      hide_colour_(o.hide_colour),
      on_cells_([this](const uint8_t *cells, size_t n, const Mode &mode, int, int) {  // (no strips: whole frames)
        if (cuda_blocks_) {
          const auto t0 = std::chrono::steady_clock::now();
          float dmg = 0.f;
          const uint8_t *px = cuda_blocks_->decode_rows_pinned(
              mode, cells, n, 0, mode.rows, hide_ > 0, 0, hide_, hide_colour_, hide_ > 0 ? &dmg : nullptr);
          if (px) {
            prof_.blocks += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            gpu_damaged_ = hide_ > 0 ? dmg : 0.f;
            last_mode_ = &mode;
            (*on_frame_)(px, mode);
            return;
          }
        }
        gpu_damaged_ = -1.f;
        const Hide hide = hidden_ ? hidden_->from(mode, 0, hide_, hide_colour_) : Hide{};
        decode_frame(mode, cells, n, rgbx_.data(), &prof_, hidden_ ? &hide : nullptr);
        last_mode_ = &mode;
        (*on_frame_)(rgbx_.data(), mode);
      }) {
  fe_.set_doubt(o.hide > 0);
  if (cuda::available(cuda::kStageBlocks)) {
    auto dec = std::make_unique<cuda::BlockDecoder>();
    if (dec->init()) cuda_blocks_ = std::move(dec);
  }
}

void Decoder::push(const int16_t *iq, size_t pairs, const FrameFn &on_frame, const int16_t *iq_b) {
  on_frame_ = &on_frame;
  fe_.push(iq, pairs, on_cells_, iq_b);
}

Profile Decoder::profile() const {
  Profile p = fe_.profile();
  p.blocks = prof_.blocks, p.colour = prof_.colour;
  return p;
}

}  // namespace hdz
