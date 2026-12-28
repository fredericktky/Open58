#include "rec_store.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <sstream>

#include "json_check.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#endif

namespace fs = std::filesystem;

namespace kp {
namespace {
constexpr int64_t kMinFreeStart = 1000LL << 20;  // no new recording under 1 GB free
constexpr int64_t kMinFree = 400LL << 20;        // recordings are closed under 400 MB

std::string read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream o;
  if (in) o << in.rdbuf();
  return o.str();
}
}  // namespace

std::string json_quote(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (static_cast<unsigned char>(c) < 0x20) continue;
    if (c == '"' || c == '\\') o += '\\';
    o += c;
  }
  return o + "\"";
}

std::string file_safe(const std::string &name) {
  std::string o;
  for (char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    if (ok) o += c;
    else if (!o.empty() && o.back() != '-') o += '-';
    if (o.size() >= 40) break;
  }
  while (!o.empty() && o.back() == '-') o.pop_back();
  return o;
}

bool valid_rec_id(const std::string &id) {
  if (id.size() < 17 || id.size() > 80) return false;
  static const char pat[] = "dddd-dd-dd_dddddd";
  for (size_t i = 0; i < 17; i++) {
    if (pat[i] == 'd' ? !(id[i] >= '0' && id[i] <= '9') : id[i] != pat[i]) return false;
  }
  return id.size() == 17 || (id[17] == '_' && std::all_of(id.begin() + 18, id.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
         }));
}

bool valid_rec_file(const std::string &f) {
  if (f.empty() || f.size() > 80 || f[0] == '.' || f.find("..") != std::string::npos) return false;
  return std::all_of(f.begin(), f.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
  });
}

fs::path default_rec_dir() {
#ifdef _WIN32
  PWSTR p = nullptr;
  fs::path out;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &p)) && p) out = fs::path(p) / "Open58";
  CoTaskMemFree(p);
  if (!out.empty()) return out;
#endif
  return fs::current_path() / "recordings";
}

bool write_file_atomic(const fs::path &p, const std::string &data) {
  fs::path tmp = p;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << data;
    out.flush();
    if (!out) return false;
  }
  std::error_code ec;
  fs::rename(tmp, p, ec);
  return !ec;
}

RecStore::~RecStore() {
  stop("");
  {
    std::lock_guard<std::mutex> l(_m);
    _quit = true;
  }
  _cv.notify_all();
  if (_disk.joinable()) _disk.join();
}

int64_t RecStore::free_bytes() const {
  std::error_code ec;
  fs::path p = _dir;
  while (!fs::exists(p, ec) && p.has_parent_path() && p != p.parent_path()) p = p.parent_path();
  const auto s = fs::space(p, ec);
  return ec ? -1 : static_cast<int64_t>(s.available);
}

fs::path RecStore::file_path(const std::string &id, const std::string &file) const {
  if (!valid_rec_id(id) || !valid_rec_file(file)) return {};
  return _dir / id / file;
}

RecStore::Result RecStore::start(const std::string &title, const std::vector<FeedReq> &feeds, double quality,
                                 const std::string &race) {
  if (feeds.empty()) return {false, "no feed to record"};
  if (!race.empty() && !JsonCheck::valid(race)) return {false, "the race data is not JSON"};
  const int64_t room = free_bytes();
  if (room >= 0 && room < kMinFreeStart) return {false, "less than 1 GB free on the disk"};
  std::lock_guard<std::mutex> l(_m);
  uint32_t mask = 0;
  for (const FeedReq &f : feeds) {
    if (f.slot < 0 || f.slot >= 32) return {false, "bad feed"};
    if ((_slots.load() | mask) >> f.slot & 1u)
      return {false, "feed " + std::to_string(f.slot + 1) + " is already being recorded"};
    mask |= 1u << f.slot;
  }
  auto s = std::make_shared<Session>();
  s->t0_us = steady_us();
  s->t0_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                 .count();
  const std::string safe = file_safe(title);
  std::error_code ec;
  for (int sec = 0; sec < 5; sec++) {  // two started in the same second: the next free name
    const std::time_t now = static_cast<std::time_t>(s->t0_ms / 1000 + sec);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H%M%S", &tm);
    s->id = stamp + (safe.empty() ? "" : "_" + safe);
    s->dir = _dir / s->id;
    if (!fs::exists(s->dir, ec)) break;
  }
  if (!fs::create_directories(s->dir, ec) || ec) return {false, "cannot create the recordings folder"};
  if (!race.empty()) write_file_atomic(s->dir / "race.json", race);
  for (const FeedReq &r : feeds) {
    auto f = std::make_shared<Feed>();
    f->slot = r.slot;
    f->name = r.name;
    const std::string n = "feed" + std::to_string(r.slot + 1), nm = file_safe(r.name);
    f->file = n + (nm.empty() ? "" : "_" + nm) + ".mp4";
    f->osd_file = n + ".osd.jsonl";
    f->osd_path = s->dir / f->osd_file;
    f->rec = std::make_unique<VideoRecorder>(s->dir / f->file, s->t0_us, quality);
    s->feeds.push_back(std::move(f));
  }
  write_file_atomic(s->dir / "video.json", video_json(*s, false));
  _active.push_back(s);
  _error.clear();
  _slots.fetch_or(mask, std::memory_order_release);
  if (!_disk.joinable()) _disk = std::thread([this] { watch_disk(); });
  return {true, s->id, s->t0_ms};
}

