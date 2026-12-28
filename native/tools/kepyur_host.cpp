// kepyur-host: local HTTP + WebSocket server for multi-adapter native FPV reception on Windows / desktop.
// Serves the built Svelte UI (build/web/site) on http://127.0.0.1:<port>/ and exposes:
//   GET /api/info                  host capabilities
//   GET /api/adapters              connected supported RTL8812BU adapters (JSON array)
//   GET /api/channels              standard 5.8 GHz FPV channels (JSON array)
//   GET /api/sessions              active adapter sessions (JSON array, for OBS / read-only viewers)
//   WS  /ws/adapter?bus=N&port=P   one kp::Radio per connection (same text commands as web/kepyur_web.cpp;
//                                  binary frames = 16-byte header + opaque RGBA pixels, paced by "ack")
//   WS  /ws/race                   the race's message board (race/race_bus.h) and the RotorHazard connection
//   WS  /ws/stream                 a live stream's video, on to ffmpeg (race/stream_out.h)
//   GET /api/rec, /api/rec/list    recordings going on / on disk; POST start, stop, delete, reveal; PUT /api/rec/race
//   GET /rec/ID/FILE               a recording's file, any part of it (Range)
//   WS  /ws/view?bus=N&port=P      read-only viewer mirroring an active adapter session (also accepts slot=N or id=N:P)
//
// Usage:
//   kepyur-host [--port 8080] [--site build/web/site] [--open] [--rec-dir DIR]
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "adapters_usb.h"
#include "cores.h"
#include "log.h"
#include "radio.h"
#include "spectrum.h"
#include "ws_server.h"
// (after the radio's: these bring in windows.h, whose macros its headers do not take)
#include "race/race_bus.h"
#include "race/rec_store.h"
#include "race/rh_client.h"
#include "race/stream_out.h"

#ifdef _WIN32
#include <mstcpip.h>
#include <shellapi.h>
#ifndef SIO_LOOPBACK_FAST_PATH
#define SIO_LOOPBACK_FAST_PATH _WSAIOW(IOC_VENDOR, 16)
#endif
#endif

namespace fs = std::filesystem;

namespace kp {
struct EmbeddedAsset {
  const char *path;
  const uint8_t *data;
  size_t size;
};
const EmbeddedAsset *find_embedded_asset(const std::string &path);
size_t embedded_asset_count();
}  // namespace kp

namespace {

std::atomic<bool> g_stop{false};
kp::ws::Socket g_listen_sock = kp::ws::kInvalidSocket;
// Serialize USB 2 -> USB 3 switches so two feeds connecting at once never race on re-enumeration.
std::mutex g_usb3_mutex;
kp::RecStore g_rec;
kp::RaceBus g_bus;
kp::RhClient g_rh{g_bus};

int64_t epoch_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string jstr(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}

std::string channels_json() {
  std::string o = "[";
  for (const auto &c : kp::fpv_channels())
    o += std::string(o.size() > 1 ? "," : "") + "{\"name\":\"" + c.name + "\",\"mhz\":" +
         std::to_string(static_cast<int>(c.mhz)) + "}";
  return o + "]";
}

const char *mime_type(const fs::path &p) {
  const std::string ext = kp::ws::lower_ascii(p.extension().string());
  if (ext == ".html") return "text/html; charset=utf-8";
  if (ext == ".js" || ext == ".mjs") return "text/javascript; charset=utf-8";
  if (ext == ".css") return "text/css; charset=utf-8";
  if (ext == ".json") return "application/json; charset=utf-8";
  if (ext == ".svg") return "image/svg+xml";
  if (ext == ".png") return "image/png";
  if (ext == ".bmp") return "image/bmp";
  if (ext == ".ttf") return "font/ttf";
  if (ext == ".woff2") return "font/woff2";
  if (ext == ".wasm") return "application/wasm";
  if (ext == ".mp4") return "video/mp4";
  if (ext == ".jsonl") return "text/plain; charset=utf-8";
  if (ext == ".webmanifest") return "application/manifest+json";
  return "application/octet-stream";
}

fs::path default_site_dir(const char *argv0) {
  std::vector<fs::path> candidates;
  if (argv0 && *argv0) {
    std::error_code ec;
    const fs::path exe = fs::weakly_canonical(fs::path(argv0), ec);
    if (!ec) {
      candidates.push_back(exe.parent_path() / ".." / "web" / "site");
      candidates.push_back(exe.parent_path() / "site");
    }
  }
  candidates.push_back(fs::current_path() / "build" / "web" / "site");
  candidates.push_back(fs::current_path() / "site");
  for (const auto &c : candidates) {
    std::error_code ec;
    if (fs::exists(c / "index.html", ec)) return fs::weakly_canonical(c, ec);
  }
  return fs::current_path() / "build" / "web" / "site";
}

bool serve_static_file(kp::ws::Socket s, const fs::path &site_root, const std::string &req_path, bool prefer_disk) {
  std::string rel = req_path;
  if (rel.empty() || rel[0] != '/') rel = "/" + rel;
  if (rel.back() == '/') rel += "index.html";
  // Reject path traversal and backslashes
  if (rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos) {
    kp::ws::send_http_text(s, 403, "Forbidden", "text/plain", "forbidden");
    return true;
  }

  auto try_embedded = [&]() -> bool {
    if (const auto *a = kp::find_embedded_asset(rel)) {
      kp::ws::send_http(s, 200, "OK", mime_type(fs::path(rel)), reinterpret_cast<const char *>(a->data), a->size);
      return true;
    }
    return false;
  };

  auto try_disk = [&]() -> bool {
    if (site_root.empty()) return false;
    std::error_code ec;
    fs::path full = fs::weakly_canonical(site_root / rel.substr(1), ec);
    if (ec || !fs::is_regular_file(full, ec)) return false;
    const std::string root_s = site_root.string();
    const std::string full_s = full.string();
    const bool inside = full_s.size() > root_s.size() && full_s.compare(0, root_s.size(), root_s) == 0 &&
                        (full_s[root_s.size()] == '/' || full_s[root_s.size()] == '\\');
    if (!inside) return false;
    std::ifstream in(full, std::ios::binary);
    if (!in) return false;
    std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    kp::ws::send_http(s, 200, "OK", mime_type(full), data.data(), data.size());
    return true;
  };

  if (prefer_disk) {
    if (try_disk() || try_embedded()) return true;
  } else {
    if (try_embedded() || try_disk()) return true;
  }
  kp::ws::send_http_text(s, 404, "Not Found", "text/plain", "not found");
  return true;
}

#ifdef __AVX2__
constexpr const char *kBuildArch = "AVX2+FMA";
#else
constexpr const char *kBuildArch = "SSE2";
#endif

// Binary frame wire formats:
//   KPFR (whole frame): 16-byte little-endian header + width*height*4 RGBX pixels
//     [0..3]  magic 0x5246504B ('K','P','F','R')
//     [4..5]  uint16 width
//     [6..7]  uint16 height
//     [8..15] int64  timestamp_ms
//   KPST (low-latency strip): 20-byte little-endian header + width*(y1-y0)*4 RGBX pixels
//     [0..3]  magic 0x5453504B ('K','P','S','T')
//     [4..5]  uint16 width
//     [6..7]  uint16 height
//     [8..9]  uint16 y0 (inclusive)
//     [10..11] uint16 y1 (exclusive)
//     [12..19] int64  timestamp_ms
// Each packet reserves kWsHeadroom bytes ahead of the header so send_preframed_binary() transmits
// the WebSocket header + payload in one send() call with no extra copy.
constexpr size_t kWsHeadroom = kp::ws::Connection::kFrameHeadroom;
constexpr size_t kKpfrHeader = 16;
constexpr size_t kKpstHeader = 20;
constexpr size_t kMaxPool = 32;  // frames in use at once: a recording's queue (20), the senders', the viewers'

struct FramePacket {
  std::vector<uint8_t> bytes;
  size_t frame_offset = 0;
  size_t frame_len = 0;
  int width = 0, height = 0;
};

// Per-viewer latest-value mailbox. AdapterWsSession only drops pointers/strings under `m` and notifies `cv`,
// so a slow or stalled OBS Browser Source can never block the radio decoder or the main Open58 window.
struct ViewerSink {
  std::mutex m;
  std::condition_variable cv;
  std::shared_ptr<const FramePacket> pending_frame;
  std::string pending_status;
  std::string pending_osd;
  bool has_status = false;
  bool has_osd = false;
  bool ack_ready = true;
  bool detached = false;
  bool stop = false;
};

// Shared broadcast hub owned by an active AdapterWsSession and referenced by read-only ViewerWsSessions.
struct SessionHub {
  int slot = -1;
  int bus = -1;
  std::string port;

