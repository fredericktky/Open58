#include "adapters_usb.h"

#include <libusb.h>

#include <chrono>
#include <sstream>
#include <thread>

#include "log.h"
#if KP_MT7921
#include "mt7921_split.h"
#endif
#include "session.h"

#ifndef KP_MT7921
#define KP_MT7921 0
#endif

namespace kp {

std::string usb_port_path(libusb_device *d) {
  uint8_t ports[8];
  const int n = libusb_get_port_numbers(d, ports, sizeof ports);
  std::string s;
  for (int i = 0; i < n; i++) s += (i ? "." : "") + std::to_string(ports[i]);
  return s;
}

namespace {

const char *speed_label(int speed, bool superspeed) {
  switch (speed) {
  case LIBUSB_SPEED_SUPER_PLUS:
  case LIBUSB_SPEED_SUPER: return "USB 3";
  case LIBUSB_SPEED_HIGH: return "USB 2";
  case LIBUSB_SPEED_FULL:
  case LIBUSB_SPEED_LOW: return "USB 1.1";
  default: return superspeed ? "USB 3" : "unknown";
  }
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

std::vector<AdapterInfo> list_adapters(std::string *error) {
  std::vector<AdapterInfo> out;
  libusb_context *ctx = nullptr;
  if (const int rc = libusb_init(&ctx); rc != 0) {
    if (error) *error = std::string("libusb_init: ") + libusb_error_name(rc);
    return out;
  }
  libusb_device **list = nullptr;
  const ssize_t n = libusb_get_device_list(ctx, &list);
  if (n < 0) {
    if (error) *error = std::string("libusb_get_device_list: ") + libusb_error_name(static_cast<int>(n));
    libusb_exit(ctx);
    return out;
  }
  for (ssize_t i = 0; i < n; i++) {
    libusb_device_descriptor dd{};
    if (libusb_get_device_descriptor(list[i], &dd) != 0) continue;
    const uint16_t rtl = wsdr::realtek_pid(dd.idVendor, dd.idProduct);
    const bool mtk = KP_MT7921 && is_mt7921(dd.idVendor, dd.idProduct);
    if (rtl != wsdr::kPid8812bu && !mtk) continue;
    const int speed = libusb_get_device_speed(list[i]);
    const bool ss = speed != LIBUSB_SPEED_UNKNOWN ? speed >= LIBUSB_SPEED_SUPER : dd.bcdUSB >= 0x0300;
    AdapterInfo a;
    a.bus = libusb_get_bus_number(list[i]);
    a.port = usb_port_path(list[i]);
    a.vid = dd.idVendor;
    a.pid = dd.idProduct;
    a.rtl_pid = mtk ? 0 : rtl;
    a.superspeed = ss;
    a.speed_name = speed_label(speed, ss);
    a.model = adapter_model_name(dd.idVendor, dd.idProduct);
#if KP_MT7921
    if (mtk && mt7921_split_on()) {  // two receivers in one
      const std::string port = a.port;
      a.port = port + "a", a.model = "MT7921AU, first channel";
      out.push_back(a);
      a.port = port + "b", a.model = "MT7921AU, second channel";
    }
#endif
    out.push_back(std::move(a));
  }
  if (list) libusb_free_device_list(list, 1);
  libusb_exit(ctx);
  sort_adapters(out);
  return out;
}

Usb3SwitchResult switch_adapter_usb3(int bus, const std::string &port, bool wait, int timeout_ms, bool force) {
  Usb3SwitchResult res;
  std::string err;
  const auto before_list = list_adapters(&err);
  if (!err.empty()) {
    res.detail = err;
    return res;
  }
  const auto picked = pick_adapter(before_list, bus, port, &err);
  if (!picked) {
    res.detail = err;
    return res;
  }
  const AdapterInfo target = *picked;
  res.found = true;
  res.before = target;
  res.after = target;

  if (target.superspeed) {
    res.status = wsdr::Usb3Switch::NotNeeded;
    return res;
  }

  if (is_mt7921(target.vid, target.pid)) {  // (nothing to ask the chip for: the port or the cable is a USB 2 one)
    res.detail = "the MT7921AU is at USB 2 and needs USB 3: use a USB 3 port, and push the plug in fully";
    return res;
  }

  KP_LOGI("usb3: switching bus %d port %s (%s %s, %s) to USB 3", target.bus,
          target.port.empty() ? "?" : target.port.c_str(), usb_id_string(target.vid, target.pid).c_str(),
          target.model.c_str(), target.speed_name.c_str());

  res.status = wsdr::request_usb3(wsdr::kPid8812bu, target.bus, target.port, &res.detail, force);
  if (res.status != wsdr::Usb3Switch::Requested || !wait) return res;

  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  bool saw_gone = false;
  while (Clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto now = list_adapters();
    if (!adapter_present_usb2(now, target)) saw_gone = true;
    const auto m = find_switched_adapter(target, before_list, now, saw_gone);
    if (m.status == SwitchMatch::Status::Switched) {
      res.after = m.adapter;
      res.switched_port = (m.adapter.bus != target.bus || m.adapter.port != target.port);
      KP_LOGI("usb3: bus %d port %s (%s) -> bus %d port %s (%s)", target.bus,
              target.port.empty() ? "?" : target.port.c_str(), usb_id_string(target.vid, target.pid).c_str(),
              m.adapter.bus, m.adapter.port.empty() ? "?" : m.adapter.port.c_str(), m.adapter.speed_name.c_str());
      // Give the OS/WinUSB driver stack a moment to finish binding the newly enumerated SuperSpeed device.
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      return res;
    }
    if (m.status == SwitchMatch::Status::ReturnedUsb2) {
      res.after = m.adapter;
      res.returned_usb2 = true;
      KP_LOGW("usb3: bus %d port %s (%s) came back at USB 2 (USB 2 port or cable?)", target.bus,
              target.port.empty() ? "?" : target.port.c_str(), usb_id_string(target.vid, target.pid).c_str());
      return res;
    }
  }

  // Final check after timeout in case the adapter came back on USB 2 faster than our first poll saw it disconnect.
  const auto final_list = list_adapters();
  if (adapter_present_usb2(final_list, target)) {
    res.returned_usb2 = true;
    KP_LOGW("usb3: bus %d port %s (%s) stayed at USB 2 (USB 2 port or cable?)", target.bus,
            target.port.empty() ? "?" : target.port.c_str(), usb_id_string(target.vid, target.pid).c_str());
    return res;
  }

  res.timed_out = true;
  res.detail = "timed out waiting for USB 3 re-enumeration";
  KP_LOGW("usb3: bus %d port %s (%s): %s", target.bus, target.port.empty() ? "?" : target.port.c_str(),
          usb_id_string(target.vid, target.pid).c_str(), res.detail.c_str());
  return res;
}

std::string switch_result_to_json(const Usb3SwitchResult &r) {
  std::ostringstream o;
  o << "{\"found\":" << (r.found ? "true" : "false")
    << ",\"status\":" << jstr(r.found ? wsdr::usb3_switch_name(r.status) : "not_found");
  if (r.found) {
    o << ",\"before\":" << adapter_to_json(r.before) << ",\"after\":" << adapter_to_json(r.after);
  }
  o << ",\"switched_port\":" << (r.switched_port ? "true" : "false")
    << ",\"returned_usb2\":" << (r.returned_usb2 ? "true" : "false")
    << ",\"timed_out\":" << (r.timed_out ? "true" : "false")
    << ",\"detail\":" << jstr(r.detail) << "}";
  return o.str();
}

}  // namespace kp
