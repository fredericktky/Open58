#include "mt7921_split.h"

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "cuda_runtime.h"
#include "cuda_split80.h"
#include "log.h"
#include "split80.h"

namespace kp {

namespace {
constexpr double kSide = 20e6, kReach = 3.5e6;  // a half's stream lies this far from the centre; how far off it a channel may be
constexpr size_t kBank = 8192;
}  // namespace

void boost_thread(const char *what, int nice);  // radio.cpp

static std::atomic<bool> &split_flag() {
  static std::atomic<bool> on{std::getenv("KEPYUR_SPLIT") != nullptr};
  return on;
}
bool mt7921_split_on() { return split_flag(); }
void set_mt7921_split(bool on) { split_flag() = on; }

class SplitHub {
public:
  static std::shared_ptr<SplitHub> at(Logger_t log, int bus, const std::string &port) {
    static std::mutex m;
    static std::map<std::string, std::weak_ptr<SplitHub>> all;
    std::lock_guard<std::mutex> l(m);
    auto &w = all[std::to_string(bus) + ":" + port];
    auto h = w.lock();
    if (!h) w = h = std::make_shared<SplitHub>(std::move(log), bus, port);
    return h;
  }
  SplitHub(Logger_t log, int bus, std::string port) : _rx(std::move(log), true), _bus(bus), _port(std::move(port)) {}
  ~SplitHub() {
    _rx.close();
    {
      std::lock_guard<std::mutex> l(_qm);
      _quit = true;
    }
    _qcv.notify_one();
    if (_splitter.joinable()) _splitter.join();
  }

  void open(int half, const wsdr::RxSettings &s) {
    std::lock_guard<std::mutex> o(_open_m);  // (both halves open at once when the page loads)
    const auto st = _rx.status().state;
    if (!_opened || st == wsdr::RxState::Error || st == wsdr::RxState::Lost) {
      _rx.close();
      _opened = false;
      wsdr::RxSettings w = s;
      w.rate_sel = 0;
      w.freq = 5676.5e6;
      w.agc = false;
      w.gain_db = 30;
      _rx.open(w, _bus, _port, -1);
      _opened = true;
      _rx.start([this](const uint8_t *b, size_t, const wsdr::BankMeta &m) { push(b, m); });
      if (!_splitter.joinable()) _splitter = std::thread([this] { split_loop(); });
    }
    std::lock_guard<std::mutex> l(_m);
    _h[half].set = s;  // (asked stays: a reopened radio does not tune again)
  }
  void leave(int half) {
    take(half, nullptr);
    std::lock_guard<std::mutex> l(_m);
    _h[half].asked = false;
  }
  void take(int half, wsdr::BankSink sink) {
    std::lock_guard<std::mutex> d(_deliver);  // (after this no bank is on its way into the old one)
    _h[half].sink = std::move(sink);
    _h[half].last = -1;
  }
  void set(int half, const wsdr::RxSettings &s) {
    std::lock_guard<std::mutex> l(_m);
    Half &me = _h[half], &other = _h[1 - half];
    if (!me.asked || me.set.freq != s.freq) me.own_gen++;
    me.set = s;
    me.asked = true;
    // the centre: both channels in reach if they can be, else this one's stream on its channel
    double c;
    bool alone = false;
    if (other.asked && std::fabs(std::fabs(s.freq - other.set.freq) - 2 * kSide) <= 2 * kReach) {
      c = (s.freq + other.set.freq) / 2;
    } else if (other.asked && std::fabs(s.freq - other.set.freq) <= 2 * kReach) {
      c = (s.freq + other.set.freq) / 2 + kSide;
    } else {
      c = s.freq + (half ? -kSide : kSide);
      alone = true;  // (its gain too: the other hears nothing now)
      if (other.asked)
        KP_LOGD("split: %.0f and %.0f MHz do not fit in one adapter (34 to 46 MHz apart do): half %c waits", s.freq / 1e6,
                other.set.freq / 1e6, 'a' + 1 - half);
    }
    wsdr::RxSettings w = _rx.settings();
    // one gain: the lower of the two, so that the stronger signal is not driven into overload
    double g = s.agc ? -1 : s.gain_db;
    if (other.asked && !alone && !other.set.agc) g = g < 0 ? other.set.gain_db : std::min(g, other.set.gain_db);
    w.agc = false;
    if (g >= 0) w.gain_db = g;
    if (w.freq != c) KP_LOGD("split: centre %.1f MHz", c / 1e6);
    w.freq = c;
    _rx.set(w);
  }
  wsdr::RxSettings settings(int half) const {
    std::lock_guard<std::mutex> l(_m);
    return _h[half].set;
  }
  wsdr::RxStatus status(int half) const {
    wsdr::RxStatus s = _rx.status();
    std::lock_guard<std::mutex> l(_m);
    s.gen += _h[half].own_gen;
    s.fs = 40e6;
    s.banks /= 2, s.drops /= 2;
    return s;
  }
  wsdr::RxCaps caps() const { return _rx.caps(); }

private:
  struct Half {
    wsdr::RxSettings set;
    bool asked = false;  // tuned since it opened (what it opens with is no channel)
    uint32_t own_gen = 0;
    wsdr::BankSink sink;  // _deliver's
    int64_t last = -1;
    uint32_t last_gen = 0;
  };

