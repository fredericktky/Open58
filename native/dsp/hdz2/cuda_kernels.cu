// NVIDIA CUDA kernels for fpvDROID's HDZero decoder (native/dsp/hdz2). The arithmetic is the CPU's, file by file:
//   1. h2_draw .. h2_pack       a picture's blocks: drawn as they came, judged by their neighbours, repaired, coloured
//                               (block_code.h, block_pixels.h, block_repair.h)
//   2. h2_sums .. h2_fir        40 MS/s samples -> the band's, with the adapter's DC filter undone (resample.cpp)
//   3. h2_fft .. h2_noise       symbols: their carriers, the channel, the cells and their doubts
//                               (symbol.cpp, channel.cpp, mrc.cpp, frontend.cpp, doubt.cpp)
// What decides (where the symbols are, what they are to the frames) stays on the CPU, in frontend.cpp's own code:
// cuda_frontend.cpp says how the two go together.
// Compiled to cuda_kernels_ptx.h by scripts/build-cuda-ptx.sh.
#include "cuda_device.h"

// =================================================================================================
// 1. THE PICTURE'S BLOCKS
// =================================================================================================
// Four blocks a unit: 0 and 1 luma (8 x 8), 2 Cb, 3 Cr (16 x 8, the colour at the luma's width). Three planes of 16-bit
// lines, a level in 1 / 16. Block n of the rows in hand: unit n / 4, its block n % 4.

struct H2Pic {
  int32_t w, units, rows;    // of the rows in hand (rows: how many)
  int32_t luma, chroma;      // cells a block
  uint32_t n_cells;
  int32_t unit0;             // the first row's first unit in the Hide's memory
  int32_t hide;
};
struct H2Count {
  uint32_t bad;
  uint32_t pad[3];
};

constexpr float LUMA_SCALE = 128.0f / 24576, CHROMA_SCALE = 127.0f / 1920;
constexpr int kHideFrames = 4, kHideRows = 10;
constexpr float kHideStep = 4, kHideFits = 3.2f, kHideTurned = 3.8f, kHideEven = 64;
constexpr float kHideGarbage = 0.8f, kHideWrong = 0.15f, kHideWorth = 12;
constexpr float kLogBefore = 3.8479969065549503f;  // log2(kHideBefore), 14.4

__device__ __forceinline__ uint32_t h2_add(uint32_t *p, uint32_t v) {
  uint32_t r;
  asm volatile("atom.global.add.u32 %0, [%1], %2;" : "=r"(r) : "l"(p), "r"(v) : "memory");
  return r;
}
__device__ __forceinline__ uint32_t h2_or(uint32_t *p, uint32_t v) {
  uint32_t r;
  asm volatile("atom.global.or.b32 %0, [%1], %2;" : "=r"(r) : "l"(p), "r"(v) : "memory");
  return r;
}
__device__ __forceinline__ float h2_exp2(float x) {  // (within 2e-7 of it)
  const float n = HDZ_FLOORF(x + 0.5f), f = (x - n) * 0.693147180559945f;
  const float e = 1 + f * (1 + f * (0.5f + f * (0.166666667f + f * (0.0416666667f + f * (0.00833333333f + f * 0.00138888889f)))));
  return e * hdz_u32_to_float(uint32_t(int(n) + 127) << 23);
}

// block_code.h block_bits: a block's stream bits; up 4: its doubts
__device__ __forceinline__ Bits128 h2_bits(const uint8_t *c, int n, int up) {
  uint64_t s = 0, m = 0;
  for (int i = 0; i < n; i++) {
    const uint32_t v = uint32_t(c[i]) >> up;
    s = s << 2 | uint64_t((v & 1) << 1 | (v >> 1 & 1)), m = m << 2 | uint64_t((v >> 2 & 1) << 1 | (v >> 3 & 1));
  }
  uint64_t hi = s << (64 - 2 * n), lo = 0;
  if (4 * n <= 64) hi |= m << (64 - 4 * n);
  else hi |= m >> (4 * n - 64), lo = m << (128 - 4 * n);
  return {hi, lo};
}

// block_repair.h Doubted: what the doubted bits would do, and the one that would do most
struct H2Doubted {
  Bits128 doubt;
  int on, from;
  int32_t all[4], most[4], bit[4];
  __device__ __forceinline__ void begin(const Bits128 &d, int with) {
    doubt = d, on = with, from = 0;
    for (int k = 0; k < 4; k++) all[k] = most[k] = bit[k] = 0;
  }
  __device__ __forceinline__ uint64_t word(int p) { return on ? (from = p, doubt.from(p)) : 0; }
  // k: the value's lane. (On a PC each value is told by itself, to lane 0: `value`; so it is here.)
  __device__ __forceinline__ void value(uint64_t d, int sb, int at, int w, int32_t step, int32_t v) {
    if (!on) return;
    const uint64_t m = (d << at) >> 1 >> (63 - w);
    const int32_t sign = int32_t(d >> (63 - sb) & 1) * 2 * (v < 0 ? -v : v);
    all[0] += sign + int32_t(m) * step;
    if (sign > most[0]) most[0] = sign, bit[0] = from + sb;
    if (m == 0) return;
    const int first = 31 - HDZ_CLZ(uint32_t(m));
    if (step << first > most[0]) most[0] = step << first, bit[0] = from + at + w - 1 - first;
  }
};
struct H2Damage {
  float expected;
  int worst;
};
__device__ __forceinline__ H2Damage h2_damage(const H2Doubted &d, int colour) {
  const float rms = (colour ? CHROMA_SCALE : LUMA_SCALE) / 8;
  const int H = colour ? 10 : 21;
  float sum = float(d.all[0]) * rms, worst = kHideWorth;
  int turn = -1;
  if (const float l = float(d.most[0]) * rms; l > worst) worst = l, turn = d.bit[0];
  for (int i = 0; i < H; i++) {
    if (!(d.doubt.hi >> (63 - i) & 1)) continue;
    const float l = colour ? K_CHROMA_HEADER[i] : K_LUMA_HEADER[i];
    sum += l;
    if (l > worst) worst = l, turn = i;
  }
  return {kHideWrong * sum, turn};
}