  std::mutex m;
  bool closed = false;
  std::vector<std::shared_ptr<ViewerSink>> viewers;
  std::atomic<int> viewer_count{0};
  std::shared_ptr<const FramePacket> last_frame;
  std::string last_status;
  std::string last_osd;

  void attach(const std::shared_ptr<ViewerSink> &v) {
    std::shared_ptr<const FramePacket> snap_frame;
    std::string snap_status, snap_osd;
    {
      std::lock_guard<std::mutex> l(m);
      if (closed) {
        std::lock_guard<std::mutex> vl(v->m);
        v->detached = true;
        v->cv.notify_all();
        return;
      }
      viewers.push_back(v);
      viewer_count.store(static_cast<int>(viewers.size()), std::memory_order_relaxed);
      snap_frame = last_frame;
      snap_status = last_status;
      snap_osd = last_osd;
    }
    if (snap_frame || !snap_status.empty() || !snap_osd.empty()) {
      std::lock_guard<std::mutex> vl(v->m);
      if (snap_frame) v->pending_frame = std::move(snap_frame);
      if (!snap_status.empty()) { v->pending_status = std::move(snap_status); v->has_status = true; }
      if (!snap_osd.empty()) { v->pending_osd = std::move(snap_osd); v->has_osd = true; }
      v->cv.notify_one();
    }
  }

  void detach(const std::shared_ptr<ViewerSink> &v) {
    std::lock_guard<std::mutex> l(m);
    viewers.erase(std::remove(viewers.begin(), viewers.end(), v), viewers.end());
    viewer_count.store(static_cast<int>(viewers.size()), std::memory_order_relaxed);
  }

  void publish_frame(const std::shared_ptr<const FramePacket> &pkt) {
    std::vector<std::shared_ptr<ViewerSink>> targets;
    {
      std::lock_guard<std::mutex> l(m);
      last_frame = pkt;
      if (viewers.empty()) return;
      targets = viewers;
    }
    for (auto &v : targets) {
      std::lock_guard<std::mutex> vl(v->m);
      v->pending_frame = pkt;
      v->cv.notify_one();
    }
  }

  void publish_status(const std::string &json) {
    std::vector<std::shared_ptr<ViewerSink>> targets;
    {
      std::lock_guard<std::mutex> l(m);
      last_status = json;
      if (viewers.empty()) return;
      targets = viewers;
    }
    for (auto &v : targets) {
      std::lock_guard<std::mutex> vl(v->m);
      v->pending_status = json;
      v->has_status = true;
      v->cv.notify_one();
    }
  }

  void publish_osd(const std::string &json) {
    std::vector<std::shared_ptr<ViewerSink>> targets;
    {
      std::lock_guard<std::mutex> l(m);
      last_osd = json;
      if (viewers.empty()) return;
      targets = viewers;
    }
    for (auto &v : targets) {
      std::lock_guard<std::mutex> vl(v->m);
      v->pending_osd = json;
      v->has_osd = true;
      v->cv.notify_one();
    }
  }

  void close_all() {
    std::vector<std::shared_ptr<ViewerSink>> targets;
    {
      std::lock_guard<std::mutex> l(m);
      closed = true;
      targets.swap(viewers);
      viewer_count.store(0, std::memory_order_relaxed);
    }
    for (auto &v : targets) {
      std::lock_guard<std::mutex> vl(v->m);
      v->detached = true;
      v->cv.notify_all();
    }
  }
};

class SessionRegistry {
public:
  void add(const std::shared_ptr<SessionHub> &h) {
    {
      std::lock_guard<std::mutex> l(_m);
      _hubs.push_back(h);
    }
    _cv.notify_all();
  }

  void update(const std::shared_ptr<SessionHub> &h, int bus, const std::string &port) {
    {
      std::lock_guard<std::mutex> l(_m);
      h->bus = bus;
      h->port = port;
    }
    _cv.notify_all();
  }

  void remove(const std::shared_ptr<SessionHub> &h) {
    {
      std::lock_guard<std::mutex> l(_m);
      _hubs.erase(std::remove(_hubs.begin(), _hubs.end(), h), _hubs.end());
    }
    h->close_all();
    _cv.notify_all();
  }

  std::shared_ptr<SessionHub> find(int slot, int bus, const std::string &port) {
    std::lock_guard<std::mutex> l(_m);
    if (slot >= 0) {
      for (const auto &h : _hubs) {
        if (h->slot == slot) return h;
      }
      return nullptr;
    }
    if (bus >= 0 || !port.empty()) {
      for (const auto &h : _hubs) {
        const bool bus_ok = bus < 0 || h->bus == bus;
        const bool port_ok = port.empty() || h->port == port;
        if (bus_ok && port_ok) return h;
      }
      // Fallback: if bus changed across USB 3 re-enumeration, match by physical port path alone.
      if (!port.empty()) {
        for (const auto &h : _hubs) {
          if (h->port == port) return h;
        }
      }
      return nullptr;
    }
    return _hubs.empty() ? nullptr : _hubs.front();
  }

  void wait_change(int timeout_ms) {
    std::unique_lock<std::mutex> l(_m);
    _cv.wait_for(l, std::chrono::milliseconds(timeout_ms));
  }

  void notify_all() { _cv.notify_all(); }

  std::string to_json() {
    std::lock_guard<std::mutex> l(_m);
    std::string o = "[";
    bool first = true;
    for (const auto &h : _hubs) {
      if (!first) o += ",";
      first = false;
      o += "{\"slot\":" + std::to_string(h->slot) + ",\"bus\":" + std::to_string(h->bus) +
           ",\"port\":" + jstr(h->port) + ",\"viewers\":" + std::to_string(h->viewer_count.load()) + "}";
    }
    return o + "]";
  }

private:
  std::mutex _m;
  std::condition_variable _cv;
  std::vector<std::shared_ptr<SessionHub>> _hubs;
};

SessionRegistry g_registry;

class AdapterWsSession {
public:
  AdapterWsSession(kp::ws::Socket s, int bus, std::string port, int slot = -1)
      : _conn(s), _bus(bus), _port(std::move(port)), _slot(slot), _hub(std::make_shared<SessionHub>()) {
    _hub->slot = _slot;
    _hub->bus = _bus;
    _hub->port = _port;
  }

