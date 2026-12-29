// kepyur-host: local HTTP + WebSocket server for multi-adapter native FPV reception on Windows / desktop.
// Serves the built Svelte UI (build/web/site) on http://127.0.0.1:<port>/ and exposes:
//   GET /api/info                  host capabilities
//   GET /api/adapters[?dual=0|1]   connected supported adapters (JSON array); dual: an MT7921AU as two from now on, or one
//   GET /api/channels              standard 5.8 GHz FPV channels (JSON array)
//   GET /api/sessions              active adapter sessions (JSON array, for OBS / read-only viewers)
//   WS  /ws/adapter?bus=N&port=P   one kp::Radio per connection (same text commands as web/kepyur_web.cpp;
//                                  binary frames = 16-byte header + opaque RGBA pixels, paced by "ack")
//   WS  /ws/view?bus=N&port=P      read-only viewer mirroring an active adapter session (also accepts slot=N or id=N:P)
//
// Usage:
//   kepyur-host [--port 8080] [--site build/web/site] [--open]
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
#include "cuda_runtime.h"
#include "log.h"
#include "radio.h"
#if KP_MT7921
#include "mt7921_split.h"  // after radio.h: it brings in windows.h, whose NEAR and FAR break the decoder's headers
#endif
#include "spectrum.h"
#include "ws_server.h"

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
//   KPHZ (HDZero still coded, whole or a strip; only to a page that said "pixels 0"): 24-byte header + 48 bytes a unit of
//   16 x 8 pixels (hdz::block_rows), which the page's GPU draws (web/app/src/lib/hdzBlocks.js). A tenth of the pixels.
//     [0..19] as KPST, magic 0x5A48504B ('K','P','H','Z')
//     [20]    uint8  a luma block's cells, [21] a chroma block's
//     [22..23] uint16 units a row
constexpr size_t kKphzHeader = 24;

struct FramePacket {
  std::vector<uint8_t> bytes;
  size_t frame_offset = 0;
  size_t frame_len = 0;
  int width = 0, height = 0;
  bool coded = false;  // KPHZ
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
  std::atomic<int> pixel_viewers{0};  // viewers that cannot draw KPHZ (or have not said): pixels for all while there is one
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
    _radio->set_newer_hdz(true);  // HDZero: fpvDROID's decoder until the page says another ("decoder")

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
  void on_frame(const kp::Frame &f) {
    if (_stop || g_stop) return;
    if (f.width <= 0 || f.height <= 0) return;
    const int y0 = std::max(0, f.y0);
    const int y1 = std::min(f.height, f.y1);
    if (y1 <= y0) return;

    const size_t rowb = static_cast<size_t>(f.width) * 4;

    if (f.blocks) {
      on_coded(f, y0, y1);
      return;
    }
    if (_low_latency.load(std::memory_order_relaxed)) {
      if (!_staging || _staging.use_count() > 1) _staging = std::make_shared<FramePacket>();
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
      _staging->coded = false;
      _staging->width = f.width;
      _staging->height = f.height;

      publish_staging();
      return;
    }

    if (!_staging || _staging.use_count() > 1) _staging = std::make_shared<FramePacket>();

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
    _staging->coded = false;
    _staging->width = f.width;
    _staging->height = f.height;

    publish_staging();
  }

  // The finished packet in _staging to the page (the latest only) and to every viewer.
  void publish_staging() {
    std::shared_ptr<const FramePacket> ready = _staging;
    {
      std::lock_guard<std::mutex> l(_fm);
      if (_pending) _skipped++;
      // Recycle a previously consumed buffer when no viewer holds it, avoiding allocations in the common case.
      if (_recycle && _recycle.use_count() == 1) {
        _staging = std::move(_recycle);
      } else {
        _staging.reset();
      }
      _pending = ready;
    }
    _fcv.notify_one();

    if (_hub->viewer_count.load(std::memory_order_relaxed) > 0) {
      _hub->publish_frame(ready);
    }
  }

