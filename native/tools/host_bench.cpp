// host_bench: takes the pictures of every adapter open58-host (or open58-sim) lists, as a browser would but drawing
// nothing, and prints each feed's pictures a second, their age, the data and the host's CPU (cycles, not ticks).
//   host_bench PORT HZ SECONDS [HOST_PID] [--feeds N] [--maxfps N] [--coded] [--lowlat] [--antennas 0|1|2] [--decoder 0|1]
// HZ: one for every feed, or each feed's own (5658000000,5695000000): the last goes on for the rest.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "ws_server.h"
using namespace kp::ws;
using Clock = std::chrono::steady_clock;

static Socket dial(int port) {
  Socket s = ::socket(AF_INET, SOCK_STREAM, 0);
  int buf = 4 << 20;
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buf), sizeof buf);
  sockaddr_in a{};
  a.sin_family = AF_INET, a.sin_port = htons(uint16_t(port)), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) return kInvalidSocket;
  return s;
}
static void say(Socket s, const std::string &t) {  // a client's frames are masked (here with zeros)
  std::string f = {char(0x81), char(0x80 | t.size()), 0, 0, 0, 0};
  f += t;
  send_all(s, f.data(), f.size());
}

int main(int argc, char **argv) {
  if (argc < 4) return 2;
  init_sockets();
  const int port = std::atoi(argv[1]);
  const std::string hz = argv[2];
  const double seconds = std::atof(argv[3]);
  int feeds = 99, dec = 0, div = 0, maxfps = 0, fmt = 0, low = 0; unsigned long pid = 0;
  for (int i = 4; i < argc; i++) {
    if (!std::strcmp(argv[i], "--feeds")) feeds = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--maxfps")) maxfps = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--coded")) fmt = 1;
    else if (!std::strcmp(argv[i], "--decoder")) dec = std::atoi(argv[++i]);  // HDZero: 1 the newer
    else if (!std::strcmp(argv[i], "--lowlat")) low = 1;
    else if (!std::strcmp(argv[i], "--antennas")) div = std::atoi(argv[++i]);  // 0 one, 1 both together, 2 the better
    else pid = std::strtoul(argv[i], nullptr, 10);
  }
  Socket h = dial(port);
  if (h == kInvalidSocket) { std::fprintf(stderr, "no host on port %d\n", port); return 1; }
  const std::string get = "GET /api/adapters HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n\r\n";
  send_all(h, get.data(), get.size());
  std::string list; char tmp[4096];
  for (int n; (n = int(::recv(h, tmp, sizeof tmp, 0))) > 0;) list.append(tmp, size_t(n));
  close_socket(h);
  std::vector<std::pair<std::string, std::string>> ad;
  for (size_t at = 0; (at = list.find("\"bus\":", at)) != std::string::npos; at++) {
    const size_t p = list.find("\"port\":\"", at);
    if (p == std::string::npos) break;
    ad.push_back({std::to_string(std::atoi(list.c_str() + at + 6)), list.substr(p + 8, list.find('"', p + 8) - p - 8)});
  }
  if (int(ad.size()) > feeds) ad.resize(size_t(feeds));
  struct Feed { std::atomic<uint64_t> n{0}, bytes{0}; std::vector<float> age, gap; std::string status; };
  std::vector<Feed> fs(ad.size());
  std::atomic<bool> on{false}, stop{false};
  std::vector<std::thread> th; std::vector<Socket> socks(ad.size(), kInvalidSocket);
  for (size_t k = 0; k < ad.size(); k++) th.emplace_back([&, k] {
    Socket s = socks[k] = dial(port);
    const std::string up = "GET /ws/adapter?bus=" + ad[k].first + "&port=" + ad[k].second + "&slot=" + std::to_string(k) +
        " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
        "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    send_all(s, up.data(), up.size());
    std::string head; char c;
    while (head.find("\r\n\r\n") == std::string::npos && ::recv(s, &c, 1, 0) == 1) head += c;
    say(s, "open"), say(s, "diversity " + std::to_string(div)), say(s, "maxfps " + std::to_string(maxfps)), say(s, "hide 1"), say(s, "decoder " + std::to_string(dec)), say(s, "lowlat " + std::to_string(low));
    if (fmt) say(s, "pixels 0");
    std::string mine = hz;
    for (size_t i = 0; i < k && mine.find(',') != std::string::npos; i++) mine = mine.substr(mine.find(',') + 1);
    say(s, "watch " + mine.substr(0, mine.find(',')) + " 1");
    std::vector<uint8_t> buf; Clock::time_point last{};
    for (;;) {
      uint8_t hd[2], ext[8];
      if (!recv_exact(s, hd, 2)) break;
      uint64_t len = hd[1] & 127;
      if (len == 126) { if (!recv_exact(s, ext, 2)) break; len = uint64_t(ext[0]) << 8 | ext[1]; }
      else if (len == 127) { if (!recv_exact(s, ext, 8)) break; len = 0; for (uint8_t e : ext) len = len << 8 | e; }
      if (buf.size() < len) buf.resize(len);
      if (!recv_exact(s, buf.data(), len)) break;
      if ((hd[0] & 15) != 2) { if (len > 14 && !std::memcmp(buf.data(), "{\"ev\":\"status\"", 14)) fs[k].status.assign(buf.begin(), buf.begin() + ptrdiff_t(len)); continue; }
      say(s, "ack 1");
      if (!on) { last = {}; continue; }
      const auto now = Clock::now();
      int64_t ts = 0; std::memcpy(&ts, buf.data() + (buf[3] == 'R' ? 8 : 12), 8);
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
      fs[k].n++, fs[k].bytes += len, fs[k].age.push_back(float(ms - ts));
      if (last != Clock::time_point{}) fs[k].gap.push_back(std::chrono::duration<float, std::milli>(now - last).count());
      last = now;
    }
  });
  std::this_thread::sleep_for(std::chrono::seconds(3));
