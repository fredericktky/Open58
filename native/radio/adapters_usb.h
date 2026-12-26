// libusb enumeration, and targeted USB 2 -> USB 3 switching for RTL8812BU adapters.
#pragma once
#include <string>
#include <vector>

#include "adapters.h"
#include "usbmode.h"

struct libusb_device;

namespace kp {

// A device's USB port path ("4", "1.4").
std::string usb_port_path(libusb_device *d);

// List every connected adapter this build supports (RTL8812BU and its OEM aliases; the MT7921AU where it is built),
// sorted by bus/port.
std::vector<AdapterInfo> list_adapters(std::string *error = nullptr);

struct Usb3SwitchResult {
  wsdr::Usb3Switch status = wsdr::Usb3Switch::Failed;
  bool found = false;
  AdapterInfo before;
  AdapterInfo after;          // updated bus/port/speed when Switched, NotNeeded, or ReturnedUsb2
  bool switched_port = false; // true when bus or port path changed after switching to USB 3
  bool returned_usb2 = false; // true when switch was requested but adapter came back at USB 2
  bool timed_out = false;     // true when wait timed out without seeing the adapter return
  std::string detail;
};

// Switch the selected adapter (by bus/port, or the first adapter if neither given) to USB 3.
// When `wait` is true and the switch is requested, polls until the adapter re-enumerates on the USB 3
// side of its hub/controller, updates `after` with its new bus/port, and logs both old and new paths.
Usb3SwitchResult switch_adapter_usb3(int bus = -1, const std::string &port = {}, bool wait = true,
                                     int timeout_ms = 6000, bool force = false);

std::string switch_result_to_json(const Usb3SwitchResult &r);

}  // namespace kp
