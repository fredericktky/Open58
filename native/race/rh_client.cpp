#include "rh_client.h"

#include <chrono>
#include <random>
#include <sstream>

#include "rec_store.h"  // json_quote
#include "socketio.h"

namespace kp {
namespace {
// Sent many times a second or of no use here
bool ignored(const std::string &ev) {
  static const char *const list[] = {"heartbeat", "node_data", "environmental_data", "all_languages", "language",
                                     "cluster_status", "enter_and_exit_at_levels", "node_crossing_change",
                                     "scan_data", "imdtabler_rating", "node_tuning", "plugin_repo", "plugin_list"};
  for (const char *s : list)
    if (ev == s) return true;
  return false;
}

ws::Socket dial(const std::string &host, int port, std::string &err) {
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
    err = "address not found";
    return ws::kInvalidSocket;
  }
  ws::Socket out = ws::kInvalidSocket;
  for (addrinfo *a = res; a && out == ws::kInvalidSocket; a = a->ai_next) {
    ws::Socket s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s == ws::kInvalidSocket) continue;
#ifdef _WIN32
    u_long nb = 1;
    ::ioctlsocket(s, FIONBIO, &nb);
    ::connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen));
    fd_set wr, ex;
    FD_ZERO(&wr);
    FD_ZERO(&ex);
    FD_SET(s, &wr);
    FD_SET(s, &ex);
    timeval tv{3, 0};
    const bool ok = ::select(0, nullptr, &wr, &ex, &tv) > 0 && FD_ISSET(s, &wr);
    nb = 0;
    ::ioctlsocket(s, FIONBIO, &nb);
#else
    const bool ok = ::connect(s, a->ai_addr, a->ai_addrlen) == 0;
#endif
    if (ok) out = s;
    else ws::close_socket(s);
  }
  ::freeaddrinfo(res);
  if (out == ws::kInvalidSocket) err = "no answer";
  return out;
}

void read_timeout(ws::Socket s, int seconds) {
#ifdef _WIN32
  const DWORD t = seconds * 1000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&t), sizeof t);
  const DWORD w = 5000;
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&w), sizeof w);
#else
  timeval t{seconds, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
#endif
}

// The answer to the WebSocket request, up to its empty line; the status code, 0 if there was none.
int read_status(ws::Socket s) {
  std::string h;
  char c;
  while (h.size() < 8192 && ws::recv_exact(s, &c, 1)) {
    h += c;
    if (h.size() >= 4 && h.compare(h.size() - 4, 4, "\r\n\r\n") == 0) {
      const size_t sp = h.find(' ');
      return sp == std::string::npos ? 0 : std::atoi(h.c_str() + sp + 1);
    }
  }
  return 0;
}

std::string masked(uint8_t op, const std::string &t) {
  static thread_local std::mt19937 rng{std::random_device{}()};
  std::string f(1, static_cast<char>(0x80 | op));
  const size_t n = t.size();
  if (n < 126) {
    f += static_cast<char>(0x80 | n);
  } else if (n <= 0xFFFF) {
    f += static_cast<char>(0x80 | 126);
    f += static_cast<char>(n >> 8);
    f += static_cast<char>(n & 0xFF);
  } else {
    f += static_cast<char>(0x80 | 127);
    for (int i = 7; i >= 0; i--) f += static_cast<char>((static_cast<uint64_t>(n) >> (8 * i)) & 0xFF);
  }
  const uint32_t k = rng();
  char key[4];
  std::memcpy(key, &k, 4);
  f.append(key, 4);
  for (size_t i = 0; i < n; i++) f += static_cast<char>(t[i] ^ key[i & 3]);
  return f;
}
}  // namespace

void RhClient::state(const char *s, const std::string &host, int port, const std::string &text) {
  _bus.publish("rh", std::string("{\"state\":\"") + s + "\",\"host\":" + json_quote(host) + ",\"port\":" +
                         std::to_string(port) + ",\"text\":" + json_quote(text) + "}", true);
}

void RhClient::connect(const std::string &host, int port, const std::string &user, const std::string &password) {
  close();
  std::lock_guard<std::mutex> l(_api);
  {
    std::lock_guard<std::mutex> lm(_m);
    _quit = false;
  }
  _bus.forget_prefix("rh:");
  _th = std::thread([=, this] { run(host, port, user, password); });
}