struct H2Zero {
  int32_t plus, minus;
};
__device__ __forceinline__ int32_t h2_value(uint64_t neg, int32_t mag, int32_t step, H2Zero z) {
  const int32_t v = mag ? mag * step : neg ? z.minus : z.plus;
  return neg ? -v : v;
}
__device__ __forceinline__ int h2_head(const Bits128 &x, int s, Lw lw, int32_t mean_step, int32_t step, H2Zero z, int32_t *out,
                                       H2Doubted &dmg) {
  const uint64_t d = dmg.word(0);
  out[0] = h2_value(uint64_t(x.at(s)), x.num(s + 4, lw.L), mean_step, {0, 0});
  dmg.value(d, s, s + 4, lw.L, mean_step, out[0]);
  for (int k = 0; k < 3; k++) {
    const int at = s + 4 + lw.L + k * lw.w;
    out[1 + k] = h2_value(uint64_t(x.at(s + 1 + k)), x.num(at, lw.w), step, z);
    dmg.value(d, s + 1 + k, at, lw.w, step, out[1 + k]);
  }
  return s + 4 + lw.L + 3 * lw.w;
}
__device__ __forceinline__ int h2_group(const Bits128 &x, int p, int32_t *out, int cnt, int a, int b, int32_t step, H2Zero z,
                                        H2Doubted &dmg) {
  if (a + b == 0) {
    for (int k = 0; k < cnt; k++) out[k] = 0;
    return p;
  }
  const uint64_t g = x.from(p), d = dmg.word(p);
  for (int k = 0, at = cnt; k < cnt; k++) {
    const int w = k < cnt / 2 ? a : b;
    out[k] = h2_value(g >> (63 - k) & 1, int32_t((g << at) >> 1 >> (63 - w)), step, z);
    dmg.value(d, k, at, w, step, out[k]);
    at += w;
  }
  return p + cnt + cnt / 2 * (a + b);
}
// A block's coefficients (block_code.h luma: 32, chroma: 16)
__device__ __forceinline__ void h2_coefficients(const Bits128 &x, int colour, int32_t *out, H2Doubted &dmg) {
  if (!colour) {
    constexpr int32_t LOW_1 = 256, LOW = 512, HIGH = 768;
    constexpr H2Zero Z1{LOW_1 * 3 / 2, LOW_1 * 2}, Z{LOW * 3 / 2, LOW * 2}, NONE{0, 0};
    const int w4 = x.num(6, 3), w12 = x.num(13, 3), w16 = x.num(16, 3), w24 = x.num(19, 2);
    const Ab w8 = K_CFIELD[x.num(9, 4)];
    int p = h2_head(x, 21, K_LUMA_TAB[x.num(0, 6)], 128 * 8, LOW_1 << 2, Z1, out, dmg);
    p = h2_group(x, p, out + 4, 4, w4, w4, LOW << 2, Z, dmg);
    p = h2_group(x, p, out + 8, 4, w8.a, w8.b, p > 64 ? LOW << 3 : LOW << 2, Z, dmg);
    p = h2_group(x, p, out + 12, 4, w12, w12, p > 64 ? LOW << 3 : LOW << 2, Z, dmg);
    p = h2_group(x, p, out + 16, 8, w16, w16, p > 64 ? HIGH << 2 : p > 48 ? HIGH << 1 : HIGH, NONE, dmg);
    h2_group(x, p, out + 24, 8, w24, w24, HIGH, NONE, dmg);
  } else {
    constexpr int32_t CLOW = 40;
    constexpr H2Zero CZ1{CLOW * 3 / 2, CLOW * 2}, CZ4{CLOW / 2, CLOW}, NONE{0, 0};
    const int code = x.num(0, 5), w4 = x.num(5, 3), w8 = x.num(8, 2);
    const int p = h2_head(x, 10, code ? K_LUMA_TAB[code] : Lw{0, 0}, 32 * 8, CLOW << 2, code ? CZ1 : NONE, out, dmg);
    const int q = h2_group(x, code ? p : 10, out + 4, 4, w4, w4, CLOW << 1, CZ4, dmg);
    h2_group(x, q, out + 8, 8, w8, w8, CLOW, NONE, dmg);
  }
}

// block_pixels.h idct: a block's coefficients to 8 lines of WD values, `stride` apart
template <int WD, int SENT, int DIAG, int VMAX>
__device__ __forceinline__ void h2_idct(const int32_t *coef, float scale, int16_t *o, int stride) {
  float c[SENT];
  for (int k = 0; k < SENT; k++) c[k] = float(coef[k]) * scale;
  for (int n = 0; n < WD; n++) {
    float sum[VMAX + 1];
#pragma unroll
    for (int v = 0; v <= VMAX; v++) {
      float s = 0;
#pragma unroll
      for (int u = 0; u <= DIAG - v; u++)
        if (zigzag_at(v, u) < SENT) s += (WD == 8 ? K_D[u][n] : K_D2[u][n]) * c[zigzag_at(v, u)];
      sum[v] = s;
    }
#pragma unroll
    for (int i = 0; i < 4; i++) {
      float even = 0, odd = 0;
#pragma unroll
      for (int v = 0; v <= VMAX; v++) (v % 2 ? odd : even) += sum[v] * K_D[v][i];
      constexpr float over = 1.5f * float(1 << 19);  // (the sum's low 16 bits: the number in 16ths, to the nearest)
      o[i * stride + n] = int16_t(hdz_float_to_u32(even + odd + over));
      o[(7 - i) * stride + n] = int16_t(hdz_float_to_u32(even - odd + over));
    }
  }
}
__device__ __forceinline__ void h2_draw_block(const Bits128 &x, int colour, int16_t *o, int stride) {
  int32_t coef[32];
  H2Doubted none;
  none.begin({0, 0}, 0);
  h2_coefficients(x, colour, coef, none);
  if (colour) h2_idct<16, 16, 5, 4>(coef, CHROMA_SCALE, o, stride);
  else h2_idct<8, 32, 7, 6>(coef, LUMA_SCALE, o, stride);
}

// Where block n is: its plane and first pixel, its cells in the stream and in the Hide's memory
struct H2Place {
  int r, u, b, colour, cells, plane, x;
  uint32_t at, kept;
  __device__ __forceinline__ H2Place(const H2Pic &p, int n) {
    const int unit = n >> 2;
    r = unit / p.units, u = unit - r * p.units, b = n & 3, colour = b >= 2;
    cells = colour ? p.chroma : p.luma, plane = b < 2 ? 0 : b - 1, x = 16 * u + (b == 1 ? 8 : 0);
    const uint32_t U = uint32_t(2 * (p.luma + p.chroma)), in = uint32_t(colour ? 2 * p.luma + (b - 2) * p.chroma : b * p.luma);
    at = uint32_t(unit) * U + in, kept = uint32_t(p.unit0 + unit) * U + in;
  }
  __device__ __forceinline__ int16_t *pixels(const H2Pic &p, int16_t *px) const {
    return px + size_t(plane * p.rows + r) * 8 * size_t(p.w) + x;
  }
};
__device__ __forceinline__ void h2_load(const H2Pic &p, const H2Place &q, const uint8_t *cells, uint8_t *c, int &any, int &all) {
  uint32_t o = 0, a = 0xf0;
  for (int i = 0; i < q.cells; i++) {
    c[i] = q.at + uint32_t(i) < p.n_cells ? cells[q.at + uint32_t(i)] : uint8_t(0xf0);  // (never came: doubted most)
    o |= c[i], a &= c[i];
  }
  any = (o & 0xf0) != 0, all = a == 0xf0;
}

