// One stretch of 40 MS/s samples (int16 I, Q) of each antenna (b: null with one), of several that follow on from each other.
#pragma once
#include <cstddef>
#include <cstdint>

namespace hdz {
struct IqPart {
  const int16_t *a, *b;
  size_t pairs;
};
}  // namespace hdz
