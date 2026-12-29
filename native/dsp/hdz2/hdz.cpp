#include "hdz.h"

#include <algorithm>
#include <chrono>

#include "blocks.h"
#include "cuda_symbols.h"

namespace hdz2 {

Decoder::Decoder(Options o)
    : fe_(o.offset_hz, o.antennas, o.band, o.dc_corner_hz),
      rgbx_(size_t(MAX_W) * MAX_H * 4),
      hidden_(o.hide ? std::optional<HideState>(std::in_place) : std::nullopt),
      on_cells_([this](const uint8_t *cells, size_t n, const Mode &mode, int from, int to) { draw(cells, n, mode, from, to); }),
      gpu_(cuda::kernels() != nullptr),
      gpu_blocks_ok_(gpu_ && gpu_blocks_.init()) {
  fe_.set_doubt(o.hide);
}

// (set_strips: some rows)
void Decoder::draw(const uint8_t *cells, size_t n, const Mode &mode, int from, int to) {
  if (gpu_blocks_ok_) {
    const auto t0 = std::chrono::steady_clock::now();
    const uint8_t *const px = gpu_blocks_.decode(mode, cells, n, from, to, hidden_.has_value());
    prof_.blocks += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (px) return (*on_frame_)(px, mode);
    gpu_blocks_ok_ = false;
  }
  const Hide hide = hidden_ ? hidden_->from(mode, from, to) : Hide{};
  decode_rows(mode, cells, n, rgbx_.data() + size_t(8 * from) * mode.w * 4, 0, to - from, &prof_, hidden_ ? &hide : nullptr);
  (*on_frame_)(rgbx_.data(), mode);
}

void Decoder::push(const int16_t *iq, size_t pairs, const FrameFn &on_frame, const int16_t *iq_b) {
  on_frame_ = &on_frame;
  while (gpu_ && pairs) {
    const hdz::IqPart part{iq, iq_b, std::min(pairs, cuda::Symbols::kMostPairs)};
    if (!fe_.push_gpu({&part, 1}, false, {}, on_cells_)) {
      gpu_ = false;
      break;
    }
    iq += 2 * part.pairs, pairs -= part.pairs;
    if (iq_b) iq_b += 2 * part.pairs;
  }
  if (pairs) fe_.push(iq, pairs, on_cells_, iq_b);
}

void Decoder::lost(size_t pairs, const FrameFn &on_frame) {
  on_frame_ = &on_frame;
  if (gpu_) {
    std::vector<int16_t> iq(2 * pairs), iq_b(fe_.antennas() == 2 ? 2 * pairs : 0);
    uint32_t seed = 1;
    placeholders(iq.data(), iq.size(), seed), placeholders(iq_b.data(), iq_b.size(), seed);
    const hdz::IqPart part{iq.data(), iq_b.empty() ? nullptr : iq_b.data(), pairs};
    const LostSpan all{0, pairs};
    if (fe_.push_gpu({&part, 1}, false, {&all, 1}, on_cells_)) return;
    gpu_ = false;
  }
  fe_.push_lost(pairs, on_cells_);
}

Profile Decoder::profile() const {
  Profile p = fe_.profile();
  p.blocks = prof_.blocks, p.colour = prof_.colour;
  return p;
}

}  // namespace hdz2
