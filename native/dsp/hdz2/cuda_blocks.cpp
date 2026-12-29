#include "cuda_blocks.h"

#include <algorithm>
#include <cstring>

namespace hdz2::cuda {

namespace {
struct Pic {  // cuda_kernels.cu H2Pic
  int32_t w, units, rows, luma, chroma;
  uint32_t n_cells;
  int32_t unit0, hide;
};
constexpr size_t kUnits = size_t(MAX_ROWS) * kMaxUnits, kWords = 12;
}  // namespace

bool BlockDecoder::init() {
  if (rt_) return kernels() != nullptr;
  k_ = kernels();
  Runtime *const rt = k_ ? Runtime::get() : nullptr;
  if (!rt) return false;
  if (!h_cells_.ensure(rt, MAX_STREAM + 64, 6) || !d_cells_.ensure(rt, MAX_STREAM + 64) ||
      !h_rgbx_.ensure(rt, size_t(MAX_W) * MAX_H * 4) || !d_out_.ensure(rt, size_t(MAX_W) * MAX_H * 4) ||
      !h_words_.ensure(rt, kUnits * kWords * 4) || !h_count_.ensure(rt, 16) || !d_count_.ensure(rt, 16) ||
      !d_px_.ensure(rt, size_t(MAX_W) * MAX_H * 3 * sizeof(int16_t)) || !d_look_.ensure(rt, kUnits * 4) ||
      !d_misfits_.ensure(rt, size_t(MAX_ROWS) * 4) || !d_age_.ensure(rt, kUnits * 4) || !d_age_before_.ensure(rt, kUnits * 4) ||
      !d_shown_.ensure(rt, kUnits * kMaxUnitCells) || !d_shown_before_.ensure(rt, kUnits * kMaxUnitCells))
    return false;
  std::memset(h_rgbx_.get(), 0, h_rgbx_.capacity());
  rt_ = rt;
  return true;
}

bool BlockDecoder::run(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0, int row1, bool hide, bool pixels,
                       HideCount *count) {
  if (!init()) return false;
  if (&mode != mode_) cleared_ = false, mode_ = &mode;
  const size_t units = size_t(row1 - row0) * mode.units, u0 = size_t(row0) * mode.units, U = size_t(mode.unit.cells());
  n_cells = std::min(n_cells, units * U);
  std::memcpy(h_cells_.get(), cells, n_cells);
  const Pic p{mode.w, mode.units, row1 - row0, mode.unit.luma, mode.unit.chroma, uint32_t(n_cells), int32_t(u0), hide};
  const bool clear = hide && !cleared_;
  // (HideState::from: a picture that never finished leaves nothing; a strip's rows are set aside before it is decoded)
  int back_from = 0, back_to = 0;
  if (hide) {
    if (clear) to_ = 0;
    if (to_ && row0 != to_) back_from = from_, back_to = to_, to_ = 0;
    if (row1 < mode.rows) {
      if (!to_) from_ = row0;
      to_ = row1;
    } else {
      to_ = 0;
    }
  }
  const auto copy = [&](const Runtime *rt, CUstream s, DeviceBuf &to_age, DeviceBuf &to_shown, DeviceBuf &age, DeviceBuf &shown,
                        int r0, int r1) {
    const size_t u = size_t(r0) * mode.units, n = size_t(r1 - r0) * mode.units;
    return n == 0 || (rt->dtod_async(to_age.get() + 4 * u, age.get() + 4 * u, 4 * n, s) &&
                      rt->dtod_async(to_shown.get() + U * u, shown.get() + U * u, U * n, s));
  };
  const size_t line = size_t(mode.w) * 4 * 8, at = size_t(row0) * line;
  const bool ok = Scheduler::get()->run_3phase(
      [&](const Runtime *rt, CUstream s) { return n_cells == 0 || rt->htod_async(d_cells_.get(), h_cells_.get(), n_cells, s); },
      [&](const Runtime *rt, CUstream s) {
        const CUdeviceptr c = d_cells_.get(), px = d_px_.get(), age = d_age_.get(), shown = d_shown_.get(), look = d_look_.get();
        const size_t by128 = (4 * units + 127) / 128, by64 = (4 * units + 63) / 64;
        if (clear && !rt->memset_d8_async(age, kHideNothing, kUnits * 4, s)) return false;
        if (!copy(rt, s, d_age_, d_shown_, d_age_before_, d_shown_before_, back_from, back_to)) return false;
        if (hide && to_ && !copy(rt, s, d_age_before_, d_shown_before_, d_age_, d_shown_, row0, row1)) return false;
        if ((pixels || hide) && !launch(rt, s, k_->draw, by128, 1, 128, p, c, px, age, shown, look)) return false;
        if (hide) {
          if (!rt->memset_d8_async(d_misfits_.get(), 0, size_t(row1 - row0) * 4, s) || !rt->memset_d8_async(d_count_.get(), 0, 16, s) ||
              !launch(rt, s, k_->fit, by128, 1, 128, p, c, px, age, shown, look, d_misfits_.get()) ||
              !launch(rt, s, k_->judge, by64, 1, 64, p, c, px, age, shown, look, d_misfits_.get(), d_count_.get()))
            return false;
          if (pixels && !launch(rt, s, k_->redraw, by128, 1, 128, p, px, shown, look)) return false;
        }
        if (pixels) return launch(rt, s, k_->colour, (units * 128 + 255) / 256, 1, 256, p, px, d_out_.get());
        return launch(rt, s, k_->pack, by128, 1, 128, p, c, shown, d_out_.get());
      },
      [&](const Runtime *rt, CUstream s) {
        if (hide && !rt->dtoh_async(h_count_.get(), d_count_.get(), 16, s)) return false;
        return pixels ? rt->dtoh_async(h_rgbx_.as<uint8_t>() + at, d_out_.get(), size_t(row1 - row0) * line, s)
                      : rt->dtoh_async(h_words_.get(), d_out_.get(), units * kWords * 4, s);
      },
      reinterpret_cast<uint64_t>(this));
  if (!ok) return false;
  cleared_ |= hide;
  if (count && hide) {
    count->blocks.fetch_add(units * 4, std::memory_order_relaxed);
    count->bad.fetch_add(*h_count_.as<uint32_t>(), std::memory_order_relaxed);
  }
  return true;
}

const uint8_t *BlockDecoder::decode(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0, int row1, bool hide,
                                    HideCount *count) {
  return run(mode, cells, n_cells, row0, row1, hide, true, count) ? h_rgbx_.as<uint8_t>() : nullptr;
}
bool BlockDecoder::pack(const Mode &mode, const uint8_t *cells, size_t n_cells, uint32_t *out, int row0, int row1, bool hide,
                        HideCount *count) {
  if (!run(mode, cells, n_cells, row0, row1, hide, false, count)) return false;
  std::memcpy(out, h_words_.get(), size_t(row1 - row0) * mode.units * kWords * 4);
  return true;
}

}  // namespace hdz2::cuda
