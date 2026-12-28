// Minimal, self-contained localhost HTTP + RFC 6455 WebSocket helper for kepyur-host (Windows Winsock2 & POSIX).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace kp::ws {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kInvalidSocket = INVALID_SOCKET;
inline void close_socket(Socket s) {
  if (s != kInvalidSocket) ::closesocket(s);
}
inline bool init_sockets() {
  WSADATA wsa{};
  return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}
#else
using Socket = int;
constexpr Socket kInvalidSocket = -1;
inline void close_socket(Socket s) {
  if (s >= 0) ::close(s);
}
inline bool init_sockets() { return true; }
#endif

inline bool send_all(Socket s, const void *data, size_t len) {
  const auto *p = static_cast<const char *>(data);
  size_t off = 0;
  while (off < len) {
    const int chunk = static_cast<int>(std::min<size_t>(len - off, 1 << 20));
#ifdef MSG_NOSIGNAL
    const int n = static_cast<int>(::send(s, p + off, chunk, MSG_NOSIGNAL));
#else
    const int n = static_cast<int>(::send(s, p + off, chunk, 0));
#endif
    if (n <= 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

inline bool recv_exact(Socket s, void *data, size_t len) {
  auto *p = static_cast<char *>(data);
  size_t off = 0;
  while (off < len) {
    const int chunk = static_cast<int>(std::min<size_t>(len - off, 1 << 20));
    const int n = static_cast<int>(::recv(s, p + off, chunk, 0));
    if (n <= 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

// ---- SHA-1 + Base64 for RFC 6455 Sec-WebSocket-Accept ----
inline std::array<uint8_t, 20> sha1(const std::string &input) {
  uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
  std::vector<uint8_t> msg(input.begin(), input.end());
  const uint64_t bit_len = static_cast<uint64_t>(msg.size()) * 8u;
  msg.push_back(0x80u);
  while ((msg.size() % 64) != 56) msg.push_back(0);
  for (int i = 7; i >= 0; i--) msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));

  const auto rol = [](uint32_t v, unsigned bits) { return (v << bits) | (v >> (32 - bits)); };
  for (size_t off = 0; off < msg.size(); off += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
      w[i] = (uint32_t(msg[off + i * 4]) << 24) | (uint32_t(msg[off + i * 4 + 1]) << 16) |
             (uint32_t(msg[off + i * 4 + 2]) << 8) | uint32_t(msg[off + i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; i++) {
      uint32_t f = 0, k = 0;
      if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
      else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
      else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
      else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
      const uint32_t tmp = rol(a, 5) + f + e + k + w[i];
      e = d; d = c; c = rol(b, 30); b = a; a = tmp;
    }
    h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
  }
  std::array<uint8_t, 20> out{};
  const uint32_t hs[5] = {h0, h1, h2, h3, h4};
  for (int i = 0; i < 5; i++) {
    out[i * 4 + 0] = static_cast<uint8_t>((hs[i] >> 24) & 0xFFu);
    out[i * 4 + 1] = static_cast<uint8_t>((hs[i] >> 16) & 0xFFu);
    out[i * 4 + 2] = static_cast<uint8_t>((hs[i] >> 8) & 0xFFu);
    out[i * 4 + 3] = static_cast<uint8_t>(hs[i] & 0xFFu);
  }
  return out;
}

inline std::string base64_encode(const uint8_t *data, size_t len) {
  static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    const uint32_t n = (uint32_t(data[i]) << 16) | (i + 1 < len ? uint32_t(data[i + 1]) << 8 : 0u) |
                       (i + 2 < len ? uint32_t(data[i + 2]) : 0u);
    out.push_back(kTab[(n >> 18) & 63]);
    out.push_back(kTab[(n >> 12) & 63]);
    out.push_back(i + 1 < len ? kTab[(n >> 6) & 63] : '=');
    out.push_back(i + 2 < len ? kTab[n & 63] : '=');
  }
  return out;
}

inline std::string ws_accept_key(const std::string &client_key) {
  const auto digest = sha1(client_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
  return base64_encode(digest.data(), digest.size());
}

// ---- HTTP request parsing ----
struct HttpRequest {
  std::string method;
  std::string target; // raw path + query
  std::string path;   // decoded path without query
  std::string query;  // raw query after '?'
  std::map<std::string, std::string> headers; // lowercased header names
  std::string body;   // what came with the head; read_http_body() gets the rest
};

inline std::string lower_ascii(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}

inline std::string trim_ascii(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
  return s.substr(a, b - a);
}

inline std::string url_decode(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size()) {
      const int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    } else if (s[i] == '+') {
      out.push_back(' ');
      continue;
    }
    out.push_back(s[i]);
  }
  return out;
}

inline std::map<std::string, std::string> parse_query(const std::string &q) {
  std::map<std::string, std::string> out;
  size_t i = 0;
  while (i < q.size()) {
    size_t amp = q.find('&', i);
    const std::string pair = amp == std::string::npos ? q.substr(i) : q.substr(i, amp - i);
    const size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      out[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
    } else if (!pair.empty()) {
      out[url_decode(pair)] = "";
    }
    if (amp == std::string::npos) break;
    i = amp + 1;
  }
  return out;
}

inline bool read_http_request(Socket s, HttpRequest &req) {
  std::string buf;
  buf.reserve(2048);
  char tmp[1024];
  size_t end_pos = std::string::npos;
  while (buf.size() < 16384) {
    const int n = static_cast<int>(::recv(s, tmp, sizeof tmp, 0));
    if (n <= 0) return false;
    buf.append(tmp, static_cast<size_t>(n));
    end_pos = buf.find("\r\n\r\n");
    if (end_pos != std::string::npos) break;
  }
  if (end_pos == std::string::npos) return false;

  const size_t line_end = buf.find("\r\n");
  if (line_end == std::string::npos) return false;
  const std::string req_line = buf.substr(0, line_end);
  const size_t sp1 = req_line.find(' ');
  const size_t sp2 = sp1 == std::string::npos ? std::string::npos : req_line.find(' ', sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
  req.method = req_line.substr(0, sp1);
  req.target = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
  const size_t qpos = req.target.find('?');
  if (qpos == std::string::npos) {
    req.path = url_decode(req.target);
    req.query.clear();
  } else {
    req.path = url_decode(req.target.substr(0, qpos));
    req.query = req.target.substr(qpos + 1);
  }

  size_t pos = line_end + 2;
  while (pos < end_pos) {
    size_t next = buf.find("\r\n", pos);
    if (next == std::string::npos || next > end_pos) break;
    const std::string line = buf.substr(pos, next - pos);
    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
      req.headers[lower_ascii(trim_ascii(line.substr(0, colon)))] = trim_ascii(line.substr(colon + 1));
    }
    pos = next + 2;
  }
  req.body = buf.substr(end_pos + 4);
  return true;
}

// The rest of the request's body, by its Content-Length.
inline bool read_http_body(Socket s, HttpRequest &req, size_t max) {
  const auto it = req.headers.find("content-length");
  const size_t want = it == req.headers.end() ? 0 : static_cast<size_t>(std::strtoull(it->second.c_str(), nullptr, 10));
  if (want > max) return false;
  const size_t have = std::min(req.body.size(), want);
  req.body.resize(want);
  return have == want || recv_exact(s, req.body.data() + have, want - have);
}

// "bytes=a-b", "bytes=a-" or "bytes=-n" of a file of `size` bytes, as first and last byte.
inline bool parse_range(const std::string &h, uint64_t size, uint64_t &a, uint64_t &b) {
  if (h.compare(0, 6, "bytes=") != 0 || size == 0) return false;
  const std::string r = trim_ascii(h.substr(6));
  const size_t dash = r.find('-');
  if (dash == std::string::npos || r.find_first_not_of("0123456789-") != std::string::npos || r.size() < 2) return false;
  const std::string x = r.substr(0, dash), y = r.substr(dash + 1);
  if (x.empty()) {
    const uint64_t n = std::strtoull(y.c_str(), nullptr, 10);
    if (n == 0) return false;
    a = n >= size ? 0 : size - n;
    b = size - 1;
    return true;
  }
  a = std::strtoull(x.c_str(), nullptr, 10);
  b = y.empty() ? size - 1 : std::min<uint64_t>(std::strtoull(y.c_str(), nullptr, 10), size - 1);
  return a < size && a <= b;
}

inline void send_http(Socket s, int status, const char *status_text, const char *content_type, const void *body,
                      size_t len, const std::string &extra_headers = {}) {
  char hdr[1024];
  const int n = std::snprintf(
      hdr, sizeof hdr,
      "HTTP/1.1 %d %s\r\n"
      "Content-Type: %s\r\n"
      "Content-Length: %zu\r\n"
      "Cache-Control: no-store\r\n"
      "Connection: close\r\n%s\r\n",
      status, status_text, content_type, len, extra_headers.c_str());
  if (n > 0) send_all(s, hdr, static_cast<size_t>(n));
  if (len > 0 && body) send_all(s, body, len);
}

inline void send_http_text(Socket s, int status, const char *status_text, const char *content_type,
                           const std::string &body) {
  send_http(s, status, status_text, content_type, body.data(), body.size());
}

// ---- WebSocket connection (thread-safe send) ----
class Connection {
public:
  explicit Connection(Socket s) : _s(s) {}
  ~Connection() { close(); }
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  bool upgrade(const HttpRequest &req) {
    auto it = req.headers.find("sec-websocket-key");
    if (it == req.headers.end() || it->second.empty()) return false;
    const std::string accept = ws_accept_key(it->second);
    const std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
    int one = 1;
    setsockopt(_s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&one), sizeof one);
    // Larger loopback buffers (4 MB) avoid dozens of TCP window round-trips per HDZero frame.
    int buf_sz = 4 * 1024 * 1024;
    setsockopt(_s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buf_sz), sizeof buf_sz);
    setsockopt(_s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buf_sz), sizeof buf_sz);
    return send_all(_s, resp.data(), resp.size());
  }

  static constexpr size_t kFrameHeadroom = 10;

  bool send_text(const std::string &text) { return send_frame(0x1, text.data(), text.size()); }
  bool send_binary(const void *data, size_t len) { return send_frame(0x2, data, len); }

  // Write a binary WebSocket frame header into the headroom ahead of `buf + kFrameHeadroom`.
  // Returns the byte offset inside `buf` where the WebSocket header begins (kFrameHeadroom - hlen).
  static size_t write_binary_header(uint8_t *buf, size_t len) {
    size_t hlen = 2;
    if (len >= 126 && len <= 0xFFFFu) hlen = 4;
    else if (len > 0xFFFFu) hlen = 10;
    const size_t offset = kFrameHeadroom - hlen;
    uint8_t *hdr = buf + offset;
    hdr[0] = 0x82u;  // FIN + binary opcode
    if (hlen == 2) {
      hdr[1] = static_cast<uint8_t>(len);
    } else if (hlen == 4) {
      hdr[1] = 126;
      hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFFu);
      hdr[3] = static_cast<uint8_t>(len & 0xFFu);
    } else {
      hdr[1] = 127;
      for (int i = 0; i < 8; i++) hdr[2 + i] = static_cast<uint8_t>((static_cast<uint64_t>(len) >> ((7 - i) * 8)) & 0xFFu);
    }
    return offset;
  }

  // Send a pre-framed binary WebSocket packet (header already written via write_binary_header) in one send() call.
  bool send_preframed_binary(const uint8_t *buf, size_t offset, size_t total_len) {
    std::lock_guard<std::mutex> l(_send_m);
    if (_closed) return false;
    return send_all(_s, buf + offset, total_len);
  }

  // Send a binary WebSocket frame in one send() call: `buf` must have kFrameHeadroom writable bytes
  // ahead of the `len`-byte payload starting at `buf + kFrameHeadroom`.
  bool send_binary_with_headroom(uint8_t *buf, size_t len) {
    const size_t offset = write_binary_header(buf, len);
    return send_preframed_binary(buf, offset, (kFrameHeadroom - offset) + len);
  }

  bool send_frame(uint8_t opcode, const void *data, size_t len) {
    std::lock_guard<std::mutex> l(_send_m);
    if (_closed) return false;
    uint8_t hdr[10];
    size_t hlen = 2;
    hdr[0] = static_cast<uint8_t>(0x80u | (opcode & 0x0Fu));
    if (len < 126) {
      hdr[1] = static_cast<uint8_t>(len);
    } else if (len <= 0xFFFFu) {
      hdr[1] = 126;
      hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFFu);
      hdr[3] = static_cast<uint8_t>(len & 0xFFu);
      hlen = 4;
    } else {
      hdr[1] = 127;
      for (int i = 0; i < 8; i++) hdr[2 + i] = static_cast<uint8_t>((static_cast<uint64_t>(len) >> ((7 - i) * 8)) & 0xFFu);
      hlen = 10;
    }
    if (!send_all(_s, hdr, hlen)) return false;
    if (len > 0 && !send_all(_s, data, len)) return false;
    return true;
  }

  // Blocking read of next complete text or binary message. Responds to pings automatically.
  // Returns false on close or socket error.
  bool recv_message(std::string &out, bool *is_binary = nullptr) {
    out.clear();
    uint8_t msg_op = 0;
    for (;;) {
      uint8_t hdr[2];
      if (!recv_exact(_s, hdr, 2)) return false;
      const bool fin = (hdr[0] & 0x80u) != 0;
      const uint8_t op = hdr[0] & 0x0Fu;
      const bool masked = (hdr[1] & 0x80u) != 0;
      uint64_t len = hdr[1] & 0x7Fu;
      if (len == 126) {
        uint8_t ext[2];
        if (!recv_exact(_s, ext, 2)) return false;
        len = (uint64_t(ext[0]) << 8) | ext[1];
      } else if (len == 127) {
        uint8_t ext[8];
        if (!recv_exact(_s, ext, 8)) return false;
        len = 0;
        for (int i = 0; i < 8; i++) len = (len << 8) | ext[i];
      }
      if (len > (16u << 20)) return false; // sanity cap (control messages are tiny)
      uint8_t mask[4] = {};
      if (masked && !recv_exact(_s, mask, 4)) return false;
      std::string payload(static_cast<size_t>(len), '\0');
      if (len > 0 && !recv_exact(_s, payload.data(), static_cast<size_t>(len))) return false;
      if (masked) {
        for (size_t i = 0; i < payload.size(); i++) payload[i] = static_cast<char>(payload[i] ^ mask[i & 3]);
      }

      if (op == 0x8) {
        send_frame(0x8, nullptr, 0);
        return false;
      }
      if (op == 0x9) {
        send_frame(0xA, payload.data(), payload.size());
        continue;
      }
      if (op == 0xA) continue;
      if (op == 0x1 || op == 0x2) {
        msg_op = op;
        out = std::move(payload);
      } else if (op == 0x0) {
        out.append(payload);
      }
      if (fin && (msg_op == 0x1 || msg_op == 0x2)) {
        if (is_binary) *is_binary = (msg_op == 0x2);
        return true;
      }
    }
  }

  void close() {
    std::lock_guard<std::mutex> l(_send_m);
    if (_closed) return;
    _closed = true;
#ifdef _WIN32
    ::shutdown(_s, SD_BOTH);
#else
    ::shutdown(_s, SHUT_RDWR);
#endif
    close_socket(_s);
    _s = kInvalidSocket;
  }

private:
  Socket _s = kInvalidSocket;
  std::mutex _send_m;
  bool _closed = false;
};

}  // namespace kp::ws
