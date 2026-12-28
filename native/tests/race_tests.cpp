// The race code that needs no radio: JSON, names, ranges, Socket.IO packets, the message board, the colour conversion;
// on Windows also a real recording through the encoder (kp_race_tests [DIR]).
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include "race/json_check.h"
#include "race/race_bus.h"
#include "race/rec_store.h"
#include "race/socketio.h"
#include "race/stream_out.h"
#include "tools/ws_server.h"

static int g_bad = 0;
#define CHECK(x) \
  do { \
    if (!(x)) { \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); \
      g_bad++; \
    } \
  } while (0)

using namespace kp;

static void json() {
  for (const char *ok : {"{}", "[]", " {\"a\":[1,-2.5e3,true,null,\"x\\n\\u00e9\"]} ", "\"s\"", "0", "[[],{}]"}) CHECK(JsonCheck::valid(ok));
  for (const char *bad : {"", "{", "{}x", "[1,]", "{\"a\"}", "{a:1}", "\"\\x\"", "01", "nul", "[1 2]", "\"a\nb\""}) CHECK(!JsonCheck::valid(bad));
  CHECK(!JsonCheck::valid(std::string(5000, '[')));
}

static void names() {
  CHECK(file_safe("Ann / Bob: \"x\"") == "Ann-Bob-x");
  CHECK(file_safe("..\\..") == "");
  CHECK(valid_rec_id("2026-12-28_165012"));
  CHECK(valid_rec_id("2026-12-28_165012_Heat-3"));
  CHECK(!valid_rec_id("2026-12-28_165012_../x"));
  CHECK(!valid_rec_id(".."));
  CHECK(!valid_rec_id("2026-12-28_165012x"));
  CHECK(valid_rec_file("feed1_Ann.mp4"));
  CHECK(!valid_rec_file("../video.json"));
  CHECK(!valid_rec_file("a/b"));
  CHECK(!valid_rec_file("C:x"));
}

static void ranges() {
  uint64_t a = 0, b = 0;
  CHECK(ws::parse_range("bytes=0-", 100, a, b) && a == 0 && b == 99);
  CHECK(ws::parse_range("bytes=10-19", 100, a, b) && a == 10 && b == 19);
  CHECK(ws::parse_range("bytes=90-500", 100, a, b) && b == 99);
  CHECK(ws::parse_range("bytes=-5", 100, a, b) && a == 95 && b == 99);
  CHECK(!ws::parse_range("bytes=100-", 100, a, b));
  CHECK(!ws::parse_range("bytes=5-1", 100, a, b));
  CHECK(!ws::parse_range("bytes=0-1,4-5", 100, a, b));
  CHECK(!ws::parse_range("bytes=0-", 0, a, b));
}

static void packets() {
  using K = sio::Packet::Kind;
  CHECK(sio::parse("0{\"sid\":\"x\"}").kind == K::Open);
  CHECK(sio::parse("2").kind == K::Ping);
  CHECK(sio::parse("40{\"sid\":\"x\"}").kind == K::Connected);
  auto p = sio::parse("42[\"race_status\",{\"race_status\":1}]");
  CHECK(p.kind == K::Event && p.name == "race_status" && p.data == "{\"race_status\":1}");
  CHECK(sio::parse("42[\"stop_timer\"]").data == "null");
  CHECK(sio::parse("42[\"x\",1,2]").data == "[1,2]");
  p = sio::parse("437[{\"server_time_s\":1.5}]");
  CHECK(p.kind == K::Ack && p.id == 7 && p.data == "[{\"server_time_s\":1.5}]");
  CHECK(sio::parse("42[\"bad").kind == K::Other);
  CHECK(sio::parse("42[\"a b\",1]").kind == K::Other);
}

static void bus() {
  RaceBus b;
  auto tv = b.join(false), phone = b.join(true);
  CHECK(b.post("pub race {\"a\":1}", nullptr));
  CHECK(b.post("evt replay 5", nullptr));
  CHECK(!b.post("pub race {", nullptr));
  CHECK(!b.post("pub ../x 1", nullptr));
  CHECK(!b.post("rhclose", nullptr));
  CHECK(tv->q.size() == 2 && phone->q.size() == 1);
  CHECK(tv->q.front() == "{\"topic\":\"race\",\"data\":{\"a\":1}}");
  CHECK(b.join(false)->q.size() == 1);  // the kept one alone
  b.publish("rh:leaderboard", "{}", true);
  b.forget_prefix("rh:");
  CHECK(b.join(false)->q.size() == 1);
}

