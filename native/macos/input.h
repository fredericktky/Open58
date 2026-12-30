// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <functional>
#include <cstdint>
int tx20_stream(int ch, const std::atomic<bool>& stop, const std::function<bool(const uint8_t*, uint64_t)>& bank);

int tx20_check(bool switchMode);