// Grid (blocks / 128), block 128: every block drawn as it came. With a Hide those without a doubt are shown so; look[n]:
// 1 those that have one, 2 those with every doubt.
extern "C" __global__ void h2_draw(H2Pic p, const uint8_t *__restrict__ cells, int16_t *__restrict__ px, uint8_t *__restrict__ age,
                                   uint8_t *__restrict__ shown, uint8_t *__restrict__ look) {
  const int n = int(HDZ_BID_X() * 128 + HDZ_TID_X());
  if (n >= 4 * p.units * p.rows) return;
  const H2Place q(p, n);
  uint8_t c[24];
  int any, all;
  h2_load(p, q, cells, c, any, all);
  h2_draw_block(h2_bits(c, q.cells, 0), q.colour, q.pixels(p, px), p.w);
  if (!p.hide) return;
  look[n] = uint8_t(any ? all ? 2 : 1 : 0);
  if (any) return;
  age[4 * p.unit0 + n] = 0;
  for (int i = 0; i < q.cells; i++) shown[q.kept + uint32_t(i)] = c[i];
}

// block_repair.h Around
struct H2Around {
  const int16_t *left, *right, *above, *below;
  int stride, wd;
  float there[4], usual[4];
  int32_t steps[4];
  __device__ __forceinline__ static int32_t apart(int a, int b) { return a < b ? b - a : a - b; }
  __device__ __forceinline__ H2Around(const H2Pic &p, const H2Place &q, const int16_t *px) {
    wd = q.colour ? 16 : 8, stride = p.w;
    const int s = stride, l = q.x > 0, r = q.x + wd < 16 * p.units, in = q.r % kHideRows;
    const int a = in > 0, b = in < kHideRows - 1 && q.r + 1 < p.rows;
    left = px - l, right = px + wd - 1 + r, above = a ? px - s : px, below = b ? px + 8 * s : px + 7 * s;
    there[0] = float(l), there[1] = float(r), there[2] = float(a), there[3] = float(b);
    int32_t on[4] = {0, 0, 0, 0};
    for (int k = 0; k < 4; k++) steps[k] = 0;
    for (int i = 0; i < 8; i++) {
      const int16_t *const e = px + i * s;
      if (l) on[0] += apart(e[-2], e[-1]), steps[0] += apart(e[-1], e[0]);
      if (r) on[1] += apart(e[wd], e[wd + 1]), steps[1] += apart(e[wd - 1], e[wd]);
    }
    for (int i = 0; i < wd; i++) {
      if (a) on[2] += apart(above[i], above[i - s]), steps[2] += apart(px[i], above[i]);
      if (b) on[3] += apart(below[i], below[i + s]), steps[3] += apart(px[7 * s + i], below[i]);
    }
    for (int k = 0; k < 4; k++) usual[k] = kHideStep * 16 * float(k < 2 ? 8 : wd) + float(on[k]);
  }
  __device__ __forceinline__ float misfit(const int32_t *st) const {
    float f = 1;
    for (int k = 0; k < 4; k++) f *= 1 + float(st[k]) * (there[k] / usual[k]);
    return f;
  }
  __device__ __forceinline__ bool fits() const {
    float most = 1;
    for (int k = 0; k < 4; k++) most *= 1 + there[k] * (kHideFits - 1);
    return misfit(steps) <= most;
  }
  __device__ __forceinline__ float misfit_as(const int16_t *as) const {
    int32_t st[4] = {0, 0, 0, 0};
    for (int i = 0; i < 8; i++)
      st[0] += apart(as[i * wd], left[i * stride]), st[1] += apart(as[i * wd + wd - 1], right[i * stride]);
    for (int i = 0; i < wd; i++) st[2] += apart(as[i], above[i]), st[3] += apart(as[7 * wd + i], below[i]);
    return misfit(st);
  }
};

// Grid (blocks / 128), block 128: of the doubted blocks those that fit as they came are shown so; misfits[r]: the others
extern "C" __global__ void h2_fit(H2Pic p, const uint8_t *__restrict__ cells, const int16_t *__restrict__ px,
                                  uint8_t *__restrict__ age, uint8_t *__restrict__ shown, uint8_t *__restrict__ look,
                                  uint32_t *__restrict__ misfits) {
  const int n = int(HDZ_BID_X() * 128 + HDZ_TID_X());
  if (n >= 4 * p.units * p.rows || !look[n]) return;
  const H2Place q(p, n);
  if (look[n] == 2 || !H2Around(p, q, q.pixels(p, const_cast<int16_t *>(px))).fits()) {
    h2_add(misfits + q.r, 1);
    return;
  }
  uint8_t c[24];
  int any, all;
  h2_load(p, q, cells, c, any, all);
  look[n] = 0, age[4 * p.unit0 + n] = 0;
  for (int i = 0; i < q.cells; i++) shown[q.kept + uint32_t(i)] = c[i];
}