  void run(const kp::ws::HttpRequest &req) {
    if (!_conn.upgrade(req)) return;

    g_registry.add(_hub);
    _radio = std::make_unique<kp::Radio>([this](const kp::Frame &f) { on_frame(f); });

    std::thread cmd_th([this] { cmd_loop(); });
    std::thread frame_th([this] { frame_loop(); });
    std::thread status_th([this] { status_loop(); });

    std::string msg;
    bool is_bin = false;
    while (!_stop && !g_stop && _conn.recv_message(msg, &is_bin)) {
      if (is_bin) continue;
      if (msg == "ack" || msg.rfind("ack ", 0) == 0) {
        if (msg.size() > 4) {
          const double ms = std::atof(msg.c_str() + 4);
          if (ms > 0 && _radio) _radio->note_display(ms);
        }
        {
          std::lock_guard<std::mutex> l(_fm);
          _ack_ready = true;
        }
        _fcv.notify_one();
        continue;
      }
      {
        std::lock_guard<std::mutex> l(_cm);
        _cmds.push_back(std::move(msg));
      }
      _ccv.notify_one();
    }

    _stop = true;
    g_registry.remove(_hub);
    _ccv.notify_all();
    _fcv.notify_all();
    _conn.close();

    if (cmd_th.joinable()) cmd_th.join();
    if (frame_th.joinable()) frame_th.join();
    if (status_th.joinable()) status_th.join();
    if (_radio) _radio->close();
  }

private:
  void reply(const std::string &cmd, bool ok, const std::string &text, const std::string &extra = {}) {
    std::string j = "{\"ev\":\"reply\",\"cmd\":" + jstr(cmd) + ",\"ok\":" + (ok ? "true" : "false") +
                    ",\"text\":" + jstr(text) + extra + "}";
    _conn.send_text(j);
  }

  // Called on Radio's decoder thread: write strips into an exclusively-owned staging buffer, pre-frame the
  // WebSocket binary header once when the frame finishes, then publish as an immutable shared_ptr to both
  // the main sender and any attached read-only OBS viewers (zero extra copies).
  // A frame buffer nobody holds any more, or a new one. (Decoder thread only: others only ever let go of one.)
  static std::shared_ptr<FramePacket> take_packet(std::vector<std::shared_ptr<FramePacket>> &pool) {
    for (const auto &p : pool) {
      if (p.use_count() == 1) {
        std::atomic_thread_fence(std::memory_order_acquire);
        return p;
      }
    }
    auto p = std::make_shared<FramePacket>();
    if (pool.size() < kMaxPool) pool.push_back(p);
    return p;
  }

  void on_frame(const kp::Frame &f) {
    if (_stop || g_stop) return;
    if (f.width <= 0 || f.height <= 0) return;
    const int y0 = std::max(0, f.y0);
    const int y1 = std::min(f.height, f.y1);
    if (y1 <= y0) return;

    const size_t rowb = static_cast<size_t>(f.width) * 4;

    const bool rec = g_rec.wants(_slot);
    if (_low_latency.load(std::memory_order_relaxed)) {
      if (rec && y1 >= f.height) {  // recordings take whole pictures
        auto whole = take_packet(_rec_pool);
        whole->bytes.resize(rowb * static_cast<size_t>(f.height));
        std::memcpy(whole->bytes.data(), f.data, whole->bytes.size());
        const uint8_t *px = whole->bytes.data();
        g_rec.frame(_slot, std::move(whole), px, f.width, f.height);
      }
      if (!_staging) _staging = take_packet(_pool);
      const size_t strip_bytes = rowb * static_cast<size_t>(y1 - y0);
      const size_t payload_len = kKpstHeader + strip_bytes;
      const size_t total = kWsHeadroom + payload_len;
      if (_staging->bytes.size() != total) _staging->bytes.resize(total);
      uint8_t *pixels = _staging->bytes.data() + kWsHeadroom + kKpstHeader;
      std::memcpy(pixels, f.data + static_cast<size_t>(y0) * rowb, strip_bytes);

      const int64_t ts = epoch_ms();
      uint8_t *h = _staging->bytes.data() + kWsHeadroom;
      h[0] = 'K'; h[1] = 'P'; h[2] = 'S'; h[3] = 'T';
      h[4] = static_cast<uint8_t>(f.width & 0xFF);
      h[5] = static_cast<uint8_t>((f.width >> 8) & 0xFF);
      h[6] = static_cast<uint8_t>(f.height & 0xFF);
      h[7] = static_cast<uint8_t>((f.height >> 8) & 0xFF);
      h[8] = static_cast<uint8_t>(y0 & 0xFF);
      h[9] = static_cast<uint8_t>((y0 >> 8) & 0xFF);
      h[10] = static_cast<uint8_t>(y1 & 0xFF);
      h[11] = static_cast<uint8_t>((y1 >> 8) & 0xFF);
      for (int i = 0; i < 8; i++) h[12 + i] = static_cast<uint8_t>((static_cast<uint64_t>(ts) >> (i * 8)) & 0xFFu);
      const size_t ws_off = kp::ws::Connection::write_binary_header(_staging->bytes.data(), payload_len);
      _staging->frame_offset = ws_off;
      _staging->frame_len = (kWsHeadroom - ws_off) + payload_len;
      _staging->width = f.width;
      _staging->height = f.height;

      std::shared_ptr<const FramePacket> ready = _staging;
      {
        std::lock_guard<std::mutex> l(_fm);
        if (_pending) _skipped++;
        _staging.reset();
        _pending = ready;
      }
      _fcv.notify_one();

      if (_hub->viewer_count.load(std::memory_order_relaxed) > 0) {
        _hub->publish_frame(ready);
      }
      return;
    }

    if (!_staging) _staging = take_packet(_pool);

    const size_t pic_bytes = rowb * static_cast<size_t>(f.height);
    const size_t payload_len = kKpfrHeader + pic_bytes;
    const size_t total = kWsHeadroom + payload_len;
    if (_staging->bytes.size() != total) _staging->bytes.resize(total);
    uint8_t *pixels = _staging->bytes.data() + kWsHeadroom + kKpfrHeader;
    std::memcpy(pixels + static_cast<size_t>(y0) * rowb, f.data + static_cast<size_t>(y0) * rowb,
                static_cast<size_t>(y1 - y0) * rowb);
    if (y1 < f.height) return;

    const int64_t ts = epoch_ms();
    uint8_t *h = _staging->bytes.data() + kWsHeadroom;
    h[0] = 'K'; h[1] = 'P'; h[2] = 'F'; h[3] = 'R';
    h[4] = static_cast<uint8_t>(f.width & 0xFF);
    h[5] = static_cast<uint8_t>((f.width >> 8) & 0xFF);
    h[6] = static_cast<uint8_t>(f.height & 0xFF);
    h[7] = static_cast<uint8_t>((f.height >> 8) & 0xFF);
    for (int i = 0; i < 8; i++) h[8 + i] = static_cast<uint8_t>((static_cast<uint64_t>(ts) >> (i * 8)) & 0xFFu);
    const size_t ws_off = kp::ws::Connection::write_binary_header(_staging->bytes.data(), payload_len);
    _staging->frame_offset = ws_off;
    _staging->frame_len = (kWsHeadroom - ws_off) + payload_len;
    _staging->width = f.width;
    _staging->height = f.height;

    std::shared_ptr<const FramePacket> ready = _staging;
    {
      std::lock_guard<std::mutex> l(_fm);
      if (_pending) _skipped++;
      _staging.reset();
      _pending = ready;
    }
    _fcv.notify_one();
    if (rec) g_rec.frame(_slot, ready, ready->bytes.data() + kWsHeadroom + kKpfrHeader, f.width, f.height);

    if (_hub->viewer_count.load(std::memory_order_relaxed) > 0) {
      _hub->publish_frame(ready);
    }
  }

