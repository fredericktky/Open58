// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
namespace wsdr {
struct Stream8822b {static constexpr size_t kBankSamples=8192,kBankBytes=kBankSamples*8;};
struct BankInfo {uint64_t seq=0; int igi=0;};
struct StreamStats {uint64_t banks=0,mid_drops=0,strays=0; unsigned depth=0;};
struct StreamCfg {
  struct { int rate_sel=1,igi=0x40; } la;
  int depth=768,pkt_timeout_ms=1200;
  const int *live_igi=nullptr;
  std::function<void(bool)> on_drop;
};
}
