#include "cuda_blocks.h"

#include <algorithm>
#include <cstring>

#include "cuda_scheduler.h"

namespace hdz::cuda {

namespace {
constexpr size_t kMaxFrameBytes = size_t(MAX_W) * size_t(MAX_H) * 4u;
constexpr size_t kMaxUnitsTotal = size_t(MAX_ROWS) * size_t(kMaxUnits);
constexpr size_t kMaxHideCells = kMaxUnitsTotal * size_t(kMaxUnitCells);
}  // namespace

bool BlockDecoder::init() {
  if (ready()) return enabled();
  rt_ = Runtime::get();
  if (!rt_ || !Scheduler::get()) {
    rt_ = nullptr;
    return false;
  }
  if (!stream_.init(rt_)) {
    rt_ = nullptr;
    return false;
  }
  // h_cells_ is write-only on host (write-combined pinned memory boosts PCIe H2D without polluting CPU cache).
  if (!h_cells_.ensure(rt_, MAX_STREAM + 64, 6u) || !d_cells_.ensure(rt_, MAX_STREAM + 64) ||
      !h_rgbx_.ensure(rt_, kMaxFrameBytes, 2u) || !d_rgbx_.ensure(rt_, kMaxFrameBytes) ||
      !h_damaged_.ensure(rt_, kMaxUnitsTotal, 2u)) {
    stream_.reset();
    rt_ = nullptr;
    return false;
  }
  return true;
}

bool BlockDecoder::ensure_hide_buffers() {
  if (d_age_.get() != 0) return true;
  if (!d_age_.ensure(rt_, kMaxUnitsTotal * 4u) || !d_shown_.ensure(rt_, kMaxHideCells) ||
      !d_came_.ensure(rt_, kMaxHideCells) || !d_damaged_.ensure(rt_, kMaxUnitsTotal))
    return false;
  clear_hide();
  return true;
}

void BlockDecoder::clear_hide() {
  if (!ready() || !d_age_.get()) {
    hide_cleared_ = false;
    return;
  }
  Scheduler::get()->run(
      [&](const Runtime *rt, CUstream s) {
        return rt->memset_d8_async(d_age_.get(), kHideNothing, kMaxUnitsTotal * 4u, s) &&
               rt->memset_d8_async(d_damaged_.get(), 0, kMaxUnitsTotal, s);
      },
      reinterpret_cast<uint64_t>(this));
  hide_cleared_ = true;
}

uint8_t *BlockDecoder::pinned_frame_buffer() {
  if (!init()) return nullptr;
  return h_rgbx_.as<uint8_t>();
}

bool BlockDecoder::launch_decode(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0, int row1,
                                 bool use_hide, int hide_row_offset, float hide_limit, float hide_colour,
                                 float *damaged_share_out, bool copy_into_full_frame) {
  if (!init()) return false;
  if (row1 <= row0) return true;

  const size_t clamped_cells = std::min(n_cells, mode.stream());
  const size_t copy_cells = std::min(clamped_cells, size_t(row1) * mode.row_cells());
  if (use_hide) {
    if (!ensure_hide_buffers()) return false;
    if (hide_mode_ != &mode || !hide_cleared_) {
      clear_hide();
      hide_mode_ = &mode;
    }
  }

  if (copy_cells > 0) {
    std::memcpy(h_cells_.get(), cells, copy_cells);
  }

  const size_t row_bytes = size_t(mode.w) * 8u * 4u;
  const size_t dev_off = size_t(row0) * row_bytes;
  const size_t host_off = copy_into_full_frame ? size_t(hide_row_offset + row0) * row_bytes : dev_off;
  const size_t out_bytes = size_t(row1 - row0) * row_bytes;
  const size_t total_frame_units = size_t(mode.rows) * size_t(mode.units);

  const bool ok = Scheduler::get()->run_3phase(
      // Phase 1: H2D
      [&](const Runtime *rt, CUstream s) {
        return copy_cells == 0 || rt->htod_async(d_cells_.get(), h_cells_.get(), copy_cells, s);
      },
      // Phase 2: Compute
      [&](const Runtime *rt, CUstream s) {
        CUdeviceptr p_cells = d_cells_.get();
        uint32_t p_ncells = uint32_t(clamped_cells);
        CUdeviceptr p_rgbx = d_rgbx_.get();
        int p_w = mode.w;
        int p_units = mode.units;
        int p_row0 = row0;
        int p_nrows = row1 - row0;
        int p_lc = mode.unit.luma;
        int p_cc = mode.unit.chroma;
        int p_use_hide = use_hide ? 1 : 0;
        int p_hide_off = hide_row_offset * mode.units;
        CUdeviceptr p_age = use_hide ? d_age_.get() : 0;
        CUdeviceptr p_shown = use_hide ? d_shown_.get() : 0;
        CUdeviceptr p_came = use_hide ? d_came_.get() : 0;
        CUdeviceptr p_damaged = use_hide ? d_damaged_.get() : 0;
        float p_limit = hide_limit;
        float p_colour = hide_colour;

        void *params[] = {&p_cells, &p_ncells, &p_rgbx, &p_w, &p_units, &p_row0, &p_nrows, &p_lc, &p_cc,
                          &p_use_hide, &p_hide_off, &p_age, &p_shown, &p_came, &p_damaged, &p_limit, &p_colour};
        const unsigned total_units = unsigned(p_nrows * p_units);
        const unsigned grid_x = (total_units + 31u) / 32u;
        return rt->launch(rt->kernels().decode_blocks, grid_x, 1, 1, 128, 1, 1, 0, s, params);
      },
      // Phase 3: D2H
      [&](const Runtime *rt, CUstream s) {
        if (!rt->dtoh_async(h_rgbx_.as<uint8_t>() + host_off, d_rgbx_.get() + dev_off, out_bytes, s)) return false;
        if (use_hide && damaged_share_out) {
          if (!rt->dtoh_async(h_damaged_.get(), d_damaged_.get(), total_frame_units, s)) return false;
        }
        return true;
      },
      reinterpret_cast<uint64_t>(this));
  if (!ok) return false;

  if (use_hide && damaged_share_out) {
    const uint8_t *d = h_damaged_.as<uint8_t>();
    unsigned sum = 0;
    for (size_t i = 0; i < total_frame_units; i++) sum += d[i];
    *damaged_share_out = float(sum) / float(2u * total_frame_units);
  } else if (damaged_share_out) {
    *damaged_share_out = 0.0f;
  }
  return true;
}

bool BlockDecoder::decode_rows(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0,
                               int row1, bool use_hide, int hide_row_offset, float hide_limit, float hide_colour,
                               float *damaged_share_out) {
  if (!launch_decode(mode, cells, n_cells, row0, row1, use_hide, hide_row_offset, hide_limit, hide_colour,
                     damaged_share_out, false))
    return false;
  if (row1 > row0) {
    const size_t row_bytes = size_t(mode.w) * 8u * 4u;
    const size_t off = size_t(row0) * row_bytes;
    std::memcpy(rgbx + off, h_rgbx_.as<uint8_t>() + off, size_t(row1 - row0) * row_bytes);
  }
  return true;
}

const uint8_t *BlockDecoder::decode_rows_pinned(const Mode &mode, const uint8_t *cells, size_t n_cells, int row0,
                                                int row1, bool use_hide, int hide_row_offset, float hide_limit,
                                                float hide_colour, float *damaged_share_out) {
  if (!launch_decode(mode, cells, n_cells, row0, row1, use_hide, hide_row_offset, hide_limit, hide_colour,
                     damaged_share_out, true))
    return nullptr;
  return h_rgbx_.as<uint8_t>();
}

bool BlockDecoder::decode_rows_host_hide(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx,
                                         int row0, int row1, const Hide *hide) {
  if (!init()) return false;
  if (row1 <= row0) return true;
  const size_t u_cnt = size_t(row1) * size_t(mode.units);
  const size_t u_cells = size_t(mode.unit.cells());
  if (hide) {
    if (!ensure_hide_buffers()) return false;
    const bool up_ok = Scheduler::get()->run(
        [&](const Runtime *rt, CUstream s) {
          return rt->htod_async(d_age_.get(), hide->age, u_cnt * 4u, s) &&
                 rt->htod_async(d_shown_.get(), hide->shown, u_cnt * u_cells, s) &&
                 rt->htod_async(d_came_.get(), hide->came, u_cnt * u_cells, s) &&
                 rt->htod_async(d_damaged_.get(), hide->damaged, u_cnt, s);
        },
        reinterpret_cast<uint64_t>(this));
    if (!up_ok) return false;
    hide_mode_ = &mode;
    hide_cleared_ = true;
  }
  if (!decode_rows(mode, cells, n_cells, rgbx, row0, row1, hide != nullptr, 0,
                   hide ? hide->limit : kHideLimit, hide ? hide->colour : kHideColour, nullptr))
    return false;
  if (hide) {
    const bool dn_ok = Scheduler::get()->run(
        [&](const Runtime *rt, CUstream s) {
          return rt->dtoh_async(hide->age, d_age_.get(), u_cnt * 4u, s) &&
                 rt->dtoh_async(hide->shown, d_shown_.get(), u_cnt * u_cells, s) &&
                 rt->dtoh_async(hide->came, d_came_.get(), u_cnt * u_cells, s) &&
                 rt->dtoh_async(hide->damaged, d_damaged_.get(), u_cnt, s);
        },
        reinterpret_cast<uint64_t>(this));
    if (!dn_ok) return false;
  }
  return true;
}

}  // namespace hdz::cuda
