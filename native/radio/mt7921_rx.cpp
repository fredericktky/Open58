#include "mt7921_rx.h"

#include <libusb.h>
#ifdef __ANDROID__
#include <unistd.h>
#endif

#include <chrono>
#include <stdexcept>

#include "adapters_usb.h"
#include "birriasdr.h"
#include "log.h"
#include "mt7921_split.h"

namespace kp {

namespace {

constexpr size_t kBank = 8192;      // samples, as wifi-sdr's (Stream8822b::kBankSamples)
// USB reads kept queued, 64 KiB each; the chip fills half of one, so 256 are 52 ms at 40 MS/s. Linux keeps all of an
// app's in 16 MiB (usbfs_memory_mb), which 256 would go over: 160 there, 32 ms, and fewer if even those are refused.
#ifdef __ANDROID__
constexpr uint32_t kReads = 160;
#else
constexpr uint32_t kReads = 256;
#endif
constexpr uint32_t kFewestReads = 40;
constexpr double kSettleS = 0.005;  // what may still be on its way from before a change once it is made
constexpr int kFailsInARow = 3;     // reads that end with no bank before the radio is told to open again

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string message(int error) {
  switch (error) {
  case BIRRIASDR_ERROR_COLD_BOOT:
    return "the MT7921AU still runs its Wi-Fi driver's program: unplug it and plug it back in";
  case BIRRIASDR_ERROR_ACCESS: return "cannot open the MT7921AU: in use, or without the WinUSB driver (Zadig)";
  case BIRRIASDR_ERROR_BUSY: return "the MT7921AU is in use by another program or its Wi-Fi driver";
  default: return std::string("MT7921AU: ") + birriasdr_strerror(error);
  }
}

#ifdef __ANDROID__
// Whether the device behind a usbfs descriptor is an MT7921AU: reading one from its start gives its device descriptor.
bool fd_is_mt7921(int fd) {
  uint8_t d[18];
  if (pread(fd, d, sizeof d, 0) != static_cast<ssize_t>(sizeof d)) return false;
  return is_mt7921(static_cast<uint16_t>(d[8] | d[9] << 8), static_cast<uint16_t>(d[10] | d[11] << 8));
}
#endif

// BirriaSDR's number for the adapter at bus / port (it knows bus and address), -1 if it is not there.
int device_index(int bus, const std::string &port) {
#ifdef KP_SIM_ADAPTERS
  return 0;  // (open58-sim: tools/sim_birriasdr.cpp)
#endif
  int address = -1;
  libusb_context *ctx = nullptr;
  if (libusb_init(&ctx) != 0) return -1;
  libusb_device **list = nullptr;
  const ssize_t n = libusb_get_device_list(ctx, &list);
  for (ssize_t i = 0; i < n; i++)
    if (libusb_get_bus_number(list[i]) == bus && usb_port_path(list[i]) == port)
      address = libusb_get_device_address(list[i]);
  if (list) libusb_free_device_list(list, 1);
  libusb_exit(ctx);
  if (address < 0) return -1;
  const int count = birriasdr_get_device_count();
  for (int i = 0; i < count; i++) {
    birriasdr_device_info info{};
    if (birriasdr_get_device_info(static_cast<uint32_t>(i), &info) == 0 && info.bus == bus && info.address == address)
      return i;
  }
  return -1;
}

}  // namespace

std::unique_ptr<RxBackend> make_rx_backend(Logger_t log, int fd, int &bus, std::string &port) {
#ifdef __ANDROID__
  if (fd >= 0 && fd_is_mt7921(fd)) return std::make_unique<Mt7921Rx>(std::move(log));
#endif
  if (fd < 0) {
    if (const auto a = pick_adapter(list_adapters(), bus, port); a && is_mt7921(a->vid, a->pid)) {
      bus = a->bus;
      port = a->port;
      if (is_mt7921_half(port)) return std::make_unique<Mt7921Half>(std::move(log), port.back() == 'b');
      return std::make_unique<Mt7921Rx>(std::move(log));
    }
  }
  return std::make_unique<RealtekRx>(std::move(log));
}

void Mt7921Rx::open(const wsdr::RxSettings &s, int bus, const std::string &port, int fd) {
  close();
  const int index = fd >= 0 ? 0 : device_index(bus, port);
  if (index < 0) throw std::runtime_error("the MT7921AU is not there any more");
  if (const int r = fd >= 0 ? birriasdr_open_fd(&_dev, fd) : birriasdr_open(&_dev, static_cast<uint32_t>(index)); r != 0) {
    _dev = nullptr;
    throw std::runtime_error(r == BIRRIASDR_ERROR_UNSUPPORTED ? "the MT7921AU needs a USB 3 port" : message(r));
  }
  _bus = bus;
  _port = port;
  _reads = kReads;
  std::lock_guard<std::mutex> l(_m);
  const uint32_t gen = _st.gen;
  _st = {};
  _st.gen = gen;  // (goes on counting: a reopened stream is a new one)
  _st.state = wsdr::RxState::Starting;
  _set = s;
  _set.rate_sel = std::clamp(s.rate_sel, _wide ? 0 : 1, 3);
}

void Mt7921Rx::close() {
  stop();
  if (_dev) birriasdr_close(_dev);
  _dev = nullptr;
  std::lock_guard<std::mutex> l(_m);
  _st.state = wsdr::RxState::Closed;
}

wsdr::RxCaps Mt7921Rx::caps() const {
  wsdr::RxCaps c;
  c.pid = 0x7961;
  c.superspeed = true;  // (open() takes no other)
  c.chip = "MT7921AU";
  c.min_rate_sel = 1;
  c.paths = 1;
  c.gain_max = kMt7921GainMax;
  return c;
}

void Mt7921Rx::start(wsdr::BankSink sink) {
  if (_active || !_dev) return;
  stop();
  _sink = std::move(sink);
  _bank.assign(kBank, 0);
  _active = true;
  _ended = false;
  _worker = std::thread([this] { worker(); });
  _control = std::thread([this] { control(); });
}

void Mt7921Rx::stop() {
  {
    std::lock_guard<std::mutex> l(_m);  // (or the control thread could miss it just before it waits)
    _active = false;
  }
  _cv.notify_all();
  // (again until it has ended: a read that is only just starting does not take the first one)
  while (!_ended) {
    birriasdr_cancel_async(_dev);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  if (_control.joinable()) _control.join();
  if (_worker.joinable()) _worker.join();
}

void Mt7921Rx::set(const wsdr::RxSettings &s) {
  {
    std::lock_guard<std::mutex> l(_m);
    _set = s;
    _set.rate_sel = std::clamp(s.rate_sel, _wide ? 0 : 1, 3);
  }
  _cv.notify_all();
}

wsdr::RxSettings Mt7921Rx::settings() const {
  std::lock_guard<std::mutex> l(_m);
  return _set;
}

wsdr::RxStatus Mt7921Rx::status() const {
  std::lock_guard<std::mutex> l(_m);
  wsdr::RxStatus s = _st;
  s.running = _active;
  return s;
}

int Mt7921Rx::apply_gain(const wsdr::RxSettings &s) {
  if (s.agc) return birriasdr_set_tuner_gain_mode(_dev, 0);
  if (const int r = birriasdr_set_tuner_gain_mode(_dev, 1); r != 0) return r;
  const Mt7921Gain g = mt7921_gain(s.gain_db);
  const birriasdr_gain codes{static_cast<uint8_t>(g.lna), static_cast<uint8_t>(g.lpf), static_cast<uint8_t>(g.digital)};
  return birriasdr_set_gain_codes(_dev, &codes);
}

int Mt7921Rx::configure(const wsdr::RxSettings &s) {
  if (const int r = birriasdr_set_sample_rate(_dev, static_cast<uint32_t>(wsdr::Receiver::rate_of(s.rate_sel))); r != 0)
    return r;
  if (const int r = birriasdr_set_center_freq(_dev, static_cast<uint64_t>(std::llround(s.freq))); r != 0) return r;
  if (const int r = apply_gain(s); r != 0) return r;
  // (one fault of its own the library may restart from; a chip that ran over does not count)
  return birriasdr_set_recovery(_dev, 1, gap_cb, this);
}

void Mt7921Rx::worker() {
  int fails = 0;
  while (_active) {
    wsdr::RxSettings s;
    uint64_t banks;
    {
      std::lock_guard<std::mutex> l(_m);
      s = _applied = _set;
      _st.gen++;
      _st.state = wsdr::RxState::Starting;
      _st.fs = wsdr::Receiver::rate_of(s.rate_sel);
      _st.centre_hz = s.freq;
      banks = _st.banks;
      _muted = false;
      _skip = _gain_wait = 0;
    }
    int r = configure(s);
    if (r == 0) {
      {
        std::lock_guard<std::mutex> l(_m);
        _reading = true;
      }
      _cv.notify_all();
      r = birriasdr_read_async(_dev, samples_cb, this, _reads, 0);
      std::lock_guard<std::mutex> l(_m);
      _reading = false;
    }
    if (!_active || r == 0) continue;  // stopped, or cancelled for a new rate
    if (r == BIRRIASDR_ERROR_NO_MEMORY && _reads > kFewestReads) {
      _reads = std::max(kFewestReads, _reads / 2);
      KP_LOGW("mt7921: the system refused the USB reads: trying %u", _reads);
      continue;
    }
    std::lock_guard<std::mutex> l(_m);
    fails = _st.banks > banks ? 1 : fails + 1;
    _st.restarts++;
    _st.error = _st.last_fault = message(r);
    if (r == BIRRIASDR_ERROR_NO_DEVICE) {
      _st.state = wsdr::RxState::Lost;
      _st.gave_up = wsdr::RxGaveUp::AdapterLost;
    } else if (fails >= kFailsInARow || r == BIRRIASDR_ERROR_COLD_BOOT) {
      _st.state = wsdr::RxState::Error;
      _st.gave_up = wsdr::RxGaveUp::StreamFailing;
    } else {
      continue;
    }
    _active = false;
  }
  _cv.notify_all();
  _ended = true;
}

// Settings into the running stream. The library takes a frequency or a gain while it reads, and answers "busy" while it
// is starting or stopping: then again a little later.
void Mt7921Rx::control() {
  const auto gain_differs = [](const wsdr::RxSettings &a, const wsdr::RxSettings &b) {
    return a.agc != b.agc || (!a.agc && a.gain_db != b.gain_db);
  };
  std::unique_lock<std::mutex> l(_m);
  while (_active) {
    const wsdr::RxSettings want = _set, have = _applied;
    const bool rate = want.rate_sel != have.rate_sel, freq = want.freq != have.freq, gain = gain_differs(want, have);
    if (!_reading || !(rate || freq || gain)) {
      _cv.wait(l);
      continue;
    }
    int r;
    if (rate) {  // the worker starts the next read with all of _set
      l.unlock();
      r = birriasdr_cancel_async(_dev);
      l.lock();
      if (r == 0) {
        _cv.wait(l, [&] { return !_reading || !_active; });
        continue;
      }
    } else if (freq) {
      _muted = true;
      l.unlock();
      r = birriasdr_set_center_freq(_dev, static_cast<uint64_t>(std::llround(want.freq)));
      l.lock();
      if (r == 0) {
        _applied.freq = _st.centre_hz = want.freq;
        _st.gen++;
        _skip = static_cast<int64_t>(kSettleS * _st.fs);
      } else if (r == BIRRIASDR_ERROR_UNSUPPORTED) {
        _applied.freq = want.freq;  // (out of the chip's range: asked once; no bank then says it is there)
      }
      _muted = false;
    } else {
      _gain_wait = -1;
      l.unlock();
      r = apply_gain(want);
      l.lock();
      if (r == 0) _applied.agc = want.agc, _applied.gain_db = want.gain_db;
      _gain_wait = static_cast<int64_t>(kSettleS * _st.fs);
    }
    if (r != 0) _cv.wait_for(l, std::chrono::milliseconds(5));
  }
}

void Mt7921Rx::samples_cb(const int16_t *iq, uint32_t n, uint64_t, void *self) {
  static_cast<Mt7921Rx *>(self)->on_samples(iq, n);
}

void Mt7921Rx::gap_cb(const birriasdr_recovery_event *e, void *self) { static_cast<Mt7921Rx *>(self)->on_gap(e->error); }

void Mt7921Rx::on_gap(int error) {
  _have = 0;
  _hole = true;
  KP_LOGD("mt7921: a gap in the stream: %s", birriasdr_strerror(error));
}

// The worker, inside the library's read: fill banks and hand them on.
void Mt7921Rx::on_samples(const int16_t *iq, uint32_t n) {
  if (!_active) {
    birriasdr_cancel_async(_dev);
    return;
  }
  wsdr::BankMeta m;
  {
    std::lock_guard<std::mutex> l(_m);
    if (_muted || _skip > 0) {
      if (!_muted) _skip -= n;
      _have = 0;
      return;
    }
    m.gen = _st.gen;
    m.fs = _st.fs;
    m.centre_hz = _st.centre_hz;
    m.gain_db = _applied.agc || _gain_wait != 0 ? -1 : _applied.gain_db;
    if (_gain_wait > 0) _gain_wait = std::max<int64_t>(0, _gain_wait - n);
  }
  if (m.gen != _bank_gen) {
    _bank_gen = m.gen;
    _have = 0;
    _hole = false;
    _seq = 0;
    _clock = MissedBanks(kBank / m.fs);
  }
  while (n > 0) {
    const size_t k = std::min<size_t>(n, kBank - _have);
    for (size_t i = 0; i < k; i++) _bank[_have + i] = mt7921_word(iq[2 * i], iq[2 * i + 1]);
    _have += k;
    iq += 2 * k;
    n -= static_cast<uint32_t>(k);
    if (_have < kBank) break;
    _have = 0;
    m.gap = _clock.arrived(steady_s(), _hole);
    _hole = false;
    _seq += m.gap;
    m.seq = _seq++;
    {
      std::lock_guard<std::mutex> l(_m);
      _st.banks++;
      _st.drops += m.gap;
      _st.state = wsdr::RxState::Streaming;
      _st.error.clear();
    }
    _sink(reinterpret_cast<const uint8_t *>(_bank.data()), kBank * 8, m);
  }
}

}  // namespace kp
