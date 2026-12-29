// The HDZero half of the radio: its watch (resampler on the DSP thread, then the front-end, equalizer and decode
// threads) and its scan step (the decoder's lock test on a channel). Copied from kepyur-hd's radio.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "blocks.h"
#include "cores.h"
#include "cuda_blocks.h"
#include "cuda_runtime.h"
#include "log.h"
#include "radio.h"
#include "receiver.h"
#include "rx_backend.h"
#include "stream_cu.h"
#include "tables.h"

namespace kp {

namespace {
constexpr double kScanCapture = 0.03; // s of IQ per scan step: the decoder's lock-on reads ~10 ms, then tracks
constexpr int kGainBanks = 488;       // the gain controller's stretch: 100 ms
constexpr int kRawBanks = 24;         // banks in one go to the GPU front end: 4.92 ms
constexpr int kAvgCycles = 8;         // scattered-pilot cycles the front end's channel estimate averages
// Latency's fixed part, ms: the mean age of `rows` picture rows when the equalizer gives them out together (a
// whole frame, or a strip). Half of their share of the symbols a frame's picture takes (mode.h picture_symbols), and
// the symbols it waits for after their last before that one is equalized (FrontEnd: look_ = half the channel
// window - 1).
double rows_age_ms(int rows, const hdz::Mode &m, bool newer) {
  const int wait = newer ? hdz2::kLook : 4 * kAvgCycles / 2 - 1;
  return (m.picture_symbols() * rows / double(m.rows) / 2 + wait) * m.symbol_s() * 1e3;
}
// The newer decoder's words in the first one's (each has its own copy of these)
const hdz::Mode &mode_of(const hdz2::Mode &m) {
  for (const hdz::Mode *k : hdz::kModes)
    if (!std::strcmp(k->name, m.name)) return *k;
  return hdz::k720p60;
}
hdz::Status status_of(const hdz2::Status &s) {
  return {s.locked, s.carrier_hz, s.clock_ppm, s.evm_db, s.frames, s.dropped, s.held, {s.ant_snr_db[0], s.ant_snr_db[1]}, s.ants, &mode_of(*s.mode)};
}
hdz::Osd osd_of(const hdz2::Osd &o) {
  hdz::Osd r;
  r.serial = o.serial, r.cols = o.cols, r.rows = o.rows, r.have_status = o.have_status;
  static_assert(sizeof r.cell == sizeof o.cell && sizeof r.status == sizeof o.status);
  std::memcpy(r.cell, o.cell, sizeof r.cell), std::memcpy(r.status, o.status, sizeof r.status);
  r.status_repeats = o.status_repeats, r.packets = o.packets, r.bad = o.bad;
  return r;
}
float ms_between(Radio::Clock::time_point a, Radio::Clock::time_point b) {
  return std::chrono::duration<float, std::milli>(b - a).count();
}

// Split 32-bit unpack helpers (matching watch_analog.cpp's vectorisable layout): 12-bit signed fields at
// bits 0, 12 (path A) and 24, 36 (path B), scaled by 16 (LA value x 16 = .cs16 format).
void unpack16_a_range(const uint8_t *__restrict p, int16_t *__restrict out, size_t start, size_t end) {
  for (size_t i = start; i < end; i++) {
    uint32_t lo;
    __builtin_memcpy(&lo, p + 8 * i, 4);
    out[2 * i] = static_cast<int16_t>(static_cast<int32_t>(lo << 20) >> 16);
    out[2 * i + 1] = static_cast<int16_t>(static_cast<int32_t>(lo << 8) >> 16);
  }
}

void unpack16_b_range(const uint8_t *__restrict p, int16_t *__restrict out, size_t start, size_t end) {
  for (size_t i = start; i < end; i++) {
    uint32_t lo, hi;
    __builtin_memcpy(&lo, p + 8 * i, 4);
    __builtin_memcpy(&hi, p + 8 * i + 4, 4);
    const uint32_t x = lo >> 24 | hi << 8;  // bits 24 .. 55
    out[2 * i] = static_cast<int16_t>(static_cast<int32_t>(x << 20) >> 16);
    out[2 * i + 1] = static_cast<int16_t>(static_cast<int32_t>(x << 8) >> 16);
  }
}

}  // namespace
void unpack16_a(const uint8_t *words, int16_t *out, size_t n) { unpack16_a_range(words, out, 0, n); }
namespace {

// One bank of LA words -> int16 I, Q as wsdr_probe writes .cs16 (the LA value x 16): what the decoder was checked on.
void unpack16(const std::vector<uint8_t> &data, std::vector<int16_t> &out) {
  const size_t ns = data.size() / 8;
  out.resize(2 * ns);
  unpack16_a_range(data.data(), out.data(), 0, ns);
}

// The same with path B beside it: the 8812BU's word carries both antennas (wifi-sdr stream_cu.h).
void unpack16b(const std::vector<uint8_t> &data, std::vector<int16_t> &a, std::vector<int16_t> &b,
               size_t b_headroom_pairs = 0) {
  const size_t ns = data.size() / 8;
  a.resize(2 * ns);
  b.resize(2 * (b_headroom_pairs + ns));
  unpack16_a_range(data.data(), a.data(), 0, ns);
  unpack16_b_range(data.data(), b.data() + 2 * b_headroom_pairs, 0, ns);
}
}  // namespace

void Radio::start_hdz() {
  // Pre-warm CUDA (wake dGPU, retain primary context, JIT PTX) before USB streaming starts so the first live
  // watch never stalls the real-time DSP or decode threads.
  (void)hdz::cuda::available();
  (void)hdz2::cuda::kernels();
  _fdropped = 0;
  _edropped = 0;
  {
    std::lock_guard<std::mutex> l(_bm);
    _b_quit = false;
  }
  _dsp_b = std::thread([this] { resample_b_loop(); });
  _frontend = std::thread([this] { frontend_loop(); });
  _equalizer = std::thread([this] { equalize_loop(); });
  _hdecoder = std::thread([this] { decode_hdz_loop(); });
}

void Radio::stop_hdz() {
  {
    std::lock_guard<std::mutex> l(_bm);
    _b_quit = true;
  }
  _bcv.notify_all();
  if (_dsp_b.joinable()) _dsp_b.join();
  _fqcv.notify_all();
  if (_frontend.joinable()) _frontend.join();
  {
    std::lock_guard<std::mutex> l(_fqm);
    _fq.clear();
  }
  _eqcv.notify_all();
  if (_equalizer.joinable()) _equalizer.join();
  {
    std::lock_guard<std::mutex> l(_eqm);
    _eq.clear();
  }
  _hdqcv.notify_all();
  if (_hdecoder.joinable()) _hdecoder.join();
  {
    std::lock_guard<std::mutex> l(_hdqm);
    _hdq.clear();
  }
  _rs.reset();
  _cuda_rs.reset();
  _gpu_full = false, _wake_banks = 1, _a_only = false;
  _gpu_iq.clear(), _gpu_iq_b.clear(), _raw.reset(), _raw_b.reset();
  _gpu_banks = 0, _gpu_hole = false;
  std::lock_guard<std::mutex> l(_bm);
  _bq.clear();
}

// A mode change: what is on its way through the pipeline is of the watch before.
void Radio::reset_hdz() {
  ++_watch_id;
  _probe = {};
  _gpu_behind = 0;
  _rs.reset();
  _cuda_rs.reset();
  _gpu_full = false, _wake_banks = 1, _a_only = false;
  _gpu_iq.clear(), _gpu_iq_b.clear(), _raw.reset(), _raw_b.reset();
  _gpu_banks = 0, _gpu_hole = false;
  _lv_power = _lv_power_b = 0;
  _lv_banks = 0, _lv_off = false;
  {
    std::scoped_lock l(_bm, _fqm);
    for (auto &f : _bq) _bpool.push_back(std::move(f.iq_b)), recycle(f);
    _bq.clear();
    for (auto &f : _fq) recycle(f);
    _fq.clear();
  }
  {
    std::lock_guard<std::mutex> l(_eqm);
    for (auto &e : _eq) _epool.push_back(std::move(e.syms));
    _eq.clear();
  }
  {
    std::lock_guard<std::mutex> l(_hdqm);
    for (auto &c : _hdq) _hdpool.push_back(std::move(c.cells));
    _hdq.clear();
  }
}

int Radio::begin_watch_hdz() {
  std::lock_guard<std::mutex> l(_m);
  _band = hdz::Band::Wide;
  _probe = {};
  _vstat = {};
  _picture_poor = false;
  _last_frame_ms = -1;
  _osd = {}, _osd_gen++;
  for (auto &v : _hlat) v = 0;
  return 1;  // 40 MS/s: both bands are resampled from it (dsp/hdz/resample.h)
}

// The band (dsp/hdz/band.h), while the front end has no lock: the other one once two stretches of the samples in a
// row show it, so a fade alone never moves the watch. The stream stays as it is; the resampler and the front end are
// built again for the new band (a new watch to the threads after this one).
bool Radio::detect_hdz() {
  if (_fe_locked) {
    _probe.locked();
    return false;
  }
  const hdz::Band was = _band;
  const hdz::Band next = _probe.push(was, _hiq.data(), _two || _best ? _hiq_b.data() : nullptr, _hiq.size() / 2);
  if (next == was) return false;
  KP_LOGI("radio: HDZero %s band -> %s band (the samples show it)", hdz::band_name(was), hdz::band_name(next));
  reset_hdz();
  _band = next;
  std::lock_guard<std::mutex> l(_m);
  _osd = {}, ++_osd_gen;
  _vstat = {};
  _last_frame_ms = -1;
  return true;
}

void Radio::tick_hdz(double dt) {
  double busy_b, cpu_b;
  {
    std::lock_guard<std::mutex> l(_bm);
    busy_b = _b_busy_s, cpu_b = _b_cpu_s;
    _b_busy_s = 0;
  }
  std::lock_guard<std::mutex> l(_m);
  _load_b = busy_b / dt;
  _cpu_b = (cpu_b - _cpu_b_t0) / dt;
  _cpu_b_t0 = cpu_b;
}

void Radio::watch_hdz(Bank &b) {
  const auto t_in = Clock::now();
  double req;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
  }
  // ignore banks from before the retune
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != kFs) return;
  if (!_rs || b.shift_hz != _rs_shift || _newer != _want_newer) {
    // the carrier sits at shift_hz (requested - hardware centre) in the samples
    _rs = std::make_unique<hdz::Resampler>(b.shift_hz, _band.load());
    _rs_shift = b.shift_hz;
    _watch_id++;
    bool two, best, asked;
    {
      std::lock_guard<std::mutex> l(_m);
      asked = _div_req != Diversity::One;
      two = _div_req == Diversity::Combine && _paths >= 2;
      best = _div_req == Diversity::Best && _paths >= 2;
    }
    if (asked && !two && !best) KP_LOGW("radio: one antenna (the adapter has one path)");
    // (the resampler takes the adapter's offset out, each antenna's; Best's selector also takes each one's own out)
    _two = two;
    _best = best;
    _sel = hdz::AntennaSelect();
    _fe_locked = false, _fe_reading = 0;
    _ants = two || best ? 2 : 1;
    _ant_active = best ? 0 : -1;
    _lv_power = _lv_power_b = 0;
    _lv_banks = 0, _lv_off = false;
    _cuda_rs.reset();
    _gpu_full = false;
    _gpu_iq.clear(), _gpu_iq_b.clear(), _raw.reset(), _raw_b.reset();
    _gpu_banks = 0, _gpu_hole = false;
    _gpu_prep = hdz::AntennaPrep();
    _newer = _want_newer, _newer_pairs = 0, _newer_lost.clear(), _lost_run = 0;
    const bool gpu = _gpu_behind < kGpuBehind && hdz::cuda::available(hdz::cuda::kStageFullGpu);
    _newer_gpu = _newer && gpu && hdz2::cuda::kernels();
    if (_newer) {
      _wake_banks = _strips ? 2 : 8;
    } else if (gpu) {
      _gpu_full = true;
      _wake_banks = _strips ? 2 : 8;
    } else if (hdz::cuda::available(hdz::cuda::kStageAsyncResample)) {
      auto cr = std::make_unique<hdz::cuda::Resampler>(b.shift_hz, _band.load(), two ? 2 : 1);
      if (cr->init()) _cuda_rs = std::move(cr);
    }
    _a_only = !two && !best;
    KP_LOGI("radio: watching, carrier at %+.3f MHz of the centre %.1f MHz, %s%s", b.shift_hz / 1e6, b.centre_hz / 1e6,
            two ? "two antennas, combined" : best ? "two antennas, the better one at a time" : "one antenna",
            _newer ? _newer_gpu ? " (fpvDROID's decoder, NVIDIA CUDA)" : " (fpvDROID's decoder)"
            : _gpu_full ? " (NVIDIA CUDA full pipeline)" : _cuda_rs ? " (NVIDIA CUDA)" : "");
  } else if (b.gen != _gen_seen) {
    if (_newer) flush_newer();
    else if (_gpu_full) flush_gpu_full();
    else flush_gpu_resample(true);
    // same settings: keep the front end; it re-locks onto the restarted stream within a frame
    std::string why;
    if (_rx) why = _rx->status().last_fault;
    KP_LOGW("radio: stream restarted (gen %u, %s), front end keeps going", b.gen, why.c_str());
    std::lock_guard<std::mutex> l(_m);
    _faults.add(now_ms());
  }
  _gen_seen = b.gen;
  constexpr size_t kSkew = hdz::AntennaPrep::SKEW;
  const size_t ns_bank = b.data.size() / 8;
  const bool best_fast = _best && !_rec && _fe_locked && _fe_reading >= hdz::AntennaSelect::kWeakDb &&
                         _sel.fill() == 0 && (ns_bank % hdz::AntennaSelect::BLOCK) == 0 && ns_bank >= kSkew;
  if (b.a_only && (_two || _best)) return;  // (from the watch before this one)
  if (b.a_only) {
    _hiq.resize(b.data.size() / 2);
    std::memcpy(_hiq.data(), b.data.data(), b.data.size());
  } else if (best_fast) {
    // Locked on a clean signal in Best mode: AntennaSelect will not switch mid-bank, so only unpack the
    // active antenna in full and the inactive antenna on its STAT measurement windows (+ SKEW tail for B).
    _hiq.resize(2 * ns_bank);
    _hiq_b.resize(2 * (kSkew + ns_bank));
    int16_t *const b_dst = _hiq_b.data() + 2 * kSkew;
    const uint8_t *const raw = b.data.data();
    constexpr size_t kBlock = hdz::AntennaSelect::BLOCK, kStat = hdz::AntennaSelect::STAT;
    if (_sel.active() == 0) {
      unpack16_a_range(raw, _hiq.data(), 0, ns_bank);
      for (size_t off = 0; off < ns_bank; off += kBlock) {
        const size_t s0 = off >= kSkew ? off - kSkew : 0;
        unpack16_b_range(raw, b_dst, s0, std::min(ns_bank, off + kStat));
      }
      unpack16_b_range(raw, b_dst, ns_bank - kSkew, ns_bank);
    } else {
      unpack16_b_range(raw, b_dst, 0, ns_bank);
      for (size_t off = 0; off < ns_bank; off += kBlock) {
        unpack16_a_range(raw, _hiq.data(), off, std::min(ns_bank, off + kStat));
      }
    }
  } else if (_best) {
    unpack16b(b.data, _hiq, _hiq_b, kSkew);
  } else if (_two) {
    unpack16b(b.data, _hiq, _hiq_b);
  } else {
    unpack16(b.data, _hiq);
  }
  // Debug recording: the watched IQ as .cs16 (int16 I, Q = LA value x 16), whole banks, each antenna as it came
  // (hdz_replay REC.cs16 --b REC-b.cs16 lines B up itself).
  if (const size_t ns = record_begin(b, _hiq.size() / 2, _two || _best)) {
    std::fwrite(_hiq.data(), 4, ns, _rec);
    if (_rec_b) std::fwrite(_hiq_b.data() + (_best ? 2 * kSkew : 0), 4, ns, _rec_b);
    record_wrote(ns);
  }
  if (detect_hdz()) return;
  gain_bank(b);
  if (_best) {  // one antenna from here on: the one in use, as the front end reads it now (select.h)
    _sel.process_ahead(_hiq.data(), _hiq_b.data() + 2 * kSkew, _hiq.size() / 2, _fe_locked, _fe_reading);
    _ant_active = _sel.active();
  }
  if ((_gpu_full || _newer_gpu) && _gpu_behind >= kGpuBehind) {
    KP_LOGW("radio: the graphics card cannot keep up with this many feeds: this one goes on on the CPU");
    _rs.reset();  // (as a new watch, from the next bank on)
    return;
  }
  if (_newer) return watch_newer(b, t_in);
  if (_gpu_full) {
    // Straight into memory the GPU reads: at 40 MS/s a feed's every extra copy is 320 MB/s of the PC's memory, and with
    // six feeds and a browser drawing them the memory is what runs out first.
    if (!gather_raw(_raw, _hiq) || (_two && !gather_raw(_raw_b, _hiq_b))) {
      KP_LOGW("radio: no memory for the CUDA front end, going on without it");
      _gpu_full = false, _raw.reset(), _raw_b.reset(), _gpu_banks = 0, _wake_banks = 1;
      return;
    }
    _gpu_t0 = b.t;
    _gpu_t1 = t_in;
    _gpu_hole = _gpu_hole || b.hole;
    // 24 banks = 4.92 ms normal (~125 OFDM symbols/batch, ~200 GPU submissions/sec/feed), 8 banks = 1.64 ms in strips.
    const int target = _strips ? 8 : kRawBanks;
    if (++_gpu_banks >= target || b.hole) flush_gpu_full();
    return;
  }
  if (_cuda_rs) {
    _gpu_iq.insert(_gpu_iq.end(), _hiq.begin(), _hiq.end());
    if (_two) _gpu_iq_b.insert(_gpu_iq_b.end(), _hiq_b.begin(), _hiq_b.end());
    _gpu_t0 = b.t;
    _gpu_t1 = t_in;
    _gpu_hole = _gpu_hole || b.hole;
    const int target = _strips ? 4 : 8;  // 0.82 ms in strip mode, 1.64 ms normal (double-buffered async on GPU)
    if (++_gpu_banks >= target || b.hole) flush_gpu_resample(b.hole);
    return;
  }
  std::vector<std::complex<float>> y;
  {
    std::lock_guard<std::mutex> l(_fqm);
    if (!_fpool.empty()) {
      y = std::move(_fpool.back());
      _fpool.pop_back();
    }
  }
  const size_t pairs = _hiq.size() / 2;
  y.resize(_rs->capacity(pairs));
  y.resize(_rs->process(_hiq.data(), pairs, y.data()));
  FBlock blk{std::move(y), {}, {}, _watch_id, _band.load(), _rs_shift, {b.t, t_in}, b.hole};
  if (_two) {  // on to antenna B's resampler (resample_b_loop), which queues it for the front end
    {
      std::unique_lock<std::mutex> l(_bm);
      _bcv.wait(l, [&] { return _bq.size() < kBQueue || _stop; });
      blk.iq_b = std::move(_hiq_b);
      if (!_bpool.empty()) {
        _hiq_b = std::move(_bpool.back());
        _bpool.pop_back();
      }
      _bq.push_back(std::move(blk));
    }
    _bcv.notify_all();
    return;
  }
  queue_block(blk);
}

