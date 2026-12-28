// Records one feed's picture to an MP4 file, H.264 encoded by the GPU through Windows' Media Foundation.
//
// push() is called on the radio's decoder thread and never waits: frames go through a short queue to a thread of
// their own, and when that falls behind the recording loses frames, not the live picture. The file is a fragmented
// MP4, so what is written stays playable if the program or the PC stops in the middle.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kp {

int64_t steady_us();

struct RecStats {
  int width = 0, height = 0, fps = 0;
  uint64_t frames = 0, dropped = 0;
  int64_t first_ms = -1;     // the first real picture, from the recording's start (-1: none yet)
  int64_t duration_ms = 0;
  struct Part {
    std::string file;
    int64_t from_ms;
  };
  std::vector<Part> parts;  // further files, each from its time on: the encoder got stuck and another took over
  std::string error;
};

// 8-bit RGBX to NV12, limited range: BT.709 from 720 lines up, BT.601 below (what players assume when a file does not
// say). Another size than the output's is scaled (nearest): an MP4 track keeps one size when the VTX changes mode.
void rgbx_to_nv12(const uint8_t *rgbx, int sw, int sh, uint8_t *nv12, int dw, int dh);

// The nominal frame rate for a run of frame times (us): 25, 30, 50, 60 or 90.
int nominal_fps(const std::vector<int64_t> &t_us);

class VideoRecorder {
public:
  // t0_us: steady_us() of the recording's start, shared by every feed of a race so their files line up.
  // quality: bits per pixel and frame (0.12 is about 5 Mbps at 960x720p60)
  VideoRecorder(std::filesystem::path file, int64_t t0_us, double quality);
  ~VideoRecorder();
  VideoRecorder(const VideoRecorder &) = delete;
  VideoRecorder &operator=(const VideoRecorder &) = delete;

  // `keep` owns the pixels at `rgbx` (w x h x 4) and must not change them any more.
  void push(std::shared_ptr<const void> keep, const uint8_t *rgbx, int w, int h, int64_t t_us);
  void finish(int64_t t_end_us);  // writes what is queued, closes the file; waits
  RecStats stats() const;

private:
  struct Item {
    std::shared_ptr<const void> keep;
    const uint8_t *rgbx;
    int w, h;
    int64_t t_us;
  };
  void run();

  const std::filesystem::path _file;
  const int64_t _t0;
  const double _quality;
  mutable std::mutex _m;
  std::condition_variable _cv;
  std::deque<Item> _q;
  bool _stop = false;
  int64_t _t_end = 0;
  RecStats _st;
  std::thread _th;
};

}  // namespace kp
