// kp_dcprobe: research on the 8812BU's dip at 0 Hz (a DC-blocking high-pass near 30 kHz that spoils HDZero's carriers
// next to the adapter's centre on channels off the 5 MHz grid; docs/HDZERO-OFF-GRID-CHANNELS.md).
// Measures the dip from LA snapshots (wifi-sdr La8822b): the power within 12 kHz of 0 Hz against 150-500 kHz out, in
// dB, averaged over snapshots. No signal is needed: the receiver's own noise shows the dip.
//   kp_dcprobe [--mhz 5660] [--gain 30] [--snaps 16] [--raw] [--bus N] [--port P]
//       the dip, through the normal tap (dma 0, 40 MS/s, the app's) and with --raw also the raw ADC (dma 11, 160 MS/s,
//       before any digital filter: a dip there is analog)
//   kp_dcprobe --search [--from 0x00] [--to 0xff] [--path 0|1] [--min 3] ...
//       for each RF register of the path and each of its 20 bits: flip it, measure, put it back. Prints every bit
//       that moves the dip by --min dB or more (and how the band's power moved), as JSON lines.
//   kp_dcprobe --set REG=VAL[,REG=VAL...] ...
//       measure with these RF values (path --path) written, then put them back.
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "la88xx.h"
#include "receiver.h"
#include "session.h"
#include "stream88xx.h"

using namespace wsdr;

namespace {

uint32_t rf_rd(Reg &r, int path, int a) { return r.r32(uint16_t((path ? 0x2c00 : 0x2800) + 4 * (a & 0xff))) & 0xfffffu; }
void rf_wr(Reg &r, int path, int a, uint32_t v) {
  r.w32(path ? 0x0e90 : 0x0c90, uint32_t(((a & 0xff) << 20) | (v & 0xfffff)));
}

void fft(std::vector<std::complex<double>> &x) {  // in place, radix 2
  const size_t n = x.size();
  for (size_t i = 1, j = 0; i < n; i++) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(x[i], x[j]);
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    const std::complex<double> w = std::polar(1.0, -2 * M_PI / double(len));
    for (size_t i = 0; i < n; i += len) {
      std::complex<double> u = 1;
      for (size_t k = 0; k < len / 2; k++, u *= w) {
        const auto a = x[i + k], b = x[i + k + len / 2] * u;
        x[i + k] = a + b, x[i + k + len / 2] = a - b;
      }
    }
  }
}

struct Dip {
  double dip_db = 0, inner2_db = 0, ref_pow = 0, dc = 0;
  int ok = 0;
};

class Meter {
 public:
  Meter(Reg &r, bool raw) : la_(r), raw_(raw) {
    la_.snapshot();
    LaRingCfg c;
    c.rate_sel = raw ? 0 : 1, c.dma_type = raw ? 11 : 0, c.no_cca = true, c.dfir = raw ? 0 : 40;
    c.igi = igi_;
    la_.configure(c);
  }
  ~Meter() { la_.restore(); }
  static void set_igi(int igi) { igi_ = igi; }
  Dip measure(int snaps) {
    const double fs = raw_ ? 160e6 : 40e6;
    std::vector<double> p;
    Dip d;
    for (int k = 0; k < snaps; k++) {
      const SnapInfo si = la_.snap(out_, 2000);
      if (!si.done || si.samples < 8192) continue;
      std::vector<std::complex<double>> x;
      for (size_t i = 0; i < 8192; i++) {
        const uint64_t w = out_[i];
        if (raw_) {  // path A: bytes [2,3] then [0,1], int8 I, Q
          x.emplace_back(double(int8_t(w >> 16)), double(int8_t(w >> 24)));
          x.emplace_back(double(int8_t(w)), double(int8_t(w >> 8)));
        } else x.emplace_back(double(la_i(w)), double(la_q(w)));
      }
      std::complex<double> m = 0;
      for (auto &v : x) m += v;
      m /= double(x.size());
      d.dc += std::abs(m);
      const size_t n = x.size();
      for (size_t i = 0; i < n; i++) x[i] = (x[i] - m) * (0.5 - 0.5 * std::cos(2 * M_PI * double(i) / double(n)));
      fft(x);
      if (p.empty()) p.assign(n, 0);
      for (size_t i = 0; i < n; i++) p[i] += std::norm(x[i]);
      d.ok++;
    }
    if (!d.ok) return d;
    const size_t n = p.size();
    const double bin = fs / double(n);
    double in = 0, in2 = 0, ref = 0;
    int nin = 0, nin2 = 0, nref = 0;
    for (size_t i = 0; i < n; i++) {
      const double f = std::fabs((i < n / 2 ? double(i) : double(i) - double(n)) * bin);
      if (f >= 2e3 && f <= 12.5e3) in += p[i], nin++;
      if (f > 12.5e3 && f <= 40e3) in2 += p[i], nin2++;
      if (f >= 150e3 && f <= 500e3) ref += p[i], nref++;
    }
    ref /= nref;
    d.dip_db = 10 * std::log10(in / nin / ref);
    d.inner2_db = 10 * std::log10(in2 / nin2 / ref);
    d.ref_pow = 10 * std::log10(ref / d.ok);
    d.dc /= d.ok;
    return d;
  }

 private:
  La8822b la_;
  bool raw_;
  std::vector<uint64_t> out_;
  static inline int igi_ = 0x30;
};