bool Radio::gather_raw(std::unique_ptr<hdz::cuda::IqBatch> &r, const std::vector<int16_t> &v) {
  if (!r) {
    {
      std::lock_guard<std::mutex> l(_fqm);
      if (!_rawpool.empty()) r = std::move(_rawpool.back()), _rawpool.pop_back();
    }
    if (!r) r = std::make_unique<hdz::cuda::IqBatch>();
    r->clear();
  }
  return r->reserve(kRawBanks * 2 * 8192) && r->add(v.data(), v.size());
}

// The newer decoder takes the samples as they came and does all the rest on the front-end thread, or on the GPU. For banks
// the stream lost it wants placeholders, and to be told which they are (FrontEnd::push_lost): the symbols after them then
// come when they are due, and those lost show nothing. More of them in a row than that serves are left out: it finds the
// symbols again.
void Radio::watch_newer(Bank &b, Clock::time_point t_in) {
  const size_t pairs = _hiq.size() / 2;
  if (b.hole) {
    if (++_lost_run > hdz2::kLostMost / pairs) return;
    uint32_t seed = uint32_t(b.seq);
    hdz2::placeholders(_hiq.data(), 2 * pairs, seed);
    if (_two) hdz2::placeholders(_hiq_b.data(), 2 * pairs, seed);
    _newer_lost.push_back({_newer_pairs, pairs});
  } else {
    _lost_run = 0;
  }
  if (_newer_gpu) {
    if (!gather_raw(_raw, _hiq) || (_two && !gather_raw(_raw_b, _hiq_b))) {
      KP_LOGW("radio: no memory for the CUDA front end, going on without it");
      _newer_gpu = false, _raw.reset(), _raw_b.reset(), _gpu_banks = 0, _newer_pairs = 0, _newer_lost.clear();
      return;
    }
  } else {
    _gpu_iq.insert(_gpu_iq.end(), _hiq.begin(), _hiq.end());
    if (_two) _gpu_iq_b.insert(_gpu_iq_b.end(), _hiq_b.begin(), _hiq_b.begin() + long(2 * pairs));
  }
  _newer_pairs += pairs;
  _gpu_t0 = b.t, _gpu_t1 = t_in;
  if (++_gpu_banks >= (_strips || !_newer_gpu ? 8 : kRawBanks)) flush_newer();
}