// Grid (blocks / 64), block 64: those left judged (block_repair.h Plane::judge, look_closer, Kept::show). look[n] is
// then 1 for those shown otherwise than they came: to be drawn from `shown` (h2_redraw), once every row is judged.
extern "C" __global__ void h2_judge(H2Pic p, const uint8_t *__restrict__ cells, const int16_t *__restrict__ px,
                                    uint8_t *__restrict__ age, uint8_t *__restrict__ shown, uint8_t *__restrict__ look,
                                    const uint32_t *__restrict__ misfits, H2Count *__restrict__ count) {
  const int n = int(HDZ_BID_X() * 64 + HDZ_TID_X());
  if (n >= 4 * p.units * p.rows || !look[n]) return;
  const H2Place q(p, n);
  uint8_t c[24], was[24];
  int any, all;
  h2_load(p, q, cells, c, any, all);
  uint8_t &a = age[4 * p.unit0 + n];
  bool before = true;
  int turn = -1;
  const bool garbage = float(misfits[q.r]) > kHideGarbage * float(4 * p.units);
  if (!garbage && look[n] != 2) {
    const H2Around around(p, q, q.pixels(p, const_cast<int16_t *>(px)));
    const int wd = q.colour ? 16 : 8;
    const Bits128 x = h2_bits(c, q.cells, 0);
    H2Doubted doubted;
    doubted.begin(h2_bits(c, q.cells, 4), 1);
    int32_t coef[32];
    h2_coefficients(x, q.colour, coef, doubted);
    const H2Damage d = h2_damage(doubted, q.colour);
    before = false;
    float least = around.misfit(around.steps);
    int16_t as[8 * 16];
    if (d.worst >= 0 && d.expected <= 2 * kHideEven) {
      Bits128 y = x;
      if (d.worst < 64) y.hi ^= 1ull << (63 - d.worst);
      else y.lo ^= 1ull << (127 - d.worst);
      h2_draw_block(y, q.colour, as, wd);
      if (const float f = kHideTurned * around.misfit_as(as); f < least) least = f, turn = d.worst;
    }
    if (d.expected > 0 && a != 255) {
      for (int i = 0; i < q.cells; i++) was[i] = shown[q.kept + uint32_t(i)];
      h2_draw_block(h2_bits(was, q.cells, 0), q.colour, as, wd);
      const float by = 1 - hdz_fminf(d.expected / kHideEven, 2.0f);
      before = h2_exp2(kLogBefore * by) * around.misfit_as(as) < least;
    }
  }
  if (before || turn >= 0) h2_add(&count->bad, 1);
  if (before && a < kHideFrames) {
    a++, look[n] = 1;
    return;
  }
  if (turn >= 0) {
    const int level = turn >= 2 * q.cells, i = turn - level * 2 * q.cells;
    c[i / 2] ^= uint8_t(1 << (2 * level + i % 2));
  }
  for (int i = 0; i < q.cells; i++) shown[q.kept + uint32_t(i)] = c[i];
  a = 0, look[n] = uint8_t(turn >= 0);
}

extern "C" __global__ void h2_redraw(H2Pic p, int16_t *__restrict__ px, const uint8_t *__restrict__ shown,
                                     const uint8_t *__restrict__ look) {
  const int n = int(HDZ_BID_X() * 128 + HDZ_TID_X());
  if (n >= 4 * p.units * p.rows || !look[n]) return;
  const H2Place q(p, n);
  uint8_t c[24];
  for (int i = 0; i < q.cells; i++) c[i] = shown[q.kept + uint32_t(i)];
  h2_draw_block(h2_bits(c, q.cells, 0), q.colour, q.pixels(p, px), p.w);
}

// Grid (pixels / 256), block 256: the planes to R, G, B, 255 (block_pixels.h colour_line)
extern "C" __global__ void h2_colour(H2Pic p, const int16_t *__restrict__ px, uint32_t *__restrict__ rgbx) {
  const size_t i = size_t(HDZ_BID_X()) * 256 + HDZ_TID_X(), n = size_t(p.w) * 8 * size_t(p.rows);
  if (i >= n) return;
  const float L = float(px[i]) * (1.0f / 16) + 128, b = float(px[n + i]) * (1.0f / 16), r = float(px[2 * n + i]) * (1.0f / 16);
  const auto level = [](float v) __attribute__((device)) { return uint32_t(int(hdz_fminf(hdz_fmaxf(v, 0), 255))); };
  rgbx[i] = level(L + 1.402f * r) | level(L - 0.344f * b - 0.714f * r) << 8 | level(L + 1.772f * b) << 16 | 0xff000000u;
}

// Grid (blocks / 128), block 128: the picture still coded, as dsp/hdz/blocks.h block_rows has it (the web page draws it):
// from `shown`, which with a Hide are the cells each block is shown from, or from the cells as they came
extern "C" __global__ void h2_pack(H2Pic p, const uint8_t *__restrict__ cells, const uint8_t *__restrict__ shown,
                                   uint32_t *__restrict__ out) {
  const int n = int(HDZ_BID_X() * 128 + HDZ_TID_X());
  if (n >= 4 * p.units * p.rows) return;
  const H2Place q(p, n);
  uint8_t c[24];
  int any, all;
  if (p.hide)
    for (int i = 0; i < q.cells; i++) c[i] = shown[q.kept + uint32_t(i)];
  else h2_load(p, q, cells, c, any, all);
  const Bits128 x = h2_bits(c, q.cells, 0);
  uint32_t *const o = out + 12 * (n >> 2) + (q.b < 2 ? 4 * q.b : 8 + 2 * (q.b - 2));
  o[0] = uint32_t(x.hi >> 32), o[1] = uint32_t(x.hi);
  if (q.b < 2) o[2] = uint32_t(x.lo >> 32), o[3] = uint32_t(x.lo);
}

// =================================================================================================
// 2. THE RESAMPLER
// =================================================================================================
// resample.cpp's BLOCKs of 320 inputs, 8 groups of 40, a group's outputs from its own 40 and the 23 before them.

struct H2Resample {
  uint64_t phase, step;  // the oscillator's at the first input, and a step's, in 2^-64 turns
  uint64_t ny;           // outputs before these
  uint32_t groups;       // of 40 inputs
  uint32_t in_stride, mix_stride;
  int32_t up, ants, mixes;
  float gather, fade;    // the DC filter undone: what an input adds to m, and what of m is left after a group
};
struct H2Dc {  // an antenna's, from batch to batch
  float mean[2], m[2];
  int32_t means, pad[3];
};
struct H2Group {  // what comes off a group's inputs (I, Q), what of the DC filter's is put back, and whether it is
  float mean[2], m[2];
};

// Grid (groups / 128, ants), block 128: each group's sums of I and of Q
extern "C" __global__ void h2_sums(H2Resample a, const int16_t *__restrict__ iq, int32_t *__restrict__ sums) {
  const uint32_t g = HDZ_BID_X() * 128 + HDZ_TID_X();
  if (g >= a.groups) return;
  const uint32_t x = HDZ_BID_Y();
  const int16_t *const p = iq + size_t(x) * a.in_stride + size_t(g) * 80;
  int32_t i = 0, q = 0;
  for (int n = 0; n < 40; n++) i += p[2 * n], q += p[2 * n + 1];
  sums[2 * (x * a.groups + g)] = i, sums[2 * (x * a.groups + g) + 1] = q;
}

