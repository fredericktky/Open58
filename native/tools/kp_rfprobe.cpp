// kp_rfprobe: research on the 8812BU's synthesizer, for tuning between the 5 MHz steps
// (docs/HDZERO-OFF-GRID-CHANNELS.md).
//   kp_rfprobe [--bus N] [--port P] [CHANNEL ...]
//       RF registers (paths A and B, 0x00-0xff, through the direct read window at 0x2800 / 0x2c00) after a full tune
//       of each 20 MHz channel listed, as JSON lines (default 130-136: 5650-5680 MHz). Reads only.
//   kp_rfprobe --search [--from 0xb0] [--to 0xdf] [--bus N] [--port P]
//       Tuned to channel 132: for each register in the range and each of its 20 bits, flip the bit, write a new
//       fraction to RF 0xC7 (the divider's, read-only as the chip normally runs) and read it back, then put
//       everything back. A bit after which 0xC7 keeps the written value is printed as a candidate for a manual
//       divider mode. Also prints which registers in the range take a written value at all.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "session.h"

using namespace wsdr;

namespace {

uint32_t rf_rd(Reg &r, int path, int a) { return r.r32(uint16_t((path ? 0x2c00 : 0x2800) + 4 * (a & 0xff))) & 0xfffffu; }
void rf_wr(Reg &r, int path, int a, uint32_t v) {
  r.w32(path ? 0x0e90 : 0x0c90, uint32_t(((a & 0xff) << 20) | (v & 0xfffff)));
}

int search(Session &s, int from, int to) {
  Reg &r = s.reg();
  s.tune(132, 20, 1);
  const uint32_t c6 = rf_rd(r, 0, 0xc6), c7 = rf_rd(r, 0, 0xc7);
  const uint32_t want = c7 ^ 0x77777;  // a fraction far from the current one
  std::printf("{\"ev\":\"start\",\"c6\":\"%05x\",\"c7\":\"%05x\",\"want\":\"%05x\"}\n", c6, c7, want);
  // 0xC7 alone first: does it take a write as things are?
  rf_wr(r, 0, 0xc7, want);
  std::printf("{\"ev\":\"c7_alone\",\"read\":\"%05x\"}\n", rf_rd(r, 0, 0xc7));
  // which registers in the range take a write at all (flip bit 0, read, restore)
  std::printf("{\"ev\":\"writable\",\"regs\":[");
  bool first = true;
  for (int a = from; a <= to; a++) {
    if (a == 0x18) continue;
    const uint32_t o = rf_rd(r, 0, a);
    rf_wr(r, 0, a, o ^ 1);
    const uint32_t g = rf_rd(r, 0, a);
    rf_wr(r, 0, a, o);
    if (g == (o ^ 1)) std::printf("%s\"%02x\"", first ? "" : ",", a), first = false;
  }
  std::printf("]}\n");
  std::fflush(stdout);
  int hits = 0, retunes = 0;
  for (int a = from; a <= to; a++) {
    if (a == 0x18 || a == 0xc7) continue;
    const uint32_t o = rf_rd(r, 0, a);
    for (int b = 0; b < 20; b++) {
      rf_wr(r, 0, a, o ^ (1u << b));
      rf_wr(r, 0, 0xc7, want);
      const uint32_t g7 = rf_rd(r, 0, 0xc7), g6 = rf_rd(r, 0, 0xc6);
      rf_wr(r, 0, a, o);
      if (g7 != c7 || g6 != c6) {
        std::printf("{\"ev\":\"hit\",\"reg\":\"%02x\",\"bit\":%d,\"orig\":\"%05x\",\"c7\":\"%05x\",\"c6\":\"%05x\"}\n", a, b, o,
                    g7, g6);
        std::fflush(stdout);
        hits++;
      }
      // back to the tuned state if anything stuck
      if (rf_rd(r, 0, 0xc7) != c7 || rf_rd(r, 0, 0xc6) != c6 || rf_rd(r, 0, a) != o) {
        s.tune(131, 20, 1);  // a different channel byte first: the synth re-latches only on a change
        s.tune(132, 20, 1);
        retunes++;
      }
    }
  }
  std::printf("{\"ev\":\"done\",\"hits\":%d,\"retunes\":%d}\n", hits, retunes);
  // Pass 2: the divider is worked out when RF18's channel byte changes. Flip each bit, re-latch RF18 (another byte,
  // then the right one), read the divider, put the bit back and re-latch again: a register that offsets the
  // frequency moves the divider here.
  const uint32_t rf18 = rf_rd(r, 0, 0x18) & ~0x8000u, alt = (rf18 & ~0xffu) | ((rf18 & 0xff) ^ 1);
  const auto relatch = [&] {
    rf_wr(r, 0, 0x18, alt);
    rf_wr(r, 0, 0x18, rf18);
  };
  relatch();
  const uint32_t d6 = rf_rd(r, 0, 0xc6), d7 = rf_rd(r, 0, 0xc7);
  std::printf("{\"ev\":\"pass2\",\"rf18\":\"%05x\",\"c6\":\"%05x\",\"c7\":\"%05x\"}\n", rf18, d6, d7);
  int moved = 0;
  for (int a = from; a <= to; a++) {
    if (a == 0x18 || a == 0xc6 || a == 0xc7 || a == 0xb8) continue;
    const uint32_t o = rf_rd(r, 0, a);
    for (int b = 0; b < 20; b++) {
      rf_wr(r, 0, a, o ^ (1u << b));
      relatch();
      const uint32_t g7 = rf_rd(r, 0, 0xc7), g6 = rf_rd(r, 0, 0xc6);
      rf_wr(r, 0, a, o);
      relatch();
      if (g7 != d7 || g6 != d6) {
        std::printf("{\"ev\":\"moved\",\"reg\":\"%02x\",\"bit\":%d,\"orig\":\"%05x\",\"c7\":\"%05x\",\"c6\":\"%05x\"}\n", a,
                    b, o, g7, g6);
        std::fflush(stdout);
        moved++;
      }
      if (rf_rd(r, 0, 0xc7) != d7 || rf_rd(r, 0, 0xc6) != d6) {
        s.tune(131, 20, 1);
        s.tune(132, 20, 1);
      }
    }
  }
  std::printf("{\"ev\":\"done2\",\"moved\":%d}\n", moved);
  return 0;
}

}  // namespace