#ifdef _WIN32
  HANDLE hp = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid)) : nullptr;
  const auto cycles = [&](HANDLE x) { ULONG64 c = 0; if (x) QueryProcessCycleTime(x, &c); return double(c); };
  FILETIME i0, k0, u0, i1, k1, u1; GetSystemTimes(&i0, &k0, &u0);
  const double c0 = cycles(hp), m0 = cycles(GetCurrentProcess());
#endif
  const uint64_t r0 = __builtin_ia32_rdtsc(); const auto t0 = Clock::now(); on = true;
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
  on = false;
  const double wall = std::chrono::duration<double>(Clock::now() - t0).count(), hzc = double(__builtin_ia32_rdtsc() - r0);
#ifdef _WIN32
  GetSystemTimes(&i1, &k1, &u1);
  const auto v = [](FILETIME f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime); };
  const double all = v(k1) - v(k0) + v(u1) - v(u0);
  std::printf("host %.2f cores, this client %.2f cores, whole PC %.0f %%\n", (cycles(hp) - c0) / hzc, (cycles(GetCurrentProcess()) - m0) / hzc, 100 * (1 - (v(i1) - v(i0)) / all));
#endif
  double mb = 0;
  for (size_t k = 0; k < fs.size(); k++) {
    auto &f = fs[k]; std::sort(f.age.begin(), f.age.end()), std::sort(f.gap.begin(), f.gap.end());
    const auto q = [](const std::vector<float> &x, double p) { return x.empty() ? -1. : double(x[size_t(p * double(x.size() - 1))]); };
    mb += double(f.bytes) / 1e6 / wall;
    std::printf("  feed %zu: %5.1f fps, gap between pictures p50 %.1f p99 %.1f max %.1f ms\n", k + 1, double(f.n) / wall, q(f.gap, .5), q(f.gap, .99), q(f.gap, 1));
  }
  std::printf("  %.0f MB/s of pictures\n", mb);
  if (!fs.empty()) std::printf("  feed 1 says: %.0s\n", fs[0].status.c_str());
  stop = true;
  for (Socket s : socks) close_socket(s);
  std::fflush(nullptr);
  std::_Exit(0);
}
