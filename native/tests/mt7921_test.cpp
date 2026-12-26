// The MT7921AU's rules (radio/mt7921_rules.h), no hardware.
#include <cassert>
#include <cstdio>

#include "mt7921_rules.h"

using namespace kp;

static double total_db(double db) {
  const Mt7921Gain g = mt7921_gain(db);
  assert(g.lna >= 0 && g.lna <= 5 && g.lpf == 8 && g.digital >= 0 && g.digital <= 12);
  return kMt7921LnaDb[g.lna] + g.digital;
}

static int s12(uint64_t w, int bit) { return static_cast<int32_t>(static_cast<uint32_t>(w >> bit) << 20) >> 20; }

int main() {
  // gain: the radio's top rung is the LNA at its top without digital gain; every dB in the range is met, below it the least
  assert(mt7921_gain(30).lna == 5 && mt7921_gain(30).digital == 0);
  for (int db = 6; db <= 42; db++) assert(total_db(db) == db);
  assert(total_db(0) == 6);
  assert(total_db(99) == kMt7921GainMax);

  // samples: 14 bits to 12, rounded, both signs, held at the ends
  assert(s12(mt7921_word(400, -400), 0) == 100 && s12(mt7921_word(400, -400), 12) == -100);
  assert(s12(mt7921_word(2, 1), 0) == 1 && s12(mt7921_word(2, 1), 12) == 0);
  assert(s12(mt7921_word(8191, -8192), 0) == 2047 && s12(mt7921_word(8191, -8192), 12) == -2048);
  assert(mt7921_word(-1, -8192) >> 24 == 0);  // nothing of antenna B's

  // missed banks: jitter alone is none, a break is counted from the clock, and the count stays right after it
  const double T = 8192 / 40e6;
  MissedBanks c(T);
  double t = 100;
  for (int i = 0; i < 1000; i++, t += T) assert(c.arrived(t + (i % 7 ? 0 : 0.4 * T), false) == 0);
  t += 32 * T;  // 6.5 ms away
  assert(c.arrived(t + 0.3 * T, true) == 32);
  t += T;
  for (int i = 0; i < 50; i++, t += T) assert(c.arrived(t, false) == 0);
  t += 5 * T;
  assert(c.arrived(t, true) == 5);
  t += T;
  assert(c.arrived(t, true) == 1);  // a break is never less than the bank it was in
  std::puts("mt7921: ok");
}