void Radio::flush_newer() {
  if (_gpu_banks == 0) return;
  FBlock blk{};
  blk.newer = true, blk.watch = _watch_id, blk.band = _band.load(), blk.shift = _rs_shift, blk.ts = {_gpu_t0, _gpu_t1};
  blk.lost.swap(_newer_lost);
  if (_newer_gpu) {
    blk.raw = std::move(_raw), blk.raw_b = std::move(_raw_b);
  } else {
    {
      std::lock_guard<std::mutex> l(_bm);
      for (auto *v : {&blk.iq_a, &blk.iq_b})
        if (!_bpool.empty()) *v = std::move(_bpool.back()), _bpool.pop_back();
    }
    blk.iq_a.swap(_gpu_iq), blk.iq_b.swap(_gpu_iq_b);
    _gpu_iq.clear(), _gpu_iq_b.clear();
  }
  _gpu_banks = 0, _newer_pairs = 0;
  queue_block(blk);
}

// Front-end thread: a block of the newer decoder's, and what has come meanwhile (as the first decoder's, below).
void Radio::run_newer(hdz2::FrontEnd &fe, FBlock &blk) {
  fe.set_strips(_strips ? _hdz_rows.load() : 0);
  _eq_ts = blk.ts;
  _eq_ts[3] = Clock::now();
  _eq_watch = blk.watch;
  std::array<FBlock, 5> all;
  size_t n = 0, pairs = blk.pairs();
  all[n++] = std::move(blk);
  if (all[0].raw) {
    std::lock_guard<std::mutex> l(_fqm);
    while (n < all.size() && !_fq.empty() && _fq.front().newer && _fq.front().raw && _fq.front().watch == all[0].watch &&
           !_fq.front().hole && pairs + _fq.front().pairs() <= size_t(kRawBanks) * 8192) {
      pairs += _fq.front().pairs();
      all[n++] = std::move(_fq.front());
      _fq.pop_front();
    }
  }
  const hdz2::FrontEnd::FrameFn on = [this](const uint8_t *cells, size_t c, const hdz2::Mode &m, int row0, int row1) {
    _cells_newer = &m;
    on_cells(cells, c, mode_of(m), row0, row1);
    _cells_newer = nullptr;
  };
  std::array<hdz::IqPart, 5> parts;
  std::vector<hdz2::LostSpan> lost;
  size_t at = 0;
  for (size_t i = 0; i < n; i++) {
    const FBlock &f = all[i];
    parts[i] = f.raw ? hdz::IqPart{f.raw->data(), f.raw_b ? f.raw_b->data() : nullptr, f.pairs()}
                     : hdz::IqPart{f.iq_a.data(), f.iq_b.empty() ? nullptr : f.iq_b.data(), f.pairs()};
    for (const hdz2::LostSpan &s : f.lost) lost.push_back({at + s.from, s.n});
    at += parts[i].pairs;
  }
  if (!all[0].raw || !fe.push_gpu({parts.data(), n}, true, lost, on)) {
    for (size_t i = 0; i < n; i++) {
      size_t done = 0;
      const auto push = [&](size_t to) {
        if (to > done) fe.push(parts[i].a + 2 * done, to - done, on, parts[i].b ? parts[i].b + 2 * done : nullptr);
        done = to;
      };
      for (const hdz2::LostSpan &s : all[i].lost) push(s.from), fe.push_lost(s.n, on), done += s.n;
      push(parts[i].pairs);
    }
  }
  {
    const hdz2::Status st = fe.status();
    _fe_locked = st.locked, _fe_reading = st.ant_snr_db[0];
    const hdz2::Osd &o = fe.osd();
    std::lock_guard<std::mutex> l(_m);
    if (all[0].watch == _watch_id && (o.serial != _osd.serial || o.packets != _osd.packets)) {
      if (o.serial != _osd.serial) _osd_gen++;
      _osd = osd_of(o);
    }
  }
  {
    std::lock_guard<std::mutex> l(_bm);
    for (size_t i = 0; i < n; i++)
      for (auto *v : {&all[i].iq_a, &all[i].iq_b})
        if (v->capacity() && _bpool.size() < 2 * kBQueue) v->clear(), _bpool.push_back(std::move(*v));
  }
  std::lock_guard<std::mutex> l(_fqm);
  for (size_t i = 0; i < n; i++) recycle(all[i]);
}