  // The library's reading thread: copy only. It takes most of a core at 80 MS/s, and the chip holds 0.8 ms.
  void push(const uint8_t *b, const wsdr::BankMeta &m) {
    thread_local bool boosted = false;
    if (!boosted) boosted = true, boost_thread("split usb", -19);
    std::vector<uint8_t> v;
    {
      std::lock_guard<std::mutex> l(_qm);
      if (!_pool.empty()) v = std::move(_pool.back()), _pool.pop_back();
    }
    v.assign(b, b + kBank * 8);
    {
      std::lock_guard<std::mutex> l(_qm);
      if (_q.size() >= 400) {  // 40 ms behind: this one is lost (a gap before the next)
        _lost++;
        _pool.push_back(std::move(v));
        return;
      }
      wsdr::BankMeta o = m;
      o.gap += _lost;
      _lost = 0;
      _q.emplace_back(std::move(v), o);
    }
    _qcv.notify_one();
  }
  void split_loop() {
    boost_thread("splitter", -10);
    std::unique_ptr<hdz::cuda::Split80> gpu;
    if (hdz::cuda::available(hdz::cuda::kStageSplit80)) {
      auto g = std::make_unique<hdz::cuda::Split80>();
      if (g->init()) {
        gpu = std::move(g);
        KP_LOGI("split: using NVIDIA CUDA Split80");
      }
    }
    constexpr size_t kGpuBatchBanks = 32;  // 32 x 8192 = 262144 words (3.28 ms @ 80 MS/s = 16 full 40 MS/s banks/half)
    std::vector<uint64_t> g_in, g_lo, g_hi;
    std::vector<wsdr::BankMeta> g_meta;
    if (gpu) {
      g_in.reserve(kGpuBatchBanks * kBank);
      g_lo.resize(kGpuBatchBanks * kBank / 2);
      g_hi.resize(kGpuBatchBanks * kBank / 2);
      g_meta.reserve(kGpuBatchBanks);
    }

    const auto flush_gpu = [&] {
      if (g_meta.empty()) return;
      const size_t nb = g_meta.size();
      const size_t total_n = nb * kBank;
      if (gpu && gpu->run(g_in.data(), total_n, g_lo.data(), g_hi.data())) {
        std::lock_guard<std::mutex> d(_deliver);
        for (size_t i = 0; i < nb; i++) {
          const uint64_t at = _n++;
          const size_t part = at & 1;
          if (!part) _first = at;
          std::memcpy(_out[0].data() + part * kBank / 2, g_lo.data() + i * (kBank / 2), (kBank / 2) * sizeof(uint64_t));
          std::memcpy(_out[1].data() + part * kBank / 2, g_hi.data() + i * (kBank / 2), (kBank / 2) * sizeof(uint64_t));
          if (part && _first + 1 == at) deliver_pair(g_meta[i], at);
        }
      } else {
        gpu.reset();
        for (size_t i = 0; i < nb; i++) on_bank(reinterpret_cast<const uint8_t *>(g_in.data() + i * kBank), g_meta[i]);
      }
      g_in.clear();
      g_meta.clear();
    };

    for (;;) {
      std::pair<std::vector<uint8_t>, wsdr::BankMeta> x;
      {
        std::unique_lock<std::mutex> l(_qm);
        _qcv.wait(l, [&] { return _quit || !_q.empty(); });
        if (_quit) return;
        x = std::move(_q.front());
        _q.pop_front();
      }
      if (gpu) {
        const wsdr::BankMeta &m = x.second;
        bool reset_now = false;
        double off_lo = 0, off_hi = 0;
        bool set_lo = false, set_hi = false;
        if (m.gen != _gen || m.gap != 0) {
          flush_gpu();
          reset_now = true;
        } else if (!g_meta.empty() && g_meta[0].centre_hz != m.centre_hz) {
          flush_gpu();
        }
        if (reset_now) {
          std::lock_guard<std::mutex> d(_deliver);
          if (m.gen != _gen) _gen = m.gen, _n = 0, _at[0] = _at[1] = 0, _h[0].last = _h[1].last = -1;
          if (m.gap) _n += m.gap;
          _split.reset();
          gpu->reset();
        }
        if (g_meta.empty()) {
          std::lock_guard<std::mutex> l(_m);
          for (Half &h : _h) {
            if (!h.asked) continue;
            const int side = h.set.freq < m.centre_hz ? 0 : 1;
            const double off = h.set.freq - (m.centre_hz + (side ? kSide : -kSide));
            if (std::fabs(off) <= kReach + 1e3) {
              _at[side] = h.set.freq;
              if (side == 0) off_lo = off, set_lo = true;
              else off_hi = off, set_hi = true;
            }
          }
          if (set_lo) gpu->set_offset(0, off_lo), _split.set_offset(0, off_lo);
          if (set_hi) gpu->set_offset(1, off_hi), _split.set_offset(1, off_hi);
        }
        const uint64_t *w = reinterpret_cast<const uint64_t *>(x.first.data());
        g_in.insert(g_in.end(), w, w + kBank);
        g_meta.push_back(m);
        if (g_meta.size() >= kGpuBatchBanks) flush_gpu();
      } else {
        on_bank(x.first.data(), x.second);
      }
      std::lock_guard<std::mutex> l(_qm);
      if (_pool.size() < 400) _pool.push_back(std::move(x.first));
    }
  }
  void deliver_pair(const wsdr::BankMeta &m, uint64_t at) {
    for (Half &h : _h) {
      if (!h.sink) continue;
      wsdr::BankMeta o = m;
      int side;
      double want;
      {
        std::lock_guard<std::mutex> l(_m);
        // (before its first tune a half gets its stream as it is: the radio tunes only once banks arrive)
        side = !h.asked ? int(&h - _h) : h.set.freq < m.centre_hz ? 0 : 1;
        o.centre_hz = h.asked ? _at[side] : m.centre_hz + (side ? kSide : -kSide);
        want = h.asked ? h.set.freq : o.centre_hz;
        o.shift_hz = 0;
        o.gen = m.gen + h.own_gen;
      }
      if (o.centre_hz != want) continue;  // (out of reach, or not there yet: this half waits)
      const auto seq = static_cast<int64_t>(at / 2);
      if (o.gen != h.last_gen) h.last_gen = o.gen, h.last = -1;
      o.gap = h.last < 0 ? 0 : static_cast<uint32_t>(seq - h.last - 1);
      h.last = seq;
      o.seq = static_cast<uint64_t>(seq);
      o.fs = 40e6;
      h.sink(reinterpret_cast<const uint8_t *>(_out[side].data()), kBank * 8, o);
    }
  }
  void on_bank(const uint8_t *b, const wsdr::BankMeta &m) {
    std::lock_guard<std::mutex> d(_deliver);
    if (m.gen != _gen) _gen = m.gen, _n = 0, _at[0] = _at[1] = 0, _split.reset(), _h[0].last = _h[1].last = -1;
    if (m.gap) _n += m.gap, _split.reset();
    const uint64_t at = _n++;
    const size_t part = at & 1;
    if (!part) _first = at;
    if (!part) {  // each channel to its stream's centre, where HDZero is empty (the decoder's DC repair is there)
      std::lock_guard<std::mutex> l(_m);
      for (Half &h : _h) {
        if (!h.asked) continue;
        const int side = h.set.freq < m.centre_hz ? 0 : 1;
        const double off = h.set.freq - (m.centre_hz + (side ? kSide : -kSide));
        if (std::fabs(off) <= kReach + 1e3) _split.set_offset(side, off), _at[side] = h.set.freq;
      }
    }
    _split.run(reinterpret_cast<const uint64_t *>(b), kBank, _out[0].data() + part * kBank / 2, _out[1].data() + part * kBank / 2);
    if (!part || _first + 1 != at) return;
    deliver_pair(m, at);
  }