// Grid (ants, 1), block 32: the offsets' running means and m, BLOCK after BLOCK (the first two threads: I and Q)
extern "C" __global__ void h2_offsets(H2Resample a, const int32_t *__restrict__ sums, const uint8_t *__restrict__ lost,
                                      H2Dc *__restrict__ dc, H2Group *__restrict__ groups) {
  const int c = int(HDZ_TID_X());
  if (c >= 2) return;
  const uint32_t x = HDZ_BID_X();
  H2Dc &s = dc[x];
  float mean = s.mean[c], m = s.m[c];
  int means = s.means;
  const float add = a.gather * (1 + a.fade) / 2;
  for (uint32_t b = 0; b < a.groups / 8; b++) {
    const bool undo = a.gather > 0 && !lost[b] && means >= 12;
    int32_t total = 0;
    if (!undo) m = 0;
    for (uint32_t j = 0; j < 8; j++) {
      const uint32_t g = 8 * b + j;
      const int32_t sum = sums[2 * (x * a.groups + g) + uint32_t(c)];
      H2Group &o = groups[x * a.groups + g];
      o.mean[c] = mean, o.m[c] = undo ? m : 1e30f;  // (1e30: nothing is put back)
      if (undo) m = hdz_fminf(hdz_fmaxf(m * a.fade + (float(sum) * (1.0f / 2048) - 40 * mean) * add, -10), 10);
      total += sum;
    }
    if (!lost[b]) {
      means = means < 819 ? means + 1 : 819;
      mean += (float(total) * (1.0f / 2048) - 320 * mean) / float(320 * means);
    }
  }
  s.mean[c] = mean, s.m[c] = m;
  HDZ_SYNCWARP(3);
  if (c == 0) s.means = means;
}

// Grid (groups / 128, ants), block 128: the inputs less their offset, with what the DC filter took, turned to the carrier
extern "C" __global__ void h2_mix(H2Resample a, const int16_t *__restrict__ iq, const H2Group *__restrict__ groups,
                                  float *__restrict__ mix) {
  const uint32_t g = HDZ_BID_X() * 128 + HDZ_TID_X();
  if (g >= a.groups) return;
  const uint32_t x = HDZ_BID_Y();
  const int16_t *const p = iq + size_t(x) * a.in_stride + size_t(g) * 80;
  const H2Group o = groups[x * a.groups + g];
  float *const out = mix + 2 * (size_t(x) * a.mix_stride + 23 + size_t(g) * 40);
  const bool undo = o.m[0] < 1e29f;
  const float add = undo ? a.gather : 0, mi = undo ? o.m[0] : 0, mq = undo ? o.m[1] : 0;
  float si = 0, sq = 0;
  for (uint32_t n = 0; n < 40; n++) {
    const float i = float(p[2 * n]) * (1.0f / 2048) - o.mean[0], q = float(p[2 * n + 1]) * (1.0f / 2048) - o.mean[1];
    const float r = i + si * add + mi, s = q + sq * add + mq;
    si += i, sq += q;
    float cs = 1, sn = 0;
    if (a.mixes) hdz_sincosf(float(int32_t(uint32_t((a.phase + a.step * (uint64_t(g) * 40 + n)) >> 32))) * 1.4629180792671596e-9f, sn, cs);
    out[2 * n] = r * cs - s * sn, out[2 * n + 1] = r * sn + s * cs;
  }
}

// Grid (outputs / 256, ants), block 256: the filter, into the ring
extern "C" __global__ void h2_fir(H2Resample a, const float *__restrict__ taps, const float *__restrict__ mix, float *__restrict__ ring) {
  const uint32_t k = HDZ_BID_X() * 256 + HDZ_TID_X(), up = uint32_t(a.up);
  if (k >= a.groups * up) return;
  const uint32_t x = HDZ_BID_Y(), g = k / up, o = k - g * up;
  const float *const h = taps + 24 * o, *const m = mix + 2 * (size_t(x) * a.mix_stride + size_t(g) * 40 + o * 40 / up);
  float re = 0, im = 0;
#pragma unroll
  for (int t = 0; t < 24; t++) re += h[t] * m[2 * t], im += h[t] * m[2 * t + 1];
  float *const d = ring + 2 * (size_t(x) * 524288 + size_t((a.ny + k) & 524287));
  d[0] = re, d[1] = im;
}

// Grid (n / 256, ants), block 256: `n` of the ring's samples from `from` on, one after the other (for the CPU, when it looks
// for the symbols itself)
extern "C" __global__ void h2_unring(const float *__restrict__ ring, uint64_t from, uint32_t n, float *__restrict__ out) {
  const uint32_t k = HDZ_BID_X() * 256 + HDZ_TID_X(), x = HDZ_BID_Y();
  if (k >= n) return;
  const float *const s = ring + 2 * (size_t(x) * 524288 + size_t((from + k) & 524287));
  out[2 * (size_t(x) * n + k)] = s[0], out[2 * (size_t(x) * n + k) + 1] = s[1];
}

// =================================================================================================
// 3. SYMBOLS
// =================================================================================================

constexpr int NB = 889, STRIDE = 896;  // the band's carriers, and how far apart two bands lie

struct H2Tables {
  float tw_r[3 * 340], tw_i[3 * 340];  // the FFT's
  int16_t pilot_bin[24], hole_bin[16], empty_bin[112];
  int32_t n_hole, n_empty;
  float fit[8][8][8];                  // channel.cpp Fit
  float pilot_sign[112];               // by comb carrier (channel.h kPilotSign)
  float fill[STRIDE], turned[STRIDE];  // sequences.cpp Signs
  float all_data[STRIDE];              // 1: a cell in every pilot phase
  uint8_t gx[4][STRIDE], cell[4][STRIDE];
  float n_all_data;
};
struct H2Spec {  // a symbol to transform
  uint32_t at;   // its window's first sample, in the ring
  float phase;   // the carrier's there, to be taken off
  int32_t extra; // where its H2Extra goes (-1: none)
};
struct H2Seen {  // what the CPU goes by, of each antenna
  float pilot[2][24][2];
  float hole[2][16];
  float power[2];
};
struct H2Extra {
  float comb[2][112];
  float empty[2][112][2];
};