  // A coded picture (KPHZ): each strip on its own with low latency, else the whole of it (Radio gives it whole then).
  void on_coded(const kp::Frame &f, int y0, int y1) {
    if (!_staging || _staging.use_count() > 1) _staging = std::make_shared<FramePacket>();
    const size_t bytes = static_cast<size_t>((y1 - y0 + 7) / 8) * f.units * hdz::kBlockWords * 4;
    const size_t payload_len = kKphzHeader + bytes, total = kWsHeadroom + payload_len;
    if (_staging->bytes.size() < total) _staging->bytes.resize(total);
    uint8_t *h = _staging->bytes.data() + kWsHeadroom;
    std::memcpy(h, "KPHZ", 4);
    const uint16_t v[4] = {uint16_t(f.width), uint16_t(f.height), uint16_t(y0), uint16_t(y1)};
    std::memcpy(h + 4, v, 8);
    const int64_t ts = epoch_ms();
    std::memcpy(h + 12, &ts, 8);
    h[20] = uint8_t(f.luma_cells), h[21] = uint8_t(f.chroma_cells);
    const uint16_t units = uint16_t(f.units);
    std::memcpy(h + 22, &units, 2);
    std::memcpy(h + kKphzHeader, f.blocks, bytes);
    _staging->frame_offset = kp::ws::Connection::write_binary_header(_staging->bytes.data(), payload_len);
    _staging->frame_len = (kWsHeadroom - _staging->frame_offset) + payload_len;
    _staging->width = f.width, _staging->height = f.height, _staging->coded = true;
    publish_staging();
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
      // Return buffer to _recycle if we were the sole remaining owner (0 viewers).
      if (pkt.use_count() == 1) {
        std::lock_guard<std::mutex> l(_fm);
        if (!_recycle) _recycle = std::const_pointer_cast<FramePacket>(std::move(pkt));
      }
    }
  }

  void status_loop() {
    uint32_t last_osd = 0;
    uint32_t last_spec = 0;
    kp::SpectrumFrame sf;
    int tick = 0;
    while (!_stop && !g_stop) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      if (_stop || g_stop) break;
      if (_radio) _radio->set_coded(_coded_ok && _hub->pixel_viewers.load(std::memory_order_relaxed) == 0);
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
          if (!_conn.send_text(j)) { _stop = true; break; }
        }
      }
#endif
      if (++tick % 5 == 0 && _radio) {
        const std::string j = "{\"ev\":\"status\",\"t\":" + std::to_string(epoch_ms()) +
                              ",\"sent\":" + std::to_string(_sent.load()) +
                              ",\"skipped\":" + std::to_string(_skipped.load()) +
                              ",\"viewers\":" + std::to_string(_hub->viewer_count.load()) +
                              ",\"st\":" + _radio->status_json() + "}";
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
      } else if (op == "decoder") {  // HDZero: 0 Open58's decoder, 1 fpvDROID's newer one, at once (Radio::set_newer_hdz)
        int on = 0;
        if (!args(on)) return;
        _radio->set_newer_hdz(on != 0);
        reply(op, true, on ? "fpvdroid" : "open58");
      } else if (op == "light") {  // HDZero: packed samples 0|1, from the next watch (Radio::set_packed)
        int on = 1;
        if (!args(on)) return;
        _radio->set_packed(on != 0);
        reply(op, true, on ? "on" : "off");
      } else if (op == "maxfps") {  // HDZero: pictures a second at the most, 0 all (Radio::set_max_fps)
        int fps = 0;
        if (!args(fps)) return;
        _radio->set_max_fps(fps);
        reply(op, true, std::to_string(fps));
      } else if (op == "pixels") {  // HDZero: 1 pixels (as from the start), 0 coded pictures (KPHZ), which this page draws
        int on = 1;
        if (!args(on)) return;
        _coded_ok = on == 0;
        reply(op, true, std::to_string(on));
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
  std::atomic<bool> _coded_ok{false};  // the page said "pixels 0": it draws KPHZ

  std::mutex _cm;
  std::condition_variable _ccv;
  std::deque<std::string> _cmds;

  std::shared_ptr<FramePacket> _staging;  // decoder thread only
  std::mutex _fm;
  std::condition_variable _fcv;
  std::shared_ptr<const FramePacket> _pending;
  std::shared_ptr<FramePacket> _recycle;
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
      if (msg == "pixels 0" || msg == "pixels 1") _coded_ok = msg.back() == '0';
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
      bool counted = !_coded_ok;  // (said "pixels 0" already: it can draw KPHZ)
      if (counted) hub->pixel_viewers++;
      hub->attach(_sink);
      _sent_waiting = false;

      const std::string attached_msg =
          "{\"ev\":\"attached\",\"slot\":" + std::to_string(hub->slot) +
          ",\"bus\":" + std::to_string(hub->bus) + ",\"port\":" + jstr(hub->port) + "}";
      if (!_conn.send_text(attached_msg)) {
        hub->detach(_sink);
        if (counted) hub->pixel_viewers--;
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
        if (counted && _coded_ok) hub->pixel_viewers--, counted = false;
        if (pkt && pkt->coded && !_coded_ok) {  // (from before it came: the next one is in pixels)
          pkt.reset();
          std::lock_guard<std::mutex> l(_sink->m);
          _sink->ack_ready = true;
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
      if (counted) hub->pixel_viewers--;
    }
  }

  kp::ws::Connection _conn;
  int _slot = -1;
  int _bus = -1;
  std::string _port;
  std::shared_ptr<ViewerSink> _sink;
  std::atomic<bool> _stop{false};
  bool _sent_waiting = false;
  std::atomic<bool> _coded_ok{false};  // it said "pixels 0": it draws KPHZ
};

