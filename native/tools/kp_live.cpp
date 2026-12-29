// kp_live: kepyur's radio (scan / watch / stream test) on the desktop with the adapter plugged in; kp_sim is the
// same program against a recording played back as a tunable adapter (tools/sim_receiver.cpp).
//   kp_live --list [--json]                 list connected supported adapters (bus, port path, USB speed, USB ID)
//   kp_live --scan [analog|hdz|both]        scan for those systems (default both), then watch the best pilot
//   kp_live --watch 5769 [--kind analog|hdz]  watch one frequency (MHz) as that system (default analog), whether
//                                           or not anything is there
//   kp_live --test 1 60                     stream test: rate_sel (1 = 40 MS/s, 2 = 20 MS/s), seconds
//   kp_live --usb3 [--bus N] [--port P] [--wait [S]] [--force] [--json]
//                                           switch the selected 8812BU (or first found) from USB 2 to USB 3 and exit;
//                                           with --wait, waits for re-enumeration and prints the new bus/port
//   ... --bus N --port P                    pick one adapter by USB bus number and/or port path (e.g. --port 1.4)
//   ... --auto-usb3                         switch the selected adapter to USB 3 before opening (tracks port change)
//   ... --antennas 2|best                   both of the adapter's antennas: combined, or the better one at a
//                                           time (default 1: antenna A)
//   ... --stop-after S                      end the scan after S seconds (watch what it found, else idle)
//   ... --retune S MHZ                      after S seconds, watch MHZ instead (the same kind)
//   ... --rate 40|20                        an analog watch's sample rate, MS/s (default 20)
//   ... --gain DB|auto                      fixed gain, or each system's own way (the default)
//   ... --record SECONDS PREFIX             save the first SECONDS of the watch as PREFIX.cs16 + .json (two
//                                           antennas: + PREFIX-b.cs16), then stop
//   ... --strips [ROWS]                     the watched picture in strips as it is decoded (Radio::set_strips;
//                                           ROWS: HDZero's strip size in picture rows, 10 unless given);
//                                           --frames still writes whole pictures, each put together from its strips
//   ... --hide                              HDZero: block hiding on (Radio::set_hide_blocks; off by default)
//   ... --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 720x484 -framerate 60 -fflags nobuffer -i -
//                                           (HDZero: 960x720 or 720x540)
// Status JSON goes to stderr once a second.
#include <map>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "adapters_usb.h"
#include "cores.h"
#include "cuda_runtime.h"
#include "log.h"
#include "radio.h"
#include "session.h"
#include "usbmode.h"

using namespace kp;
static std::atomic<bool> g_stop{false};

static bool parse_nonneg_int(const char *s, int &out) {
  if (!s || !*s) return false;
  char *end = nullptr;
  const long v = std::strtol(s, &end, 10);
  if (end == s || *end != '\0' || v < 0 || v > 65535) return false;
  out = static_cast<int>(v);
  return true;
}

static int run_list(bool json) {
  std::string err;
  const auto adapters = list_adapters(&err);
  if (!err.empty()) {
    std::fprintf(stderr, "list failed: %s\n", err.c_str());
    return 1;
  }
  if (json) {
    std::printf("%s\n", adapters_to_json(adapters).c_str());
    return 0;
  }
  if (adapters.empty()) {
    std::fprintf(stderr, "No supported adapters found.\n");
    return 0;
  }
  for (const auto &a : adapters) {
    std::printf("bus %-2d  port %-8s  %-7s  %s  %s\n", a.bus, a.port.empty() ? "-" : a.port.c_str(),
                a.speed_name.c_str(), usb_id_string(a.vid, a.pid).c_str(), a.model.c_str());
  }
  return 0;
}

// --usb3: switch the selected 8812BU (or first found) from USB 2 to USB 3.
// With wait=true, waits for re-enumeration and follows any bus/port change on the USB 3 side of the hub.
static int run_usb3(int bus, const std::string &port, bool wait, int wait_ms, bool force, bool json) {
  const auto r = switch_adapter_usb3(bus, port, wait, wait_ms, force);
  if (json) {
    std::printf("%s\n", switch_result_to_json(r).c_str());
    if (!r.found) return 2;
    if (r.timed_out) return 1;
    return (r.status == wsdr::Usb3Switch::Requested || r.status == wsdr::Usb3Switch::NotNeeded) ? 0 : 1;
  }
  if (!r.found) {
    if (!r.detail.empty() && r.detail != "no supported adapter found")
      std::fprintf(stderr, "%s\n", r.detail.c_str());
    std::printf("NotFound\n");
    return 2;
  }
  if (r.status == wsdr::Usb3Switch::NotNeeded) {
    std::printf("NotNeeded bus=%d port=%s\n", r.after.bus, r.after.port.c_str());
    return 0;
  }
  if (r.status == wsdr::Usb3Switch::Requested) {
    if (wait && !r.timed_out) {
      std::printf("requested bus=%d port=%s usb=%d\n", r.after.bus, r.after.port.c_str(), r.after.superspeed ? 3 : 2);
      return 0;
    }
    std::printf("%s%s\n", wsdr::usb3_switch_name(r.status), r.detail.empty() ? "" : (": " + r.detail).c_str());
    return r.timed_out ? 1 : 0;
  }
  std::printf("%s%s\n", wsdr::usb3_switch_name(r.status), r.detail.empty() ? "" : (": " + r.detail).c_str());
  return 1;
}