void Radio::collect_gpu_resample() {
  if (!_cuda_rs || !_cuda_rs->has_pending()) return;
  const size_t nout = _cuda_rs->pending_output_count();
  std::vector<std::complex<float>> y, y_b;
  {
    std::lock_guard<std::mutex> l(_fqm);
    if (!_fpool.empty()) { y = std::move(_fpool.back()); _fpool.pop_back(); }
    if (_gpu_pend_two && !_fpool.empty()) { y_b = std::move(_fpool.back()); _fpool.pop_back(); }
  }
  y.resize(nout);
  if (_gpu_pend_two) y_b.resize(nout);
  const size_t got = _cuda_rs->collect_async(y.data(), _gpu_pend_two ? y_b.data() : nullptr);
  if (got == SIZE_MAX) {
    KP_LOGW("radio: CUDA resampler failed, falling back to CPU");
    _cuda_rs.reset();
    return;
  }
  y.resize(got);
  if (_gpu_pend_two) y_b.resize(got);
  FBlock blk{std::move(y), std::move(y_b), {}, _gpu_pend_watch, _gpu_pend_band, _gpu_pend_shift,
             {_gpu_pend_t0, _gpu_pend_t1}, _gpu_pend_hole};
  queue_block(blk);
}

void Radio::flush_gpu_resample(bool sync_now) {
  // Collect the previous in-flight batch first: it has had ~1.6 ms to finish on GPU, so stream_sync returns at once.
  collect_gpu_resample();
  if (_gpu_banks == 0 || !_cuda_rs) {
    _gpu_iq.clear(), _gpu_iq_b.clear();
    _gpu_banks = 0, _gpu_hole = false;
    return;
  }
  const size_t pairs = _gpu_iq.size() / 2;
  if (_two) _gpu_prep.process(_gpu_iq_b.data(), pairs);
  const bool ok = _cuda_rs->submit_async(_gpu_iq.data(), pairs, _two ? _gpu_iq_b.data() : nullptr);
  _gpu_iq.clear(), _gpu_iq_b.clear();
  _gpu_banks = 0;
  const bool hole = _gpu_hole;
  _gpu_hole = false;
  if (!ok) {
    KP_LOGW("radio: CUDA resampler submit failed, falling back to CPU");
    _cuda_rs.reset();
    return;
  }
  _gpu_pend_watch = _watch_id;
  _gpu_pend_band = _band.load();
  _gpu_pend_shift = _rs_shift;
  _gpu_pend_t0 = _gpu_t0;
  _gpu_pend_t1 = _gpu_t1;
  _gpu_pend_hole = hole;
  _gpu_pend_two = _two;
  if (sync_now) collect_gpu_resample();
}

void Radio::flush_gpu_full() {
  if (_gpu_banks == 0) {
    _gpu_hole = false;
    return;
  }
  if (_two) _gpu_prep.process(_raw_b->data(), _raw_b->size() / 2);
  FBlock blk{{}, {}, {}, _watch_id, _band.load(), _rs_shift, {_gpu_t0, _gpu_t1}, _gpu_hole, std::move(_raw), std::move(_raw_b)};
  _gpu_banks = 0;
  _gpu_hole = false;
  queue_block(blk);
}

void Radio::queue_block(FBlock &blk) {
  {
    std::lock_guard<std::mutex> l(_fqm);
    if (blk.raw && _fq.size() >= most_queued(blk)) {
      // The GPU is behind: all that waits goes at once, one gap, and what follows is whole again. (One block at a time
      // left a gap before every block, and a feed still looking for its signal, as six do when all start together, never had
      // the 8 ms in one piece that it takes.)
      for (FBlock &f : _fq) recycle(f), _fdropped++;
      _fq.clear();
      blk.hole = true;
      _gpu_behind++;
    }
    if (_fq.size() >= most_queued(blk)) {  // the front end is behind: drop the oldest block (it re-locks), never wait
      recycle(_fq.front());
      _fq.pop_front();
      _fdropped++;
      if (!_fq.empty()) _fq.front().hole = true;  // samples are missing before it
      else blk.hole = true;
    }
    blk.ts[2] = Clock::now();
    _fq.push_back(std::move(blk));
  }
  _fqcv.notify_one();
}

void Radio::recycle(FBlock &f) {
  if (f.y.capacity() && _fpool.size() < 2 * kFrontEndQueue) _fpool.push_back(std::move(f.y));
  if (f.y_b.capacity() && _fpool.size() < 2 * kFrontEndQueue) _fpool.push_back(std::move(f.y_b));
  for (auto *r : {&f.raw, &f.raw_b})
    if (*r && _rawpool.size() < 16) _rawpool.push_back(std::move(*r));
}

// Antenna B's half of handle_watch: each block's bank of B through the delay and B's resampler, then the block to
// the front end's queue. A's resampler and this one are built for the same watch and see the same banks, so the two
// halves of a block come out the same length.
void Radio::resample_b_loop() {
  boost_thread("dsp b");
  std::unique_ptr<hdz::Resampler> rs;
  hdz::AntennaPrep prep;
  uint64_t watch = 0;
  std::unique_lock<std::mutex> l(_bm);
  for (;;) {
    _bcv.wait(l, [&] { return !_bq.empty() || _b_quit; });
    if (_bq.empty()) return;
    FBlock blk = std::move(_bq.front());
    _bq.pop_front();
    l.unlock();
    _bcv.notify_all();  // room for the DSP thread
    const auto t0 = Clock::now();
    if (!rs || blk.watch != watch) {
      rs = std::make_unique<hdz::Resampler>(blk.shift, blk.band);
      prep = hdz::AntennaPrep();
      watch = blk.watch;
    }
    {
      std::lock_guard<std::mutex> f(_fqm);
      if (!_fpool.empty()) {
        blk.y_b = std::move(_fpool.back());
        _fpool.pop_back();
      }
    }
    const size_t pairs = blk.iq_b.size() / 2;
    prep.process(blk.iq_b.data(), pairs);
    blk.y_b.resize(rs->capacity(pairs));
    rs->process(blk.iq_b.data(), pairs, blk.y_b.data());
    blk.y_b.resize(blk.y.size());  // (the same count by construction; the front end reads this many of both)
    std::vector<int16_t> iq_b = std::move(blk.iq_b);
    queue_block(blk);
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    const double cpu = thread_cpu_s();
    l.lock();
    _bpool.push_back(std::move(iq_b));
    _b_busy_s += s, _b_cpu_s = cpu;
  }
}

void Radio::gain_bank(const Bank &b) {
  // a stretch the gain follows is of banks the chip took at the gain in use alone (the stamp: 0.95 dB steps)
  _lv_off |= !(b.gain_db >= 0 && std::fabs(b.gain_db - _agc.gain()) < 1);
  // shortcut: every 16th sample and no DC removal (the chip's DC is ~2.4 of 2048, far under kLow)
  for (size_t i = 0; i + 1 < _hiq.size(); i += 32) {
    const double a = _hiq[i] / 16.0, q = _hiq[i + 1] / 16.0;
    _lv_power += a * a + q * q;
  }
  if (_two || _best)
    for (size_t i = 0; i + 1 < _hiq_b.size(); i += 32) {
      const double a = _hiq_b[i] / 16.0, q = _hiq_b[i + 1] / 16.0;
      _lv_power_b += a * a + q * q;
    }
  if (++_lv_banks < kGainBanks) return;
  // two antennas share the gain: it follows the stronger one, or that one would be pushed into overload
  const double n = kGainBanks * (_hiq.size() / 32), rms_a = std::sqrt(_lv_power / n), rms_b = std::sqrt(_lv_power_b / n);
  const double rms = std::max(rms_a, rms_b);
  _lv_power = _lv_power_b = 0;
  _lv_banks = 0;
  const bool off = _lv_off;
  _lv_off = false;
  bool follow;
  {
    std::lock_guard<std::mutex> l(_m);
    _level_rms = rms, _level_a = rms_a, _level_b = rms_b;
    follow = _gain_db >= kGainAuto && _gain_max > 0 && !off;
  }
  if (!follow) return;
  const double before = _agc.gain(), g = _agc.update(rms);
  if (g == before) return;
  // the gain alone: the stream applies it while it runs (wifi-sdr FINDINGS "Gain changes while streaming")
  wsdr::RxSettings s = _rx->settings();
  s.gain_db = g;
  _rx->set(s);
  KP_LOGD("gain: level %.0f, %.0f -> %.0f dB", rms, before, g);
  std::lock_guard<std::mutex> l(_m);
  _gain_now = g;
}