  Mt7921Rx _rx;
  int _bus;
  std::string _port;
  std::mutex _open_m;
  bool _opened = false;
  mutable std::mutex _m;  // the halves' settings; taken inside _deliver, never the other way round
  std::mutex _deliver;
  std::mutex _qm;
  std::condition_variable _qcv;
  std::deque<std::pair<std::vector<uint8_t>, wsdr::BankMeta>> _q;
  std::vector<std::vector<uint8_t>> _pool;
  uint32_t _lost = 0;
  bool _quit = false;
  std::thread _splitter;
  Half _h[2];
  // the stream's thread
  Split80 _split;
  std::vector<uint64_t> _out[2]{std::vector<uint64_t>(kBank), std::vector<uint64_t>(kBank)};
  uint32_t _gen = 0;
  uint64_t _n = 0, _first = 1;
  double _at[2] = {0, 0};  // the frequency at 0 Hz of each stream
};

void Mt7921Half::open(const wsdr::RxSettings &s, int bus, const std::string &port, int) {
  if (!_hub) _hub = SplitHub::at(_log, bus, port.substr(0, port.size() - 1));
  _hub->take(_half, nullptr);
  _hub->open(_half, s);
}
void Mt7921Half::close() {
  if (_hub) _hub->leave(_half);
  _hub.reset();
}
void Mt7921Half::start(wsdr::BankSink sink) { _hub->take(_half, std::move(sink)); }
void Mt7921Half::stop() { if (_hub) _hub->take(_half, nullptr); }
void Mt7921Half::set(const wsdr::RxSettings &s) { _hub->set(_half, s); }
wsdr::RxSettings Mt7921Half::settings() const { return _hub->settings(_half); }
wsdr::RxStatus Mt7921Half::status() const { return _hub ? _hub->status(_half) : wsdr::RxStatus{}; }
wsdr::RxCaps Mt7921Half::caps() const { return _hub->caps(); }

}  // namespace kp