int main(int argc, char **argv) {
  std::string mode = "scan";
  double mhz = 5769, secs = 60, rec_secs = 0, stop_after = -1, retune_s = -1, retune_mhz = 0, gain = Radio::kGainAuto;
  int systems = kBoth;
  Kind kind = Kind::Analog;
  const auto is_hdz = [](const std::string &v) { return v == "hdz" || v == "hdzero"; };
  std::string rec_prefix;
  int rate = 1, watch_rate = 2;
  Diversity diversity = Diversity::One;
  bool frames = false, strips = false, undc = true, hide = false;
  int strip_rows = 0;
  int bus = -1;
  std::string port;
  bool do_list = false, do_usb3 = false, auto_usb3 = false, wait_usb3 = false, force_usb3 = false, json_out = false;
  int wait_ms = 6000;
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--list") do_list = true;
    else if (k == "--json") json_out = true;
    else if (k == "--bus" && i + 1 < argc) {
      if (!parse_nonneg_int(argv[++i], bus)) {
        std::fprintf(stderr, "invalid --bus value: %s\n", argv[i]);
        return 2;
      }
    }
    else if (k == "--port" && i + 1 < argc) port = argv[++i];
    else if (k == "--usb3") do_usb3 = true;
    else if (k == "--auto-usb3") auto_usb3 = true;
    else if (k == "--force") force_usb3 = true;
    else if (k == "--wait") {
      wait_usb3 = true;
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        const double s = std::atof(argv[i + 1]);
        if (s > 0) { wait_ms = static_cast<int>(s * 1000); i++; }
      }
    }
    else if (k == "--scan") {
      mode = "scan";
      const std::string v = i + 1 < argc ? argv[i + 1] : "";
      if (v == "analog" || v == "both" || is_hdz(v)) systems = v == "analog" ? kAnalog : v == "both" ? kBoth : kHdz, i++;
    }
    else if (k == "--kind" && i + 1 < argc) kind = is_hdz(argv[++i]) ? Kind::Hdz : Kind::Analog;
    else if (k == "--gain" && i + 1 < argc) gain = std::string(argv[++i]) == "auto" ? Radio::kGainAuto : std::atof(argv[i]);
    else if (k == "--watch" && i + 1 < argc) { mode = "watch"; mhz = std::atof(argv[++i]); }
    else if (k == "--test" && i + 2 < argc) { mode = "test"; rate = std::atoi(argv[++i]); secs = std::atof(argv[++i]); }
    else if (k == "--rate" && i + 1 < argc) watch_rate = std::atoi(argv[++i]) == 40 ? 1 : 2;
    else if (k == "--stop-after" && i + 1 < argc) stop_after = std::atof(argv[++i]);
    else if (k == "--retune" && i + 2 < argc) { retune_s = std::atof(argv[++i]); retune_mhz = std::atof(argv[++i]); }
    else if (k == "--frames") frames = true;
    else if (k == "--no-undc") undc = false;
    else if (k == "--hide") hide = true;
    else if (k == "--no-hide") hide = false;  // (the default)
    else if (k == "--no-cuda") hdz::cuda::set_enabled(false);
    else if (k == "--strips") {
      strips = true;
      if (i + 1 < argc && std::atoi(argv[i + 1]) > 0) strip_rows = std::atoi(argv[++i]);
    }
    else if (k == "--antennas" && i + 1 < argc) {
      const std::string v = argv[++i];
      diversity = v == "best" ? Diversity::Best : v == "2" ? Diversity::Combine : Diversity::One;
    }
    else if (k == "--record" && i + 2 < argc) { rec_secs = std::atof(argv[++i]); rec_prefix = argv[++i]; }
    else if (k == "-v") set_log_debug(true);
    else {
      std::fprintf(stderr,
                   "usage: kp_live [--list [--json] | --usb3 [--bus N] [--port P] [--wait [SECONDS]] [--force] [--json]\n"
                   "               | --scan [analog|hdz|both] [--stop-after SECONDS]\n"
                   "               | --watch MHZ [--kind analog|hdz] [--retune SECONDS MHZ]\n"
                   "               | --test RATE_SEL SECONDS]\n"
                   "               [--bus N] [--port P] [--auto-usb3] [--antennas 1|2|best] [--gain DB|auto]\n"
                   "               [--record SECONDS PREFIX] [--frames] [--strips [ROWS]] [--hide] [--no-cuda] [-v]\n");
      return 2;
    }
  }
  if (do_list) return run_list(json_out);
  if (do_usb3) return run_usb3(bus, port, wait_usb3, wait_ms, force_usb3, json_out);
  if (auto_usb3) {
    const auto r = switch_adapter_usb3(bus, port, /*wait=*/true, wait_ms, force_usb3);
    if (!r.found) {
      std::fprintf(stderr, "open failed: %s\n", r.detail.empty() ? "no supported adapter found" : r.detail.c_str());
      return 1;
    }
    if (r.timed_out) {
      std::fprintf(stderr, "usb3 switch failed: %s\n", r.detail.c_str());
      return 1;
    }
    if (r.status == wsdr::Usb3Switch::Failed) {
      std::fprintf(stderr, "usb3 switch failed: %s\n", r.detail.c_str());
      return 1;
    }
    // Pin Radio::open (and any future Radio::reopen) to the concrete post-switch bus/port.
    bus = r.after.bus;
    port = r.after.port;
  }
  if (int n = kp::avoid_usb_cores()) KP_LOGI("kp_live: on %d CPUs, off 0 and 1 (the USB driver's)", n);
