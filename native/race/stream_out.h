// Live streaming: the page's encoded picture (H.264 from MediaRecorder) goes to ffmpeg, which adds a silent sound track
// (YouTube wants one) and sends it on by RTMP without encoding again. ffmpeg must be on the PATH.
#pragma once
#include <filesystem>
#include <memory>
#include <string>

namespace kp {

bool valid_rtmp_url(const std::string &url);
std::filesystem::path find_ffmpeg();

class StreamOut {
public:
  StreamOut();
  ~StreamOut();
  bool start(const std::string &url, std::string &err);
  bool write(const std::string &data);  // false: ffmpeg has gone
  std::string last_words();             // what ffmpeg said last (the address, with its stream key, taken out)
  void stop();

private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};

}  // namespace kp