bool is_allowed_ws_origin(const std::string &origin, int bound_port) {
  if (origin.empty()) return true; // non-browser local clients
  const std::string p = std::to_string(bound_port);
  return origin == "http://127.0.0.1:" + p || origin == "http://localhost:" + p;
}

void handle_client(kp::ws::Socket s, fs::path site_root, int bound_port, bool prefer_disk) {
  kp::ws::HttpRequest req;
  if (!kp::ws::read_http_request(s, req)) {
    kp::ws::close_socket(s);
    return;
  }

  auto up_it = req.headers.find("upgrade");
  const bool is_ws = up_it != req.headers.end() && kp::ws::lower_ascii(up_it->second) == "websocket";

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
    const auto ci = hdz::cuda::info();
    std::string body = std::string("{\"host\":\"open58-host\",\"version\":1,\"max_feeds\":9,\"obs\":true,\"arch\":\"") +
                       kBuildArch + "\",\"gpu\":";
    body += ci.available ? jstr(ci.device_name) : "null";
    body += "}";
    kp::ws::send_http_text(s, 200, "OK", "application/json", body);
    kp::ws::close_socket(s);
    return;
  }
  if (req.path == "/api/sessions") {
    kp::ws::send_http_text(s, 200, "OK", "application/json", g_registry.to_json());
    kp::ws::close_socket(s);
    return;
  }
  if (req.path == "/api/adapters") {
#if KP_MT7921
    const auto q = kp::ws::parse_query(req.query);
    if (const auto d = q.find("dual"); d != q.end()) kp::set_mt7921_split(d->second == "1");
#endif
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

  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--port" && i + 1 < argc) { port = std::atoi(argv[++i]); port_explicit = true; }
    else if (k == "--site" && i + 1 < argc) { site_root = fs::path(argv[++i]); site_explicit = true; }
    else if (k == "--open") open_browser = true;
    else if (k == "--no-open") open_browser = false;
    else if (k == "--no-cuda") hdz::cuda::set_enabled(false);
    else if (k == "-v") kp::set_log_debug(true);
    else {
      std::fprintf(stderr, "usage: open58-host [--port 8080] [--site DIR] [--open] [--no-open] [--no-cuda] [-v]\n");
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
#ifdef SIGPIPE
  std::signal(SIGPIPE, SIG_IGN);
#endif

  const int max_tries = port_explicit ? 1 : 20;
  kp::ws::Socket srv = kp::ws::kInvalidSocket;
  int bound_port = -1;
  for (int attempt = 0; attempt < max_tries; attempt++) {
    const int try_port = port + attempt;
    kp::ws::Socket s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s == kp::ws::kInvalidSocket) {
      std::fprintf(stderr, "open58-host: socket() failed\n");
      return 1;
    }
    int one = 1;
#ifdef _WIN32
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&one), sizeof one);
    int fast_path = 1;
    DWORD ignored_bytes = 0;
    WSAIoctl(s, SIO_LOOPBACK_FAST_PATH, &fast_path, sizeof fast_path, nullptr, 0, &ignored_bytes, nullptr, nullptr);
#else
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
  const auto ci = hdz::cuda::info();
  if (ci.available) {
    std::fprintf(stdout, "open58-host (%s, CUDA: %s) listening on %s\n", kBuildArch, ci.device_name.c_str(), url.c_str());
  } else {
    std::fprintf(stdout, "open58-host (%s) listening on %s\n", kBuildArch, url.c_str());
  }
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
  return 0;
}