void RecStore::close_session(const std::shared_ptr<Session> &s) {
  const int64_t end = steady_us();
  std::vector<std::thread> th;  // side by side: each file takes a moment to close
  for (auto &f : s->feeds) th.emplace_back([&f, end] { f->rec->finish(end); });
  for (auto &t : th) t.join();
  for (auto &f : s->feeds) {
    std::lock_guard<std::mutex> l(f->m);
    f->osd.close();
  }
  write_file_atomic(s->dir / "video.json", video_json(*s, true));
}

bool RecStore::stop(const std::string &id) {
  std::vector<std::shared_ptr<Session>> out;
  {
    std::lock_guard<std::mutex> l(_m);
    for (auto it = _active.begin(); it != _active.end();) {
      if (!id.empty() && (*it)->id != id) {
        ++it;
        continue;
      }
      for (const auto &f : (*it)->feeds) _slots.fetch_and(~(1u << f->slot), std::memory_order_release);
      out.push_back(*it);
      it = _active.erase(it);
    }
  }
  for (const auto &s : out) close_session(s);
  return !out.empty();
}

std::shared_ptr<RecStore::Feed> RecStore::feed(int slot, int64_t *t0_us) const {
  std::lock_guard<std::mutex> l(_m);
  for (const auto &s : _active)
    for (const auto &f : s->feeds)
      if (f->slot == slot) {
        if (t0_us) *t0_us = s->t0_us;
        return f;
      }
  return nullptr;
}

void RecStore::frame(int slot, std::shared_ptr<const void> keep, const uint8_t *rgbx, int w, int h) {
  if (auto f = feed(slot)) f->rec->push(std::move(keep), rgbx, w, h, steady_us());
}

void RecStore::osd(int slot, const std::string &json) {
  int64_t t0 = 0;
  auto f = feed(slot, &t0);
  if (!f) return;
  std::lock_guard<std::mutex> l(f->m);
  if (json == f->last_osd) return;
  if (!f->osd.is_open()) f->osd.open(f->osd_path, std::ios::binary | std::ios::app);
  f->last_osd = json;
  f->osd << "{\"t\":" << (steady_us() - t0) / 1000 << ",\"osd\":" << json << "}\n";
  f->osd.flush();
}

void RecStore::aspect(int slot, bool wide) {
  if (auto f = feed(slot)) f->wide = wide;
}

std::string RecStore::video_json(const Session &s, bool complete) const {
  std::string o = "{\"id\":" + json_quote(s.id) + ",\"t0\":" + std::to_string(s.t0_ms) +
                  ",\"complete\":" + (complete ? "true" : "false") + ",\"feeds\":[";
  for (size_t i = 0; i < s.feeds.size(); i++) {
    const Feed &f = *s.feeds[i];
    const RecStats st = f.rec->stats();
    o += std::string(i ? "," : "") + "{\"slot\":" + std::to_string(f.slot) + ",\"name\":" + json_quote(f.name) +
         ",\"file\":" + json_quote(f.file) + ",\"osd\":" + json_quote(f.osd_file) +
         ",\"w\":" + std::to_string(st.width) + ",\"h\":" + std::to_string(st.height) +
         ",\"fps\":" + std::to_string(st.fps) + ",\"wide\":" + (f.wide ? "true" : "false") +
         ",\"frames\":" + std::to_string(st.frames) + ",\"dropped\":" + std::to_string(st.dropped) +
         ",\"first_ms\":" + std::to_string(st.first_ms) + ",\"dur_ms\":" + std::to_string(st.duration_ms) +
         ",\"error\":" + json_quote(st.error) + ",\"parts\":[";
    for (size_t k = 0; k < st.parts.size(); k++)
      o += std::string(k ? "," : "") + "{\"file\":" + json_quote(st.parts[k].file) + ",\"from_ms\":" + std::to_string(st.parts[k].from_ms) + "}";
    o += "]}";
  }
  return o + "]}";
}