void print(const char *ev, const Dip &d, const char *extra = "") {
  std::printf("{\"ev\":\"%s\",\"dip_db\":%.1f,\"dip_12_40k_db\":%.1f,\"band_db\":%.1f,\"dc\":%.1f,\"snaps\":%d%s}\n", ev,
              d.dip_db, d.inner2_db, d.ref_pow, d.dc, d.ok, extra);
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char **argv) {
  OpenOpts o;
  o.pid = kPid8812bu;
  o.thermal_track = false;
  double mhz = 5660, gain = 30, min_db = 3;
  int snaps = 16, from = 0x00, to = 0xff, path = 0;
  bool raw = false, search = false;
  std::string set;
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    const auto v = [&] { return i + 1 < argc ? argv[++i] : ""; };
    if (k == "--bus") o.bus = std::atoi(v());
    else if (k == "--port") o.port = v();
    else if (k == "--mhz") mhz = std::atof(v());
    else if (k == "--gain") gain = std::atof(v());
    else if (k == "--snaps") snaps = std::atoi(v());
    else if (k == "--raw") raw = true;
    else if (k == "--search") search = true;
    else if (k == "--from") from = int(std::strtol(v(), nullptr, 0));
    else if (k == "--to") to = int(std::strtol(v(), nullptr, 0));
    else if (k == "--path") path = std::atoi(v());
    else if (k == "--min") min_db = std::atof(v());
    else if (k == "--set") set = v();
    else {
      std::fprintf(stderr, "kp_dcprobe [--mhz 5660] [--gain 30] [--snaps 16] [--raw] [--search [--from A] [--to B] "
                           "[--path P] [--min DB]] [--set REG=VAL,...] [--bus N] [--port P]\n");
      return 2;
    }
  }
  const int centre = (int(std::lround(mhz)) - 5000) / 5;
  const Receiver::Primary pr = Receiver::primary_for(centre, 40);
  o.channel = pr.channel, o.bw = 40, o.offset = pr.offset;
  Meter::set_igi(Receiver::igi_for(gain, false));
  Session s(std::make_shared<Logger>());
  try {
    s.open(o);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "open: %s\n", e.what());
    return 1;
  }
  Reg &r = s.reg();
  std::printf("{\"ev\":\"open\",\"centre_mhz\":%d,\"primary\":%d,\"offset\":%d,\"igi\":%d}\n", 5000 + 5 * centre,
              pr.channel, pr.offset, Receiver::igi_for(gain, false));
  try {
    if (!search && set.empty()) {
      {
        Meter m(r, false);
        print("tap_dma0_40msps", m.measure(snaps));
      }
      if (raw) {
        Meter m(r, true);
        print("raw_adc_160msps", m.measure(snaps));
      }
      return 0;
    }
    Meter m(r, raw);
    if (!set.empty()) {
      std::vector<std::pair<int, uint32_t>> old;
      print("before", m.measure(snaps));
      for (size_t pos = 0; pos < set.size();) {
        const size_t e = std::min(set.find(',', pos), set.size());
        const std::string t = set.substr(pos, e - pos);
        const size_t eq = t.find('=');
        const int a = int(std::strtol(t.substr(0, eq).c_str(), nullptr, 0));
        const uint32_t val = uint32_t(std::strtoul(t.substr(eq + 1).c_str(), nullptr, 0));
        old.push_back({a, rf_rd(r, path, a)});
        rf_wr(r, path, a, val);
        std::printf("{\"ev\":\"write\",\"reg\":\"%02x\",\"old\":\"%05x\",\"new\":\"%05x\",\"read\":\"%05x\"}\n", a,
                    old.back().second, val, rf_rd(r, path, a));
        pos = e + 1;
      }
      print("with", m.measure(snaps));
      for (auto it = old.rbegin(); it != old.rend(); ++it) rf_wr(r, path, it->first, it->second);
      print("after", m.measure(snaps));
      return 0;
    }
    Dip base = m.measure(snaps);
    print("base", base);
    int hits = 0;
    for (int a = from; a <= to; a++) {
      if (a == 0x18) continue;  // the channel word: a retune
      const uint32_t o0 = rf_rd(r, path, a);
      for (int b = 0; b < 20; b++) {
        rf_wr(r, path, a, o0 ^ (1u << b));
        const Dip d = m.measure(snaps);
        rf_wr(r, path, a, o0);
        if (rf_rd(r, path, a) != o0) rf_wr(r, path, a, o0);
        if (d.ok && std::fabs(d.dip_db - base.dip_db) >= min_db) {
          char ex[96];
          std::snprintf(ex, sizeof ex, ",\"reg\":\"%02x\",\"bit\":%d,\"orig\":\"%05x\"", a, b, o0);
          print("hit", d, ex);
          hits++;
        }
      }
      if ((a & 0x0f) == 0x0f) {  // the baseline again: drift, or a write that stuck
        base = m.measure(snaps);
        char ex[48];
        std::snprintf(ex, sizeof ex, ",\"after_reg\":\"%02x\"", a);
        print("base", base, ex);
      }
    }
    std::printf("{\"ev\":\"done\",\"hits\":%d}\n", hits);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "kp_dcprobe: %s\n", e.what());
    return 1;
  }
  return 0;
}