#ifdef _WIN32
  _setmode(_fileno(stdout), _O_BINARY);  // --frames: raw pictures, never text-mode newlines
#endif
  std::signal(SIGINT, [](int) { g_stop = true; });
  std::signal(SIGTERM, [](int) { g_stop = true; });
#ifdef SIGPIPE
  std::signal(SIGPIPE, [](int) { g_stop = true; });
#endif
  std::vector<uint8_t> pic;  // as a screen that draws only the lines a frame says are new (Frame::y0, y1)
  std::map<std::pair<int, int>, long> written;  // --frames: the pictures written, by size (said at the end)
  Radio radio([&](const Frame &f) {
    if (!frames || g_stop) return;
    const size_t rowb = static_cast<size_t>(f.width) * 4;
    pic.resize(rowb * f.height);
    std::memcpy(pic.data() + f.y0 * rowb, f.data + f.y0 * rowb, (f.y1 - f.y0) * rowb);
    if (f.y1 < f.height) return;  // (a picture's last strip, or all of it)
    std::fwrite(pic.data(), 1, pic.size(), stdout);
    std::fflush(stdout);
    written[{f.width, f.height}]++;
  });
  try {
    radio.open(-1, bus, port);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "open failed: %s\n", e.what());
    return 1;
  }
  radio.set_diversity(diversity);
  radio.set_gain(gain);
  radio.set_watch_rate(watch_rate);
  radio.set_strips(strips);
  radio.set_hide_blocks(hide);
  radio.set_blind_spot_repair(undc);
  if (strip_rows) radio.set_hdz_strip_rows(strip_rows);
  if (rec_secs > 0) radio.record(rec_secs, rec_prefix);
  if (mode == "scan") radio.scan(systems);
  else if (mode == "watch") radio.watch(mhz * 1e6, kind);
  else radio.stream_test(rate, secs);
  const auto t0 = std::chrono::steady_clock::now();
  for (int tick = 1; !g_stop; tick++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (stop_after >= 0 && std::chrono::steady_clock::now() - t0 > std::chrono::duration<double>(stop_after)) {
      radio.stop_scan();
      stop_after = -1;
    }
    if (retune_s >= 0 && std::chrono::steady_clock::now() - t0 > std::chrono::duration<double>(retune_s)) {
      radio.watch(retune_mhz * 1e6, kind);
      retune_s = -1;
    }
    if (tick % 10) continue;
    const std::string st = radio.status_json();
    std::fprintf(stderr, "%s\n", st.c_str());
    if (mode == "test" && st.find("\"done\":true") != std::string::npos) break;
    // a recording: stop once its .json is there (written last)
    if (rec_secs > 0)
      if (FILE *j = std::fopen((rec_prefix + ".json").c_str(), "r")) {
        std::fclose(j);
        break;
      }
    if (mode == "test" && std::chrono::steady_clock::now() - t0 > std::chrono::duration<double>(secs + 30)) break;
  }
  radio.close();
  for (const auto &[size, n] : written) std::fprintf(stderr, "pictures %dx%d %ld\n", size.first, size.second, n);
  return 0;
}