  void frame_loop() {
    while (!_stop && !g_stop) {
      std::shared_ptr<const FramePacket> pkt;
      {
        std::unique_lock<std::mutex> l(_fm);
        _fcv.wait_for(l, std::chrono::milliseconds(100), [&] {
          return _stop || g_stop || (_pending && _ack_ready);
        });
        if (_stop || g_stop) break;
        if (!_pending || !_ack_ready) continue;
        pkt = std::move(_pending);
        _ack_ready = false;
      }
      if (!_conn.send_preframed_binary(pkt->bytes.data(), pkt->frame_offset, pkt->frame_len)) {
        _stop = true;
        break;
      }
      _sent++;
    }
  }

  void status_loop() {
    uint32_t last_osd = 0;
    uint32_t last_spec = 0;
    std::string last_osd_json;
    kp::SpectrumFrame sf;
    int tick = 0;
    while (!_stop && !g_stop) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      if (_stop || g_stop) break;
      if (_radio) {
        const uint32_t sseq = _radio->spectrum_data(sf);
        if (sseq != 0 && sseq != last_spec) {
          last_spec = sseq;
          std::string j;
          j.reserve(128 + sf.bins_db.size() * 6);
          char hdr[160];
          std::snprintf(hdr, sizeof(hdr),
                        "{\"ev\":\"spectrum\",\"seq\":%u,\"start_mhz\":%.3f,\"end_mhz\":%.3f,\"floor_db\":%.1f,\"peak_db\":%.1f,\"bins\":[",
                        sf.seq, sf.start_hz / 1e6, sf.end_hz / 1e6, sf.floor_db, sf.peak_db);
          j += hdr;
          char num[16];
          for (size_t i = 0; i < sf.bins_db.size(); i++) {
            std::snprintf(num, sizeof(num), i ? ",%.1f" : "%.1f", sf.bins_db[i]);
            j += num;
          }
          j += "]}";
          if (!_conn.send_text(j)) { _stop = true; break; }
        }
      }
#if KP_HDZ
      if (_radio) {
        hdz::Osd o;
        const uint32_t gen = _radio->osd(o);
        if (gen != last_osd) {
          last_osd = gen;
          std::string j = "{\"ev\":\"osd\",\"gen\":" + std::to_string(gen) + ",\"cols\":" + std::to_string(o.cols) +
                          ",\"rows\":" + std::to_string(o.rows) + ",\"cells\":[";
          for (int r = 0; r < o.rows; r++)
            for (int c = 0; c < o.cols; c++) j += (r || c ? "," : "") + std::to_string(o.cell[r][c]);
          j += "]}";
          _hub->publish_osd(j);
          last_osd_json = j;
          if (!_conn.send_text(j)) { _stop = true; break; }
        }
      }
#endif
      const bool rec = g_rec.wants(_slot);
      if (rec && !last_osd_json.empty()) g_rec.osd(_slot, last_osd_json);  // (it leaves out what has not changed)
      if (++tick % 5 == 0 && _radio) {
        const std::string radio_st = _radio->status_json();
        if (rec) g_rec.aspect(_slot, radio_st.find("\"aspect\":\"16:9\"") != std::string::npos);
        const std::string j = "{\"ev\":\"status\",\"t\":" + std::to_string(epoch_ms()) +
                              ",\"sent\":" + std::to_string(_sent.load()) +
                              ",\"skipped\":" + std::to_string(_skipped.load()) +
                              ",\"viewers\":" + std::to_string(_hub->viewer_count.load()) +
                              ",\"rec\":" + (rec ? "true" : "false") +
                              ",\"st\":" + radio_st + "}";
        _hub->publish_status(j);
        if (!_conn.send_text(j)) { _stop = true; break; }
      }
    }
  }

  void cmd_loop() {
    while (!_stop && !g_stop) {
      std::string line;
      {
        std::unique_lock<std::mutex> l(_cm);
        _ccv.wait(l, [&] { return _stop || g_stop || !_cmds.empty(); });
        if (_stop || g_stop) break;
        line = std::move(_cmds.front());
        _cmds.pop_front();
      }
      handle_cmd(line);
    }
  }

  void handle_cmd(const std::string &line) {
    std::istringstream in(line);
    std::string op;
    in >> op;
    auto args = [&](auto &...v) {
      if ((in >> ... >> v)) return true;
      reply(op, false, "bad arguments");
      return false;
    };
    const auto kind_of = [](int k) { return k == 1 ? kp::Kind::Hdz : kp::Kind::Analog; };
    try {
      if (op == "usb3") {
        std::lock_guard<std::mutex> lk(g_usb3_mutex);
        const auto r = kp::switch_adapter_usb3(_bus, _port, /*wait=*/true, /*timeout_ms=*/6000);
        if (!r.found) {
          reply(op, false, r.detail.empty() ? "NotFound" : r.detail);
          return;
        }
        _bus = r.after.bus;
        _port = r.after.port;
        g_registry.update(_hub, _bus, _port);
        const std::string extra = ",\"bus\":" + std::to_string(_bus) + ",\"port\":" + jstr(_port) +
                                  ",\"usb\":" + std::to_string(r.after.superspeed ? 3 : 2);
        reply(op, !r.timed_out && r.status != wsdr::Usb3Switch::Failed,
              wsdr::usb3_switch_name(r.status), extra);
      } else if (op == "open") {
        // Automatically switch to USB 3 if needed, serialized across feeds so re-enumeration is unambiguous.
        {
          std::lock_guard<std::mutex> lk(g_usb3_mutex);
          const auto r = kp::switch_adapter_usb3(_bus, _port, /*wait=*/true, /*timeout_ms=*/6000);
          if (!r.found) {
            reply(op, false, r.detail.empty() ? "no supported adapter found" : r.detail);
            return;
          }
          if (r.timed_out || r.status == wsdr::Usb3Switch::Failed) {
            reply(op, false, r.detail.empty() ? "USB 3 switch failed" : r.detail);
            return;
          }
          _bus = r.after.bus;
          _port = r.after.port;
          g_registry.update(_hub, _bus, _port);
        }
        _radio->open(-1, _bus, _port);
        const std::string extra = ",\"bus\":" + std::to_string(_bus) + ",\"port\":" + jstr(_port);
        reply(op, true, _radio->superspeed() ? "USB 3" : "USB 2", extra);
      } else if (op == "close") {
        _radio->close();
        reply(op, true, "closed");
      } else if (op == "idle") {
        _radio->idle();
        reply(op, true, "idle");
      } else if (op == "scan") {
        int systems = 0, kind = 0;
        double hz = 0;
        if (!args(systems, hz, kind)) return;
        _radio->scan(systems, hz, kind_of(kind));
        reply(op, true, "scanning");
      } else if (op == "stop") {
        _radio->stop_scan();
        reply(op, true, "stopped");
      } else if (op == "watch") {
        double hz = 0;
        int kind = 0;
        if (!args(hz, kind)) return;
        _radio->watch(hz, kind_of(kind));
        reply(op, true, "watching");
      } else if (op == "channels") {
        reply(op, true, channels_json());
      } else if (op == "diversity") {
        int d = 0;
        if (!args(d)) return;
        _radio->set_diversity(d == 2 ? kp::Diversity::Best : d == 1 ? kp::Diversity::Combine : kp::Diversity::One);
        reply(op, true, std::to_string(d));
      } else if (op == "autokind") {
        int on = 1;
        if (!args(on)) return;
        _radio->set_auto_kind(on != 0);
        reply(op, true, on ? "on" : "off");
      } else if (op == "hide") {  // HDZero block hiding 0|1, at once (Radio::set_hide_blocks)
        int on = 1;
        if (!args(on)) return;
        _radio->set_hide_blocks(on != 0);
        reply(op, true, on ? "on" : "off");
      } else if (op == "comb") {
        int on = 0;
        if (!args(on)) return;
        _radio->set_comb(on != 0);
        reply(op, true, on ? "on" : "off");
      } else if (op == "smooth") {
        int on = 1;
        if (!args(on)) return;
        _radio->set_smooth_lines(on != 0);
        reply(op, true, on ? "on" : "off");
      } else if (op == "lowlat") {
        int on = 0;
        if (!args(on)) return;
        _low_latency.store(on != 0, std::memory_order_relaxed);
        _radio->set_strips(on != 0);
        reply(op, true, on ? "on" : "off");
      } else if (op == "watchrate") {
        int r = 1;
        if (!args(r)) return;
        _radio->set_watch_rate(r);
        reply(op, true, std::to_string(r));
      } else if (op == "test") {
        int r = 2;
        double secs = 20;
        if (!args(r, secs)) return;
        _radio->stream_test(r, secs);
        reply(op, true, "stream test started");
      } else if (op == "spectrum") {
        double start_hz = 5640e6, end_hz = 5960e6;
        if (!(in >> start_hz >> end_hz)) {
          start_hz = 5640e6;
          end_hz = 5960e6;
        }
        _radio->spectrum(start_hz, end_hz);
        reply(op, true, "spectrum");
      } else {
        reply(op, false, "unknown command");
      }
    } catch (const std::exception &e) {
      reply(op, false, e.what());
    }
  }

