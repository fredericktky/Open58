// Is this text one well-formed JSON value? For JSON the host stores and hands out without reading it itself.
#pragma once
#include <cctype>
#include <cstring>
#include <string>

namespace kp {
class JsonCheck {
public:
  static bool valid(const std::string &s) {
    JsonCheck c{s};
    return c.value(0) && (c.ws(), c._i == s.size());
  }

private:
  explicit JsonCheck(const std::string &s) : _s(s) {}
  const std::string &_s;
  size_t _i = 0;
  char at() const { return _i < _s.size() ? _s[_i] : '\0'; }
  void ws() {
    while (_i < _s.size() && std::strchr(" \t\r\n", _s[_i]) && _s[_i]) _i++;
  }
  bool lit(const char *t) {
    const size_t n = std::strlen(t);
    if (_s.compare(_i, n, t) != 0) return false;
    _i += n;
    return true;
  }
  bool digits() {
    const size_t a = _i;
    while (std::isdigit(static_cast<unsigned char>(at()))) _i++;
    return _i > a;
  }
  bool number() {
    if (at() == '-') _i++;
    if (at() == '0') _i++;
    else if (!digits()) return false;
    if (at() == '.') {
      _i++;
      if (!digits()) return false;
    }
    if (at() == 'e' || at() == 'E') {
      _i++;
      if (at() == '+' || at() == '-') _i++;
      if (!digits()) return false;
    }
    return true;
  }
  bool string() {
    if (at() != '"') return false;
    for (_i++; _i < _s.size(); _i++) {
      const unsigned char c = static_cast<unsigned char>(_s[_i]);
      if (c == '"') {
        _i++;
        return true;
      }
      if (c < 0x20) return false;
      if (c != '\\') continue;
      _i++;
      if (at() == 'u') {
        for (int k = 0; k < 4; k++) {
          _i++;
          if (!std::isxdigit(static_cast<unsigned char>(at()))) return false;
        }
      } else if (!at() || !std::strchr("\"\\/bfnrt", at())) {
        return false;
      }
    }
    return false;
  }
  bool value(int depth) {
    if (depth > 64) return false;
    ws();
    const char c = at();
    if (c == '"') return string();
    if (c == 't') return lit("true");
    if (c == 'f') return lit("false");
    if (c == 'n') return lit("null");
    if (c != '{' && c != '[') return number();
    const char end = c == '{' ? '}' : ']';
    _i++;
    ws();
    if (at() == end) return _i++, true;
    for (;;) {
      ws();
      if (c == '{') {
        if (!string()) return false;
        ws();
        if (at() != ':') return false;
        _i++;
      }
      if (!value(depth + 1)) return false;
      ws();
      if (at() == end) return _i++, true;
      if (at() != ',') return false;
      _i++;
    }
  }
};
}  // namespace kp
