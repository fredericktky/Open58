// The Socket.IO packets RotorHazard's server speaks (Engine.IO 4, text only), taken apart without reading the JSON.
#pragma once
#include <string>

#include "json_check.h"

namespace kp::sio {

struct Packet {
  enum class Kind { Other, Open, Ping, Close, Connected, Refused, Event, Ack } kind = Kind::Other;
  std::string name;  // Event: its name
  std::string data;  // Event: its argument (null: none; an array: several). Ack: the array. Refused: the reason
  int id = -1;       // Ack: the number the request was sent with
};

inline Packet parse(const std::string &s) {
  Packet p;
  if (s.empty()) return p;
  using K = Packet::Kind;
  if (s[0] == '0') return p.kind = K::Open, p;
  if (s[0] == '1') return p.kind = K::Close, p;
  if (s[0] == '2') return p.kind = K::Ping, p;
  if (s[0] != '4' || s.size() < 2) return p;
  if (s[1] == '0') return p.kind = K::Connected, p;
  if (s[1] == '1') return p.kind = K::Close, p;
  if (s[1] == '4') {
    p.kind = K::Refused;
    p.data = s.substr(2);
    return p;
  }
  if (s[1] != '2' && s[1] != '3') return p;
  size_t i = 2;
  int id = 0;
  bool has_id = false;
  for (; i < s.size() && s[i] >= '0' && s[i] <= '9' && id < 100000000; i++) {
    id = id * 10 + (s[i] - '0');
    has_id = true;
  }
  const std::string body = s.substr(i);
  if (body.empty() || body[0] != '[' || !JsonCheck::valid(body)) return p;
  if (s[1] == '3') {
    if (!has_id) return p;
    p.kind = K::Ack;
    p.id = id;
    p.data = body;
    return p;
  }
  // ["name",arg,...]
  size_t a = body.find('"');
  size_t b = a == std::string::npos ? a : body.find('"', a + 1);
  if (b == std::string::npos) return p;
  p.name = body.substr(a + 1, b - a - 1);
  for (char c : p.name)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return p;
  if (p.name.empty()) return p;
  p.kind = K::Event;
  const size_t comma = body.find_first_not_of(" ", b + 1);
  if (comma == std::string::npos || body[comma] != ',') return p.data = "null", p;
  p.data = body.substr(comma + 1, body.rfind(']') - comma - 1);
  if (!JsonCheck::valid(p.data)) p.data = "[" + p.data + "]";
  return p;
}

}  // namespace kp::sio
