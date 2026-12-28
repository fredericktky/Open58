// Multi-adapter matching, sorting, and USB 2 -> USB 3 re-enumeration tracking unit tests (no hardware).
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "../../third_party/wifi-sdr-open58/iqdsp.h"
#include "adapters.h"

using namespace kp;

static AdapterInfo mk(int bus, const char *port, bool ss, uint16_t vid = 0x2357, uint16_t pid = 0x0115) {
  AdapterInfo a;
  a.bus = bus;
  a.port = port;
  a.vid = vid;
  a.pid = pid;
  a.rtl_pid = 0xb812;
  a.superspeed = ss;
  a.speed_name = ss ? "USB 3" : "USB 2";
  a.model = adapter_model_name(vid, pid);
  return a;
}

// packed 40 MS/s: one raw ADC word becomes two in the usual layout, the earlier sample first
static void test_unpack_raw8() {
  const int8_t in[8] = {3, -4, 1, -2, 127, -128, 5, -6};  // A later, A earlier, B later, B earlier
  uint8_t out[16];
  wsdr::unpack_raw8(reinterpret_cast<const uint8_t *>(in), out, 1);
  const auto field = [&](int word, int bit) {
    uint64_t w = 0;
    for (int b = 0; b < 8; b++) w |= uint64_t(out[8 * word + b]) << (8 * b);
    const int v = int((w >> bit) & 0xFFF);
    return v > 2047 ? v - 4096 : v;
  };
  assert(field(0, 0) == 7 && field(0, 12) == -14 && field(0, 24) == 35 && field(0, 36) == -42);
  assert(field(1, 0) == 21 && field(1, 12) == -28 && field(1, 24) == 889 && field(1, 36) == -896);
}

static void test_sort_and_format() {
  std::vector<AdapterInfo> list = {mk(2, "1", true), mk(1, "10", true), mk(1, "2.10", false), mk(1, "2.2", true),
                                   mk(1, "2", true)};
  sort_adapters(list);
  assert(list[0].bus == 1 && list[0].port == "2");
  assert(list[1].bus == 1 && list[1].port == "2.2");
  assert(list[2].bus == 1 && list[2].port == "2.10");
  assert(list[3].bus == 1 && list[3].port == "10");
  assert(list[4].bus == 2 && list[4].port == "1");
  assert(usb_id_string(0x2357, 0x0115) == "2357:0115");
  assert(adapter_model_name(0x2357, 0x0115) == "TP-Link Archer T4U v3");
  assert(adapter_model_name(0x0bda, 0xb812) == "Realtek RTL8812BU");
  assert(adapter_model_name(0x0e8d, 0x7961) == "MediaTek MT7921AU" && is_mt7921(0x0e8d, 0x7961));
  assert(is_mt7921(0x3574, 0x6211) && !is_mt7921(0x0e8d, 0x7925) && !is_mt7921(0x2357, 0x0115));
}

static void test_pick_adapter() {
  std::string err;
  assert(!pick_adapter({}, -1, "", &err).has_value());
  assert(err == "no supported adapter found");

  const std::vector<AdapterInfo> two = {mk(1, "4", false), mk(2, "4", true)};
  // No filter: picks first adapter (single-adapter backwards compatibility).
  auto p = pick_adapter(two, -1, "", &err);
  assert(p.has_value() && p->bus == 1 && p->port == "4");

  // Port-only filter matching two buses: ambiguous -> rejected cleanly.
  err.clear();
  assert(!pick_adapter(two, -1, "4", &err).has_value());
  assert(err.find("multiple adapters") != std::string::npos);

  // Bus + port filter: unambiguous.
  p = pick_adapter(two, 2, "4", &err);
  assert(p.has_value() && p->bus == 2 && p->port == "4" && p->superspeed);

  // Non-existent port: clear error.
  err.clear();
  assert(!pick_adapter(two, 1, "9", &err).has_value());
  assert(err.find("no adapter matching") != std::string::npos);
}

