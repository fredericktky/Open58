#include "stream_out.h"

#include <cstdlib>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace kp {

// These characters only: the address becomes part of a command line.
bool valid_rtmp_url(const std::string &u) {
  const size_t n = u.compare(0, 7, "rtmp://") == 0 ? 7 : u.compare(0, 8, "rtmps://") == 0 ? 8 : 0;
  if (!n || u.size() <= n || u.size() > 500) return false;
  for (char c : u)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string("._:/?=&%+~-").find(c) != std::string::npos))
      return false;
  return true;
}

#ifdef _WIN32
fs::path find_ffmpeg() {
  wchar_t self[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  std::error_code ec;
  const fs::path beside = fs::path(self).parent_path() / "ffmpeg.exe";
  if (fs::is_regular_file(beside, ec)) return beside;
  const wchar_t *path = _wgetenv(L"PATH");
  std::wstring p = path ? path : L"";
  for (size_t a = 0; a <= p.size();) {
    size_t b = p.find(L';', a);
    if (b == std::wstring::npos) b = p.size();
    std::wstring d = p.substr(a, b - a);
    if (d.size() > 1 && d.front() == L'"' && d.back() == L'"') d = d.substr(1, d.size() - 2);
    if (!d.empty() && fs::path(d).is_absolute() && fs::is_regular_file(fs::path(d) / "ffmpeg.exe", ec)) return fs::path(d) / "ffmpeg.exe";
    a = b + 1;
  }
  return {};
}

struct StreamOut::Impl {
  HANDLE in = nullptr, err = nullptr, proc = nullptr;
  std::thread reader;
  std::mutex m;
  std::string words, url;
};

StreamOut::StreamOut() : _i(std::make_unique<Impl>()) {}
StreamOut::~StreamOut() { stop(); }

bool StreamOut::start(const std::string &url, std::string &err) {
  if (_i->proc) return err = "already streaming", false;
  if (!valid_rtmp_url(url)) return err = "the address must start with rtmp:// or rtmps://", false;
  const fs::path exe = find_ffmpeg();
  if (exe.empty()) return err = "ffmpeg is not installed. In a terminal: winget install Gyan.FFmpeg", false;
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE in_r = nullptr, in_w = nullptr, er_r = nullptr, er_w = nullptr;
  if (!CreatePipe(&in_r, &in_w, &sa, 1 << 20) || !CreatePipe(&er_r, &er_w, &sa, 0)) return err = "no pipe", false;
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(er_r, HANDLE_FLAG_INHERIT, 0);
  std::wstring cmd = L"\"" + exe.wstring() +
                     L"\" -hide_banner -loglevel warning -fflags +genpts -i pipe:0 -f lavfi -i anullsrc=r=44100:cl=stereo"
                     L" -map 0:v:0 -map 1:a:0 -c:v copy -c:a aac -b:a 128k -shortest -f flv " +
                     std::wstring(url.begin(), url.end());
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r;
  si.hStdOutput = er_w;
  si.hStdError = er_w;
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi);
  CloseHandle(in_r);
  CloseHandle(er_w);
  if (!ok) {
    CloseHandle(in_w);
    CloseHandle(er_r);
    return err = "ffmpeg did not start", false;
  }
  CloseHandle(pi.hThread);
  _i->in = in_w;
  _i->err = er_r;
  _i->proc = pi.hProcess;
  _i->url = url;
  _i->reader = std::thread([this] {
    char b[512];
    DWORD n = 0;
    while (ReadFile(_i->err, b, sizeof b, &n, nullptr) && n) {
      std::lock_guard<std::mutex> l(_i->m);
      _i->words.append(b, n);
      if (_i->words.size() > 4000) _i->words.erase(0, _i->words.size() - 2000);
    }
  });
  return true;
}

bool StreamOut::write(const std::string &data) {
  size_t off = 0;
  while (off < data.size()) {
    DWORD n = 0;
    if (!_i->in || !WriteFile(_i->in, data.data() + off, static_cast<DWORD>(data.size() - off), &n, nullptr) || !n) return false;
    off += n;
  }
  return true;
}

std::string StreamOut::last_words() {
  std::lock_guard<std::mutex> l(_i->m);
  std::string w = _i->words;
  for (size_t p; !_i->url.empty() && (p = w.find(_i->url)) != std::string::npos;) w.replace(p, _i->url.size(), "(address)");
  const size_t slash = _i->url.rfind('/');  // the key on its own
  const std::string key = slash == std::string::npos ? "" : _i->url.substr(slash + 1);
  for (size_t p; key.size() > 3 && (p = w.find(key)) != std::string::npos;) w.replace(p, key.size(), "(key)");
  while (!w.empty() && (w.back() == '\n' || w.back() == '\r')) w.pop_back();
  const size_t nl = w.rfind('\n');
  return nl == std::string::npos ? w : w.substr(nl + 1);
}

void StreamOut::stop() {
  if (_i->in) CloseHandle(_i->in);  // the end of its input: it closes the stream itself
  _i->in = nullptr;
  if (_i->proc) {
    if (WaitForSingleObject(_i->proc, 4000) == WAIT_TIMEOUT) TerminateProcess(_i->proc, 1);
    CloseHandle(_i->proc);
  }
  _i->proc = nullptr;
  if (_i->reader.joinable()) _i->reader.join();
  if (_i->err) CloseHandle(_i->err);
  _i->err = nullptr;
}
#else
fs::path find_ffmpeg() { return {}; }
struct StreamOut::Impl {};
StreamOut::StreamOut() = default;
StreamOut::~StreamOut() = default;
bool StreamOut::start(const std::string &, std::string &err) { return err = "streaming needs Windows", false; }
bool StreamOut::write(const std::string &) { return false; }
std::string StreamOut::last_words() { return {}; }
void StreamOut::stop() {}
#endif

}  // namespace kp
