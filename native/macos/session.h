// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <libusb.h>
#include <stdexcept>
#include <string>
namespace wsdr {
struct OpenOpts {};
struct OpenError: std::runtime_error {
  enum Code { Busy };
  OpenError(Code, const std::string& msg):std::runtime_error(msg) {}
};
libusb_device_handle *open_adapter(libusb_context *,const OpenOpts&);
}
