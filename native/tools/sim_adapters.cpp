// Made-up adapters for open58-sim (with sim_receiver.cpp): KP_SIM_FEEDS of them (6), all on USB 3, each playing KP_SIM_FILE,
// and KP_SIM_SPLIT MT7921AU after them (0), one feed or two as the app's Dual mode is (sim_birriasdr.cpp).
#include <cstdlib>

#include "adapters_usb.h"
#include "mt7921_split.h"

namespace kp {

std::vector<AdapterInfo> list_adapters(std::string *) {
  const char *n = std::getenv("KP_SIM_FEEDS");
  std::vector<AdapterInfo> v;
  for (int i = 0; i < (n ? std::atoi(n) : 6); i++) {
    AdapterInfo a;
    a.bus = 1 + i / 4, a.port = std::to_string(1 + i % 4);
    a.vid = 0x0bda, a.pid = a.rtl_pid = 0xb812;
    a.superspeed = true, a.speed_name = "USB 3", a.model = "Simulated adapter";
    v.push_back(a);
  }
  const char *mt = std::getenv("KP_SIM_SPLIT");
  for (int i = 0; i < (mt ? std::atoi(mt) : 0); i++) {
    AdapterInfo a;
    a.bus = 9, a.port = std::to_string(1 + i);
    a.vid = 0x0e8d, a.pid = 0x7961;
    a.superspeed = true, a.speed_name = "USB 3", a.model = "Simulated MT7921AU";
    const std::string port = a.port;
    if (mt7921_split_on()) a.port = port + "a", v.push_back(a), a.port = port + "b";
    v.push_back(a);
  }
  return v;
}

Usb3SwitchResult switch_adapter_usb3(int bus, const std::string &port, bool, int, bool) {
  Usb3SwitchResult r;
  if (const auto a = pick_adapter(list_adapters(), bus, port, &r.detail)) {
    r.found = true, r.before = r.after = *a, r.status = wsdr::Usb3Switch::NotNeeded;
  }
  return r;
}

std::string switch_result_to_json(const Usb3SwitchResult &) { return "{}"; }

}  // namespace kp
