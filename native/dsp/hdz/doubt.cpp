#include "doubt.h"

#include <algorithm>
#include <cmath>

#include "frontend.h"

namespace hdz {

void add_doubts(const float *z, int n, float k, float u, uint8_t *c) {
  const float ks = 4 * u, kl = 2 * u;
  for (int i = 0; i < n; i++) {
    const float ar = std::abs(z[2 * i] * k), ai = std::abs(z[2 * i + 1] * k);
    const bool s = std::min(ar, ai) * ks < kDoubtT;  // the less sure sign bit's t ...
    const bool l = std::min(std::abs(ar - 0.67f), std::abs(ai - 0.67f)) * kl < kDoubtT;  // ... and level bit's
    const uint8_t f = uint8_t(s * kSignDoubt | l * kLevelDoubt);
    c[n - 1 - i] |= uint8_t(f | f << 2);  // (the carrier's are where the symbol's are)
  }
}

namespace {

constexpr int NB = EqIn::NB, HALF = NB / 2;  // the band's carriers, and its centre carrier's (the upper half's first)

// The running mean of each carrier's squared error to the nearest point over the symbol's mean (inv_mean: 1 over
// it), towards this picture symbol's where the carrier has a cell (cell: 0 / 1). No branches.
void measure(const float *z, const float *scale, const uint8_t *cell, float inv_mean, float *rel) {
  for (int half = 0; half < 2; half++) {
    const float k = scale[half];
    for (int i = half ? HALF : 0; i < (half ? NB : HALF); i++) {
      const float ar = std::abs(z[2 * i] * k), ai = std::abs(z[2 * i + 1] * k);
      const float er = ar - (ar > 0.67f ? 0.894f : 0.447f), ei = ai - (ai > 0.67f ? 0.894f : 0.447f);
      rel[i] += cell[i] ? kCarrierRate * ((er * er + ei * ei) * inv_mean - rel[i]) : 0.0f;
    }
  }
}

}  // namespace

// On a carrier that runs worse than its symbols s2 is that many times larger. Which carriers those are is looked at
// every kCarrierEvery-th picture symbol (measure); they are few (those at the adapter's centre, one in a fade), so their
// cells' doubts are worked out again one by one.
void CarrierNoise::add_doubts(const float *z, const float *scale, const uint8_t *cell, float inv_mean, float u,
                              uint8_t *c) {
  if (tick_++ % kCarrierEvery == 0) {
    if (err_.empty()) err_.assign(NB, 1.0f), worse_.reserve(NB), worse_w_.reserve(NB);  // every carrier as its symbols
    measure(z, scale, cell, inv_mean, err_.data());
    worse_.clear(), worse_w_.clear();
    for (int i = 0; i < NB; i++)
      if (err_[i] > kCarrierWorse) worse_.push_back(uint16_t(i)), worse_w_.push_back(1 / err_[i]);
  }
  for (size_t n = 0; n < worse_.size(); n++) {
    const int i = worse_[n];
    const float k = scale[i >= HALF], ar = std::abs(z[2 * i] * k), ai = std::abs(z[2 * i + 1] * k), w = worse_w_[n];
    const bool s = std::min(ar, ai) * (4 * u) * w < kDoubtT;
    const bool l = std::min(std::abs(ar - 0.67f), std::abs(ai - 0.67f)) * (2 * u) * w < kDoubtT;
    c[NB - 1 - i] |= uint8_t(s * kSignDoubtCarrier | l * kLevelDoubtCarrier);
  }
}

void CarrierNoise::add_doubts_from_band(const float *band0, const float *band1, const float *g0r, const float *g0i,
                                        const float *g1r, const float *g1i, const float *agree, const float *scale,
                                        const uint8_t *cell, float inv_mean, float u, uint8_t *c) {
  const auto eq_at = [&](int i, float &re, float &im) {
    const float ar = band0[2 * i], ai = band0[2 * i + 1];
    re = ar * g0r[i] - ai * g0i[i];
    im = ar * g0i[i] + ai * g0r[i];
    if (band1) {
      const float sg = agree[i >= HALF];
      const float br = band1[2 * i], bi = band1[2 * i + 1];
      re += sg * (br * g1r[i] - bi * g1i[i]);
      im += sg * (br * g1i[i] + bi * g1r[i]);
    }
  };
  if (tick_++ % kCarrierEvery == 0) {
    if (err_.empty()) err_.assign(NB, 1.0f), worse_.reserve(NB), worse_w_.reserve(NB);
    for (int half = 0; half < 2; half++) {
      const float k = scale[half];
      for (int i = half ? HALF : 0; i < (half ? NB : HALF); i++) {
        if (!cell[i]) continue;
        float re, im;
        eq_at(i, re, im);
        const float ar = std::abs(re * k), ai = std::abs(im * k);
        const float er = ar - (ar > 0.67f ? 0.894f : 0.447f), ei = ai - (ai > 0.67f ? 0.894f : 0.447f);
        err_[i] += kCarrierRate * ((er * er + ei * ei) * inv_mean - err_[i]);
      }
    }
    worse_.clear(), worse_w_.clear();
    for (int i = 0; i < NB; i++)
      if (err_[i] > kCarrierWorse) worse_.push_back(uint16_t(i)), worse_w_.push_back(1 / err_[i]);
  }
  for (size_t n = 0; n < worse_.size(); n++) {
    const int i = worse_[n];
    float re, im;
    eq_at(i, re, im);
    const float k = scale[i >= HALF], ar = std::abs(re * k), ai = std::abs(im * k), w = worse_w_[n];
    const bool s = std::min(ar, ai) * (4 * u) * w < kDoubtT;
    const bool l = std::min(std::abs(ar - 0.67f), std::abs(ai - 0.67f)) * (2 * u) * w < kDoubtT;
    c[NB - 1 - i] |= uint8_t(s * kSignDoubtCarrier | l * kLevelDoubtCarrier);
  }
}

}  // namespace hdz