static void test_switch_windows_xhci_port_change() {
  // Adapter A at bus 1 port 4 (USB 2), Adapter B already running at bus 1 port 19 (USB 3).
  // Switching A moves it to bus 1 port 18 (USB 3). B must be ignored because it was already USB 3.
  const AdapterInfo a_usb2 = mk(1, "4", false);
  const AdapterInfo b_usb3 = mk(1, "19", true);
  const std::vector<AdapterInfo> before = {a_usb2, b_usb3};

  // Still disconnecting: A still at USB 2, B still at USB 3 -> Waiting.
  auto m = find_switched_adapter(a_usb2, before, before, false);
  assert(m.status == SwitchMatch::Status::Waiting);

  // A gone, only B present -> Waiting.
  m = find_switched_adapter(a_usb2, before, {b_usb3}, true);
  assert(m.status == SwitchMatch::Status::Waiting);

  // A returns on USB 3 companion port 18 -> Switched to (1, "18"), NOT (1, "19")!
  const AdapterInfo a_usb3 = mk(1, "18", true);
  m = find_switched_adapter(a_usb2, before, {a_usb3, b_usb3}, true);
  assert(m.status == SwitchMatch::Status::Switched);
  assert(m.adapter.bus == 1 && m.adapter.port == "18" && m.adapter.superspeed);
}

static void test_switch_hub_leaf_preference() {
  // Two adapters switched nearly together behind dual-tier hubs:
  // target was bus 1 port 2.3; two new SuperSpeed devices appear at 14.1 and 14.3.
  // Leaf port ".3" must win.
  const AdapterInfo target = mk(1, "2.3", false);
  const std::vector<AdapterInfo> before = {target, mk(1, "2.1", false)};
  const std::vector<AdapterInfo> now = {mk(1, "14.1", true), mk(1, "14.3", true)};
  const auto m = find_switched_adapter(target, before, now, true);
  assert(m.status == SwitchMatch::Status::Switched);
  assert(m.adapter.bus == 1 && m.adapter.port == "14.3");
}

static void test_switch_linux_companion_bus() {
  // On Linux xHCI, USB 2 bus 1 port 2.3 often moves to USB 3 bus 2 port 2.3 (same port path).
  const AdapterInfo target = mk(1, "2.3", false);
  const std::vector<AdapterInfo> before = {target};
  const std::vector<AdapterInfo> now = {mk(2, "9.3", true), mk(2, "2.3", true)};
  const auto m = find_switched_adapter(target, before, now, true);
  assert(m.status == SwitchMatch::Status::Switched);
  assert(m.adapter.bus == 2 && m.adapter.port == "2.3");
}

static void test_switch_same_port_upgrade() {
  // Same bus & port upgrades from USB 2 to USB 3.
  const AdapterInfo target = mk(1, "4", false);
  const std::vector<AdapterInfo> before = {target};
  const std::vector<AdapterInfo> now = {mk(1, "4", true)};
  const auto m = find_switched_adapter(target, before, now, false);
  assert(m.status == SwitchMatch::Status::Switched);
  assert(m.adapter.bus == 1 && m.adapter.port == "4" && m.adapter.superspeed);
}

static void test_switch_usb2_only_port_fallback() {
  // Adapter on a USB 2-only port disconnects (saw_gone = true) and comes back at the same port at USB 2.
  const AdapterInfo target = mk(1, "4", false);
  const std::vector<AdapterInfo> before = {target};
  assert(adapter_present_usb2(before, target));
  assert(!adapter_present_usb2({}, target));
  auto m = find_switched_adapter(target, before, before, false);
  assert(m.status == SwitchMatch::Status::Waiting);
  m = find_switched_adapter(target, before, before, true);
  assert(m.status == SwitchMatch::Status::ReturnedUsb2);
  assert(m.adapter.bus == 1 && m.adapter.port == "4" && !m.adapter.superspeed);
}

static void test_switch_ignores_other_vid_pid() {
  // A different adapter model appearing at USB 3 must not be matched as the switched T4U v3.
  const AdapterInfo target = mk(1, "4", false, 0x2357, 0x0115);
  const std::vector<AdapterInfo> before = {target};
  const std::vector<AdapterInfo> now = {mk(1, "18", true, 0x0bda, 0xb812)};
  const auto m = find_switched_adapter(target, before, now, true);
  assert(m.status == SwitchMatch::Status::Waiting);
}

static void test_json_output() {
  const std::string j = adapters_to_json({mk(1, "18", true)});
  assert(j.find("\"bus\":1") != std::string::npos);
  assert(j.find("\"port\":\"18\"") != std::string::npos);
  assert(j.find("\"usb\":3") != std::string::npos);
  assert(j.find("\"id\":\"2357:0115\"") != std::string::npos);
}

int main() {
  test_sort_and_format();
  test_pick_adapter();
  test_switch_windows_xhci_port_change();
  test_switch_hub_leaf_preference();
  test_switch_linux_companion_bus();
  test_switch_same_port_upgrade();
  test_switch_usb2_only_port_fallback();
  test_switch_ignores_other_vid_pid();
  test_json_output();
  test_unpack_raw8();
  std::puts("adapters_test: ok");
  return 0;
}