std::string RecStore::active_json() {
  const int64_t room = free_bytes();
  std::lock_guard<std::mutex> l(_m);
  std::string o = "{\"free\":" + std::to_string(room) + ",\"dir\":" + json_quote([&] {
                    const auto u = _dir.u8string();
                    return std::string(u.begin(), u.end());
                  }()) + ",\"error\":" + json_quote(_error) + ",\"active\":[";
  for (size_t i = 0; i < _active.size(); i++) o += (i ? "," : "") + video_json(*_active[i], false);
  return o + "]}";
}

std::string RecStore::list_json() {
  std::vector<std::string> ids;
  std::error_code ec;
  for (const auto &e : fs::directory_iterator(_dir, ec)) {
    const auto u = e.path().filename().u8string();
    const std::string id(u.begin(), u.end());
    if (valid_rec_id(id) && e.is_directory(ec)) ids.push_back(id);
  }
  std::sort(ids.rbegin(), ids.rend());
  std::string o = "[";
  for (const std::string &id : ids) {
    const std::string video = read_file(_dir / id / "video.json");
    if (!JsonCheck::valid(video)) continue;  // not one of ours, or lost
    const std::string race = read_file(_dir / id / "race.json");
    uint64_t bytes = 0;
    for (const auto &e : fs::directory_iterator(_dir / id, ec)) {
      std::error_code e2;
      const auto n = e.file_size(e2);
      if (!e2) bytes += n;
    }
    o += (o.size() > 1 ? "," : "") + ("{\"id\":" + json_quote(id)) + ",\"bytes\":" + std::to_string(bytes) +
         ",\"video\":" + video + ",\"race\":" + (JsonCheck::valid(race) ? race : "null") + "}";
  }
  return o + "]";
}

bool RecStore::set_race(const std::string &id, const std::string &json, std::string &err) {
  const fs::path p = file_path(id, "race.json");
  std::error_code ec;
  if (p.empty() || !fs::is_directory(p.parent_path(), ec)) return err = "no such recording", false;
  if (!JsonCheck::valid(json)) return err = "not JSON", false;
  std::lock_guard<std::mutex> l(_m);  // (one writer at a time: the same .tmp)
  if (!write_file_atomic(p, json)) return err = "cannot write to the disk", false;
  return true;
}

bool RecStore::remove(const std::string &id, std::string &err) {
  if (!valid_rec_id(id)) return err = "no such recording", false;
  {
    std::lock_guard<std::mutex> l(_m);
    for (const auto &s : _active)
      if (s->id == id) return err = "still recording", false;
  }
  std::error_code ec;
  const fs::path p = fs::absolute(_dir / id, ec);
  if (!fs::is_directory(p, ec)) return err = "no such recording", false;
#ifdef _WIN32
  std::wstring from = p.wstring();
  std::replace(from.begin(), from.end(), L'/', L'\\');
  from.push_back(L'\0');  // the list's second terminator
  SHFILEOPSTRUCTW op{};
  op.wFunc = FO_DELETE;
  op.pFrom = from.c_str();
  // (where a drive has no Recycle Bin, FOF_WANTNUKEWARNING makes Windows ask before it deletes for good)
  op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_WANTNUKEWARNING;
  if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted) return err = "Windows could not delete it (is it open?)", false;
  return true;
#else
  err = "needs Windows";
  return false;
#endif
}

bool RecStore::reveal(const std::string &id) {
  std::error_code ec;
  fs::path p = _dir;
  if (!id.empty()) {
    if (!valid_rec_id(id)) return false;
    p /= id;
  }
  if (!fs::is_directory(p, ec)) return false;
#ifdef _WIN32
  return reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", p.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
#else
  return false;
#endif
}

void RecStore::watch_disk() {
  std::unique_lock<std::mutex> l(_m);
  while (!_quit) {
    _cv.wait_for(l, std::chrono::seconds(2));
    if (_quit || _active.empty()) continue;
    l.unlock();
    const int64_t room = free_bytes();
    const bool full = room >= 0 && room < kMinFree;
    if (full) stop("");
    l.lock();
    if (full) _error = "Recording stopped: the disk is almost full.";
  }
}

}  // namespace kp