void Radio::frontend_loop() {
  boost_thread("front end");
  // One core faster than the rest (a phone's X925, the only one with margin for the front end: dsp/hdz/README.md):
  // the front end stays on it while the phone lets that core run at its full clock (PinRule, cores.h). Cores alike (a
  // Quest 3S): the scheduler's choice. Pinned to one of four there, the thread stood still for milliseconds whenever
  // that core was given to something else.
  bool alone = false;
  long top_khz = -1;
  const int fastest = fastest_core(&alone, &top_khz);
  PinRule rule;
  int core = -2;  // where it is kept: -1 nowhere, -2 not decided yet
  std::shared_ptr<hdz::FrontEnd> fe;  // shared with the batches the equalizer thread still holds
  std::unique_ptr<hdz2::FrontEnd> newer;  // ... or the newer decoder's, of which this thread does all
  uint64_t watch = 0;
  double busy = 0;
  int64_t t0 = now_ms(), t_pin = t0;
  auto t_prev = Clock::now();  // the block before: when it was taken, the cpu time then
  double cpu_prev = thread_cpu_s(), cpu_t0 = cpu_prev;
  bool deep = false;  // the queue is half full and that was logged
  int holes = 0;  // batches still to drop the frame in progress for: a hole's symbols may come a batch late
  while (!_stop) {
    FBlock blk;
    bool have = false;
    size_t depth = 0;
    {
      std::unique_lock<std::mutex> l(_fqm);
      _fqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_fq.empty() || _stop; });
      if (!_fq.empty()) {
        blk = std::move(_fq.front());
        _fq.pop_front();
        have = true;
        depth = _fq.size();
      }
    }
    if (!have && (fe || newer)) {  // 200 ms without samples: not watching (or the stream stalled): drop the old status
      fe.reset(), newer.reset();
      _fe_locked = false, _fe_reading = 0;
      std::lock_guard<std::mutex> l(_m);
      _vstat = {};
    }
    if (have && blk.watch == _watch_id) {
      const auto ta = Clock::now();
      // A stall, for reading after a flight: a block 20 ms after the one before (they come every 0.2 ms), or the queue
      // half full. Long with the cpu = a slow path here; long without = this thread did not run (queue deep) or no
      // samples came (queue empty); deep without a long block = every block slow (see the load).
      const double gap = std::chrono::duration<double>(ta - t_prev).count(), cpu = thread_cpu_s();
      const bool was_deep = deep;
      const size_t most = most_queued(blk);
      deep = depth >= std::max<size_t>(1, deep ? most / 8 : most / 2);
      if ((fe || newer) && blk.watch == watch && (gap >= 0.020 || (deep && !was_deep)))
        KP_LOGW("stall: front end: %.1f ms since the block before, %.1f ms of it on the cpu, queue %zu of %zu, busy "
                "%.0f of the last %lld ms, dropped front end %llu",
                gap * 1e3, (cpu - cpu_prev) * 1e3, depth, most, busy * 1e3, (long long)(now_ms() - t0),
                (unsigned long long)_fdropped.load());
      t_prev = ta;
      cpu_prev = cpu;
      if (blk.newer) {
        fe.reset();
        if (!newer || blk.watch != watch) {
          const bool two = blk.raw ? blk.raw_b != nullptr : !blk.iq_b.empty();
          newer = std::make_unique<hdz2::FrontEnd>(blk.shift, two ? 2 : 1, blk.band == hdz::Band::Narrow ? hdz2::Band::Narrow : hdz2::Band::Wide,
                                                   _filters_dc ? hdz2::kDcCornerHz : 0);
          newer->set_doubt(true);
          watch = blk.watch;
        }
        run_newer(*newer, blk);
        busy += std::chrono::duration<double>(Clock::now() - ta).count();
      } else if (newer.reset(); !fe || blk.watch != watch) {
        const int n_ants = blk.raw ? (blk.raw_b ? 2 : 1) : (blk.y_b.empty() ? 1 : 2);
        fe = std::make_shared<hdz::FrontEnd>(blk.shift, kAvgCycles, n_ants, blk.band);
        fe->set_doubt(true);  // the cells' doubts, for hiding blocks received badly (the decode thread's HideState)
        watch = blk.watch;
      }
      if (blk.newer) {  // (done)
      } else if (blk.raw) {
        fe->set_strips(_strips ? _hdz_rows.load() : 0);
        fe->set_doubt(_hide_blocks);
        if (blk.hole) fe->equalize_hole();
        _eq_ts = blk.ts;
        _eq_ts[3] = Clock::now();
        _eq_watch = blk.watch;
        // What has come meanwhile goes with it, up to a normal batch: with low latency's small ones the GPU would spend its
        // time on starting them (six feeds did not keep up).
        std::array<FBlock, 4> more;
        std::array<hdz::IqPart, 5> parts;
        size_t n = 0, pairs = 0;
        const auto part = [&](const FBlock &f) {
          parts[n++] = {f.raw->data(), f.raw_b ? f.raw_b->data() : nullptr, f.raw->size() / 2};
          pairs += f.raw->size() / 2;
        };
        part(blk);
        {
          std::lock_guard<std::mutex> l(_fqm);
          while (n < parts.size() && !_fq.empty() && _fq.front().raw && _fq.front().watch == blk.watch && !_fq.front().hole &&
                 pairs + _fq.front().raw->size() / 2 <= size_t(kRawBanks) * 8192) {
            more[n - 1] = std::move(_fq.front());
            _fq.pop_front();
            part(more[n - 1]);
          }
        }
        if (!fe->push_gpu_parts(parts.data(), n, _on_cells))
          for (size_t i = 0; i < n; i++) fe->push(parts[i].a, parts[i].pairs, _on_cells, parts[i].b);
        {
          const hdz::Status st = fe->status();
          _fe_locked = st.locked, _fe_reading = st.ant_snr_db[0];
        }
        {
          const hdz::Osd &o = fe->osd();
          std::lock_guard<std::mutex> l(_m);
          if (blk.watch == _watch_id && (o.serial != _osd.serial || o.packets != _osd.packets)) {
            if (o.serial != _osd.serial) _osd_gen++;
            _osd = o;
          }
        }
        busy += std::chrono::duration<double>(Clock::now() - ta).count();
        std::lock_guard<std::mutex> l(_fqm);
        recycle(blk);
        for (FBlock &f : more)
          if (f.raw) recycle(f);
      } else {
        std::vector<hdz::EqIn> syms;
        {
          std::lock_guard<std::mutex> l(_eqm);
          if (!_epool.empty()) {
            syms = std::move(_epool.back());
            _epool.pop_back();
          }
        }
        syms.clear();
        fe->push_sync(blk.y.data(), blk.y.size(), syms, blk.y_b.empty() ? nullptr : blk.y_b.data());
        if (blk.hole) holes = 2;  // this block's batch and the next: the zeros' symbols may come out with either
        {  // for Best's selector on the DSP thread: is the antenna in use weak?
          const hdz::Status st = fe->status();
          _fe_locked = st.locked, _fe_reading = st.ant_snr_db[0];
        }
        busy += std::chrono::duration<double>(Clock::now() - ta).count();
        {
          std::lock_guard<std::mutex> l(_eqm);
          if (syms.empty()) {
            _epool.push_back(std::move(syms));
          } else {
            if (_eq.size() >= kEqQueue) {  // the equalizer is behind: drop the oldest batch, never wait
              _epool.push_back(std::move(_eq.front().syms));
              _eq.pop_front();
              _edropped++;
              _eq.front().gap = true;  // the batch after the drop
            }
            blk.ts[3] = Clock::now();
            _eq.push_back(EBatch{fe, std::move(syms), watch, false, blk.ts, holes > 0});
            if (holes > 0) holes--;
          }
        }
        _eqcv.notify_one();
        std::lock_guard<std::mutex> l(_fqm);
        recycle(blk);
      }
    }
    const int64_t t = now_ms();
    if (t - t_pin >= 100) {  // Android resets the affinity as often as every second (vivo X200 Pro): check often
      t_pin = t;
      const int mode = _pin;
      // the clock the core may run at now, read only where the rule goes by it (a file read, ten times a second)
      const long allowed = mode < 0 && alone && top_khz > 0 ? allowed_khz(fastest) : -1;
      rule = rule.after(mode, alone, allowed > 0 ? double(allowed) / top_khz : 1);
      const int want = rule.pinned ? fastest : -1;
      if (want != core) {
        if (allowed > 0 && (core != -2 || !rule.pinned))
          KP_LOGI("radio: front end thread %s cpu%d: the core may run at %.2f of its %.2f GHz",
                  rule.pinned ? "back on" : core == -2 ? "kept off" : "let off", fastest, allowed / 1e6, top_khz / 1e6);
        core = want;
        if (core < 0) any_core(), KP_LOGI("radio: front end thread not pinned");
        else KP_LOGI("radio: front end thread pinned to cpu%d: %s", core, keep_on_core(core) ? "ok" : "not pinned");
      } else if (keep_on_core(core) && _repins++ == 0) {
        KP_LOGW("radio: front end thread moved off cpu%d by Android: re-pinned (counted in status)", core);
      }
    }
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      if (fe && watch == _watch_id) _vstat = fe->status();
      if (newer && watch == _watch_id) _vstat = status_of(newer->status());
      _fload = busy / ((t - t0) / 1000.0);
      _fcpu = (cpu_prev - cpu_t0) / ((t - t0) / 1000.0);
      cpu_t0 = cpu_prev;
      busy = 0;
      t0 = t;
    }
  }
}

