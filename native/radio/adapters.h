// Multi-adapter discovery and USB 2 -> USB 3 re-enumeration tracking (pure logic; libusb I/O is in adapters_usb.*).
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace kp {

struct AdapterInfo {
  int bus = -1;
  std::string port;        // USB port path ("4", "1.4"); empty if unavailable
  uint16_t vid = 0;
  uint16_t pid = 0;
  uint16_t rtl_pid = 0;    // underlying Realtek PID (e.g. 0xb812 for RTL8812BU); 0 for an MT7921AU
  bool superspeed = false; // USB 3+
  std::string speed_name;  // "USB 3", "USB 2", "USB 1.1", "unknown"
  std::string model;       // friendly name from VID:PID
};

// Friendly adapter name for a supported VID:PID.
std::string adapter_model_name(uint16_t vid, uint16_t pid);

// The MediaTek MT7921AU adapters radio/mt7921_rx.h can drive.
bool is_mt7921(uint16_t vid, uint16_t pid);

// Lowercase "vvvv:pppp" USB ID string.
std::string usb_id_string(uint16_t vid, uint16_t pid);

// Deterministic ordering by bus, then numeric comparison of each '.'-separated port segment.
void sort_adapters(std::vector<AdapterInfo> &list);

// Filter adapters by optional bus (>= 0) and/or port path (non-empty).
std::vector<AdapterInfo> filter_adapters(const std::vector<AdapterInfo> &all, int bus, const std::string &port);

// Pick one adapter matching bus/port. With neither set, returns the first adapter (single-adapter compatibility).
// With bus or port set, requires an unambiguous single match; otherwise returns nullopt and fills *error.
std::optional<AdapterInfo> pick_adapter(const std::vector<AdapterInfo> &all, int bus, const std::string &port,
                                        std::string *error = nullptr);

// True if `target` is still present at the same (bus, port) running at USB 2 (not SuperSpeed).
bool adapter_present_usb2(const std::vector<AdapterInfo> &list, const AdapterInfo &target);

struct SwitchMatch {
  enum class Status { Waiting, Switched, ReturnedUsb2 };
  Status status = Status::Waiting;
  AdapterInfo adapter;
};

// Match the adapter that re-enumerated after wsdr::request_usb3(target).
// A USB 2 -> USB 3 switch often moves the device to the USB 3 companion port/bus (e.g. port "4" -> "18" on
// Windows xHCI, "2.3" -> "14.3" behind a hub, or bus 1 -> bus 2 on Linux). Compares `now` against the pre-switch
// snapshot `before` so other already-connected USB 3 adapters are ignored.
SwitchMatch find_switched_adapter(const AdapterInfo &target, const std::vector<AdapterInfo> &before,
                                  const std::vector<AdapterInfo> &now, bool saw_gone);

// JSON serialization helpers (for kp_live --list --json and scripting).
std::string adapter_to_json(const AdapterInfo &a);
std::string adapters_to_json(const std::vector<AdapterInfo> &list);

}  // namespace kp