int main(int argc, char **argv) {
  OpenOpts o;
  o.pid = kPid8812bu;
  o.thermal_track = false;
  std::vector<int> chans;
  bool do_search = false;
  int from = 0xb0, to = 0xdf;
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "--bus") && i + 1 < argc) o.bus = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--port") && i + 1 < argc) o.port = argv[++i];
    else if (!std::strcmp(argv[i], "--search")) do_search = true;
    else if (!std::strcmp(argv[i], "--from") && i + 1 < argc) from = int(std::strtol(argv[++i], nullptr, 0));
    else if (!std::strcmp(argv[i], "--to") && i + 1 < argc) to = int(std::strtol(argv[++i], nullptr, 0));
    else chans.push_back(std::atoi(argv[i]));
  }
  if (chans.empty()) chans = {130, 131, 132, 133, 134, 135, 136};
  o.channel = do_search ? 132 : chans[0];
  o.bw = 20;
  Session s(std::make_shared<Logger>());
  try {
    s.open(o);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "open: %s\n", e.what());
    return 1;
  }
  if (do_search) return search(s, from, to);
  Reg &r = s.reg();
  for (int ch : chans) {
    s.tune(ch, 20, 1);
    for (int path = 0; path < 2; path++) {
      std::printf("{\"ch\":%d,\"mhz\":%d,\"path\":%d,\"rf\":[", ch, 5000 + 5 * ch, path);
      for (int a = 0; a < 256; a++) std::printf("%s%u", a ? "," : "", rf_rd(r, path, a));
      std::printf("]}\n");
    }
    std::fflush(stdout);
  }
  return 0;
}
