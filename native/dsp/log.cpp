#include "log.h"

#include <atomic>
#include <cstdio>
#ifdef __ANDROID__
#include <android/log.h>
#else
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#endif

namespace kp {
namespace {
std::atomic<LogSink> g_sink{nullptr};
std::atomic<bool> g_debug{false};

#ifndef __ANDROID__
// Desktop: the console is written by a thread of its own. A console write on Windows took 30-70 ms for the status
// line, and the status line is written from the DSP thread: the samples stopped for that long every 5 s, the front
// end's queue emptied, then filled to overflowing when they came again. Here the caller only formats and queues.
// Errors are the exception: they are written at once (after what is queued), so that the last lines before a crash
// are on the console. The writer is never destroyed (threads may log while the program ends); at exit it writes
// what is queued and stops, and from then on every line is written directly.
class Writer {
 public:
  Writer() : _t([this] { run(); }) {}
  // A line to the console: queued, or at once when `now` (or once the writer has stopped).
  void push(std::string line, bool now) {
    if (now) {
      std::lock_guard<std::mutex> w(_wm);  // (the writer's batch, if it has one in hand, goes first)
      std::deque<std::string> q;
      unsigned long long lost;
      {
        std::lock_guard<std::mutex> l(_m);
        q.swap(_q);
        lost = _lost, _lost = 0;
      }
      write_queued(q, lost, &line);
      return;
    }
    {
      std::lock_guard<std::mutex> l(_m);
      if (!_stop) {
        if (_q.size() >= kMax) {
          _lost++;
          return;
        }
        _q.push_back(std::move(line));
        _cv.notify_one();
        return;
      }
    }
    push(std::move(line), true);  // the writer has stopped
  }
  // At exit: what is queued to the console, then the thread ends.
  void close() {
    {
      std::lock_guard<std::mutex> l(_m);
      _stop = true;
    }
    _cv.notify_one();
    if (_t.joinable()) _t.join();
  }

 private:
  static constexpr size_t kMax = 4096;  // lines waiting; past this they are counted, not kept
  // What is queued (and how many lines were not kept) to the console in one write. Holds _wm.
  void write_queued(std::deque<std::string> &q, unsigned long long lost, const std::string *also = nullptr) {
    std::string out;
    for (const std::string &s : q) out += s;
    q.clear();
    if (lost) out += "[kepyur W] log: " + std::to_string(lost) + " line(s) dropped, the console was too slow\n";
    if (also) out += *also;
    if (out.empty()) return;
    std::fwrite(out.data(), 1, out.size(), stderr);
    std::fflush(stderr);
  }
  void run() {
    std::deque<std::string> batch;
    for (;;) {
      {
        std::unique_lock<std::mutex> l(_m);
        _cv.wait(l, [&] { return !_q.empty() || _stop; });
      }
      std::lock_guard<std::mutex> w(_wm);  // (_wm before _m, as push does)
      unsigned long long lost;
      bool stop;
      {
        std::lock_guard<std::mutex> l(_m);
        batch.swap(_q);
        lost = _lost, _lost = 0;
        stop = _stop;
      }
      write_queued(batch, lost);
      if (stop) return;
    }
  }
  std::mutex _wm;  // held while writing to the console: lines go out in the order they were logged
  std::mutex _m;   // the queue
  std::condition_variable _cv;
  std::deque<std::string> _q;
  unsigned long long _lost = 0;
  bool _stop = false;
  std::thread _t;  // last: started once the rest is ready
};

Writer &writer() {
  static Writer *const w = [] {
    Writer *p = new Writer;  // (never deleted: see above)
    std::atexit([] { writer().close(); });
    return p;
  }();
  return *w;
}
#endif
}  // namespace

void set_log_sink(LogSink s) { g_sink = s; }
void set_log_debug(bool on) { g_debug = on; }

void logf(LogLevel l, const char *fmt, ...) {
  if (l == LogLevel::Debug && !g_debug) return;
  char buf[2048];  // the HDZero status line is ~1000 characters
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
#ifdef __ANDROID__
  static const int prio[] = {ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR};
  __android_log_write(prio[static_cast<int>(l)], "kepyur", buf);
#else
  static const char *tag[] = {"D", "I", "W", "E"};
  std::string line = "[kepyur ";
  line += tag[static_cast<int>(l)];
  line += "] ";
  line += buf;
  line += '\n';
  writer().push(std::move(line), l == LogLevel::Error);
#endif
  if (LogSink s = g_sink) s(l, buf);
}
}  // namespace kp