  kp::ws::Connection _conn;
  int _bus = -1;
  std::string _port;
  int _slot = -1;
  std::shared_ptr<SessionHub> _hub;
  std::unique_ptr<kp::Radio> _radio;
  std::atomic<bool> _stop{false};
  std::atomic<bool> _low_latency{false};

  std::mutex _cm;
  std::condition_variable _ccv;
  std::deque<std::string> _cmds;

  std::shared_ptr<FramePacket> _staging;  // decoder thread only
  std::vector<std::shared_ptr<FramePacket>> _pool, _rec_pool;  // decoder thread only
  std::mutex _fm;
  std::condition_variable _fcv;
  std::shared_ptr<const FramePacket> _pending;
  bool _ack_ready = true;
  std::atomic<uint64_t> _sent{0}, _skipped{0};
};

// Read-only WebSocket viewer for OBS Browser Source (and secondary windows). Mirrors frames, status, and OSD
// from a matching active AdapterWsSession, waiting and auto-reattaching seamlessly across reconnects.
class ViewerWsSession {
public:
  ViewerWsSession(kp::ws::Socket s, int slot, int bus, std::string port)
      : _conn(s), _slot(slot), _bus(bus), _port(std::move(port)), _sink(std::make_shared<ViewerSink>()) {}

  void run(const kp::ws::HttpRequest &req) {
    if (!_conn.upgrade(req)) return;

    std::thread send_th([this] { send_loop(); });

    std::string msg;
    bool is_bin = false;
    while (!_stop && !g_stop && _conn.recv_message(msg, &is_bin)) {
      if (is_bin) continue;
      if (msg == "ack" || msg.rfind("ack ", 0) == 0) {
        std::lock_guard<std::mutex> l(_sink->m);
        _sink->ack_ready = true;
        _sink->cv.notify_one();
      }
    }

    _stop = true;
    {
      std::lock_guard<std::mutex> l(_sink->m);
      _sink->stop = true;
      _sink->cv.notify_all();
    }
    g_registry.notify_all();
    _conn.close();
    if (send_th.joinable()) send_th.join();
  }

private:
  void send_loop() {
    while (!_stop && !g_stop) {
      auto hub = g_registry.find(_slot, _bus, _port);
      if (!hub) {
        if (!_sent_waiting) {
          if (!_conn.send_text("{\"ev\":\"waiting\"}")) { _stop = true; break; }
          _sent_waiting = true;
        }
        g_registry.wait_change(500);
        continue;
      }

      {
        std::lock_guard<std::mutex> l(_sink->m);
        _sink->detached = false;
        _sink->ack_ready = true;
      }
      hub->attach(_sink);
      _sent_waiting = false;

      const std::string attached_msg =
          "{\"ev\":\"attached\",\"slot\":" + std::to_string(hub->slot) +
          ",\"bus\":" + std::to_string(hub->bus) + ",\"port\":" + jstr(hub->port) + "}";
      if (!_conn.send_text(attached_msg)) {
        hub->detach(_sink);
        _stop = true;
        break;
      }

      while (!_stop && !g_stop) {
        std::shared_ptr<const FramePacket> pkt;
        std::string st, osd;
        bool has_st = false, has_osd = false, detached = false;
        {
          std::unique_lock<std::mutex> l(_sink->m);
          _sink->cv.wait_for(l, std::chrono::milliseconds(100), [&] {
            return _stop || g_stop || _sink->stop || _sink->detached ||
                   _sink->has_status || _sink->has_osd || (_sink->pending_frame && _sink->ack_ready);
          });
          if (_stop || g_stop || _sink->stop) break;
          detached = _sink->detached;
          if (_sink->has_status) { st = std::move(_sink->pending_status); _sink->has_status = false; has_st = true; }
          if (_sink->has_osd) { osd = std::move(_sink->pending_osd); _sink->has_osd = false; has_osd = true; }
          if (_sink->pending_frame && _sink->ack_ready) {
            pkt = std::move(_sink->pending_frame);
            _sink->ack_ready = false;
          }
        }
        if (has_st && !_conn.send_text(st)) { _stop = true; break; }
        if (has_osd && !_conn.send_text(osd)) { _stop = true; break; }
        if (pkt && !_conn.send_preframed_binary(pkt->bytes.data(), pkt->frame_offset, pkt->frame_len)) {
          _stop = true;
          break;
        }
        if (detached) break;
      }

      hub->detach(_sink);
    }
  }

  kp::ws::Connection _conn;
  int _slot = -1;
  int _bus = -1;
  std::string _port;
  std::shared_ptr<ViewerSink> _sink;
  std::atomic<bool> _stop{false};
  bool _sent_waiting = false;
};

bool is_allowed_ws_origin(const std::string &origin, int bound_port) {
  if (origin.empty()) return true; // non-browser local clients
  const std::string p = std::to_string(bound_port);
  return origin == "http://127.0.0.1:" + p || origin == "http://localhost:" + p;
}

// One of the race's pages. Its messages go out on a thread of their own, so a phone that stops reading holds up
// nobody else.
void run_race_socket(kp::ws::Socket s, const kp::ws::HttpRequest &req, bool read_only) {
  kp::ws::Connection conn(s);
  if (!conn.upgrade(req)) return;
  auto me = g_bus.join(read_only);
  std::thread out([&] {
    for (;;) {
      std::string m;
      {
        std::unique_lock<std::mutex> l(me->m);
        me->cv.wait(l, [&] { return me->stop || !me->q.empty(); });
        if (me->stop) break;
        m = std::move(me->q.front());
        me->q.pop_front();
      }
      if (!conn.send_text(m)) break;
    }
    conn.close();
  });
  std::string msg;
  bool bin = false;
  while (!g_stop && conn.recv_message(msg, &bin)) {
    if (bin || read_only) continue;
    if (!g_bus.post(msg, me.get())) g_rh.command(msg);
  }
  g_bus.leave(me);
  out.join();
}