// Grid (symbols, ants), block 256: a symbol's samples to its carriers, before the window's ramp and the pilots' phase
extern "C" __global__ void h2_fft(int n, float turn, const H2Tables *__restrict__ t, const H2Spec *__restrict__ spec,
                                  const float *__restrict__ ring, float *__restrict__ raw, H2Seen *__restrict__ seen,
                                  H2Extra *__restrict__ extra) {
  __shared__ float xr[1024], xi[1024], yr[1024], yi[1024];
  const int s = int(HDZ_BID_X()), x = int(HDZ_BID_Y()), tid = int(HDZ_TID_X());
  if (s >= n) return;
  const H2Spec sp = spec[s];
  const float *const in = ring + size_t(x) * 1048576;
  for (int i = tid; i < 1024; i += 256) {
    const uint32_t at = (sp.at + uint32_t(i)) & 524287;
    float sn, cs;
    hdz_sincosf(hdz_wrapf(sp.phase + turn * float(i)), sn, cs);
    const float r = in[2 * at], q = in[2 * at + 1];
    xr[i] = r * cs - q * sn, xi[i] = r * sn + q * cs;
  }
  HDZ_SYNCTHREADS();
  hdz_fft1024_smem(xr, xi, yr, yi, t->tw_r, t->tw_i);
  float *const out = raw + 2 * (size_t(s * 2 + x) * STRIDE);
  float p = 0;
  for (int j = tid; j < NB; j += 256) {
    const int f = (j - 443) & 1023;  // carrier j - 444's bin
    out[2 * j] = yr[f], out[2 * j + 1] = yi[f];
    p += yr[f] * yr[f] + yi[f] * yi[f];
  }
  H2Seen &o = seen[s];
  if (tid < 24) o.pilot[x][tid][0] = yr[t->pilot_bin[tid]], o.pilot[x][tid][1] = yi[t->pilot_bin[tid]];
  if (tid < t->n_hole) {
    const int f = t->hole_bin[tid];
    o.hole[x][tid] = yr[f] * yr[f] + yi[f] * yi[f];
  }
  if (sp.extra >= 0 && tid < 112) {
    H2Extra &e = extra[sp.extra];
    const int f = (8 * tid - 443) & 1023;
    e.comb[x][tid] = yr[f] * yr[f] + yi[f] * yi[f];
    if (tid < t->n_empty) e.empty[x][tid][0] = yr[t->empty_bin[tid]], e.empty[x][tid][1] = yi[t->empty_bin[tid]];
  }
  HDZ_SYNCTHREADS();
  xr[tid] = p;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) xr[tid] += xr[tid + step];
    HDZ_SYNCTHREADS();
  }
  if (tid == 0) o.power[x] = xr[0];
}

struct H2Band {   // a symbol taken in
  int32_t from;   // which of h2_fft's
  int32_t slot;   // where its band goes
  float a, b;     // carrier j times exp(i (a + b j))
};
// Grid (symbols, ants), block 128
extern "C" __global__ void h2_band(int n, const H2Band *__restrict__ bands, const float *__restrict__ raw, float *__restrict__ ring) {
  const int s = int(HDZ_BID_X()), x = int(HDZ_BID_Y());
  if (s >= n) return;
  const H2Band b = bands[s];
  const float *const in = raw + 2 * (size_t(b.from * 2 + x) * STRIDE);
  float *const out = ring + 2 * (size_t(b.slot * 2 + x) * STRIDE);
  for (int j = int(HDZ_TID_X()); j < STRIDE; j += 128) {
    float sn, cs;
    hdz_sincosf(hdz_wrapf(b.a + b.b * float(j)), sn, cs);
    const float r = j < NB ? in[2 * j] : 0, q = j < NB ? in[2 * j + 1] : 0;
    out[2 * j] = r * cs - q * sn, out[2 * j + 1] = r * sn + q * cs;
  }
}

struct H2Window {         // the symbols a channel comes from
  int32_t slot[16];       // their bands' (-1: none)
  uint8_t ph[16], heard[16];
  int32_t to;             // where its gains go
  float dc, noise[2];
  float mid[2], slope[2], turn;  // the antennas' shared noise (mrc.h)
};
constexpr float kPilotSize = 4.0f / 3, kFloor = 0.005f;

