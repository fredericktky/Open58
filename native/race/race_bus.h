// A small message board between the pages: the laptop's page posts the race, the TV and the phones read it.
//
// Text messages over a WebSocket. A page sends
//   pub TOPIC JSON     kept: a page that comes later gets the last one
//   evt TOPIC JSON     passed on once
// and gets {"topic":"TOPIC","data":JSON}. Clients on the network (read-only) get the topics in kPublic alone.
#pragma once
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "json_check.h"

namespace kp {

class RaceBus {
public:
  struct Client {
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::string> q;
    bool read_only = false;
    bool stop = false;
  };

  static bool is_public(const std::string &topic) { return topic == "race" || topic == "event"; }

  std::shared_ptr<Client> join(bool read_only) {
    auto c = std::make_shared<Client>();
    c->read_only = read_only;
    std::lock_guard<std::mutex> l(_m);
    for (const auto &[topic, data] : _kept)
      if (!read_only || is_public(topic)) c->q.push_back(wrap(topic, data));
    _clients.push_back(c);
    return c;
  }

  void leave(const std::shared_ptr<Client> &c) {
    {
      std::lock_guard<std::mutex> l(_m);
      _clients.erase(std::remove(_clients.begin(), _clients.end(), c), _clients.end());
    }
    std::lock_guard<std::mutex> l(c->m);
    c->stop = true;
    c->cv.notify_all();
  }

  // `data` must be JSON (checked by post() for what comes from outside)
  void publish(const std::string &topic, const std::string &data, bool keep, const Client *from = nullptr) {
    const std::string msg = wrap(topic, data);
    std::lock_guard<std::mutex> l(_m);
    if (keep) _kept[topic] = data;
    for (const auto &c : _clients) {
      if (c.get() == from || (c->read_only && !is_public(topic))) continue;
      std::lock_guard<std::mutex> cl(c->m);
      if (c->q.size() >= 512) c->stop = true;  // a page that stopped reading: let go, it connects again
      else c->q.push_back(msg);
      c->cv.notify_one();
    }
  }

  // "pub TOPIC JSON" / "evt TOPIC JSON"; false if it is neither
  bool post(const std::string &line, const Client *from) {
    if (line.compare(0, 4, "pub ") != 0 && line.compare(0, 4, "evt ") != 0) return false;
    const size_t sp = line.find(' ', 4);
    if (sp == std::string::npos || sp == 4 || sp > 44) return false;
    const std::string topic = line.substr(4, sp - 4);
    if (!std::all_of(topic.begin(), topic.end(), [](char c) { return (c >= 'a' && c <= 'z') || c == '-'; })) return false;
    const std::string data = line.substr(sp + 1);
    if (!JsonCheck::valid(data)) return false;
    publish(topic, data, line[0] == 'p', from);
    return true;
  }

  void forget_prefix(const std::string &prefix) {
    std::lock_guard<std::mutex> l(_m);
    for (auto it = _kept.lower_bound(prefix); it != _kept.end() && it->first.compare(0, prefix.size(), prefix) == 0;)
      it = _kept.erase(it);
  }

  void stop_all(bool only_read_only) {
    std::lock_guard<std::mutex> l(_m);
    for (const auto &c : _clients) {
      if (only_read_only && !c->read_only) continue;
      std::lock_guard<std::mutex> cl(c->m);
      c->stop = true;
      c->cv.notify_all();
    }
  }

private:
  static std::string wrap(const std::string &topic, const std::string &data) {
    return "{\"topic\":\"" + topic + "\",\"data\":" + data + "}";
  }
  std::mutex _m;
  std::map<std::string, std::string> _kept;
  std::vector<std::shared_ptr<Client>> _clients;
};

}  // namespace kp