void run_stream_socket(kp::ws::Socket s, const kp::ws::HttpRequest &req) {
  kp::ws::Connection conn(s);
  if (!conn.upgrade(req)) return;
  kp::StreamOut out;
  std::string msg, err;
  bool bin = false;
  const auto say = [&](const char *state, const std::string &text) {
    conn.send_text(std::string("{\"state\":\"") + state + "\",\"text\":" + jstr(text) + "}");
  };
  if (!conn.recv_message(msg, &bin) || bin || msg.compare(0, 6, "start ") != 0) return;
  if (!out.start(msg.substr(6), err)) {
    say("error", err);
    return;
  }
  say("on", "");
  while (!g_stop && conn.recv_message(msg, &bin)) {
    if (!bin) break;  // "stop"
    if (!out.write(msg)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      const std::string w = out.last_words();
      say("error", w.empty() ? "the streaming service closed the connection" : w);
      break;
    }
  }
  out.stop();
}

void reply_json(kp::ws::Socket s, int status, const std::string &body) {
  kp::ws::send_http_text(s, status, status == 200 ? "OK" : "Error", "application/json", body);
}
void reply_done(kp::ws::Socket s, bool ok, const std::string &err) {
  reply_json(s, ok ? 200 : 409, ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":" + jstr(err) + "}");
}

// A file, or the part of it the player asks for ("Range: bytes=a-b"). A recording still going on is served at the
// length it has now, or at "?upto=N": a player that asks for its parts one by one gives up on a file whose length
// changes meanwhile, so the page keeps to the length it found first.
void serve_recording(kp::ws::Socket s, const kp::ws::HttpRequest &req) {
  const size_t sl = req.path.find('/', 5);
  const fs::path p = sl == std::string::npos ? fs::path() : g_rec.file_path(req.path.substr(5, sl - 5), req.path.substr(sl + 1));
  std::error_code ec;
  std::ifstream in;
  uint64_t size = 0;
  bool found = false;
  if (!p.empty() && fs::is_regular_file(p, ec)) {
    in.open(p, std::ios::binary);
    in.seekg(0, std::ios::end);
    found = in.good();
    size = found ? static_cast<uint64_t>(in.tellg()) : 0;
  }
  if (!found) {
    kp::ws::send_http_text(s, 404, "Not Found", "text/plain", "not found");
    return;
  }
  if (req.query.compare(0, 5, "upto=") == 0) size = std::min<uint64_t>(size, std::strtoull(req.query.c_str() + 5, nullptr, 10));
  uint64_t a = 0, b = size ? size - 1 : 0;
  bool part = false;
  if (auto it = req.headers.find("range"); it != req.headers.end()) {
    if (!kp::ws::parse_range(it->second, size, a, b)) {
      kp::ws::send_http(s, 416, "Range Not Satisfiable", "text/plain", nullptr, 0,
                        "Content-Range: bytes */" + std::to_string(size) + "\r\n");
      return;
    }
    part = true;
  }
  const uint64_t len = size ? b - a + 1 : 0;
  std::string h = std::string("HTTP/1.1 ") + (part ? "206 Partial Content" : "200 OK") + "\r\nContent-Type: " +
                  mime_type(p) + "\r\nContent-Length: " + std::to_string(len) +
                  "\r\nAccept-Ranges: bytes\r\nCache-Control: no-store\r\nConnection: close\r\n";
  if (part) h += "Content-Range: bytes " + std::to_string(a) + "-" + std::to_string(b) + "/" + std::to_string(size) + "\r\n";
  if (req.query == "download")
    h += "Content-Disposition: attachment; filename=\"" + p.parent_path().filename().string() + "_" + p.filename().string() + "\"\r\n";
  h += "\r\n";
  if (!kp::ws::send_all(s, h.data(), h.size())) return;
  in.seekg(static_cast<std::streamoff>(a));
  std::vector<char> buf(256 << 10);
  for (uint64_t left = len; left > 0;) {
    in.read(buf.data(), static_cast<std::streamsize>(std::min<uint64_t>(left, buf.size())));
    const auto n = in.gcount();
    if (n <= 0 || !kp::ws::send_all(s, buf.data(), static_cast<size_t>(n))) return;
    left -= static_cast<uint64_t>(n);
  }
}

// The results page for phones on the same network: a second, read-only door (static files and the public topics),
// open only while asked for.
class LanDoor {
public:
  bool open(int port, const fs::path &site, bool prefer_disk) {
    std::lock_guard<std::mutex> l(_m);
    if (_s != kp::ws::kInvalidSocket) return true;
    for (int p = port; p < port + 10; p++) {
      kp::ws::Socket s = ::socket(AF_INET, SOCK_STREAM, 0);
      if (s == kp::ws::kInvalidSocket) return false;
#ifdef _WIN32
      int one = 1;
      setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&one), sizeof one);
#endif
      sockaddr_in a{};
      a.sin_family = AF_INET;
      a.sin_port = htons(static_cast<uint16_t>(p));
      a.sin_addr.s_addr = htonl(INADDR_ANY);
      if (::bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || ::listen(s, 32) != 0) {
        kp::ws::close_socket(s);
        continue;
      }
      _s = s;
      _port = p;
      std::thread([s, site, prefer_disk] {
        for (;;) {
          kp::ws::Socket c = ::accept(s, nullptr, nullptr);
          if (c == kp::ws::kInvalidSocket) break;
          if (_clients >= 200) {
            kp::ws::close_socket(c);
            continue;
          }
          _clients++;
          std::thread([c, site, prefer_disk] {
            serve(c, site, prefer_disk);
            _clients--;
          }).detach();
        }
      }).detach();
      return true;
    }
    return false;
  }
  void close() {
    std::lock_guard<std::mutex> l(_m);
    if (_s == kp::ws::kInvalidSocket) return;
    kp::ws::close_socket(_s);
    _s = kp::ws::kInvalidSocket;
    g_bus.stop_all(true);
  }
  std::string json() {
    std::lock_guard<std::mutex> l(_m);
    std::string o = "{\"on\":" + std::string(_s != kp::ws::kInvalidSocket ? "true" : "false") + ",\"urls\":[";
    if (_s != kp::ws::kInvalidSocket) {
      char name[256] = {};
      addrinfo h{}, *res = nullptr;
      h.ai_family = AF_INET;
      h.ai_socktype = SOCK_STREAM;
      if (::gethostname(name, sizeof name - 1) == 0 && ::getaddrinfo(name, nullptr, &h, &res) == 0) {
        bool first = true;
        for (addrinfo *a = res; a; a = a->ai_next) {
          char ip[64] = {};
          ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(a->ai_addr)->sin_addr, ip, sizeof ip);
          if (std::string(ip).compare(0, 4, "127.") == 0) continue;
          o += std::string(first ? "" : ",") + "\"http://" + ip + ":" + std::to_string(_port) + "\"";
          first = false;
        }
        ::freeaddrinfo(res);
      }
    }
    return o + "]}";
  }

private:
  static void serve(kp::ws::Socket s, const fs::path &site, bool prefer_disk) {
#ifdef _WIN32
    const DWORD t = 15000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&t), sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&t), sizeof t);
