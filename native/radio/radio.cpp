// What both systems share: the adapter, the bank queue, the DSP thread's loop, the scan's steps, recording, status.
#include "radio.h"

#include <cstdlib>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <sstream>
#include <stdexcept>

#include "log.h"
#include "receiver.h"
#include "rx_backend.h"
#include "stream88xx.h"
#include "stream_cu.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace kp {

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

#ifdef _WIN32
double thread_cpu_s() {
  FILETIME c, e, k, u;
  if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return 0;
  const auto s = [](const FILETIME &f) { return ((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
  return s(k) + s(u);
}

// nice -20..19 as Windows thread priorities: below 0 above normal, -10 or below highest, -15 or below (the usb
// stream) time critical, above 0 below normal. At highest the usb stream was level with the 7 DSP threads of every
// HDZero watch, and with two watches it waited for a core long enough to miss the chip's deadline.
void boost_thread(const char *what, int nice) {
  const int p = nice <= -15 ? THREAD_PRIORITY_TIME_CRITICAL : nice <= -10 ? THREAD_PRIORITY_HIGHEST : nice < 0 ? THREAD_PRIORITY_ABOVE_NORMAL
              : nice > 0 ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL;
  const bool ok = SetThreadPriority(GetCurrentThread(), p);
  // (its name for profilers and debuggers; looked up, as Windows has it only since 10)
  using Describe = HRESULT(WINAPI *)(HANDLE, PCWSTR);
  static const auto describe = reinterpret_cast<Describe>(
      reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
  if (describe) describe(GetCurrentThread(), std::wstring(what, what + std::strlen(what)).c_str());
  KP_LOGI("radio: %s thread %lu nice %d (priority %d): %s", what, GetCurrentThreadId(), nice, p, ok ? "ok" : "refused");
}
#else
double thread_cpu_s() {
  timespec ts{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

void boost_thread(const char *what, int nice) {
  const int tid = static_cast<int>(gettid());
  const int rc = setpriority(PRIO_PROCESS, tid, nice);
  KP_LOGI("radio: %s thread %d nice %d: %s", what, tid, nice, rc == 0 ? "ok" : "refused");
}
#endif

namespace {
constexpr double kStep = 20e6;  // analog scan: a hump up to ~13 MHz wide is fully inside some step's span
// The USB stream thread goes above the others: the chip gives up on a bank the host has not taken once the
// posted transfers are used up, while every queue after it holds far longer. With HDZero's two antennas on a
// Quest the threads here wait a fifth of their time for a core, and at equal priority the stream restarted 3-4
// times a minute.
constexpr int kUsbNice = -19;

std::string jstr(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}
}  // namespace

Radio::Radio(FrameSink frames) : _frames(std::move(frames)) {
#if KP_HDZ
  _on_cells = [this](const uint8_t *c, size_t n, const hdz::Mode &m, int row0, int row1) { on_cells(c, n, m, row0, row1); };
#endif
}

Radio::~Radio() { close(); }

bool Radio::is_open() const {
  std::lock_guard<std::mutex> l(_m);
  return _open;
}

bool Radio::superspeed() const {
  std::lock_guard<std::mutex> l(_m);
  return _superspeed;
}

void Radio::open(int fd, int bus, std::string port) {
  close();
  auto log = std::make_shared<Logger>();
  auto rx = make_rx_backend(log, fd, bus, port);
  wsdr::RxSettings s;
  s.freq = 5769e6;
#ifdef _WIN32
  s.rate_sel = 2;  // 20 MS/s until a watch or a scan asks: at 40 an idle adapter took USB time from the others on its hub
#else
  s.rate_sel = 1;  // 40 MS/s
#endif
  s.wide = true;
  s.agc = true;  // (the first tune sets the gain the system it is for wants)
#ifndef __EMSCRIPTEN__  // (WebUSB reads are queued from JavaScript; not tried there)
  // 31 ms of queued USB reads at 40 MS/s: on a loaded Quest 3S the stream thread is away > 8 ms a few times a
  // minute and the default 256 (10 ms) then missed the chip's deadline (2026-11-24)
  s.depth = 768;
#endif
  if (fd >= 0) KP_LOGI("radio: opening adapter (Android fd)");
  else if (bus >= 0 || !port.empty())
    KP_LOGI("radio: opening adapter (bus %d port %s)", bus, port.empty() ? "any" : port.c_str());
  else KP_LOGI("radio: opening adapter (bus scan)");
  rx->open(s, bus, port, fd);
  const auto caps = rx->caps();
  KP_LOGI("radio: %s%s, USB %s, fastest continuous rate %.1f MS/s", caps.chip.c_str(),
          caps.mac.empty() ? "" : (" (" + caps.mac + ")").c_str(), caps.superspeed ? "3" : "2",
          wsdr::Receiver::rate_of(caps.min_rate_sel) / 1e6);
  if (!caps.superspeed) {
    // 40 MS/s does not stream on USB 2; open at a rate it can, so the stream still comes up for diagnostics
    s.rate_sel = caps.min_rate_sel;
    rx->set(s);
  }
  {
    std::lock_guard<std::mutex> l(_m);
    _superspeed = caps.superspeed;
    _gain_max = caps.gain_max;
    _gain_now = -1;
    _paths = caps.paths;
    _scan_boost = rx->scan_boost_db();
    _analog_at_40 = rx->analog_at_40();
    _clean_centre = rx->clean_centre();
    _chip = caps.chip;
    _mac = caps.mac;
    _bus = bus;
    _port = std::move(port);
    _open = true;
    _mode = Mode::Idle;
    _mode_epoch++;
    _req_hz = s.freq;
    _req_rate = s.rate_sel;
    _fallback = false;
    _faults.clear();
    _dropped_at_watch = 0;
  }
  _repair.set_allowed(rx->filters_dc());
  _filters_dc = rx->filters_dc();
  _fd = fd;
  _reopens = 0;
  _banks = 0;
  _dropped = 0;
  _ddropped = 0;
  for (auto &g : _usb_gaps) g = 0;
  _stop = false;
  _rx = std::move(rx);
#if KP_HDZ
  start_hdz();
#endif
  _dsp = std::thread([this] { dsp_loop(); });
  _decoder = std::thread([this] { decode_analog_loop(); });
  start_stream();
}

void Radio::start_stream() {
  KP_LOGI("radio: stream start at %.0f MS/s (rate_sel %d)", wsdr::Receiver::rate_of(_rx->settings().rate_sel) / 1e6,
          _rx->settings().rate_sel);
  _rx->start([this](const uint8_t *b, size_t n, const wsdr::BankMeta &m) {
    // Banks wifi-sdr dropped just before this one (the host collected them too late: BankMeta::gap) go on as zeros,
    // so the decoders stay in step with the signal. More than kGapFill in a row (51 ms at 40 MS/s) are left out, as
    // banks the queue drops are: the decoders find the signal again.
    constexpr uint32_t kGapFill = 250;
    static const std::vector<uint8_t> zeros(wsdr::Stream8822b::kBankSamples * 8);
    if (m.gap && m.gap <= kGapFill)
      for (uint32_t g = m.gap; g && n <= zeros.size(); g--)
        on_bank(zeros.data(), n, m.seq - g, m.gen, m.fs, m.centre_hz, m.shift_hz + _beside, -1, true);
    // a stale bank (BankMeta::stale) partly holds an older bank and the chip's own words: zeros too, as for a gap
    // (the shift: the watched carrier from the chip's centre, which tune() may have put beside it. A bank still of
    // the tuning before fails the watches' check of centre + shift as it did, unless both asked the chip for the same
    // frequency, and then it is tuned as the new ones are.)
    const bool stale = m.stale && n <= zeros.size();
    on_bank(stale ? zeros.data() : b, n, m.seq, m.gen, m.fs, m.centre_hz, m.shift_hz + _beside,
            m.stale ? -1 : m.gain_db, stale);
  });
}

// On some USB 3 hosts (a Quest 3S; wifi-sdr FINDINGS, the C2H wedge) the chip's send path jams and no stream
// restart gets a packet out of it again: only a fresh bring-up does (about 1.6 s on the Quest). The receiver does
// this itself except with a granted fd (Android), which only its owner can open again.
bool Radio::reopen() {
  std::lock_guard<std::mutex> l(_rxm);
  if (_stop) return false;
  const auto t0 = now_ms();
  try {
    _rx->open(_rx->settings(), _bus, _port, _fd);
    start_stream();
  } catch (const std::exception &e) {
    KP_LOGE("radio: reopen failed: %s", e.what());
    return false;
  }
  _reopens++;
  KP_LOGI("radio: adapter reopened in %lld ms", (long long)(now_ms() - t0));
  return true;
}

void Radio::close() {
  _stop = true;
  _qcv.notify_all();
#if KP_HDZ
  _bcv.notify_all();  // (the DSP thread may be waiting for room in antenna B's queue)
#endif
  if (_rx) {
    std::lock_guard<std::mutex> l(_rxm);
    _rx->stop();
  }
  if (_dsp.joinable()) _dsp.join();
  _dqcv.notify_all();
  if (_decoder.joinable()) _decoder.join();
  {
    std::lock_guard<std::mutex> l(_dqm);
    _dq.clear();
  }
  _fe.reset();
#if KP_HDZ
  stop_hdz();
#endif
  for (FILE **f : {&_rec, &_rec_b})
    if (*f) std::fclose(*f), *f = nullptr;
  if (_rx) {
    _rx->close();
    _rx.reset();
    KP_LOGI("radio: closed");
  }
  std::lock_guard<std::mutex> l(_m);
  _open = false;
  _mode = Mode::Idle;
  std::lock_guard<std::mutex> q(_qm);
  _q.clear();
}

#if KP_HDZ
void unpack16_a(const uint8_t *words, int16_t *out, size_t n);  // watch_hdz.cpp
#endif

// Receiver stream thread: copy only.
void Radio::on_bank(const uint8_t *b, size_t n, uint64_t seq, uint32_t gen, double fs, double centre, double shift,
                    double gain_db, bool hole) {
  thread_local bool boosted = false;
  if (!boosted) {
    boosted = true;
    boost_thread("usb stream", kUsbNice);
  }
  // how long this thread went without a bank (they come every 0.2 ms): the chip's deadline is missed when it is
  // away for longer than the posted transfers last. Counted from 2, 5 and 8 ms; a restart's own gap is not.
  thread_local Clock::time_point last;
  thread_local uint32_t last_gen = ~0u;
  const auto t_now = Clock::now();
  if (gen == last_gen) {
    const double ms = std::chrono::duration<double, std::milli>(t_now - last).count();
    if (ms >= 2) _usb_gaps[ms >= 8 ? 2 : ms >= 5 ? 1 : 0]++;
  }
  last = t_now, last_gen = gen;
  std::vector<uint8_t> v;
  {
    std::lock_guard<std::mutex> l(_qm);
    if (!_pool.empty()) {
      v = std::move(_pool.back());
      _pool.pop_back();
    }
  }
#if KP_HDZ
  const bool a_only = _a_only;
  if (a_only) {
    v.resize(n / 2);
    unpack16_a(b, reinterpret_cast<int16_t *>(v.data()), n / 8);
  } else
#else
  const bool a_only = false;
#endif
    v.assign(b, b + n);
  bool wake;
  {
    std::lock_guard<std::mutex> l(_qm);
    if (_q.size() >= _qcap) {
      _pool.push_back(std::move(_q.front().data));
      _q.pop_front();
      _dropped++;
    }
    _q.push_back(Bank{std::move(v), seq, gen, fs, centre, shift, gain_db, t_now, hole, a_only});
    wake = hole || _q.size() >= static_cast<size_t>(_wake_banks);
  }
  _banks++;
  if (wake) _qcv.notify_one();
}

// Windows only so far (not tried on Android or in the browser); KEPYUR_NO_PACK=1 goes back to 12-bit samples.
static bool packed_40() {
#ifdef _WIN32
  static const bool on = std::getenv("KEPYUR_NO_PACK") == nullptr;
  return on;
#else
  return false;
#endif
}

void Radio::tune(double hz, int rate_sel, Kind kind) {
  wsdr::RxSettings s = _rx->settings();
  s.freq = hz;
  s.rate_sel = rate_sel;
  s.wide = true;
  {
    std::lock_guard<std::mutex> l(_m);
    // An analog watch: the chip's centre is the rule's (analog_centre: beside the carrier at 40 MS/s), asked for as
    // the frequency itself, and how far the carrier lies from it goes onto every bank's shift (start_stream). Only
    // where the chip has a 40 MHz channel at that centre (5090 to 6155 MHz: wifi-sdr Receiver::channel_for).
    _req_centre = 0;
    if (_mode == Mode::Watch && kind == Kind::Analog && !_clean_centre) {
      const double c = analog_centre(hz, wsdr::Receiver::rate_of(rate_sel));
      if (c != analog_centre(hz, 20e6) && c >= 5090e6 && c <= 6155e6) {
        s.freq = _req_centre = c;
        KP_LOGI("radio: the chip's centre %.0f MHz, the carrier %+.1f MHz beside it", c / 1e6, (hz - c) / 1e6);
      }
    }
    _beside = hz - s.freq;
    // Auto: HDZero's follower; an analog watch's pick; a scan, a sweep and the stream test at what the chip idles at
    s.agc = _gain_db < 0;
    if (!s.agc)
      s.gain_db = _gain_db < kGainAuto ? _gain_db
                  : kind == Kind::Hdz ? _agc.gain()
                  : _mode == Mode::Watch ? std::min(_again.db(), _gain_max > 0 ? _gain_max : 99.0) : kGainScan;
    if (!s.agc && _gain_db >= kGainAuto && _mode != Mode::Watch) s.gain_db += _scan_boost;
    _gain_now = s.agc ? -1 : s.gain_db;
    // 40 MS/s packed (half the USB data): two 8812BUs behind one 10 Gbps hub then stream with next to nothing lost,
    // where they lost 10 to 25 % (docs/WINDOWS-MULTI-ADAPTER.md). Only an HDZero
    // watch and the stream test: without the chip's channel filter a signal 37 MHz away folds to 3 MHz. A packed scan
    // with a strong VTX on R2 listed R1 and R3 too (2026-12-29; perhaps that, but the usual mode lists ghosts as well).
    s.packed = packed_40() && _packed && ((_mode == Mode::Watch && kind == Kind::Hdz) || _mode == Mode::Test);
  }
  KP_LOGD("radio: tune %.0f MHz at %.0f MS/s (%s)", hz / 1e6, wsdr::Receiver::rate_of(rate_sel) / 1e6,
          kind == Kind::Hdz ? "HDZero" : "analog");  // (debug: a scan tunes many times a second)
  _rx->set(s);
  std::lock_guard<std::mutex> l(_m);
  _req_hz = hz;
  _req_rate = rate_sel;
}

void Radio::scan(int systems, double prefer_hz, Kind prefer_kind) {
  std::lock_guard<std::mutex> l(_m);
  if (prefer_hz > 0) _resume_hz = prefer_hz, _resume_kind = prefer_kind;
  else if (_mode == Mode::Watch) _resume_hz = _watch_hz, _resume_kind = _watch_kind;
  else _resume_hz = 0;
  _scan_systems = systems & kBoth ? systems & kBoth : kBoth;
  _mode = Mode::Scan;
  _mode_epoch++;
}

void Radio::watch(double hz, Kind kind) {
  std::lock_guard<std::mutex> l(_m);
  _watch_hz = hz;
  _watch_kind = KP_HDZ ? kind : Kind::Analog;
  _auto_switches = 0;
  _mode = Mode::Watch;
  _mode_epoch++;
}

void Radio::stream_test(int rate_sel, double seconds) {
  std::lock_guard<std::mutex> l(_m);
  _mode = Mode::Test;
  _mode_epoch++;
  _req_rate = rate_sel;
  _test_end_ms = static_cast<int64_t>(seconds * 1000);
}

void Radio::spectrum(double start_hz, double end_hz) {
  std::lock_guard<std::mutex> l(_m);
  if (end_hz < start_hz) std::swap(start_hz, end_hz);
  _spec_req_start = std::clamp(start_hz, 5100e6, 6100e6);
  _spec_req_end = std::clamp(end_hz, 5100e6, 6100e6);
  _mode = Mode::Spectrum;
  _mode_epoch++;
}

uint32_t Radio::spectrum_data(SpectrumFrame &out) const {
  std::lock_guard<std::mutex> l(_m);
  out = _spec_out;
  return _spec_out.seq;
}

void Radio::idle() {
  std::lock_guard<std::mutex> l(_m);
  _mode = Mode::Idle;
  _mode_epoch++;
}

void Radio::stop_scan() {
  std::lock_guard<std::mutex> l(_m);
  if (_mode != Mode::Scan) return;
  const Next n = next_watch(_pilots, _resume_hz, _resume_kind, _scan_t0_ms);
  KP_LOGI("scan: stopped at step %zu of %zu, %zu pilot(s) listed", _step, _plan.size(), _pilots.size());
  if (n.hz > 0) {
    _watch_hz = n.hz;
    _watch_kind = n.kind;
    _mode = Mode::Watch;
  } else {
    _mode = Mode::Idle;
  }
  _mode_epoch++;  // (so a step still in flight leaves the result alone)
}

void Radio::set_watch_rate(int rate_sel) {
  std::lock_guard<std::mutex> l(_m);
  _watch_rate = rate_sel;
  _fallback = false;
}

void Radio::set_auto_kind(bool on) {
  std::lock_guard<std::mutex> l(_m);
  _auto_kind = KP_HDZ && on;
}

void Radio::set_gain(double db) {
  std::lock_guard<std::mutex> l(_m);
  _gain_db = db;
}

void Radio::set_comb(bool on) {
  std::lock_guard<std::mutex> l(_m);
  _comb = on;
}

void Radio::set_diversity(Diversity d) {
  std::lock_guard<std::mutex> l(_m);
  _div_req = d;
}

void Radio::record(double seconds, const std::string &prefix) {
  std::lock_guard<std::mutex> l(_m);
  _rec_req_s = seconds;
  _rec_req_prefix = prefix;
}

std::vector<Pilot> Radio::pilots() {
  std::lock_guard<std::mutex> l(_m);
  return _pilots;
}

uint64_t Radio::drops() const {
  uint64_t n = _dropped + _ddropped;
#if KP_HDZ
  n += _fdropped + _edropped;
#endif
  return n;
}

void Radio::dsp_loop() {
  boost_thread("dsp");
  Bank b;
  _load_t0_ms = now_ms();
  double cpu_t0 = thread_cpu_s();
  uint64_t faults = 0, fault_banks = ~0ull, reopen_banks = ~0ull;
  int reopens_in_a_row = 0;
  Kind kind = Kind::Analog;  // of the watch in hand
  // every stream fault's reason, as it happens (after a run of failed restarts only the last one is left).
  // True when this fault is a restart that failed: no bank since the fault before.
  const auto note_faults = [&](const wsdr::RxStatus &rs) {
    if (rs.restarts == faults) return false;
    const bool failed = _banks == fault_banks;
    faults = rs.restarts;
    fault_banks = _banks;
    KP_LOGW("radio: stream fault %llu: %s", (unsigned long long)faults, rs.last_fault.c_str());
    return failed;
  };
  while (!_stop) {
    bool idle;
    {
      std::unique_lock<std::mutex> l(_qm);
      // (_wake_banks: with some there but fewer, a stream that stopped: they are taken after 10 ms)
      const size_t few = static_cast<size_t>(_wake_banks);
      if (few > 1 && _q.empty()) _qcv.wait_for(l, std::chrono::milliseconds(10), [&] { return _q.size() >= few || _stop; });
      _qcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_q.empty() || _stop; });
      idle = _q.empty();
      if (!idle) {
        b = std::move(_q.front());
        _q.pop_front();
      }
    }
    if (idle) {
      if (_stop) break;
      const wsdr::RxStatus rs = _rx->status();
      const bool failed = note_faults(rs);
#ifdef __EMSCRIPTEN__  // a reopen is not tried over WebUSB: as before, only a receiver that gave up ends the loop
      if (rs.running) continue;
      (void)failed, (void)reopen_banks, (void)reopens_in_a_row;
      KP_LOGE("radio: receiver stopped: %s", rs.error.c_str());
      break;
#else
      if (!failed && rs.running) continue;
      // a restart got nothing, or the receiver gave up: the jam above (or the adapter is gone, and reopen fails).
      // A Quest 3S has spells where every reopened stream jams again for minutes: stopping there left a dead
      // receiver until a replug, so it goes on for as long as the adapter opens, slower after three with no bank.
      reopens_in_a_row = _banks == reopen_banks ? reopens_in_a_row + 1 : 1;
      KP_LOGW("radio: stream jammed (%s): reopening the adapter", rs.last_fault.c_str());
      if (reopens_in_a_row > 3) {
        std::unique_lock<std::mutex> l(_qm);
        _qcv.wait_for(l, std::chrono::seconds(std::min(reopens_in_a_row - 3, 5)), [&] { return _stop.load(); });
        if (_stop) break;
      }
      if (!reopen()) {
        KP_LOGE("radio: receiver stopped: %s", rs.last_fault.c_str());
        break;
      }
      faults = 0, fault_banks = ~0ull, reopen_banks = _banks;
      _gen_seen = ~0u;  // the watch takes the new stream as a restart
      continue;
#endif
    }
    const auto t0 = Clock::now();
    Mode mode;
    uint64_t epoch;
    {
      std::lock_guard<std::mutex> l(_m);
      mode = _mode;
      epoch = _mode_epoch;
    }
    const bool fresh = epoch != _epoch_seen;
    _epoch_seen = epoch;
    if (fresh) {
      // a mode change: set the radio up for it (a new watch builds a new decoder)
      reset_analog();
#if KP_HDZ
      reset_hdz();
#endif
      _live = -1;
      _ants = 1;
      _ant_active = -1;
      _gen_seen = ~0u;
      _agc = GainControl(kGainStart, _gain_max);
      if (mode == Mode::Watch) {
        double hz;
        {
          std::lock_guard<std::mutex> l(_m);
          hz = _watch_hz;
          kind = _watch_kind;
          _faults.clear();
          _dropped_at_watch = drops();
        }
        int rate;
#if KP_HDZ
        if (kind == Kind::Hdz) rate = begin_watch_hdz();
        else
#endif
          rate = begin_watch_analog();
        KP_LOGI("radio: watch %.3f MHz as %s at %.0f MS/s", hz / 1e6, kind_name(kind),
                wsdr::Receiver::rate_of(rate) / 1e6);
        tune(hz, rate, kind);
        _live = static_cast<int>(kind);
        _auto.started(now_ms());
      } else if (mode == Mode::Scan) {
        int systems;
        {
          std::lock_guard<std::mutex> l(_m);
          systems = _scan_systems;
        }
        _plan.clear();
        // HDZero's channels first: a step of it is 40 ms or so
        if (KP_HDZ && (systems & kHdz))
          for (const auto &ch : kHdzChannels) _plan.push_back({Kind::Hdz, ch.second, ch.first});
        if (systems & kAnalog) {
          // the common analog bands first (A, B, E, F, R: 5645..5945), then the low band (L: 5362..5621)
          for (double c = 5652e6; c <= 5940e6; c += kStep) _plan.push_back({Kind::Analog, c, ""});
          for (double c = 5370e6; c <= 5630e6; c += kStep) _plan.push_back({Kind::Analog, c, ""});
        }
        _step = 0;
        _settle = -1;
        _scan_t0_ms = now_ms();
        KP_LOGI("radio: scan, %zu steps", _plan.size());
        if (_plan.empty()) scan_found({});  // (HDZero alone where it is not built: nothing to look at)
        else tune(_plan[0].hz, 1, _plan[0].kind);
      } else if (mode == Mode::Test) {
        int rate;
        {
          std::lock_guard<std::mutex> l(_m);
          rate = _req_rate;
          _test_result.clear();
        }
        _test_banks = _test_gaps = 0;
        _test_last_seq = 0;
        _test_t0_ms = 0;
        _test_fs = wsdr::Receiver::rate_of(rate);
        KP_LOGI("radio: stream test at %.1f MS/s", _test_fs / 1e6);
        tune(5769e6, rate, Kind::Analog);
      } else if (mode == Mode::Spectrum) {
        begin_spectrum();
      }
    }
    // (banks of one antenna still queued from the HDZero watch before: nothing else reads them)
    if (b.a_only && !(mode == Mode::Watch && kind == Kind::Hdz)) mode = Mode::Idle;
    switch (mode) {
    case Mode::Watch:
#if KP_HDZ
      if (kind == Kind::Hdz) watch_hdz(b);
      else
#endif
        watch_analog(b);
      break;
    case Mode::Scan: handle_scan(b); break;
    case Mode::Test: handle_test(b); break;
    case Mode::Spectrum: handle_spectrum(b); break;
    case Mode::Idle: break;
    }
    {
      std::lock_guard<std::mutex> l(_qm);
      if (_pool.size() < _qcap) _pool.push_back(std::move(b.data));
    }
    _busy_s += std::chrono::duration<double>(Clock::now() - t0).count();
    const int64_t t = now_ms();
    if (t - _load_t0_ms >= 1000) {
      note_faults(_rx->status());
      const double dt = (t - _load_t0_ms) / 1000.0, cpu = thread_cpu_s();
#if KP_HDZ
      tick_hdz(dt);
#endif
      std::lock_guard<std::mutex> l(_m);
      _load = _busy_s / dt;
      _cpu = (cpu - cpu_t0) / dt;
      cpu_t0 = cpu;
      _busy_s = 0;
      _load_t0_ms = t;
      tick_analog();
#if KP_HDZ
      // Auto system: no picture for a while, the channel as the other system (a new watch, as a pick's)
      if (_mode == Mode::Watch && _mode_epoch == _epoch_seen && _auto_kind) {
        const bool picture = (_watch_kind == Kind::Hdz ? now_hdz() : now_analog()).locked;
        if (_auto.update(picture, t)) {
          const Kind other = _watch_kind == Kind::Hdz ? Kind::Analog : Kind::Hdz;
          const double hz = other == Kind::Hdz ? hdz_channel_near(_watch_hz) : _watch_hz;
          KP_LOGI("radio: auto system: no %s picture on %.0f MHz for %lld s, trying %s", kind_name(_watch_kind),
                  _watch_hz / 1e6, (long long)(AutoKind::kTryMs / 1000), kind_name(other));
          _watch_kind = other;
          _watch_hz = hz;
          _auto_switches++;
          _mode_epoch++;
        }
      }
#endif
      if (++_status_ticks % 5 == 0 && _mode == Mode::Watch) {
#if KP_HDZ
        if (_watch_kind == Kind::Hdz) log_status_hdz();
        else
#endif
          log_status_analog();
      }
    }
  }
}

void Radio::handle_scan(Bank &b) {
  if (_step >= _plan.size()) return;
#if KP_HDZ
  if (_plan[_step].kind == Kind::Hdz) return scan_hdz(b);
#endif
  scan_analog(b);
}

Radio::ScanStep Radio::scan_next() {
  const ScanStep cur = _plan[_step++];
  // start the next retune now; the chip settles while this step is analysed
  if (_step < _plan.size()) {
    tune(_plan[_step].hz, 1, _plan[_step].kind);
    _settle = -1;
  }
  return cur;
}

void Radio::scan_found(const std::vector<Pilot> &found) {
  std::lock_guard<std::mutex> l(_m);
  merge_pilots(_pilots, found);
  if (_step < _plan.size() || _mode_epoch != _epoch_seen) return;  // (a mode asked for meanwhile stands)
  // the channel watched before the scan, not seen in it: off the air, not listed or resumed (a Stop keeps it)
  if (drop_gone(_pilots, _resume_hz, _resume_kind, _scan_systems, _scan_t0_ms)) {
    KP_LOGI("scan: %.0f MHz %s not seen again, dropped", _resume_hz / 1e6, kind_name(_resume_kind));
    _resume_hz = 0;
  }
  const Next n = next_watch(_pilots, _resume_hz, _resume_kind, _scan_t0_ms);
  KP_LOGI("scan: done, %zu pilot(s) listed%s", _pilots.size(), n.hz > 0 ? ", watching" : "");
  if (n.hz > 0) {
    _watch_hz = n.hz;
    _watch_kind = n.kind;
    _mode = Mode::Watch;
  } else {
    _mode = Mode::Idle;
  }
  _mode_epoch++;
}

size_t Radio::record_begin(const Bank &b, size_t ns, bool two) {
  // A format change can retune the sample rate. Each recording has one rate.
  if (_rec && b.fs != _rec_fs) {
    _rec_left = 0;
    record_wrote(0);
  }
  if (!_rec) {
    double secs;
    std::string prefix;
    {
      std::lock_guard<std::mutex> l(_m);
      secs = _rec_req_s;
      prefix = _rec_req_prefix;
      _rec_req_s = 0;
    }
    if (secs <= 0) return 0;
    _rec = std::fopen((prefix + ".cs16").c_str(), "wb");
    if (!_rec) {
      KP_LOGE("record: cannot open %s.cs16", prefix.c_str());
      return 0;
    }
    std::setvbuf(_rec, nullptr, _IOFBF, 1 << 20);
    if (two && !(_rec_b = std::fopen((prefix + "-b.cs16").c_str(), "wb"))) {
      KP_LOGE("record: cannot open %s-b.cs16", prefix.c_str());
      std::fclose(_rec);
      _rec = nullptr;
      return 0;
    }
    if (_rec_b) std::setvbuf(_rec_b, nullptr, _IOFBF, 1 << 20);
    _rec_prefix = prefix;
    _rec_left = static_cast<uint64_t>(secs * b.fs);
    _rec_samples = 0;
    _rec_fs = b.fs;
    _rec_centre = b.centre_hz;
    _rec_shift = b.shift_hz;
    KP_LOGI("record: %.1f s at %.0f MS/s -> %s.cs16", secs, b.fs / 1e6, prefix.c_str());
  }
  return std::min<uint64_t>(ns, _rec_left);
}

void Radio::record_wrote(size_t ns) {
  _rec_left -= ns;
  _rec_samples += ns;
  if (_rec_left > 0) return;
  std::fclose(_rec);
  _rec = nullptr;
  const int ants = _rec_b ? 2 : 1;
  if (_rec_b) std::fclose(_rec_b), _rec_b = nullptr;
  if (FILE *j = std::fopen((_rec_prefix + ".json").c_str(), "w")) {
    std::fprintf(j, "{\"format\":\"cs16\",\"sample_rate\":%.0f,\"centre_hz\":%.0f,\"shift_hz\":%.0f,\"samples\":%llu,"
                 "\"antennas\":%d,\"source\":\"kepyur watch\"}\n", _rec_fs, _rec_centre, _rec_shift,
                 (unsigned long long)_rec_samples, ants);
    std::fclose(j);
  }
  KP_LOGI("record: done, %llu samples -> %s.cs16", (unsigned long long)_rec_samples, _rec_prefix.c_str());
}

void Radio::handle_test(Bank &b) {
  if (std::fabs(b.fs - _test_fs) > 1) return;
  const int64_t t = now_ms();
  if (_test_t0_ms == 0) {
    _test_t0_ms = t;
    _test_last_seq = b.seq;
    _test_gen = b.gen;
    _test_runs = 1;
    KP_LOGI("test: first bank at %.1f MS/s (gen %u)", b.fs / 1e6, b.gen);
  } else if (b.gen != _test_gen) {
    _test_gen = b.gen;  // a stream restart (seq starts over): counted as a run, not as a gap
    _test_runs++;
    KP_LOGW("test: stream restarted (gen %u): %s", b.gen, _rx->status().last_fault.c_str());
  } else if (b.seq != _test_last_seq + 1) {
    _test_gaps++;
  }
  _test_last_seq = b.seq;
  _test_banks++;
  const double el = (t - _test_t0_ms) / 1000.0;
  const double expect = el * b.fs / wsdr::Stream8822b::kBankSamples;
  std::ostringstream o;
  o << "{\"rate_msps\":" << b.fs / 1e6 << ",\"seconds\":" << el << ",\"banks\":" << _test_banks
    << ",\"expected\":" << static_cast<uint64_t>(expect) << ",\"seq_gaps\":" << _test_gaps
    << ",\"stream_runs\":" << _test_runs
    << ",\"restarts\":" << _rx->status().restarts << ",\"queue_dropped\":" << _dropped.load()
    << ",\"done\":" << (el * 1000 >= _test_end_ms ? "true" : "false") << "}";
  std::lock_guard<std::mutex> l(_m);
  _test_result = o.str();
  if (el * 1000 >= _test_end_ms) {
    KP_LOGI("test: result %s", _test_result.c_str());
    _mode = Mode::Idle;
    _mode_epoch++;
  }
}

void Radio::begin_spectrum() {
  double s_hz, e_hz;
  bool ss;
  {
    std::lock_guard<std::mutex> l(_m);
    s_hz = _spec_req_start;
    e_hz = _spec_req_end;
    ss = _superspeed;
  }
  _spec_rate = ss ? 1 : 2;  // 40 MS/s on USB 3, 20 MS/s on USB 2
  _spec_fs = wsdr::Receiver::rate_of(_spec_rate);
  _spec_single = (e_hz - s_hz) <= _spec_fs + 1e3;
  _spec_plan.clear();
  if (_spec_single) {
    const double mid = 0.5 * (s_hz + e_hz);
    _spec_start_hz = mid - 0.5 * _spec_fs;
    _spec_end_hz = mid + 0.5 * _spec_fs;
    _spec_step_hz = _spec_fs;
    _spec_plan.push_back(mid);
    _spec_bins.assign(512, -100.f);
    _spec_valid.assign(512, 0);
  } else {
    _spec_start_hz = s_hz;
    _spec_end_hz = e_hz;
    _spec_step_hz = 0.5 * _spec_fs;  // 20 MHz steps at 40 MS/s, 10 MHz at 20 MS/s
    for (double c = _spec_start_hz + 0.5 * _spec_step_hz; c < _spec_end_hz + 0.49 * _spec_step_hz; c += _spec_step_hz)
      _spec_plan.push_back(c);
    const size_t nbins = static_cast<size_t>(std::max(64.0, std::round((_spec_end_hz - _spec_start_hz) / 0.5e6)));
    _spec_bins.assign(nbins, -100.f);
    _spec_valid.assign(nbins, 0);
  }
  if (!_spec_psd || _spec_psd->size() != 512) _spec_psd = std::make_unique<Psd>(512);
  _spec_psd->reset();
  _spec_step = 0;
  _spec_settle = -1;
  _spec_have = 0;
  _spec_need = static_cast<size_t>(0.004 * _spec_fs);  // 4 ms of IQ (~620 overlapping 512-pt FFTs at 40 MS/s)
  _spec_last_pub_ms = 0;
  KP_LOGI("radio: spectrum %.1f..%.1f MHz (%zu steps at %.0f MS/s, %zu bins)", _spec_start_hz / 1e6,
          _spec_end_hz / 1e6, _spec_plan.size(), _spec_fs / 1e6, _spec_bins.size());
  if (!_spec_plan.empty()) tune(_spec_plan[0], _spec_rate, Kind::Analog);
}

void Radio::handle_spectrum(Bank &b) {
  if (_spec_plan.empty() || b.hole) return;
  const double req = _spec_plan[_spec_step];
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || std::fabs(b.fs - _spec_fs) > 1e3) return;
  if (_spec_settle < 0) {
    _spec_settle = kSettleBanks;
    _spec_psd->reset();
    _spec_have = 0;
  }
  if (_spec_settle > 0) {
    _spec_settle--;
    return;
  }
  // In single-span live mode, throttle updates to ~20 Hz so DSP CPU stays low
  if (_spec_single && _spec_have == 0 && _spec_last_pub_ms > 0 && now_ms() - _spec_last_pub_ms < 50) return;

  unpack(b, _spec_iq);
  const size_t take = std::min(_spec_iq.size(), _spec_need - _spec_have);
  if (take > 0) {
    _spec_psd->add(_spec_iq.data(), take);
    _spec_have += take;
  }
  if (_spec_have < _spec_need) return;

  std::vector<float> db = _spec_psd->db();
  const int nfft = static_cast<int>(db.size());
  const double bin_hz = _spec_fs / nfft;

  // Interpolate linearly across the adapter's +-0.85 MHz DC filter notch so there is no artificial dip at centre_hz
  const int mid = nfft / 2;
  const int notch = std::max(1, static_cast<int>(std::ceil(0.85e6 / bin_hz)));
  const int lo = std::max(0, mid - notch);
  const int hi = std::min(nfft - 1, mid + notch);
  if (hi > lo) {
    const float v0 = db[lo], v1 = db[hi];
    for (int i = lo + 1; i < hi; i++)
      db[i] = v0 + (v1 - v0) * static_cast<float>(i - lo) / static_cast<float>(hi - lo);
  }

  if (_spec_single) {
    _spec_start_hz = b.centre_hz - 0.5 * _spec_fs;
    _spec_end_hz = b.centre_hz + 0.5 * _spec_fs;
    _spec_bins = std::move(db);
    std::fill(_spec_valid.begin(), _spec_valid.end(), 1);
    _spec_psd->reset();
    _spec_have = 0;
    _spec_last_pub_ms = now_ms();
  } else {
    // Map FFT bins within the clean inner +-step/2 around b.centre_hz onto the fixed output frequency grid
    const double f0 = b.centre_hz - 0.5 * _spec_fs;
    const double keep_lo = req - 0.5 * _spec_step_hz;
    const double keep_hi = req + 0.5 * _spec_step_hz;
    const size_t nbins = _spec_bins.size();
    const double out_step = (_spec_end_hz - _spec_start_hz) / static_cast<double>(nbins);

    // Accumulate FFT bins into their corresponding output bin
    const int k_lo = std::max(0, static_cast<int>(std::floor((keep_lo - f0) / bin_hz)));
    const int k_hi = std::min(nfft - 1, static_cast<int>(std::ceil((keep_hi - f0) / bin_hz)));
    int cur_out = -1;
    double sum = 0;
    int cnt = 0;
    const auto flush_bin = [&] {
      if (cur_out >= 0 && cur_out < static_cast<int>(nbins) && cnt > 0) {
        _spec_bins[cur_out] = static_cast<float>(sum / cnt);
        _spec_valid[cur_out] = 1;
      }
      sum = 0;
      cnt = 0;
    };
    for (int k = k_lo; k <= k_hi; k++) {
      const double f = f0 + (k + 0.5) * bin_hz;
      if (f < keep_lo || f >= keep_hi || f < _spec_start_hz || f >= _spec_end_hz) continue;
      const int idx = static_cast<int>((f - _spec_start_hz) / out_step);
      if (idx != cur_out) {
        flush_bin();
        cur_out = idx;
      }
      sum += db[k];
      cnt++;
    }
    flush_bin();

    // Advance to the next sweep step immediately
    _spec_step = (_spec_step + 1) % _spec_plan.size();
    tune(_spec_plan[_spec_step], _spec_rate, Kind::Analog);
    _spec_settle = -1;
  }

  // Compute noise floor (10th percentile) and peak over valid bins; fill unvisited bins with floor_db on first sweep
  std::vector<float> valid;
  valid.reserve(_spec_bins.size());
  for (size_t i = 0; i < _spec_bins.size(); i++)
    if (_spec_valid[i]) valid.push_back(_spec_bins[i]);
  if (valid.empty()) return;
  std::sort(valid.begin(), valid.end());
  const float floor_db = valid[valid.size() / 10];
  const float peak_db = valid.back();

  std::lock_guard<std::mutex> l(_m);
  _spec_out.seq++;
  _spec_out.start_hz = _spec_start_hz;
  _spec_out.end_hz = _spec_end_hz;
  _spec_out.floor_db = floor_db;
  _spec_out.peak_db = peak_db;
  _spec_out.bins_db.resize(_spec_bins.size());
  for (size_t i = 0; i < _spec_bins.size(); i++)
    _spec_out.bins_db[i] = _spec_valid[i] ? _spec_bins[i] : floor_db;
}

std::string Radio::status_json() {
  std::ostringstream o;
  wsdr::RxStatus rs;
  if (_rx) rs = _rx->status();
  const int64_t t = now_ms();
  std::lock_guard<std::mutex> l(_m);
  static const char *modes[] = {"idle", "scan", "watch", "test", "spectrum"};
  [[maybe_unused]] const bool hd = KP_HDZ && _watch_kind == Kind::Hdz;
  // the fallback is analog's alone
  const char *usb = _fallback && _watch_kind == Kind::Analog ? "fallback" : _faults.unstable(t) ? "unstable" : "ok";
  o << "{\"open\":" << (_open ? "true" : "false") << ",\"usb3\":" << (_superspeed ? "true" : "false")
    << ",\"chip\":" << jstr(_chip);
  if (_bus >= 0) o << ",\"bus\":" << _bus;
  if (!_port.empty()) o << ",\"port\":" << jstr(_port);
  if (!_mac.empty()) o << ",\"mac\":" << jstr(_mac);
  o << ",\"rx_state\":" << jstr(wsdr::rx_state_name(rs.state))
    << ",\"rx_error\":" << jstr(rs.error) << ",\"last_fault\":" << jstr(rs.last_fault)
    << ",\"mode\":\"" << modes[static_cast<int>(_mode)] << "\",\"freq_hz\":" << _req_hz
    << ",\"watch_hz\":" << _watch_hz << ",\"watch_kind\":\"" << kind_name(_watch_kind) << "\",\"fs\":" << rs.fs
    << ",\"banks\":" << _banks.load() << ",\"dropped\":" << _dropped.load()
    << ",\"decode_dropped\":" << _ddropped.load() << ",\"restarts\":" << rs.restarts
    << ",\"reopens\":" << _reopens.load() << ",\"usb_unstable\":" << (_faults.unstable(t) ? "true" : "false")
    << ",\"dsp_load\":" << _load << ",\"antennas\":" << _ants.load() << ",\"gain_db\":" << _gain_now
    << ",\"gain_auto\":" << (_gain_db >= kGainAuto ? "true" : "false")
    << ",\"watch_msps\":" << (_mode == Mode::Watch ? wsdr::Receiver::rate_of(_req_rate) / 1e6 : 0)
    << ",\"fallback\":" << (_fallback ? "true" : "false")
    << ",\"auto_kind\":" << (_auto_kind ? "true" : "false") << ",\"auto_switches\":" << _auto_switches;
  if (const int act = _ant_active; _mode == Mode::Watch && act >= 0) o << ",\"ant_active\":" << act;
  if (_mode == Mode::Scan) o << ",\"scan_step\":" << _step << ",\"scan_steps\":" << _plan.size();
  if (_mode == Mode::Watch) {
    // the same keys for both systems
#if KP_HDZ
    const WatchNow w = hd ? now_hdz() : now_analog();
#else
    const WatchNow w = now_analog();
#endif
    const auto *ch = nearest_channel(_watch_hz / 1e6);
    o << ",\"watch\":{\"kind\":\"" << kind_name(_watch_kind) << "\",\"mhz\":" << _watch_hz / 1e6
      << ",\"name\":" << jstr(ch ? ch->name : "") << ",\"locked\":" << (w.locked ? "true" : "false")
      << ",\"fps\":" << w.fps << ",\"bars\":" << w.bars << ",\"antennas\":" << _ants.load()
      << ",\"latency_ms\":" << w.latency_ms << ",\"load\":" << w.load
      << ",\"dropped\":" << drops() - _dropped_at_watch << ",\"usb\":\"" << usb << "\""
      << ",\"picture\":\"" << (w.poor ? "poor" : "ok") << "\"}";
  }
  // each system's own detail ("video" and what its pipeline measures), of the system watched last
#if KP_HDZ
  if (hd) status_hdz(o);
  else
#endif
    status_analog(o);
  o << ",\"test\":" << (_test_result.empty() ? "null" : _test_result);
  o << ",\"pilots\":[";
  for (size_t i = 0; i < _pilots.size(); i++) {
    const auto &p = _pilots[i];
    o << (i ? "," : "") << "{\"kind\":\"" << kind_name(p.kind) << "\",\"mhz\":" << p.hz / 1e6
      << ",\"name\":" << jstr(p.name) << ",\"std\":" << jstr(p.std_name) << ",\"bars\":" << p.bars();
    if (p.kind == Kind::Hdz) o << ",\"evm\":" << p.evm_db;
    else o << ",\"snr\":" << p.snr_db;
    o << ",\"age_s\":" << (t - p.seen_ms) / 1000 << "}";
  }
  o << "]}";
  return o.str();
}

}  // namespace kp