// Grid (windows, 1), block 128: each antenna's channel (channel.cpp channel_from), and the gains from it (gains_from; two
// antennas: mrc.cpp Mrc::weigh). power: each antenna's channel's, for the status.
extern "C" __global__ void h2_channel(int n, int ants, const H2Tables *__restrict__ t, const H2Window *__restrict__ windows,
                                      const float *__restrict__ ring, float *__restrict__ gains, float *__restrict__ shares,
                                      float *__restrict__ power) {
  __shared__ float re[2][112], im[2][112], hr[2][112], hi[2][112], sum[2][128], total[128];
  __shared__ float turn[2], pw[2];
  __shared__ int count[2][4];
  const int s = int(HDZ_BID_X()), tid = int(HDZ_TID_X());
  if (s >= n) return;
  const H2Window w = windows[s];
  if (tid < 8) {
    int c = 0;
    for (int i = 0; i < 16; i++) c += w.slot[i] >= 0 && (w.heard[i] >> (tid / 4) & 1) && w.ph[i] == tid % 4;
    count[tid / 4][tid % 4] = c;
  }
  HDZ_SYNCTHREADS();
  const auto known = [&](int x) __attribute__((device)) {
    return (count[x][0] || count[x][2]) && (count[x][1] || count[x][3]);
  };
  for (int x = 0; x < ants; x++) {
    if (tid >= 112) break;
    float r = 0, q = 0;
    const int c = count[x][tid % 4];
    for (int i = 0; i < 16; i++) {
      if (w.slot[i] < 0 || !(w.heard[i] >> x & 1) || w.ph[i] != tid % 4) continue;
      const float *const b = ring + 2 * (size_t(w.slot[i] * 2 + x) * STRIDE + size_t(8 * tid));
      r += b[0], q += b[1];
    }
    const float k = c ? t->pilot_sign[tid] / float(c) : 0;
    re[x][tid] = r * k, im[x][tid] = q * k;
  }
  HDZ_SYNCTHREADS();
  if (tid < ants) {  // the mean turn from one comb carrier to the next
    float tr = 0, ti = 0;
    for (int c = 1; c < 112; c++)
      tr += re[tid][c] * re[tid][c - 1] + im[tid][c] * im[tid][c - 1], ti += im[tid][c] * re[tid][c - 1] - re[tid][c] * im[tid][c - 1];
    turn[tid] = hdz_atan2f(ti, tr) / 8;
  }
  HDZ_SYNCTHREADS();
  const float at = (w.dc + 444) / 8;
  int at_dc = int(HDZ_FLOORF(hdz_fabsf(at) + 0.5f));
  if (at < 0) at_dc = -at_dc;
  if (at_dc < 0 || at_dc >= 112 || hdz_fabsf(float(-444 + 8 * at_dc) - w.dc) > 1.5f) at_dc = -1;
  for (int x = 0; x < ants && tid < 112; x++) {
    float sn, cs;
    hdz_sincosf(hdz_wrapf(turn[x] * float(8 * tid)), sn, cs);
    const float r = re[x][tid] * cs + im[x][tid] * sn, q = im[x][tid] * cs - re[x][tid] * sn;
    re[x][tid] = r, im[x][tid] = q;
  }
  HDZ_SYNCTHREADS();
  for (int x = 0; x < ants && tid < 112; x++) {
    const auto silent = [&](int c) __attribute__((device)) { return c == 55 || c == at_dc || !count[x][c % 4]; };
    float r = re[x][tid], q = im[x][tid];
    if (known(x) && silent(tid)) {
      int last = tid - 1, next = tid + 1;
      while (last >= 0 && silent(last)) last--;
      while (next < 112 && silent(next)) next++;
      const int a = last >= 0 ? last : next, b = next < 112 ? next : last;
      const float f = a == b ? 0 : float(tid - a) / float(b - a);
      r = re[x][a] + (re[x][b] - re[x][a]) * f, q = im[x][a] + (im[x][b] - im[x][a]) * f;
    }
    hr[x][tid] = known(x) ? r : 0, hi[x][tid] = known(x) ? q : 0;
  }
  HDZ_SYNCTHREADS();
  // every carrier from the comb carriers around it: thread c its gap's 8
  float ch[2][8][2];
  for (int x = 0; x < 2; x++) {
    float p = 0;
    for (int c = 0; c < 8; c++) {
      float r = 0, q = 0;
      if (x < ants && tid < 112) {
        const int first = tid < 3 ? 0 : tid > 107 ? 104 : tid - 3;
#pragma unroll
        for (int i = 0; i < 8; i++) {
          const float f = t->fit[tid - first][i][c];
          r += f * hr[x][first + i], q += f * hi[x][first + i];
        }
        float sn, cs;
        hdz_sincosf(hdz_wrapf(turn[x] * float(8 * tid + c)), sn, cs);
        const float o = r * cs - q * sn;
        q = r * sn + q * cs, r = o;
      }
      ch[x][c][0] = r, ch[x][c][1] = q;
      if (c == 0) p = r * r + q * q;
    }
    sum[x][tid] = tid < 112 ? p : 0;
  }
  HDZ_SYNCTHREADS();
  for (int step = 64; step > 0; step >>= 1) {
    if (tid < step) sum[0][tid] += sum[0][tid + step], sum[1][tid] += sum[1][tid + step];
    HDZ_SYNCTHREADS();
  }
  if (tid < 2) pw[tid] = sum[tid][0] / 112, power[2 * s + tid] = pw[tid];
  HDZ_SYNCTHREADS();
  // the gains
  float k8[8], g[2][8][2], noise = w.noise[0];
  if (ants == 1) {
    for (int c = 0; c < 8; c++) {
      const float r = ch[0][c][0], q = ch[0][c][1], k = kPilotSize / (r * r + q * q + 1e-30f);
      g[0][c][0] = r * k, g[0][c][1] = -q * k, k8[c] = k;
    }
  } else {
    const float most = hdz_fmaxf(w.noise[0], w.noise[1]), least = 1e-9f * most + 1e-30f;
    const float p0 = hdz_fmaxf(w.noise[0], least), p1 = hdz_fmaxf(w.noise[1], least);
    const float over = hdz_fminf(p0, p1) < 1e-3f * most ? 1e6f : (pw[0] / p0 + pw[1] / p1) / (300 * kPilotSize * kPilotSize);
    const float f = 1 + over * over, n0 = f * HDZ_SQRTF(p0 / p1), n1 = f * HDZ_SQRTF(p1 / p0);
    for (int c = 0; c < 8; c++) {
      const float K = float(8 * tid + c - 444);
      const float r = w.mid[0] + w.slope[0] * K, q = w.mid[1] + w.slope[1] * K;
      float sn, cs;
      hdz_sincosf(hdz_wrapf(w.turn * K), sn, cs);
      const float cr = r * cs - q * sn, ci = r * sn + q * cs;
      const float ar = ch[0][c][0], ai = ch[0][c][1], br = ch[1][c][0], bi = ch[1][c][1];
      const float xr = ar * n1 - (br * cr - bi * ci), xi = -ai * n1 + (br * ci + bi * cr);
      const float yr = br * n0 - (ar * cr + ai * ci), yi = -bi * n0 - (ar * ci - ai * cr);
      const float k = kPilotSize / (xr * ar - xi * ai + yr * br - yi * bi + 1e-30f);
      g[0][c][0] = xr * k, g[0][c][1] = xi * k, g[1][c][0] = yr * k, g[1][c][1] = yi * k, k8[c] = k;
    }
    noise = HDZ_SQRTF(p0 * p1) * (f * f - (w.mid[0] * w.mid[0] + w.mid[1] * w.mid[1])) / f;
  }
  float all = 0;
  if (tid < 112)
    for (int c = 0; c < 8; c++) all += k8[c];
  total[tid] = all;
  HDZ_SYNCTHREADS();
  for (int step = 64; step > 0; step >>= 1) {
    if (tid < step) total[tid] += total[tid + step];
    HDZ_SYNCTHREADS();
  }
  if (tid >= 112) return;
  const float mean = kFloor + kPilotSize * noise * total[0] / STRIDE, base = kFloor / mean, by = kPilotSize * noise / mean;
  for (int c = 0; c < 8; c++) {
    const int j = 8 * tid + c;
    for (int x = 0; x < ants; x++) {
      float *const o = gains + 2 * (size_t(w.to * 2 + x) * STRIDE + size_t(j));
      o[0] = g[x][c][0], o[1] = g[x][c][1];
    }
    shares[size_t(w.to) * STRIDE + size_t(j)] = base + by * k8[c];
  }
}

struct H2Symbol {  // a symbol to equalize
  int32_t slot, gain, ph;
};
struct H2Told {
  float err, inner, axes, own;
  float fill, sync;  // sequences.cpp sequence_of's sums
  float link[3][2];  // the data link's cells
};

