// How the PC's encoder keeps up: FEEDS recordings at once of W x H at FPS for SECS, RUNS times (enc_probe DIR FEEDS W H FPS SECS RUNS).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "race/recorder.h"
using namespace kp;

int main(int argc, char **argv) {
  if (argc < 8) return 2;
  const int feeds = std::atoi(argv[2]), w = std::atoi(argv[3]), h = std::atoi(argv[4]), fps = std::atoi(argv[5]), secs = std::atoi(argv[6]);
  for (int run = 0; run < std::atoi(argv[7]); run++) {
    std::vector<std::shared_ptr<std::vector<uint8_t>>> px;
    for (int k = 0; k < 24; k++) {  // moving bars and noise, so the encoder has work
      px.push_back(std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(w) * h * 4));
      uint32_t r = 7 + k;
      for (auto &b : *px[k]) b = static_cast<uint8_t>(((&b - px[k]->data()) / 97 + k * 9) + ((r = r * 1664525 + 1013904223) >> 28));
    }
    const int64_t t0 = steady_us();
    std::vector<std::unique_ptr<VideoRecorder>> rec;
    for (int i = 0; i < feeds; i++)
      rec.push_back(std::make_unique<VideoRecorder>(std::filesystem::path(argv[1]) / ("probe" + std::to_string(i) + ".mp4"), t0, 0.15));
    auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < secs * fps; i++) {
      for (auto &x : rec) x->push(px[i % 24], px[i % 24]->data(), w, h, steady_us());
      t += std::chrono::microseconds(1000000 / fps);
      std::this_thread::sleep_until(t);
    }
    const int64_t end = steady_us();
    std::vector<std::thread> th;
    for (auto &x : rec) th.emplace_back([&x, end] { x->finish(end); });
    for (auto &x : th) x.join();
    uint64_t frames = 0, dropped = 0;
    std::string err;
    for (auto &x : rec) {
      const RecStats s = x->stats();
      frames += s.frames;
      dropped += s.dropped;
      err += s.error;
      for (const auto &q : s.parts) err += " [" + q.file + " from " + std::to_string(q.from_ms) + " ms]";
    }
    std::printf("run %d: %d x %dx%d@%d, frames %llu, dropped %llu, closed in %.1f s %s\n", run + 1, feeds, w, h, fps,
                static_cast<unsigned long long>(frames), static_cast<unsigned long long>(dropped), (steady_us() - end) / 1e6, err.c_str());
    std::fflush(stdout);
  }
}
