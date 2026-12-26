#include "adapters.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace kp {

namespace {

std::vector<int> parse_port_nums(const std::string &port) {
  std::vector<int> out;
  size_t i = 0;
  while (i < port.size()) {
    size_t dot = port.find('.', i);
    const std::string seg = dot == std::string::npos ? port.substr(i) : port.substr(i, dot - i);
    int v = 0;
    for (char c : seg) {
      if (c >= '0' && c <= '9') v = v * 10 + (c - '0');
    }
    out.push_back(v);
    if (dot == std::string::npos) break;
    i = dot + 1;
  }
  return out;
}

std::string leaf_port(const std::string &port) {
  const size_t dot = port.rfind('.');
  return dot == std::string::npos ? std::string{} : port.substr(dot + 1);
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

}  // namespace

std::string adapter_model_name(uint16_t vid, uint16_t pid) {
  if (vid == 0x2357 && pid == 0x0115) return "TP-Link Archer T4U v3";
  if (vid == 0x2357 && pid == 0x0138) return "TP-Link Archer T3U Plus";
  if (vid == 0x2357 && pid == 0x012d) return "TP-Link Archer T3U";
  if (vid == 0x0bda && pid == 0xb812) return "Realtek RTL8812BU";
  if (vid == 0x3574 && pid == 0x6211) return "COMFAST MT7921AU";
  if (is_mt7921(vid, pid)) return "MediaTek MT7921AU";
  return "RTL8812BU";
}

bool is_mt7921(uint16_t vid, uint16_t pid) {
  return (vid == 0x0e8d && pid == 0x7961) || (vid == 0x3574 && pid == 0x6211);
}

std::string usb_id_string(uint16_t vid, uint16_t pid) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%04x:%04x", vid, pid);
  return buf;
}

void sort_adapters(std::vector<AdapterInfo> &list) {
  std::sort(list.begin(), list.end(), [](const AdapterInfo &a, const AdapterInfo &b) {
    if (a.bus != b.bus) return a.bus < b.bus;
    const auto pa = parse_port_nums(a.port), pb = parse_port_nums(b.port);
    if (pa != pb) return pa < pb;
    if (a.port != b.port) return a.port < b.port;
    if (a.vid != b.vid) return a.vid < b.vid;
    return a.pid < b.pid;
  });
}

std::vector<AdapterInfo> filter_adapters(const std::vector<AdapterInfo> &all, int bus, const std::string &port) {
  std::vector<AdapterInfo> out;
  for (const auto &a : all) {
    if (bus >= 0 && a.bus != bus) continue;
    if (!port.empty() && a.port != port) continue;
    out.push_back(a);
  }
  return out;
}

std::optional<AdapterInfo> pick_adapter(const std::vector<AdapterInfo> &all, int bus, const std::string &port,
                                        std::string *error) {
  if (all.empty()) {
    if (error) *error = "no supported adapter found";
    return std::nullopt;
  }
  const auto matches = filter_adapters(all, bus, port);
  if (matches.empty()) {
    if (error) {
      std::ostringstream o;
      o << "no adapter matching";
      if (bus >= 0) o << " bus " << bus;
      if (!port.empty()) o << " port " << port;
      *error = o.str();
    }
    return std::nullopt;
  }
  if (bus < 0 && port.empty()) return matches.front();
  if (matches.size() == 1) return matches.front();
  if (error) {
    std::ostringstream o;
    o << "multiple adapters (" << matches.size() << ") match";
    if (bus >= 0) o << " bus " << bus;
    if (!port.empty()) o << " port " << port;
    o << " (specify both --bus and --port)";
    *error = o.str();
  }
  return std::nullopt;
}

bool adapter_present_usb2(const std::vector<AdapterInfo> &list, const AdapterInfo &target) {
  for (const auto &a : list) {
    if (!a.superspeed && a.bus == target.bus && a.port == target.port && a.vid == target.vid && a.pid == target.pid)
      return true;
  }
  return false;
}

SwitchMatch find_switched_adapter(const AdapterInfo &target, const std::vector<AdapterInfo> &before,
                                  const std::vector<AdapterInfo> &now, bool saw_gone) {
  auto was_superspeed_before = [&](int bus, const std::string &port) {
    for (const auto &b : before) {
      if (b.superspeed && b.bus == bus && b.port == port) return true;
    }
    return false;
  };

  std::vector<AdapterInfo> candidates;
  for (const auto &a : now) {
    if (!a.superspeed) continue;
    if (a.vid != target.vid || a.pid != target.pid) continue;
    if (was_superspeed_before(a.bus, a.port)) continue;
    candidates.push_back(a);
  }

  if (!candidates.empty()) {
    const std::string target_leaf = leaf_port(target.port);
    auto score = [&](const AdapterInfo &a) {
      int s = 0;
      if (!target.port.empty() && a.port == target.port) s += 100;
      const std::string a_leaf = leaf_port(a.port);
      if (!target_leaf.empty() && a_leaf == target_leaf) s += 50;
      if (a.bus == target.bus) s += 10;
      return s;
    };
    const AdapterInfo *best = &candidates.front();
    int best_score = score(*best);
    for (size_t i = 1; i < candidates.size(); i++) {
      const int sc = score(candidates[i]);
      if (sc > best_score) {
        best = &candidates[i];
        best_score = sc;
      }
    }
    return {SwitchMatch::Status::Switched, *best};
  }

  if (saw_gone) {
    for (const auto &a : now) {
      if (!a.superspeed && a.bus == target.bus && a.port == target.port && a.vid == target.vid && a.pid == target.pid)
        return {SwitchMatch::Status::ReturnedUsb2, a};
    }
  }
  return {SwitchMatch::Status::Waiting, {}};
}

std::string adapter_to_json(const AdapterInfo &a) {
  std::ostringstream o;
  o << "{\"bus\":" << a.bus << ",\"port\":" << jstr(a.port) << ",\"usb\":" << (a.superspeed ? 3 : 2)
    << ",\"speed\":" << jstr(a.speed_name) << ",\"id\":" << jstr(usb_id_string(a.vid, a.pid))
    << ",\"vid\":" << a.vid << ",\"pid\":" << a.pid << ",\"model\":" << jstr(a.model) << "}";
  return o.str();
}

std::string adapters_to_json(const std::vector<AdapterInfo> &list) {
  std::ostringstream o;
  o << "[";
  for (size_t i = 0; i < list.size(); i++) {
    if (i) o << ",";
    o << adapter_to_json(list[i]);
  }
  o << "]";
  return o.str();
}

}  // namespace kp