// Grid (symbols, 1), block 256: equalized, what tells its kind, and its cells with their doubts (FrontEnd::equalize_symbol,
// own_share, take_cells; doubt.cpp). worse: each carrier's own noise against its symbols', as h2_noise left it.
extern "C" __global__ void h2_cells(int n, int ants, int doubt, const H2Tables *__restrict__ t, const H2Symbol *__restrict__ symbols,
                                    const float *__restrict__ ring, const float *__restrict__ gains, const float *__restrict__ shares,
                                    const float *__restrict__ worse, H2Told *__restrict__ told, uint8_t *__restrict__ cells) {
  __shared__ float zr[STRIDE], zi[STRIDE], sums[5][256];
  __shared__ float all;
  const int s = int(HDZ_BID_X()), tid = int(HDZ_TID_X());
  if (s >= n) return;
  const H2Symbol y = symbols[s];
  const float *const b = ring + 2 * (size_t(y.slot * 2) * STRIDE), *const g = gains + 2 * (size_t(y.gain * 2) * STRIDE);
  float err = 0, inner = 0, axes = 0, power = 0;
  for (int j = tid; j < STRIDE; j += 256) {
    float r = b[2 * j] * g[2 * j] - b[2 * j + 1] * g[2 * j + 1], q = b[2 * j] * g[2 * j + 1] + b[2 * j + 1] * g[2 * j];
    if (ants == 2) {
      const float *const b2 = b + 2 * STRIDE, *const g2 = g + 2 * STRIDE;
      r += b2[2 * j] * g2[2 * j] - b2[2 * j + 1] * g2[2 * j + 1], q += b2[2 * j] * g2[2 * j + 1] + b2[2 * j + 1] * g2[2 * j];
    }
    zr[j] = r, zi[j] = q;
    const float m = t->all_data[j], ar = hdz_fabsf(r), ai = hdz_fabsf(q), big = hdz_fmaxf(ar, ai), small = hdz_fminf(ar, ai);
    if (big <= 0.67f && hdz_fminf(r, q) != -0.67f) inner += m;
    if (small < 0.41421356f * big) axes += m;
    const float er = ar - (ar > 0.67f ? 0.894f : 0.447f), ei = ai - (ai > 0.67f ? 0.894f : 0.447f);
    err += m * (er * er + ei * ei), power += m * (r * r + q * q);
  }
  sums[0][tid] = err, sums[1][tid] = inner, sums[2][tid] = axes, sums[3][tid] = power;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step)
      for (int k = 0; k < 4; k++) sums[k][tid] += sums[k][tid + step];
    HDZ_SYNCTHREADS();
  }
  err = sums[0][0], inner = sums[1][0], axes = sums[2][0], power = sums[3][0];
  HDZ_SYNCTHREADS();
  const float inside = 0.67f * HDZ_SQRTF(power / t->n_all_data);
  float own = 0;
  for (int j = tid; j < NB; j += 256) own += hdz_fmaxf(hdz_fabsf(zr[j]), hdz_fabsf(zi[j])) <= inside ? t->all_data[j] : 0;
  sums[4][tid] = own;
  // the known sequences: 8 parts of 112 carriers, 32 threads to each
  const int part = tid >> 5;
  float v[5] = {0, 0, 0, 0, 0};
  for (int k = tid & 31; k < 112; k += 32) {
    const int j = 112 * part + k;
    const float r = zr[j] * t->fill[j], q = zi[j] * t->fill[j];
    v[0] += r * r + q * q, v[1] += r, v[2] += q, v[3] += r * t->turned[j], v[4] += q * t->turned[j];
  }
  const uint32_t mask = 0xffffffffu;
  for (int step = 16; step > 0; step >>= 1)
    for (int k = 0; k < 5; k++) v[k] += hdz_shfl_f(mask, v[k], (tid & 31) ^ step);
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) sums[4][tid] += sums[4][tid + step];
    HDZ_SYNCTHREADS();
  }
  if (tid == 0) all = sums[4][0];
  HDZ_SYNCTHREADS();
  if ((tid & 31) == 0) {
    const float p = v[0] + 1e-30f;
    sums[0][part] = (v[1] * v[1] + v[2] * v[2]) / p, sums[1][part] = (v[3] * v[3] + v[4] * v[4]) / p;
  }
  HDZ_SYNCTHREADS();
  if (tid == 0) {
    H2Told &o = told[s];
    float fill = 0, sync = 0;
    for (int k = 0; k < 8; k++) fill += sums[0][k], sync += sums[1][k];
    o.err = err, o.inner = inner / t->n_all_data, o.axes = 2 * axes / t->n_all_data - 1, o.own = all / t->n_all_data;
    o.fill = fill, o.sync = sync;
    for (int k = 0; k < 3; k++) o.link[k][0] = zr[435 - k], o.link[k][1] = zi[435 - k];
  }
  // the cells, from the highest carrier down
  const float inv = t->n_all_data / hdz_fmaxf(err, 1e-9f), u = 0.447f * inv, sign = 6 / (4 * u), level = 6 / (2 * u);
  const float *const share = shares + size_t(y.gain) * STRIDE;
  for (int j = tid; j < NB; j += 256) {
    const float r = zr[j], q = zi[j], ar = hdz_fabsf(r), ai = hdz_fabsf(q);
    uint32_t c = uint32_t((r > 0) | (q > 0) << 1 | ((r <= -0.67f) | (r > 0.67f)) << 2 | ((q <= -0.67f) | (q > 0.67f)) << 3) ^ t->gx[y.ph][j];
    if (doubt) {
      const float w = share[j] * (worse[j] > 1.5f ? worse[j] : 1), ws = sign * w, wl = level * w;
      c |= uint32_t((ar < ws) | (ai < ws) << 1 | (hdz_fabsf(ar - 0.67f) < wl) << 2 | (hdz_fabsf(ai - 0.67f) < wl) << 3) << 4;
    }
    cells[size_t(s) * STRIDE + size_t(888 - j)] = uint8_t(c);
  }
}

struct H2Measure {  // a picture symbol whose carriers' noise is measured
  int32_t slot, gain, ph;
  float err;
};
// Grid (4, 1), block 224: doubt.cpp CarrierNoise's running means, from every 9th picture symbol
extern "C" __global__ void h2_noise(int n, int ants, const H2Tables *__restrict__ t, const H2Measure *__restrict__ picks,
                                    const float *__restrict__ ring, const float *__restrict__ gains, const float *__restrict__ shares,
                                    float *__restrict__ worse) {
  const int j = int(HDZ_BID_X() * 224 + HDZ_TID_X());
  if (j >= NB) return;
  float w = worse[j];
  for (int k = 0; k < n; k++) {
    const H2Measure y = picks[k];
    if (!t->cell[y.ph][j]) continue;
    const float *const b = ring + 2 * (size_t(y.slot * 2) * STRIDE + size_t(j)), *const g = gains + 2 * (size_t(y.gain * 2) * STRIDE + size_t(j));
    float r = b[0] * g[0] - b[1] * g[1], q = b[0] * g[1] + b[1] * g[0];
    if (ants == 2) {
      const float *const b2 = b + 2 * STRIDE, *const g2 = g + 2 * STRIDE;
      r += b2[0] * g2[0] - b2[1] * g2[1], q += b2[0] * g2[1] + b2[1] * g2[0];
    }
    const float ar = hdz_fabsf(r), ai = hdz_fabsf(q);
    const float er = ar - (ar > 0.67f ? 0.894f : 0.447f), ei = ai - (ai > 0.67f ? 0.894f : 0.447f);
    w += (1.0f / 64) * ((er * er + ei * ei) * (t->n_all_data / hdz_fmaxf(y.err, 1e-9f)) / shares[size_t(y.gain) * STRIDE + size_t(j)] - w);
  }
  worse[j] = w;
}
