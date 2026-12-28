// The connection to a RotorHazard timer: its Socket.IO events are put on the race bus as "rh:EVENT", and the pages'
// requests go back to it. The host makes the connection, not the page: RotorHazard refuses pages from another address.
#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "../tools/ws_server.h"
#include "race_bus.h"

namespace kp {

class RhClient {
public:
  explicit RhClient(RaceBus &bus) : _bus(bus) {}
  ~RhClient() { close(); }

  void connect(const std::string &host, int port, const std::string &user, const std::string &password);
  void close();
  bool emit(int id, const std::string &json_array);  // id < 0: no answer wanted
  // One of the pages' lines: "rhconnect HOST PORT USER PASSWORD" (each URL-encoded, "-": none), "rhclose", "rhemit ID [..]"
  bool command(const std::string &line);

private:
  void run(std::string host, int port, std::string user, std::string password);
  void state(const char *s, const std::string &host, int port, const std::string &text = {});
  bool send_text(const std::string &t);
  void drop();

  RaceBus &_bus;
  std::mutex _api;  // connect / close, one at a time
  std::thread _th;
  std::mutex _m;
  std::condition_variable _cv;
  bool _quit = false;
  ws::Socket _s = ws::kInvalidSocket;
  std::atomic<bool> _up{false};
};

}  // namespace kp
