// SPDX-License-Identifier: GPL-2.0-only
// Test-only replacement for device.cpp. Never link it into the app.
// TX20_TEST=stdin accepts test_pack's raw output at the 40 MS/s bank cadence.
// Other cases exercise zero IQ, an overfull queue, or a failed device open.
#include "input.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>

int tx20_stream(int ch, const std::atomic<bool>& stop,
                const std::function<bool(const uint8_t*, uint64_t)>& bank) {
  const auto* name=std::getenv("TX20_TEST");
  if(!name || ch<120 || ch>190)return 2;
  const std::string_view mode(name);
  if(mode!="stdin" && mode!="zero" && mode!="flood")return 2;
  using namespace std::chrono;
  std::array<uint8_t,8192*8> raw{};
  const bool gap=std::getenv("TX20_TEST_GAP")!=nullptr;
  auto start=steady_clock::now();
  for(uint64_t n=0;!stop.load();++n) {
    if(mode=="stdin") {
      auto len=std::fread(raw.data(),1,raw.size(),stdin);
      if(std::ferror(stdin))return 2;
      if(len==0)break;
      std::fill(raw.begin()+len,raw.end(),0);
    }
    if(!n)start=steady_clock::now();
    if(mode!="flood")std::this_thread::sleep_until(start+nanoseconds(204800*n));
    if(!bank(raw.data(),n+(gap && n>=4096)))break;
  }
  return 0;
}

int tx20_check(bool) { return 2; }
