// The recordings: what is being recorded now, and what is on disk.
//
// One folder per recording, "2026-12-28_165012_Heat-3", in the user's Videos\Open58:
//   feed1_Name.mp4    the picture of feed (slot) 1
//   feed1.osd.jsonl   its HDZero OSD, a line per change: {"t":ms,"osd":{...}}, so it can be shown or left out
//   video.json        written here: the feeds, their sizes and lengths
//   race.json         written by the web page: title, pilots, laps (never read here, only checked to be JSON)
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "recorder.h"

namespace kp {

std::string json_quote(const std::string &s);
// A name as part of a file name: ASCII letters, digits, '-', '_' (others become '-'), at most 40 characters.
std::string file_safe(const std::string &name);
// "2026-12-28_165012" with an optional "_title": the only names taken for a recording's folder.
bool valid_rec_id(const std::string &id);
bool valid_rec_file(const std::string &file);
std::filesystem::path default_rec_dir();  // Videos\Open58

class RecStore {
public:
  struct FeedReq {
    int slot;
    std::string name;
  };
  struct Result {
    bool ok;
    std::string text;  // the recording's id, or what went wrong
    int64_t t0_ms = 0;
  };

  ~RecStore();
  void set_dir(std::filesystem::path dir) { _dir = std::move(dir); }
  const std::filesystem::path &dir() const { return _dir; }

  Result start(const std::string &title, const std::vector<FeedReq> &feeds, double quality, const std::string &race);
  bool stop(const std::string &id);  // empty: all of them
  bool set_race(const std::string &id, const std::string &json, std::string &err);
  bool remove(const std::string &id, std::string &err);  // to the Recycle Bin
  bool reveal(const std::string &id);                    // in Explorer
  std::string list_json();
  std::string active_json();  // the recordings going on, and the disk
  std::filesystem::path file_path(const std::string &id, const std::string &file) const;

  // From the radio's threads
  bool wants(int slot) const { return slot >= 0 && slot < 32 && (_slots.load(std::memory_order_acquire) >> slot & 1u); }
  void frame(int slot, std::shared_ptr<const void> keep, const uint8_t *rgbx, int w, int h);
  void osd(int slot, const std::string &json);
  void aspect(int slot, bool wide);

private:
  struct Feed {
    int slot = -1;
    std::string name, file, osd_file;
    std::filesystem::path osd_path;
    std::unique_ptr<VideoRecorder> rec;
    std::mutex m;  // the OSD file
    std::ofstream osd;
    std::string last_osd;
    std::atomic<bool> wide{false};
  };
  struct Session {
    std::string id;
    std::filesystem::path dir;
    int64_t t0_us = 0, t0_ms = 0;
    std::vector<std::shared_ptr<Feed>> feeds;
  };
  std::shared_ptr<Feed> feed(int slot, int64_t *t0_us = nullptr) const;
  void close_session(const std::shared_ptr<Session> &s);
  std::string video_json(const Session &s, bool complete) const;
  int64_t free_bytes() const;
  void watch_disk();

  std::filesystem::path _dir;
  mutable std::mutex _m;
  std::vector<std::shared_ptr<Session>> _active;
  std::atomic<uint32_t> _slots{0};
  std::string _error;  // why the last recording was stopped, if not asked for
  std::thread _disk;
  std::condition_variable _cv;
  bool _quit = false;
};

bool write_file_atomic(const std::filesystem::path &p, const std::string &data);

}  // namespace kp
