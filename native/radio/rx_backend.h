// What the radio needs of an adapter, whichever chip is in it: wifi-sdr's Receiver for the RTL8812BU (RealtekRx), and
// Mt7921Rx (mt7921_rx.h) for the MediaTek MT7921AU where it is built (KP_MT7921: every native build; a browser
// cannot send the requests that chip needs).
// The settings, status and banks are wifi-sdr's own types: a bank is 8192 words of 8 bytes, antenna A's I and Q in
// bits 0 to 23, B's in 24 to 47, 12 bits each.
#pragma once
#include <memory>
#include <string>
#include <utility>

#include "receiver.h"

#ifndef KP_MT7921
#define KP_MT7921 0
#endif

namespace kp {

class RxBackend {
public:
  virtual ~RxBackend() = default;
  // Blocking bring-up; throws std::exception with a message for the user. fd >= 0: Android's.
  virtual void open(const wsdr::RxSettings &s, int bus, const std::string &port, int fd) = 0;
  virtual void close() = 0;
  virtual void start(wsdr::BankSink sink) = 0;
  virtual void stop() = 0;
  virtual void set(const wsdr::RxSettings &s) = 0;
  virtual wsdr::RxSettings settings() const = 0;
  virtual wsdr::RxStatus status() const = 0;
  virtual wsdr::RxCaps caps() const = 0;
  // Whether BlindSpotRepair undoes what the chip does to a signal at its centre, as it does the 8812BU's DC filter.
  virtual bool filters_dc() const = 0;
  // dB more than the radio's usual gain for a scan and the spectrum.
  virtual double scan_boost_db() const { return 0; }
  // Watch analog at 40 MS/s, the chip tuned beside the carrier, whatever the setting says.
  virtual bool analog_at_40() const { return false; }
  // The stream's 0 Hz is no worse than the rest of it (half of a split MT7921AU: the chip's own centre is elsewhere):
  // an analog carrier may sit there, also at 40 MS/s.
  virtual bool clean_centre() const { return false; }
};

class RealtekRx : public RxBackend {
public:
  explicit RealtekRx(Logger_t log) : _rx(std::move(log)) {}
  void open(const wsdr::RxSettings &s, int bus, const std::string &port, int fd) override {
    _rx.open(wsdr::kPid8812bu, s, bus, port, fd);
  }
  void close() override { _rx.close(); }
  void start(wsdr::BankSink sink) override { _rx.start(std::move(sink)); }
  void stop() override { _rx.stop(); }
  void set(const wsdr::RxSettings &s) override { _rx.set(s); }
  wsdr::RxSettings settings() const override { return _rx.settings(); }
  wsdr::RxStatus status() const override { return _rx.status(); }
  wsdr::RxCaps caps() const override { return _rx.caps(); }
  bool filters_dc() const override { return true; }

private:
  wsdr::Receiver _rx;
};

// The backend for the adapter at bus / port (any: the first one listed). bus and port are filled in when that is an
// MT7921AU, so a reopen finds the same one.
std::unique_ptr<RxBackend> make_rx_backend(Logger_t log, int fd, int &bus, std::string &port);

#if !KP_MT7921
inline std::unique_ptr<RxBackend> make_rx_backend(Logger_t log, int, int &, std::string &) {
  return std::make_unique<RealtekRx>(std::move(log));
}
#endif

}  // namespace kp
