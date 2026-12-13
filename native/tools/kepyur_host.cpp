// kepyur-host: local HTTP + WebSocket server for multi-adapter native FPV reception on Windows / desktop.
// Serves the built Svelte UI (build/web/site) on http://127.0.0.1:<port>/ and exposes:
//   GET /api/info                  host capabilities
//   GET /api/adapters              connected supported RTL8812BU adapters (JSON array)
//   GET /api/channels              standard 5.8 GHz FPV channels (JSON array)
//   WS  /ws/adapter?bus=N&port=P   one kp::Radio per connection (same text commands as web/kepyur_web.cpp;
//                                  binary frames = 16-byte header + opaque RGBA pixels, paced by "ack")
//
// Usage:
//   kepyur-host [--port 8080] [--site build/web/site] [--open]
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

#ifdef _WIN32
#include <shellapi.h>
#endif

namespace fs = std::filesystem;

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

bool serve_static_file(kp::ws::Socket s, const fs::path &site_root, const std::string &req_path) {
  std::string rel = req_path;
  if (rel.empty() || rel[0] != '/') rel = "/" + rel;
  if (rel.back() == '/') rel += "index.html";
  // Reject path traversal and backslashes
  if (rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos) {
    kp::ws::send_http_text(s, 403, "Forbidden", "text/plain", "forbidden");
    return true;
  }
  std::error_code ec;
  fs::path full = fs::weakly_canonical(site_root / rel.substr(1), ec);
  if (ec || !fs::is_regular_file(full, ec)) {
    kp::ws::send_http_text(s, 404, "Not Found", "text/plain", "not found");
    return true;
  }
  const std::string root_s = site_root.string();
  const std::string full_s = full.string();
  const bool inside = full_s.size() > root_s.size() && full_s.compare(0, root_s.size(), root_s) == 0 &&
                      (full_s[root_s.size()] == '/' || full_s[root_s.size()] == '\\');
  if (!inside) {
    kp::ws::send_http_text(s, 403, "Forbidden", "text/plain", "forbidden");
    return true;
  }
  std::ifstream in(full, std::ios::binary);
  if (!in) {
    kp::ws::send_http_text(s, 404, "Not Found", "text/plain", "not found");
    return true;
  }
  std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  kp::ws::send_http(s, 200, "OK", mime_type(full), data.data(), data.size());
  return true;
}

#ifdef __AVX2__
constexpr const char *kBuildArch = "AVX2+FMA";
#else
constexpr const char *kBuildArch = "SSE2";
#endif

// Binary frame wire format: 16-byte little-endian header + width*height*4 RGBX pixels (rendered opaque on canvas).
//   [0..3]  magic 0x5246504B ('K','P','F','R')
//   [4..5]  uint16 width
//   [6..7]  uint16 height
//   [8..15] int64  timestamp_ms
// Each packet reserves kWsHeadroom bytes ahead of the KPFR header so send_binary_with_headroom() transmits
// the WebSocket header + payload in one send() call with no extra copy.
constexpr size_t kWsHeadroom = kp::ws::Connection::kFrameHeadroom;
constexpr size_t kKpfrHeader = 16;

struct FramePacket {
  std::vector<uint8_t> bytes;
  size_t payload_len = 0;
  int width = 0, height = 0;
};

class AdapterWsSession {
public:
  AdapterWsSession(kp::ws::Socket s, int bus, std::string port)
      : _conn(s), _bus(bus), _port(std::move(port)) {}