void Radio::equalize_loop() {
  boost_thread("equalizer");
  double busy = 0;
  uint64_t link_packets = 0;  // of the front end whose data link _osd holds
  const void *link_fe = nullptr;
  std::vector<std::vector<hdz::EqIn>> done;  // batches the front end's equalizer side gave back
  int64_t t0 = now_ms();
  double cpu_t0 = thread_cpu_s();
  while (!_stop) {
    EBatch b;
    {
      std::unique_lock<std::mutex> l(_eqm);
      _eqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_eq.empty() || _stop; });
      if (!_eq.empty()) {
        b = std::move(_eq.front());
        _eq.pop_front();
      }
    }
    if (b.fe && b.watch == _watch_id) {
      const auto ta = Clock::now();
      if (b.gap) b.fe->equalize_gap();  // symbols are missing: as an unlock, the frame in progress is dropped and the next start awaited
      else if (b.hole) b.fe->equalize_hole();  // symbols from zeros: the frame in progress would be garbage from here
      done.clear();
      _eq_ts = b.ts;
      _eq_watch = b.watch;
      b.fe->set_strips(_strips ? _hdz_rows.load() : 0);
      b.fe->set_doubt(_hide_blocks);  // Hide broken blocks off: no doubts worked out (a fifth of the equalizer)
      b.fe->equalize(std::move(b.syms), _on_cells, done);  // (it keeps the batch a few rounds: hdz::EqIn)
      if (const hdz::Osd &o = b.fe->osd(); o.packets != link_packets || b.fe.get() != link_fe) {
        std::lock_guard<std::mutex> l(_m);
        if (b.watch != _watch_id) continue;
        if (o.serial != _osd.serial || b.fe.get() != link_fe) _osd_gen++;
        _osd = o, link_packets = o.packets, link_fe = b.fe.get();
      }
      busy += std::chrono::duration<double>(Clock::now() - ta).count();
      b.fe.reset();
      std::lock_guard<std::mutex> l(_eqm);
      for (auto &v : done)
        if (_epool.size() < kEqQueue) _epool.push_back(std::move(v));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      const double cpu = thread_cpu_s();
      _eload = busy / ((t - t0) / 1000.0);
      _ecpu = (cpu - cpu_t0) / ((t - t0) / 1000.0);
      cpu_t0 = cpu;
      busy = 0;
      t0 = t;
    }
  }
}

void Radio::on_cells(const uint8_t *cells, size_t n, const hdz::Mode &mode, int row0, int row1) {
  if (row0 == 0) {  // a picture begins (a strip after its first goes with it)
    const int most = _max_fps;
    const uint32_t every = most > 0 ? uint32_t(std::max(1L, std::lround(mode.fps() / most))) : 1;
    _fps_keep = ++_fps_n >= every;
    if (_fps_keep) _fps_n = 0;
  }
  if (!_fps_keep) return;
  std::vector<uint8_t> v;
  {
    std::lock_guard<std::mutex> l(_hdqm);
    if (!_hdpool.empty()) {
      v = std::move(_hdpool.back());
      _hdpool.pop_back();
    }
  }
  v.assign(cells, cells + n);  // these rows' own cells, from row0's first (frontend.h FrameFn)
  {
    std::lock_guard<std::mutex> l(_hdqm);
    size_t rows = 0;
    for (const HFrame &h : _hdq) rows += h.row1 - h.row0;
    if (rows >= kDecodeQueue * size_t(mode.rows)) {  // the decoder is behind: drop the oldest frame (or strip), never wait
      _hdpool.push_back(std::move(_hdq.front().cells));
      _hdq.pop_front();
      _ddropped++;
    }
    Stamps ts = _eq_ts;  // of the batch whose symbols completed these rows
    ts[4] = Clock::now();
    _hdq.push_back(HFrame{std::move(v), ts, _eq_watch, &mode, row0, row1, _cells_newer});
  }
  _hdqcv.notify_one();
}

