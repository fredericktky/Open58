// One MT7921AU as two receivers (dual mode; KEPYUR_SPLIT starts with it on): it streams 80 MS/s, and Split80 makes a 40 MS/s stream 20 MHz below its
// centre and one 20 MHz above. Two channels, analog or HDZero, 34 to 46 MHz apart fit (neighbours on Raceband are 37). Each half is a
// backend of its own for a Radio, on "ports" that end in a and b. The tuner and the gain are shared:
// while one half scans, the other gets nothing, and goes on after it.
#pragma once
#include <memory>
#include <string>
#include "mt7921_rx.h"

namespace kp {

// Whether list_adapters gives an MT7921AU as its two halves. One already open stays as it was opened.
bool mt7921_split_on();
void set_mt7921_split(bool on);
inline bool is_mt7921_half(const std::string &port) { return !port.empty() && (port.back() == 'a' || port.back() == 'b'); }
class SplitHub;

class Mt7921Half : public RxBackend {
public:
  Mt7921Half(Logger_t log, int half) : _log(std::move(log)), _half(half) {}
  ~Mt7921Half() override { close(); }
  void open(const wsdr::RxSettings &s, int bus, const std::string &port, int fd) override;
  void close() override;
  void start(wsdr::BankSink sink) override;
  void stop() override;
  void set(const wsdr::RxSettings &s) override;
  wsdr::RxSettings settings() const override;
  wsdr::RxStatus status() const override;
  wsdr::RxCaps caps() const override;
  bool filters_dc() const override { return false; }
  double scan_boost_db() const override { return 6; }
  bool analog_at_40() const override { return true; }  // (it has no other rate)
  bool clean_centre() const override { return true; }

private:
  Logger_t _log;
  int _half;
  std::shared_ptr<SplitHub> _hub;
};

}  // namespace kp