#endif
    kp::ws::HttpRequest req;
    if (!kp::ws::read_http_request(s, req) || req.method != "GET") {
      kp::ws::close_socket(s);
      return;
    }
    if (req.path == "/ws/race") {
#ifdef _WIN32
      const DWORD forever = 0;  // (it only listens: nothing to receive is no fault)
      setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&forever), sizeof forever);
#endif
      run_race_socket(s, req, /*read_only=*/true);  // closes it
      return;
    }
    if (req.path == "/" && req.query != "results")
      kp::ws::send_http(s, 302, "Found", "text/plain", nullptr, 0, "Location: /?results\r\n");
    else if (req.path.compare(0, 5, "/api/") == 0 || req.path.compare(0, 5, "/rec/") == 0)
      kp::ws::send_http_text(s, 404, "Not Found", "text/plain", "not found");
    else
      serve_static_file(s, site, req.path, prefer_disk);
    kp::ws::close_socket(s);
  }
  std::mutex _m;
  kp::ws::Socket _s = kp::ws::kInvalidSocket;
  int _port = 0;
  static inline std::atomic<int> _clients{0};
};
LanDoor g_lan;

// "0:Ann,2:Bob" (each name URL-encoded once more, so it may hold any character)
std::vector<kp::RecStore::FeedReq> parse_feeds(const std::string &s) {
  std::vector<kp::RecStore::FeedReq> out;
  std::istringstream in(s);
  for (std::string part; std::getline(in, part, ',');) {
    const size_t c = part.find(':');
    if (part.empty() || !std::isdigit(static_cast<unsigned char>(part[0]))) continue;
    out.push_back({std::atoi(part.c_str()), c == std::string::npos ? "" : kp::ws::url_decode(part.substr(c + 1))});
  }
  return out;
}

// The race's requests; false if the path is none of them. Anything that changes something is a POST or PUT, and only
// from our own page (the caller has checked its origin).
bool handle_race_api(kp::ws::Socket s, kp::ws::HttpRequest &req, const fs::path &site, int port, bool prefer_disk) {
  const bool get = req.method == "GET";
  if (get && req.path.compare(0, 5, "/rec/") == 0) return serve_recording(s, req), true;
  if (get && req.path == "/api/rec") return reply_json(s, 200, g_rec.active_json()), true;
  if (get && req.path == "/api/rec/list") return reply_json(s, 200, g_rec.list_json()), true;
  if (get && req.path == "/api/lan") return reply_json(s, 200, g_lan.json()), true;
  if (get && req.path == "/api/stream") {
    return reply_json(s, 200, std::string("{\"ffmpeg\":") + (kp::find_ffmpeg().empty() ? "false" : "true") + "}"), true;
  }
  if (req.path.compare(0, 9, "/api/rec/") != 0 && req.path != "/api/lan") return false;
  if (req.method != "POST" && req.method != "PUT") return reply_done(s, false, "wrong method"), true;
  if (!kp::ws::read_http_body(s, req, 8u << 20)) return reply_done(s, false, "bad request"), true;
  auto q = kp::ws::parse_query(req.query);
  std::string err;
  if (req.path == "/api/lan") {
    if (q["on"] == "1") {
      if (!g_lan.open(port + 100, site, prefer_disk)) return reply_done(s, false, "no free port"), true;
    } else {
      g_lan.close();
    }
    return reply_json(s, 200, g_lan.json()), true;
  }
  if (req.path == "/api/rec/start") {
    const double quality = std::clamp(std::atof(q["quality"].c_str()), 0.0, 1.0);
    const auto r = g_rec.start(q["title"], parse_feeds(q["feeds"]), quality > 0 ? quality : 0.15, req.body);
    if (!r.ok) return reply_done(s, false, r.text), true;
    return reply_json(s, 200, "{\"ok\":true,\"id\":" + jstr(r.text) + ",\"t0\":" + std::to_string(r.t0_ms) + "}"), true;
  }
  if (req.path == "/api/rec/stop") return reply_done(s, g_rec.stop(q["id"]), "nothing is being recorded"), true;
  if (req.path == "/api/rec/race") {
    const bool ok = g_rec.set_race(q["id"], req.body, err);
    return reply_done(s, ok, err), true;
  }
  if (req.path == "/api/rec/delete") {
    const bool ok = g_rec.remove(q["id"], err);
    return reply_done(s, ok, err), true;
  }
  if (req.path == "/api/rec/reveal") return reply_done(s, g_rec.reveal(q["id"]), "no such folder"), true;
  return reply_done(s, false, "unknown request"), true;
}

void handle_client(kp::ws::Socket s, fs::path site_root, int bound_port, bool prefer_disk) {
  kp::ws::HttpRequest req;
  if (!kp::ws::read_http_request(s, req)) {
    kp::ws::close_socket(s);
    return;
  }

  auto up_it = req.headers.find("upgrade");
  const bool is_ws = up_it != req.headers.end() && kp::ws::lower_ascii(up_it->second) == "websocket";

  const bool race_ws = is_ws && (req.path == "/ws/race" || req.path == "/ws/stream");
  const bool changes = req.method != "GET" && req.method != "HEAD";
  if (race_ws || changes) {
    const auto o = req.headers.find("origin");
    if (!is_allowed_ws_origin(o != req.headers.end() ? o->second : "", bound_port)) {
      kp::ws::send_http_text(s, 403, "Forbidden", "text/plain", "forbidden origin");
      kp::ws::close_socket(s);
      return;
    }
  }
  if (race_ws) {
    if (req.path == "/ws/race") run_race_socket(s, req, /*read_only=*/false);
    else run_stream_socket(s, req);
    return;
  }
  if (!is_ws && handle_race_api(s, req, site_root, bound_port, prefer_disk)) {
    kp::ws::close_socket(s);
    return;
  }

  if (is_ws && (req.path == "/ws/adapter" || req.path == "/ws/view")) {
    const auto orig_it = req.headers.find("origin");
    const std::string origin = orig_it != req.headers.end() ? orig_it->second : "";
    if (!is_allowed_ws_origin(origin, bound_port)) {
      KP_LOGW("host: rejected cross-origin ws from %s", origin.c_str());
      kp::ws::send_http_text(s, 403, "Forbidden", "text/plain", "forbidden origin");
      kp::ws::close_socket(s);
      return;
    }
    const auto q = kp::ws::parse_query(req.query);
    int bus = -1;
    int slot = -1;
    std::string port;
    if (auto it = q.find("bus"); it != q.end() && !it->second.empty()) bus = std::atoi(it->second.c_str());
    if (auto it = q.find("slot"); it != q.end() && !it->second.empty()) slot = std::atoi(it->second.c_str());
    if (auto it = q.find("port"); it != q.end()) port = it->second;
    if (auto it = q.find("id"); it != q.end() && !it->second.empty()) {
      const size_t col = it->second.find(':');
      if (col != std::string::npos) {
        bus = std::atoi(it->second.substr(0, col).c_str());
        port = it->second.substr(col + 1);
      }
    }
    if (req.path == "/ws/view") {
      KP_LOGI("host: viewer connect slot=%d bus=%d port=%s", slot, bus, port.empty() ? "any" : port.c_str());
      ViewerWsSession viewer(s, slot, bus, port);
      viewer.run(req);
      KP_LOGI("host: viewer disconnect slot=%d bus=%d port=%s", slot, bus, port.empty() ? "any" : port.c_str());
      return;
    }
    KP_LOGI("host: ws connect slot=%d bus=%d port=%s", slot, bus, port.empty() ? "any" : port.c_str());
    AdapterWsSession sess(s, bus, port, slot);
    sess.run(req);
    KP_LOGI("host: ws disconnect slot=%d bus=%d port=%s", slot, bus, port.empty() ? "any" : port.c_str());
    return;
  }

  if (req.path == "/api/info") {
    kp::ws::send_http_text(s, 200, "OK", "application/json",
                           std::string("{\"host\":\"open58-host\",\"version\":1,\"max_feeds\":4,\"obs\":true,\"arch\":\"") +
                               kBuildArch + "\"}");
    kp::ws::close_socket(s);
    return;
  }
  if (req.path == "/api/sessions") {
    kp::ws::send_http_text(s, 200, "OK", "application/json", g_registry.to_json());
    kp::ws::close_socket(s);
    return;
  }
  if (req.path == "/api/adapters") {
    std::string err;
    const auto list = kp::list_adapters(&err);
    if (!err.empty()) {
      kp::ws::send_http_text(s, 500, "Internal Server Error", "application/json",
                             "{\"error\":" + jstr(err) + "}");
    } else {
      kp::ws::send_http_text(s, 200, "OK", "application/json", kp::adapters_to_json(list));
    }
    kp::ws::close_socket(s);
    return;
  }
  if (req.path == "/api/channels") {
    kp::ws::send_http_text(s, 200, "OK", "application/json", channels_json());
    kp::ws::close_socket(s);
    return;
  }

  serve_static_file(s, site_root, req.path, prefer_disk);
  kp::ws::close_socket(s);
}

