// The MT7921AU's numbers, without the hardware (tests/mt7921_test.cpp): its gain codes on the radio's dB scale, its
// samples as the radio's 12-bit words, and how many banks a break in the stream lost.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace kp {

struct Mt7921Gain {
  int lna, lpf, digital;
};

// The radio's gain scale is the 8812BU's (GainControl, AnalogGain). MEASURED (one adapter, 2026-12-26, 5180 MHz): with
// the LNA at its top, filter stage 8 and digital 0, the chip's own noise is 5.3 counts rms on 12 bits, where the
// 8812BU has 6.1 at 30 dB, so that is 30 dB here. A digital step is 1.0 dB, of the noise too. The LNA's steps are from
// Wi-Fi packets' levels, good to 2 or 3 dB. What lies between two LNA steps is made up with digital gain.
inline constexpr double kMt7921LnaDb[6] = {6, 11, 15, 18, 24, 30};
inline constexpr double kMt7921GainMax = 42;

inline Mt7921Gain mt7921_gain(double db) {
  int lna = 0;
  while (lna < 5 && kMt7921LnaDb[lna + 1] <= db + 1e-9) lna++;
  return {lna, 8, std::clamp(static_cast<int>(std::lround(db - kMt7921LnaDb[lna])), 0, 12)};
}

// One sample (14 bits a component) as the radio's word, antenna A's half: 12 bits each, rounded.
inline uint64_t mt7921_word(int16_t i, int16_t q) {
  const auto s12 = [](int v) { return static_cast<uint64_t>(std::clamp((v + 2) >> 2, -2048, 2047) & 0xFFF); };
  return s12(i) | s12(q) << 12;
}

// Banks lost at a break, from when banks arrive. They can only arrive late, so the least late one so far says when
// each is due (allowed to creep by 100 ppm: the chip's crystal is not the PC's).
class MissedBanks {
public:
  explicit MissedBanks(double bank_s) : _bank_s(bank_s) {}
  // The next bank, arrived at t (s, steady clock); after_break: the stream broke just before it. Returns the banks
  // missing before it: 0 without a break, at least 1 with one (the bank it broke in).
  uint32_t arrived(double t, bool after_break) {
    uint32_t missing = 0;
    if (_n == 0) {
      _due = t;
    } else if (after_break) {
      missing = static_cast<uint32_t>(std::clamp(std::lround((t - _due) / _bank_s), 1L, 1000000L));
      _due += missing * _bank_s;
    }
    _due = std::min(_due + _bank_s * 1e-4, t);
    _due += _bank_s;
    _n++;
    return missing;
  }

private:
  double _bank_s, _due = 0;  // _due: when the next bank is due
  uint64_t _n = 0;
};

}  // namespace kp