void RhClient::close() {
  std::lock_guard<std::mutex> l(_api);
  {
    std::lock_guard<std::mutex> lm(_m);
    _quit = true;
    if (_s != ws::kInvalidSocket) {
#ifdef _WIN32
      ::shutdown(_s, SD_BOTH);
#else
      ::shutdown(_s, SHUT_RDWR);
#endif
    }
  }
  _cv.notify_all();
  if (_th.joinable()) {
    _th.join();
    state("off", "", 0);
  }
}

bool RhClient::send_text(const std::string &t) {
  const std::string f = masked(0x1, t);
  std::lock_guard<std::mutex> l(_m);
  return _s != ws::kInvalidSocket && ws::send_all(_s, f.data(), f.size());
}

bool RhClient::emit(int id, const std::string &a) {
  if (!_up || a.empty() || a[0] != '[' || !JsonCheck::valid(a)) return false;
  return send_text("42" + (id >= 0 ? std::to_string(id) : std::string()) + a);
}

bool RhClient::command(const std::string &line) {
  std::istringstream in(line);
  std::string op;
  in >> op;
  if (op == "rhclose") return close(), true;
  if (op == "rhconnect") {
    std::string host, user, pass;
    int port = 0;
    if (!(in >> host >> port >> user >> pass) || port <= 0 || port > 65535) return false;
    const auto dec = [](const std::string &s) { return s == "-" ? std::string() : ws::url_decode(s); };
    const std::string h = dec(host);
    for (char c : h)
      if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != ':' && c != '_') return false;
    if (h.empty()) return false;
    connect(h, port, dec(user), dec(pass));
    return true;
  }
  if (op == "rhemit") {
    int id = -1;
    std::string rest;
    if (!(in >> id) || !std::getline(in >> std::ws, rest)) return false;
    return emit(id, rest);
  }
  return false;
}

void RhClient::run(std::string host, int port, std::string user, std::string password) {
  const auto quit = [&] {
    std::lock_guard<std::mutex> l(_m);
    return _quit;
  };
  std::string why;
  while (!quit()) {
    state("connecting", host, port, why);
    ws::Socket s = dial(host, port, why);
    if (s != ws::kInvalidSocket) {
      read_timeout(s, 50);  // (the server pings every 25 s)
      std::string req = "GET /socket.io/?EIO=4&transport=websocket HTTP/1.1\r\nHost: " + host + ":" +
                        std::to_string(port) +
                        "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                        "Sec-WebSocket-Key: b3BlbjU4LXJvdG9yaGF6YQ==\r\n";
      if (!user.empty() || !password.empty()) {
        const std::string up = user + ":" + password;
        req += "Authorization: Basic " + ws::base64_encode(reinterpret_cast<const uint8_t *>(up.data()), up.size()) + "\r\n";
      }
      req += "\r\n";
      const int code = ws::send_all(s, req.data(), req.size()) ? read_status(s) : 0;
      if (code != 101) {
        why = code ? "it answers, but not as RotorHazard (HTTP " + std::to_string(code) + ")" : "no answer";
        ws::close_socket(s);
      } else {
        {
          std::lock_guard<std::mutex> l(_m);
          _s = s;
        }
        ws::Connection rd(s);  // reads only: what is sent must be masked (send_text)
        std::string msg;
        why = "connection lost";
        while (!quit() && rd.recv_message(msg)) {
          sio::Packet p = sio::parse(msg);
          using K = sio::Packet::Kind;
          if (p.kind == K::Open) send_text("40");
          else if (p.kind == K::Ping) send_text("3");
          else if (p.kind == K::Connected) {
            _up = true;
            why.clear();
            state("on", host, port);
          } else if (p.kind == K::Refused) {
            why = "RotorHazard refused the connection";
            break;
          } else if (p.kind == K::Close) {
            break;
          } else if (p.kind == K::Event && !ignored(p.name)) {
            _bus.publish("rh:" + p.name, p.data, true);
          } else if (p.kind == K::Ack) {
            _bus.publish("rh-ack", "{\"id\":" + std::to_string(p.id) + ",\"data\":" + p.data + "}", false);
          }
        }
        if (_up) why = "connection lost";
        _up = false;
        std::lock_guard<std::mutex> l(_m);
        _s = ws::kInvalidSocket;
        rd.close();
      }
    }
    if (quit()) break;
    state("connecting", host, port, why);
    std::unique_lock<std::mutex> l(_m);
    _cv.wait_for(l, std::chrono::seconds(2), [&] { return _quit; });
  }
}

}  // namespace kp