#ifdef _WIN32
// The console window closed, or Windows shutting down: a few seconds to close the recordings' files.
BOOL WINAPI on_console(DWORD what) {
  if (what != CTRL_CLOSE_EVENT && what != CTRL_LOGOFF_EVENT && what != CTRL_SHUTDOWN_EVENT) return FALSE;
  g_rec.stop("");
  return TRUE;
}
#endif

void on_signal(int) {
  g_stop = true;
  if (g_listen_sock != kp::ws::kInvalidSocket) {
    kp::ws::close_socket(g_listen_sock);
    g_listen_sock = kp::ws::kInvalidSocket;
  }
}

}  // namespace

int main(int argc, char **argv) {
  int port = 8080;
  bool port_explicit = false;
  bool site_explicit = false;
#ifdef _WIN32
  bool open_browser = (argc == 1);  // double-clicking the standalone .exe opens the UI automatically
#else
  bool open_browser = false;
#endif
  fs::path site_root = default_site_dir(argc > 0 ? argv[0] : nullptr);
  fs::path rec_dir = kp::default_rec_dir();

  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--port" && i + 1 < argc) { port = std::atoi(argv[++i]); port_explicit = true; }
    else if (k == "--site" && i + 1 < argc) { site_root = fs::path(argv[++i]); site_explicit = true; }
    else if (k == "--rec-dir" && i + 1 < argc) rec_dir = fs::path(argv[++i]);
    else if (k == "--open") open_browser = true;
    else if (k == "--no-open") open_browser = false;
    else if (k == "-v") kp::set_log_debug(true);
    else {
      std::fprintf(stderr, "usage: open58-host [--port 8080] [--site DIR] [--rec-dir DIR] [--open] [--no-open] [-v]\n");
      return 2;
    }
  }

  std::error_code ec;
  site_root = fs::weakly_canonical(site_root, ec);
  if (int n = kp::avoid_usb_cores()) KP_LOGI("open58-host: on %d CPUs, off 0 and 1 (the USB driver's)", n);

  if (!kp::ws::init_sockets()) {
    std::fprintf(stderr, "open58-host: failed to initialize sockets\n");
    return 1;
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
#ifdef _WIN32
  SetConsoleCtrlHandler(on_console, TRUE);
#endif
  g_rec.set_dir(fs::absolute(rec_dir, ec));
#ifdef SIGPIPE
  std::signal(SIGPIPE, SIG_IGN);
#endif

  const int max_tries = port_explicit ? 1 : 20;
  kp::ws::Socket srv = kp::ws::kInvalidSocket;
  int bound_port = -1;
  for (int attempt = 0; attempt < max_tries; attempt++) {
    const int try_port = port + attempt;
    // First as the port's only owner. After a crash that fails for some two minutes, as long as Windows remembers the
    // connections there were; asked for plainly, the port is free (and still refused while another program has it).
    // A race goes on at the same address then: what the page remembers belongs to the address.
    for (const bool only : {true, false}) {
      kp::ws::Socket s = ::socket(AF_INET, SOCK_STREAM, 0);
      if (s == kp::ws::kInvalidSocket) {
        std::fprintf(stderr, "open58-host: socket() failed\n");
        return 1;
      }
      int one = 1;
#ifdef _WIN32
      if (only) setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&one), sizeof one);
      int fast_path = 1;
      DWORD ignored_bytes = 0;
      WSAIoctl(s, SIO_LOOPBACK_FAST_PATH, &fast_path, sizeof fast_path, nullptr, 0, &ignored_bytes, nullptr, nullptr);
#else
      if (!only) {
        kp::ws::close_socket(s);
        break;
      }
      setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&one), sizeof one);
#endif
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_port = htons(static_cast<uint16_t>(try_port));
      addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      if (::bind(s, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0 && ::listen(s, 16) == 0) {
        srv = s;
        bound_port = try_port;
        break;
      }
      kp::ws::close_socket(s);
    }
    if (srv != kp::ws::kInvalidSocket) break;
  }
  if (srv == kp::ws::kInvalidSocket) {
    std::fprintf(stderr, "open58-host: cannot bind 127.0.0.1:%d%s (port already in use?)\n", port,
                 port_explicit ? "" : "..+19");
    return 1;
  }
  if (bound_port != port) {
    std::fprintf(stdout, "open58-host: port %d is in use, using %d instead\n", port, bound_port);
  }
  port = bound_port;
  g_listen_sock = srv;

  const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/";
  const bool has_disk = fs::exists(site_root / "index.html", ec);
  const bool has_embedded = kp::embedded_asset_count() > 0;
  const bool prefer_disk = site_explicit || (!has_embedded && has_disk);
  std::fprintf(stdout, "open58-host (%s) listening on %s\n", kBuildArch, url.c_str());
  if (prefer_disk && has_disk) {
    std::fprintf(stdout, "serving site from disk: %s\n", site_root.string().c_str());
  } else if (has_embedded) {
    std::fprintf(stdout, "serving embedded web UI (%zu assets)\n", kp::embedded_asset_count());
  } else {
    std::fprintf(stdout, "serving site: %s (WARNING: index.html not found and no embedded UI)\n",
                 site_root.string().c_str());
  }
  std::fflush(stdout);

  if (open_browser) {
#ifdef _WIN32
    ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
  }

  while (!g_stop) {
    kp::ws::Socket client = ::accept(srv, nullptr, nullptr);
    if (client == kp::ws::kInvalidSocket) {
      if (g_stop) break;
      continue;
    }
    std::thread(handle_client, client, site_root, port, prefer_disk).detach();
  }

  if (g_listen_sock != kp::ws::kInvalidSocket) {
    kp::ws::close_socket(g_listen_sock);
    g_listen_sock = kp::ws::kInvalidSocket;
  }
  g_rec.stop("");
  g_lan.close();
  g_bus.stop_all(false);
  g_rh.close();
  return 0;
}
