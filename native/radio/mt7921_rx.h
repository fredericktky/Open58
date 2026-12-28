// The MediaTek MT7921AU as a receiver for the radio, through BirriaSDR (third_party/birriasdr).
//
// What is different from the 8812BU:
//  - It tunes to any frequency (steps of about 48 Hz), so a bank's shift_hz is always 0: HDZero's empty centre is on
//    the chip's DC on every channel, not only on those of the 5 MHz grid.
//  - One antenna path is received. What lies within some 40 kHz of its centre is mostly lost, and not in the way
//    BlindSpotRepair undoes: an analog carrier must not be there (analog_at_40).
//  - A new frequency or gain is applied while it streams (about 30 and 5 ms); a new rate restarts the stream (0.5 s).
//  - The chip holds 1.6 ms of samples. When the PC is away for longer the chip starts over and says so, but not how
//    much is missing: that is worked out from the banks' arrival times (MissedBanks).
//
// Threads: the worker runs the library's blocking read, so banks reach the sink on it; the control thread applies
// settings, so set() returns at once.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mt7921_rules.h"
#include "rx_backend.h"

struct birriasdr_dev;
struct birriasdr_recovery_event;

namespace kp {

class Mt7921Rx : public RxBackend {
public:
  // wide: 80 MS/s may be asked for (mt7921_split.h)
  explicit Mt7921Rx(Logger_t, bool wide = false) : _wide(wide) {}
  ~Mt7921Rx() override { close(); }

  void open(const wsdr::RxSettings &s, int bus, const std::string &port, int fd) override;
  void close() override;
  void start(wsdr::BankSink sink) override;
  void stop() override;
  void set(const wsdr::RxSettings &s) override;
  wsdr::RxSettings settings() const override;
  wsdr::RxStatus status() const override;
  wsdr::RxCaps caps() const override;
  bool filters_dc() const override { return false; }
  // Its noise does not fall with the LNA's gain (26.5 dB at the top, 26.0 at the bottom, on 14 bits), so at a scan's
  // 12 or 15 dB it hears a weak signal some 7 dB worse than the 8812BU: most of that back.
  double scan_boost_db() const override { return 6; }
  // What lies within some 40 kHz of the chip's centre comes out 10 to 13 dB down (MEASURED at 40 MS/s, an NTSC VTX on R1,
  // 2026-12-26), and at 20 MS/s the centre is on the carrier. 20 MS/s would save nothing on USB: the chip pads it to
  // the same. (The streaks seen at 20 MS/s that day were for the most part something else: the packet detector's
  // blanking, since switched off in BirriaSDR's mt7921_capture.c.)
  bool analog_at_40() const override { return true; }

private:
  void worker();
  void control();
  int configure(const wsdr::RxSettings &s);  // the whole of s, while no read runs
  int apply_gain(const wsdr::RxSettings &s);
  void on_samples(const int16_t *iq, uint32_t n);
  void on_gap(int error);
  static void samples_cb(const int16_t *iq, uint32_t n, uint64_t first, void *self);
  static void gap_cb(const birriasdr_recovery_event *e, void *self);

  const bool _wide;
  birriasdr_dev *_dev = nullptr;
  uint32_t _reads = 0;  // USB reads kept queued
  int _bus = -1;
  std::string _port;

  mutable std::mutex _m;  // everything down to _st
  std::condition_variable _cv;
  wsdr::RxSettings _set;      // as asked for
  wsdr::RxSettings _applied;  // as the chip has it
  wsdr::RxStatus _st;
  bool _reading = false;      // the read is under way: settings go to the running stream
  bool _muted = false;        // a retune is under way: samples are dropped
  int64_t _skip = 0;          // samples still to drop after it
  int64_t _gain_wait = 0;     // samples still taken at an unknown gain after a gain change (< 0: change under way)

  std::atomic<bool> _active{false}, _ended{true};
  std::thread _worker, _control;

  // the worker's alone
  wsdr::BankSink _sink;
  std::vector<uint64_t> _bank;
  size_t _have = 0;
  uint32_t _bank_gen = 0;
  bool _hole = false;
  uint64_t _seq = 0;
  MissedBanks _clock{1};
};

}  // namespace kp
