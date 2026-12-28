// The adapter list of open58-host-sim: KP_SIM_ADAPTERS made-up RTL8812BUs (default 4), each opened as a
// sim_receiver.cpp receiver.
#include <algorithm>
#include <cstdlib>

#include "adapters_usb.h"

namespace kp {

std::vector<AdapterInfo> list_adapters(std::string *) {
  const char *n = std::getenv("KP_SIM_ADAPTERS");
  std::vector<AdapterInfo> out;
  for (int i = 0; i < (n ? std::atoi(n) : 4); i++) {
    AdapterInfo a;
    a.bus = 1;
    a.port = std::to_string(i + 1);
    a.vid = 0x2357;
    a.pid = 0x0115;
    a.rtl_pid = 0xb812;
    a.superspeed = true;
    a.speed_name = "USB 3";
    a.model = "Simulated adapter";
    out.push_back(a);
  }
  return out;
}

Usb3SwitchResult switch_adapter_usb3(int bus, const std::string &port, bool, int, bool) {
  Usb3SwitchResult r;
  if (const auto a = pick_adapter(list_adapters(), bus, port, &r.detail)) {
    r.found = true;
    r.status = wsdr::Usb3Switch::NotNeeded;
    r.before = r.after = *a;
  }
  return r;
}

}  // namespace kp