void Radio::decode_hdz_loop() {
  boost_thread("decode");
  std::vector<uint8_t> rgbx(size_t(hdz::MAX_W) * hdz::MAX_H * 4);  // the picture, its mode's size (the largest: 1080p30's)
  // Two threads decode each frame: this one and a helper each take the next picture row not yet taken, so the
  // split follows whichever core is faster at the moment and a helper that wakes late costs nothing (whole frames
  // kept one Quest 3S core at 1.65 GHz 82-88 % busy).
  std::mutex hm;
  std::condition_variable hcv;
  const std::vector<uint8_t> *job = nullptr;  // under hm: a frame the helper has not joined yet
  bool helping = false, quit = false;         // under hm
  std::atomic<int> next_row{0}, end_row{0};  // of the rows in hand (counted from their first): the next not taken, and their end
  const hdz::Mode *mode = nullptr, *rendered_mode = nullptr;
  uint8_t *out = nullptr;  // where the rows in hand go: their first line in rgbx (set with `mode` before the helper is told)
  uint64_t rendered_watch = 0;
  // Blocks received badly keep the picture before for a frame or two instead of flashing (dsp/hdz/blocks.h Hide; on
  // as in fpvDROID, where it costs 3 to 7 % of the decode). On unless the Hide broken blocks setting is off
  // (Radio::set_hide_blocks).
  hdz::HideState hidden;
  hdz::Hide hide{};  // the rows in hand's (set with `mode`)
  const hdz::Hide *use_hide = &hide;  // the rows in hand's: &hide, or nullptr with hiding off
  bool hiding = true;                 // the last frame was decoded with the Hide
  std::vector<uint32_t> coded;  // set_coded: the rows in hand
  bool was_coded = false;
  hdz::cuda::BlockDecoder gpu_dec;
  const bool use_gpu_dec = hdz::cuda::available(hdz::cuda::kStageBlocks) && gpu_dec.init();
  // ... and the newer decoder's
  const hdz2::Mode *newer = nullptr;  // the rows in hand's (null: the first decoder's)
  hdz2::HideState newer_hidden;
  hdz2::Hide newer_hide{};
  hdz2::HideCount newer_count;
  hdz2::cuda::BlockDecoder newer_gpu;
  const auto rows = [&](const std::vector<uint8_t> &cells) {
    if (newer) {
      for (int r; (r = next_row.fetch_add(hdz2::kHideRows)) < end_row;)
        hdz2::decode_rows(*newer, cells.data(), cells.size(), out, r, std::min(r + hdz2::kHideRows, end_row.load()), nullptr, &newer_hide);
      return;
    }
    for (int r; (r = next_row.fetch_add(1)) < end_row;)
      hdz::decode_rows(*mode, cells.data(), cells.size(), out, r, r + 1, nullptr, use_hide);
  };
  std::thread helper([&] {
    boost_thread("decode helper");
    std::unique_lock<std::mutex> l(hm);
    for (;;) {
      hcv.wait(l, [&] { return job || quit; });
      if (!job) return;
      const std::vector<uint8_t> *cells = job;
      job = nullptr, helping = true;
      l.unlock();
      rows(*cells);
      l.lock();
      helping = false;
      hcv.notify_all();
    }
  });
  double busy = 0, cpu_t0 = thread_cpu_s();
  int64_t t0 = now_ms();
  uint64_t decoded_at_last = _decoded, dropped_at_last = 0;
  PictureGrade grade(kPoorDamaged, kOkDamaged);  // the damaged share of each frame, and the frames the front end lost
  double lat_sum[7] = {};  // this second's frames (or strips): usb_q, resample, front_end, equalize, decode_q, decode, frame
  int lat_n = 0;
  while (!_stop) {
    std::vector<uint8_t> cells;
    Stamps ts;
    uint64_t watch = 0;
    int row0 = 0, row1 = 0;
    {
      std::unique_lock<std::mutex> l(_hdqm);
      _hdqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_hdq.empty() || _stop; });
      if (!_hdq.empty()) {
        cells = std::move(_hdq.front().cells);
        ts = _hdq.front().ts;
        watch = _hdq.front().watch;
        mode = _hdq.front().mode, newer = _hdq.front().newer;
        row0 = _hdq.front().row0, row1 = _hdq.front().row1;
        _hdq.pop_front();
      }
    }
    if (!cells.empty() && watch == _watch_id) {
      const auto ta = Clock::now();
      // Renderers may copy the whole buffer on a resize, even for the first strip.
      // (and a VTX that changed mode: the picture before is of another size)
      const bool first = watch != rendered_watch || mode != rendered_mode;
      if (first) {
        std::fill(rgbx.begin(), rgbx.end(), 0), hidden.clear();  // (nothing before to keep)
        newer_hidden.clear(), newer_gpu.clear();
        if (newer && newer_gpu.picture()) std::memset(newer_gpu.picture(), 0, size_t(mode->w) * mode->h * 4);
        if (use_gpu_dec) {
          if (uint8_t *pin = gpu_dec.pinned_frame_buffer()) std::memset(pin, 0, size_t(mode->w) * mode->h * 4);
          gpu_dec.clear_hide();
        }
      }
      if (watch != rendered_watch) grade.reset(), _picture_poor = false, dropped_at_last = 0;
      out = rgbx.data() + size_t(row0) * 8 * mode->w * 4;
      if (const bool h = _hide_blocks; h != hiding) {
        if (h) {
          hidden.clear();  // its memory is of a picture long gone (blocks.h HideState::clear)
          if (use_gpu_dec) gpu_dec.clear_hide();
        }
        hiding = h;
      }
      // (the Hide's memory is the GPU's for pixels, the CPU's for coded pictures: neither knows what the other showed)
      const bool as_coded = _coded;
      if (as_coded != was_coded) {
        hidden.clear();
        if (use_gpu_dec) gpu_dec.clear_hide();
        was_coded = as_coded;  // (the newer decoder's memory is the same for both)
      }
      const uint8_t *newer_px = nullptr;  // the newer decoder's picture, where the GPU drew it
      bool newer_done = false;
      if (newer) {
        if (row0 == 0) newer_count.blocks = newer_count.bad = 0;
        if (as_coded) coded.resize(size_t(hdz::MAX_ROWS) * hdz::kMaxUnits * hdz::kBlockWords);
        if (use_gpu_dec && newer_gpu.init()) {
          if (as_coded) newer_done = newer_gpu.pack(*newer, cells.data(), cells.size(), coded.data(), row0, row1, true, &newer_count);
          else newer_done = (newer_px = newer_gpu.decode(*newer, cells.data(), cells.size(), row0, row1, true, &newer_count));
        }
        if (!newer_done) newer_hide = newer_hidden.from(*newer, row0, row1), newer_hide.count = &newer_count;
      } else if (as_coded) {
        hide = hidden.from(*mode, row0);
        coded.resize(size_t(hdz::MAX_ROWS) * hdz::kMaxUnits * hdz::kBlockWords);
        hdz::block_rows(*mode, cells.data(), cells.size(), coded.data(), 0, row1 - row0, hiding ? &hide : nullptr);
      }
      const uint8_t *frame_ptr = as_coded ? nullptr : rgbx.data();
      float frame_damaged = -1.f;
      bool decoded_gpu = false;
      if (newer_px) frame_ptr = newer_px;
      if (use_gpu_dec && !as_coded && !newer) {
        const bool want_dmg = hiding && row1 == mode->rows;
        if (const uint8_t *px = gpu_dec.decode_rows_pinned(*mode, cells.data(), cells.size(), 0, row1 - row0, hiding,
                                                           row0, hdz::kHideLimit, hdz::kHideColour,
                                                           want_dmg ? &frame_damaged : nullptr)) {
          frame_ptr = px;
          decoded_gpu = true;
        }
      }
      if (newer ? !newer_done : !decoded_gpu && !as_coded) {
        if (!newer) hide = hidden.from(*mode, row0);
        use_hide = hiding ? &hide : nullptr;
        next_row = 0, end_row = row1 - row0;
        if (row1 - row0 > kHdzStripRows) {  // (a strip of that size is a ninth of the work: not worth waking the helper for)
          {
            std::lock_guard<std::mutex> l(hm);
            job = &cells;
          }
          hcv.notify_all();
        }
        rows(cells);
        {
          std::unique_lock<std::mutex> l(hm);
          job = nullptr;  // if the helper never woke, this thread did every row
          hcv.wait(l, [&] { return !helping; });
        }
        // (coded: the cells each block is shown from are what the newer decoder's Hide remembers, laid out as they came)
        if (newer && as_coded)
          hdz::block_rows(*mode, newer_hide.shown, size_t(row1 - row0) * mode->row_cells(), coded.data(), 0, row1 - row0, nullptr);
      }
      if (watch != _watch_id || _live != static_cast<int>(Kind::Hdz)) continue;
      rendered_watch = watch, rendered_mode = mode;
      Frame shown{frame_ptr, mode->w, mode->h, nullptr, 8 * row0, std::min(8 * row1, mode->h)};
      if (as_coded) {
        shown.blocks = coded.data(), shown.units = mode->units;
        shown.luma_cells = mode->unit.luma, shown.chroma_cells = mode->unit.chroma;
      }
      _frames(shown);
      if (row1 == mode->rows) {  // a frame is done: with its last strip
        _decoded++;
        _last_frame_ms = now_ms();
        const float dmg = newer ? float(newer_count.bad) / float(std::max<uint64_t>(1, newer_count.blocks))
                          : decoded_gpu ? (hiding ? frame_damaged : 0.f) : hidden.damaged_share(*mode);
        grade.add(dmg, 1, _last_frame_ms), _picture_poor = grade.poor();
      }
      const auto tb = Clock::now();
      for (int i = 0; i < 4; i++) lat_sum[i] += ms_between(ts[i], ts[i + 1]);
      lat_sum[4] += ms_between(ts[4], ta);
      lat_sum[5] += ms_between(ta, tb);
      lat_sum[6] += rows_age_ms(row1 - row0, *mode, newer);
      lat_n++;
      busy += std::chrono::duration<double>(tb - ta).count();
      std::lock_guard<std::mutex> l(_hdqm);
      if (_hdpool.size() < 2 * kDecodeQueue) _hdpool.push_back(std::move(cells));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      const uint64_t d = _decoded;
      std::lock_guard<std::mutex> l(_m);
      _hfps = static_cast<float>((d - decoded_at_last) * 1000.0 / (t - t0));
      decoded_at_last = d;
      // frames the front end began and lost count as wholly damaged (_vstat is a second old at most): of the channel
      // shown, and in a second with a picture (without one it is lost: the grade forgets, picture_grade.h)
      if (rendered_watch == _watch_id && _hfps > 0 && _vstat.dropped > dropped_at_last)
        grade.add(1.f, double(_vstat.dropped - dropped_at_last), t), _picture_poor = grade.poor();
      dropped_at_last = _vstat.dropped;
      for (int i = 0; i < 7; i++) _hlat[i] = lat_n ? static_cast<float>(lat_sum[i] / lat_n) : 0, lat_sum[i] = 0;
      lat_n = 0;
      const double cpu = thread_cpu_s();
      _hdload = busy / ((t - t0) / 1000.0);
      _hdcpu = (cpu - cpu_t0) / ((t - t0) / 1000.0);
      cpu_t0 = cpu;
      busy = 0;
      t0 = t;
    }
  }
  {
    std::lock_guard<std::mutex> l(hm);
    quit = true;
  }
  hcv.notify_all();
  helper.join();
}

void Radio::scan_hdz(Bank &b) {
  const double req = _plan[_step].hz;
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != kFs) return;
  if (_settle < 0) {
    _settle = kSettleBanks;
    _hcap.clear();
  }
  if (_settle > 0) {
    _settle--;
    _cap_last_seq = b.seq;
    return;
  }
  if (!_hcap.empty() && b.seq != _cap_last_seq + 1) _hcap.clear();  // a gap: start the capture over
  _cap_last_seq = b.seq;
  _cap_centre = b.centre_hz;
  _cap_shift = b.shift_hz;
  const size_t need = 2 * static_cast<size_t>(kScanCapture * kFs);
  unpack16(b.data, _hiq);
  _hcap.insert(_hcap.end(), _hiq.begin(), _hiq.begin() + std::min(_hiq.size(), need - _hcap.size()));
  if (_hcap.size() >= need) scan_hdz_done();
}