  void run(const kp::ws::HttpRequest &req) {
    if (!_conn.upgrade(req)) return;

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

  // Called on Radio's decoder thread: copy directly into _staging (no lock held, no alpha fixup pass), then
  // O(1) buffer swap into _pending so neither the decoder nor the WebSocket sender copies the frame twice.
  void on_frame(const kp::Frame &f) {
    if (_stop || g_stop) return;
    if (f.width <= 0 || f.height <= 0) return;
    const int y0 = std::max(0, f.y0);
    const int y1 = std::min(f.height, f.y1);
    if (y1 <= y0) return;

    const size_t rowb = static_cast<size_t>(f.width) * 4;
    const size_t pic_bytes = rowb * static_cast<size_t>(f.height);
    const size_t payload_len = kKpfrHeader + pic_bytes;
    const size_t total = kWsHeadroom + payload_len;
    if (_staging.bytes.size() != total) _staging.bytes.resize(total);
    uint8_t *pixels = _staging.bytes.data() + kWsHeadroom + kKpfrHeader;
    std::memcpy(pixels + static_cast<size_t>(y0) * rowb, f.data + static_cast<size_t>(y0) * rowb,
                static_cast<size_t>(y1 - y0) * rowb);
    if (y1 < f.height) return;

    const int64_t ts = epoch_ms();
    uint8_t *h = _staging.bytes.data() + kWsHeadroom;
    h[0] = 'K'; h[1] = 'P'; h[2] = 'F'; h[3] = 'R';
    h[4] = static_cast<uint8_t>(f.width & 0xFF);
    h[5] = static_cast<uint8_t>((f.width >> 8) & 0xFF);
    h[6] = static_cast<uint8_t>(f.height & 0xFF);
    h[7] = static_cast<uint8_t>((f.height >> 8) & 0xFF);
    for (int i = 0; i < 8; i++) h[8 + i] = static_cast<uint8_t>((static_cast<uint64_t>(ts) >> (i * 8)) & 0xFFu);
    _staging.payload_len = payload_len;
    _staging.width = f.width;
    _staging.height = f.height;

    std::lock_guard<std::mutex> l(_fm);
    if (_has_pending) _skipped++;
    std::swap(_pending, _staging);
    _has_pending = true;
    _fcv.notify_one();
  }

  void frame_loop() {
    FramePacket pkt;
    while (!_stop && !g_stop) {
      {
        std::unique_lock<std::mutex> l(_fm);
        _fcv.wait_for(l, std::chrono::milliseconds(100), [&] {
          return _stop || g_stop || (_has_pending && _ack_ready);
        });
        if (_stop || g_stop) break;
        if (!_has_pending || !_ack_ready) continue;
        std::swap(pkt, _pending);
        _has_pending = false;
        _ack_ready = false;
      }
      if (!_conn.send_binary_with_headroom(pkt.bytes.data(), pkt.payload_len)) {
        _stop = true;
        break;
      }
      _sent++;
    }
  }

  void status_loop() {
    uint32_t last_osd = 0;
    int tick = 0;
    while (!_stop && !g_stop) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      if (_stop || g_stop) break;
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
          if (!_conn.send_text(j + "]}")) { _stop = true; break; }
        }
      }
#endif
      if (++tick % 5 == 0 && _radio) {
        const std::string j = "{\"ev\":\"status\",\"t\":" + std::to_string(epoch_ms()) +
                              ",\"sent\":" + std::to_string(_sent.load()) +
                              ",\"skipped\":" + std::to_string(_skipped.load()) +
                              ",\"st\":" + _radio->status_json() + "}";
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
  std::unique_ptr<kp::Radio> _radio;
  std::atomic<bool> _stop{false};

  std::mutex _cm;
  std::condition_variable _ccv;
  std::deque<std::string> _cmds;

  FramePacket _staging;  // decoder thread only (swapped O(1) into _pending under _fm)
  std::mutex _fm;
  std::condition_variable _fcv;
  FramePacket _pending;
  bool _has_pending = false;
  bool _ack_ready = true;
  std::atomic<uint64_t> _sent{0}, _skipped{0};
};

bool is_allowed_ws_origin(const std::string &origin, int bound_port) {
  if (origin.empty()) return true; // non-browser local clients
  const std::string p = std::to_string(bound_port);
  return origin == "http://127.0.0.1:" + p || origin == "http://localhost:" + p;
}

void handle_client(kp::ws::Socket s, fs::path site_root, int bound_port) {
  kp::ws::HttpRequest req;
  if (!kp::ws::read_http_request(s, req)) {
    kp::ws::close_socket(s);
    return;
  }

  auto up_it = req.headers.find("upgrade");
  const bool is_ws = up_it != req.headers.end() && kp::ws::lower_ascii(up_it->second) == "websocket";

  if (is_ws && req.path == "/ws/adapter") {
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
    std::string port;
    if (auto it = q.find("bus"); it != q.end() && !it->second.empty()) bus = std::atoi(it->second.c_str());
    if (auto it = q.find("port"); it != q.end()) port = it->second;
    if (auto it = q.find("id"); it != q.end() && !it->second.empty()) {
      const size_t col = it->second.find(':');
      if (col != std::string::npos) {
        bus = std::atoi(it->second.substr(0, col).c_str());
        port = it->second.substr(col + 1);
      }
    }
    KP_LOGI("host: ws connect bus=%d port=%s", bus, port.empty() ? "any" : port.c_str());
    AdapterWsSession sess(s, bus, port);
    sess.run(req);
    KP_LOGI("host: ws disconnect bus=%d port=%s", bus, port.empty() ? "any" : port.c_str());
    return;
  }

  if (req.path == "/api/info") {
    kp::ws::send_http_text(s, 200, "OK", "application/json",
                           std::string("{\"host\":\"kepyur-host\",\"version\":1,\"max_feeds\":4,\"arch\":\"") +
                               kBuildArch + "\"}");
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

  serve_static_file(s, site_root, req.path);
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
  bool open_browser = false;
  fs::path site_root = default_site_dir(argc > 0 ? argv[0] : nullptr);

  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--port" && i + 1 < argc) { port = std::atoi(argv[++i]); port_explicit = true; }
    else if (k == "--site" && i + 1 < argc) site_root = fs::path(argv[++i]);
    else if (k == "--open") open_browser = true;
    else if (k == "-v") kp::set_log_debug(true);
    else {
      std::fprintf(stderr, "usage: kepyur-host [--port 8080] [--site DIR] [--open] [-v]\n");
      return 2;
    }
  }

  std::error_code ec;
  site_root = fs::weakly_canonical(site_root, ec);
  if (int n = kp::avoid_usb_cores()) KP_LOGI("kepyur-host: on %d CPUs, off 0 and 1 (the USB driver's)", n);

  if (!kp::ws::init_sockets()) {
    std::fprintf(stderr, "kepyur-host: failed to initialize sockets\n");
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
      std::fprintf(stderr, "kepyur-host: socket() failed\n");
      return 1;
    }
    int one = 1;
#ifdef _WIN32
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&one), sizeof one);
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
    std::fprintf(stderr, "kepyur-host: cannot bind 127.0.0.1:%d%s (port already in use?)\n", port,
                 port_explicit ? "" : "..+19");
    return 1;
  }
  if (bound_port != port) {
    std::fprintf(stdout, "kepyur-host: port %d is in use, using %d instead\n", port, bound_port);
  }
  port = bound_port;
  g_listen_sock = srv;

  const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/";
  std::fprintf(stdout, "kepyur-host (%s) listening on %s\n", kBuildArch, url.c_str());
  std::fprintf(stdout, "serving site: %s%s\n", site_root.string().c_str(),
               fs::exists(site_root / "index.html", ec) ? "" : " (WARNING: index.html not found)");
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
    std::thread(handle_client, client, site_root, port).detach();
  }

  if (g_listen_sock != kp::ws::kInvalidSocket) {
    kp::ws::close_socket(g_listen_sock);
    g_listen_sock = kp::ws::kInvalidSocket;
  }
  return 0;
}