static void colour() {
  CHECK(nominal_fps({0, 16683, 33367, 50050}) == 60);
  CHECK(nominal_fps({0, 40000, 80000, 120000}) == 25);
  CHECK(nominal_fps({0, 11111, 22222, 33333}) == 90);
  std::vector<uint8_t> px(16 * 4 * 4), out(8 * 4 * 3 / 2);
  for (size_t i = 0; i < px.size(); i += 4) px[i] = px[i + 1] = px[i + 2] = 255;
  rgbx_to_nv12(px.data(), 16, 4, out.data(), 8, 4);
  CHECK(out[0] >= 234 && out[0] <= 236 && out[31] == out[0] && out[32] >= 127 && out[32] <= 129);
  for (size_t i = 0; i < px.size(); i += 4) px[i + 1] = px[i + 2] = 0;
  rgbx_to_nv12(px.data(), 16, 4, out.data(), 8, 4);
  CHECK(out[33] > 230 && out[32] < 100);  // red: Cr high, Cb low
}

static void rtmp() {
  CHECK(valid_rtmp_url("rtmp://a.rtmp.youtube.com/live2/abcd-efgh"));
  CHECK(!valid_rtmp_url("rtmp://a b"));
  CHECK(!valid_rtmp_url("rtmp://x\" -y c:/x"));
  CHECK(!valid_rtmp_url("file:///c:/x"));
}

#ifdef _WIN32
// Four feeds at 960x720p60 for `secs`, in real time, one starting late and one changing size: as a race would.
static void record(const std::filesystem::path &dir, double secs) {
  RecStore st;
  st.set_dir(dir);
  const auto r = st.start("Test heat", {{0, "Ann"}, {1, "Bob \xc3\xa9"}, {2, ""}, {3, "Dee"}}, 0.12, "{\"title\":\"Test\"}");
  CHECK(r.ok);
  if (!r.ok) {
    std::printf("%s\n", r.text.c_str());
    return;
  }
  CHECK(!st.start("again", {{2, ""}}, 0.12, "").ok);
  auto t = std::chrono::steady_clock::now();
  const int n = static_cast<int>(secs * 60);
  for (int i = 0; i < n; i++) {
    for (int s = 0; s < 4; s++) {
      if (s == 1 && i < 90) continue;
      const int w = s == 2 && i > n / 2 ? 720 : 960, h = s == 2 && i > n / 2 ? 536 : 720;
      auto px = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(w) * h * 4, uint8_t(40 * s));
      const int bar = (i * 8) % (w - 40);
      for (int y = 0; y < h; y++) std::memset(px->data() + (static_cast<size_t>(y) * w + bar) * 4, 255, 160);
      st.frame(s, px, px->data(), w, h);
    }
    if (i % 60 == 0) st.osd(0, "{\"cols\":1,\"rows\":1,\"cells\":[" + std::to_string(i / 60) + "]}");
    t += std::chrono::microseconds(16667);
    std::this_thread::sleep_until(t);
  }
  const std::string during = st.active_json();
  CHECK(during.find(r.text) != std::string::npos);
  CHECK(st.stop(r.text));
  CHECK(!st.stop(""));
  std::string err;
  CHECK(st.set_race(r.text, "{\"title\":\"New\"}", err));
  CHECK(!st.set_race("2000-01-01_000000", "{}", err));
  std::printf("%s\n", st.list_json().c_str());
}
#endif

int main(int argc, char **argv) {
  json();
  names();
  ranges();
  packets();
  bus();
  colour();
  rtmp();
#ifdef _WIN32
  if (argc > 1) record(argv[1], argc > 2 ? std::atof(argv[2]) : 6);
#else
  (void)argc;
  (void)argv;
#endif
  std::printf(g_bad ? "%d FAILED\n" : "race: all passed\n", g_bad);
  return g_bad != 0;
}