void Radio::scan_hdz_done() {
  const ScanStep ch = scan_next();
  const auto check = [&](hdz::Band band) {
    hdz::FrontEnd fe(_cap_shift, kAvgCycles, 1, band);
    fe.push(_hcap.data(), _hcap.size() / 2, [](const uint8_t *, size_t, const hdz::Mode &, int, int) {});
    return fe.status();
  };
  hdz::Status st = check(hdz::Band::Wide);
  if (!st.locked) st = check(hdz::Band::Narrow);  // 540p60
  KP_LOGI("scan: %s %.0f MHz centre %.1f -> %s evm %.1f dB", ch.name, ch.hz / 1e6, _cap_centre / 1e6,
          st.locked ? "HDZERO" : "no lock", st.evm_db);
  _hcap.clear();
  std::vector<Pilot> found;
  if (st.locked) {
    Pilot pl;
    pl.kind = Kind::Hdz;
    pl.hz = ch.hz;
    pl.name = ch.name;
    pl.std_name = "HDZero";
    pl.evm_db = static_cast<float>(st.evm_db);
    pl.seen_ms = now_ms();
    found.push_back(pl);
  }
  scan_found(found);
}

uint32_t Radio::osd(hdz::Osd &out) {
  std::lock_guard<std::mutex> l(_m);
  out = _osd;
  return _osd_gen;
}

void Radio::log_status_hdz() {
  KP_LOGI("status: watch %.1f MHz, antennas %d%s, cpu resample %.0f%% resample b %.0f%% front end %.0f%% equalize %.0f%% decode %.0f%%, dropped "
          "usb %llu front end %llu equalize %llu decode %llu, restarts %llu, dropped banks %llu, reopens %llu, gain retries %u, re-pins %llu, %s carrier %.0f Hz "
          "clock %.1f ppm evm %.1f dB, frames %llu dropped %llu, fps %.0f, gain %.0f dB level %.0f (a %.0f b %.0f), cpu time: "
          "resample %.0f%% b %.0f%% front end %.0f%% equalize %.0f%% decode %.0f%%, usb gaps 2/5/8 ms: %llu/%llu/%llu, "
          "latency usb queue %.1f resample %.1f front end %.1f equalize %.1f decode queue %.1f decode %.1f frame %.1f "
          "display %.1f screen %.1f = %.1f ms",
          _watch_hz / 1e6, _ants.load(), _ant_active < 0 ? "" : _ant_active ? " (best, receiving B)" : " (best, receiving A)",
          _load * 100, _load_b * 100, _fload * 100, _eload * 100, _hdload * 100,
          (unsigned long long)_dropped.load(), (unsigned long long)_fdropped.load(),
          (unsigned long long)_edropped.load(), (unsigned long long)_ddropped.load(),
          (unsigned long long)(_rx ? _rx->status().restarts : 0), (unsigned long long)(_rx ? _rx->status().drops : 0),
          (unsigned long long)_reopens.load(), _rx ? _rx->status().gain_retries : 0u, (unsigned long long)_repins.load(),
          _vstat.locked ? "locked" : "searching", _vstat.carrier_hz, _vstat.clock_ppm, _vstat.evm_db,
          (unsigned long long)_vstat.frames, (unsigned long long)_vstat.dropped, _hfps, _gain_now, _level_rms, _level_a, _level_b,
          _cpu * 100, _cpu_b * 100, _fcpu * 100, _ecpu * 100, _hdcpu * 100, (unsigned long long)_usb_gaps[0].load(),
          (unsigned long long)_usb_gaps[1].load(), (unsigned long long)_usb_gaps[2].load(), _hlat[0], _hlat[1], _hlat[2],
          _hlat[3], _hlat[4], _hlat[5], _hlat[6], _display_ms.load(), _screen_ms.load(), now_hdz().latency_ms);
}

Radio::WatchNow Radio::now_hdz() {
  WatchNow w;
  // the front end's lock is its timing alone: on a transmitter a channel away it comes and goes with no frame
  // ever decoded. Here locked is a picture: frames in the last second too.
  w.locked = _vstat.locked && _hfps > 0;
  w.fps = _hfps;
  w.bars = w.locked ? evm_bars(static_cast<float>(_vstat.evm_db)) : 0;
  w.load = std::max({_load, _load_b, _fload, _eload, _hdload});
  w.latency_ms = 0;
  w.poor = w.locked && _picture_poor;
  if (_hlat[6] > 0) {
    for (float v : _hlat) w.latency_ms += v;
    w.latency_ms += _display_ms + _screen_ms;
  }
  return w;
}

void Radio::status_hdz(std::ostream &o) {
  // The VTX's mode: as the front end settled it from the frames, or the one its status packet names that the decoder
  // does not take (then no frame comes: hdz_decoded false, and the apps say which mode it is). The picture's shape as
  // the goggles would show it (mode.h picture_aspect); null while not known.
  const hdz::StatusMode *const not_taken = hdz::undecoded_mode(_osd);
  const char *const aspect = hdz::picture_aspect(*_vstat.mode, _osd);
  o << ",\"hdz_format\":\"" << (not_taken ? not_taken->name : _vstat.mode->name) << "\",\"hdz_decoded\":" << (not_taken ? "false" : "true")
    << ",\"hdz_decoder\":\"" << (_want_newer ? "fpvdroid" : "open58") << "\",\"hdz_band\":" << hdz::msps(_band.load()) << ",\"hdz_auto\":true,\"aspect\":";
  if (aspect) o << "\"" << aspect << "\"";
  else o << "null";
  o << ",\"fe_dropped\":" << _fdropped.load() << ",\"eq_dropped\":" << _edropped.load() << ",\"repins\":" << _repins.load()
    << ",\"resample_b\":" << _load_b << ",\"level_a\":" << _level_a << ",\"level_b\":" << _level_b
    << ",\"fe_load\":" << _fload << ",\"eq_load\":" << _eload << ",\"decode_load\":" << _hdload
    << ",\"level\":" << _level_rms;
  if (_mode == Mode::Watch && _hlat[6] > 0) {
    o << ",\"latency\":{\"usb_q\":" << _hlat[0] << ",\"resample\":" << _hlat[1] << ",\"front_end\":" << _hlat[2]
      << ",\"equalize\":" << _hlat[3] << ",\"decode_q\":" << _hlat[4] << ",\"decode\":" << _hlat[5]
      << ",\"frame\":" << _hlat[6] << ",\"display\":" << _display_ms.load();
    if (_screen_ms > 0) o << ",\"screen\":" << _screen_ms.load();
    o << ",\"total\":" << now_hdz().latency_ms << "}";
  }
  if (const int act = _ant_active; _mode == Mode::Watch && _vstat.ants > 0 && act >= 0) {
    // Best: the front end reads the antenna in use alone. The idle one's figure is an estimate: that reading
    // moved by the two levels' ratio (what the selector compares). None without a reading or a level (no nan).
    const double r = _vstat.ant_snr_db[0], lv[2] = {_level_a, _level_b};
    const double idle = r > 0 && lv[0] > 0 && lv[1] > 0 ? r + 20 * std::log10(lv[!act] / lv[act]) : 0;
    o << ",\"ant_snr_db\":[" << (act ? idle : r) << "," << (act ? r : idle) << "]";
  } else if (_mode == Mode::Watch && _vstat.ants > 0) {
    o << ",\"ant_snr_db\":[" << _vstat.ant_snr_db[0];
    if (_vstat.ants == 2) o << "," << _vstat.ant_snr_db[1];
    o << "]";
  }
  o << ",\"video\":{\"locked\":" << (_vstat.locked ? "true" : "false") << ",\"carrier_hz\":" << _vstat.carrier_hz
    << ",\"clock_ppm\":" << _vstat.clock_ppm << ",\"evm_db\":" << _vstat.evm_db << ",\"frames\":" << _vstat.frames
    << ",\"dropped\":" << _vstat.dropped << ",\"fps\":" << _hfps << ",\"frame_age_ms\":"
    << (_last_frame_ms < 0 ? -1 : now_ms() - _last_frame_ms) << "}";
  std::string fc;  // the flight controller's name as the VTX sends it ("BTFL"; ff ff ff ff without one): bytes off the air
  for (int i = 1; i < 5 && _osd.have_status; i++)
    if (_osd.status[i] > 0x20 && _osd.status[i] < 0x7f) fc += char(_osd.status[i]);
  o << ",\"link\":{\"packets\":" << _osd.packets << ",\"bad\":" << _osd.bad << ",\"fc\":\"" << fc
    << "\",\"format_code\":" << (_osd.have_status ? std::to_string(_osd.status[0]) : "null")
    << ",\"cols\":" << _osd.cols << ",\"rows\":" << _osd.rows << ",\"vtx_temp\":" << int(_osd.status[6]) << "}";
}

}  // namespace kp
