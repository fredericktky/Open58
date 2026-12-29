// NVIDIA CUDA kernels for the HDZero decoder (native/dsp/hdz):
//   1. hdz_decode_blocks:   16x8 unit bit-parse, optional Hide broken blocks, 2D IDCT, YCbCr -> RGBX
//   2. hdz_resample_*:      40 MS/s -> 27/17 MS/s DC block mean, NCO mix, 24-tap polyphase FIR (1 or 2 antennas)
//   3. hdz_eq_*:            OFDM channel gain + 1/2-antenna MRC equalize + running scale + 16QAM demap + doubts
//
// Compiles cleanly with either Clang NVPTX (`clang++ -x cuda --cuda-device-only --cuda-gpu-arch=sm_52
// -Xclang -target-feature -Xclang +ptx64 -nocudalib -nocudainc -O3 -S`) or NVIDIA nvcc (`nvcc -ptx -arch=sm_52 -O3`).
// Regenerate native/dsp/hdz/cuda_kernels_ptx.h via scripts/build-cuda-ptx.sh.

#ifdef __NVCC__
#include <stdint.h>
#define HDZ_TID_X() (threadIdx.x)
#define HDZ_BID_X() (blockIdx.x)
#define HDZ_BID_Y() (blockIdx.y)
#define HDZ_BDIM_X() (blockDim.x)
#define HDZ_SYNCTHREADS() __syncthreads()
#define HDZ_SYNCWARP(m) __syncwarp(m)
#define HDZ_SHFL_IDX(m, v, lane) __shfl_sync((m), (v), (lane))
#define HDZ_SQRTF(x) sqrtf(x)
#define HDZ_SQRTD(x) sqrt(x)
#define HDZ_FLOORF(x) floorf(x)
#define HDZ_FLOORD(x) floor(x)
#define HDZ_FMAF(a, b, c) fmaf((a), (b), (c))
#define HDZ_CLZ(x) __clz(x)
#else
typedef unsigned char uint8_t;
typedef signed char int8_t;
typedef unsigned short uint16_t;
typedef short int16_t;
typedef unsigned int uint32_t;
typedef int int32_t;
typedef unsigned long long uint64_t;
typedef long long int64_t;
typedef unsigned long long size_t;
#define __global__ __attribute__((global))
#define __device__ __attribute__((device))
#define __shared__ __attribute__((shared))
#define __constant__ __attribute__((constant))
#define __forceinline__ __attribute__((always_inline)) inline
#define HDZ_TID_X() (__nvvm_read_ptx_sreg_tid_x())
#define HDZ_BID_X() (__nvvm_read_ptx_sreg_ctaid_x())
#define HDZ_BID_Y() (__nvvm_read_ptx_sreg_ctaid_y())
#define HDZ_BDIM_X() (__nvvm_read_ptx_sreg_ntid_x())
__device__ __forceinline__ void HDZ_SYNCTHREADS() {
  asm volatile("bar.sync 0;" ::: "memory");
}
__device__ __forceinline__ void HDZ_SYNCWARP(uint32_t mask) {
  asm volatile("bar.warp.sync %0;" :: "r"(mask) : "memory");
}
__device__ __forceinline__ uint32_t HDZ_SHFL_IDX(uint32_t mask, uint32_t val, int lane) {
  uint32_t out;
  asm volatile("shfl.sync.idx.b32 %0, %1, %2, 31, %3;" : "=r"(out) : "r"(val), "r"(lane), "r"(mask));
  return out;
}
__device__ __forceinline__ float HDZ_SQRTF(float x) {
  float r;
  asm("sqrt.rn.f32 %0, %1;" : "=f"(r) : "f"(x));
  return r;
}
__device__ __forceinline__ double HDZ_SQRTD(double x) {
  double r;
  asm("sqrt.rn.f64 %0, %1;" : "=d"(r) : "d"(x));
  return r;
}
__device__ __forceinline__ float HDZ_FLOORF(float x) {
  float r;
  asm("cvt.rmi.f32.f32 %0, %1;" : "=f"(r) : "f"(x));
  return r;
}
__device__ __forceinline__ double HDZ_FLOORD(double x) {
  double r;
  asm("cvt.rmi.f64.f64 %0, %1;" : "=d"(r) : "d"(x));
  return r;
}
__device__ __forceinline__ float HDZ_FMAF(float a, float b, float c) {
  float r;
  asm("fma.rn.f32 %0, %1, %2, %3;" : "=f"(r) : "f"(a), "f"(b), "f"(c));
  return r;
}
__device__ __forceinline__ int HDZ_CLZ(uint32_t x) { return __builtin_clz(x); }
#endif

__device__ __forceinline__ float hdz_fabsf(float x) {
  float r;
  asm("abs.f32 %0, %1;" : "=f"(r) : "f"(x));
  return r;
}

__device__ __forceinline__ float hdz_copysignf(float x, float y) {
  union { float f; uint32_t u; } a, b;
  a.f = x;
  b.f = y;
  a.u = (a.u & 0x7fffffffu) | (b.u & 0x80000000u);
  return a.f;
}

__device__ __forceinline__ float hdz_fminf(float a, float b) { return a < b ? a : b; }
__device__ __forceinline__ float hdz_fmaxf(float a, float b) { return a > b ? a : b; }

__device__ __forceinline__ uint32_t hdz_float_to_u32(float f) {
  union { float f; uint32_t u; } v;
  v.f = f;
  return v.u;
}
__device__ __forceinline__ float hdz_u32_to_float(uint32_t u) {
  union { float f; uint32_t u; } v;
  v.u = u;
  return v.f;
}

__device__ __forceinline__ float hdz_shfl_f(uint32_t mask, float v, int lane) {
  return hdz_u32_to_float(HDZ_SHFL_IDX(mask, hdz_float_to_u32(v), lane));
}

// Half-angle polynomial sin/cos for |a| <= pi (matches frontend.cpp sincos_fast, max error < 1e-7).
__device__ __forceinline__ void hdz_sincosf(float a, float &sn, float &cs) {
  const float h = a * 0.5f;
  const float u = h * h;
  const float sh = h * (0.999999996f + u * (-0.16666658f + u * (0.00833305062f + u * (-0.000198090464f + u * 2.60516628e-06f))));
  const float ch = 0.999999953f + u * (-0.499999051f + u * (0.0416635789f + u * (-0.00138536669f + u * 2.31531742e-05f)));
  sn = 2.0f * sh * ch;
  cs = 1.0f - 2.0f * sh * sh;
}

// =================================================================================================
// 1. BLOCK DECODER + BLOCK HIDING + 2D IDCT + YCbCr -> RGBX
// =================================================================================================

struct Lw { int8_t L, w; };
struct Ab { int8_t a, b; };

__constant__ Lw K_LUMA_TAB[64] = {
    {0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}, {6, 6}, {1, 0},
    {2, 0}, {2, 1}, {3, 0}, {3, 1}, {3, 2}, {4, 0}, {4, 1}, {4, 2},
    {4, 3}, {5, 0}, {5, 1}, {5, 2}, {5, 3}, {5, 4}, {6, 0}, {6, 1},
    {6, 2}, {6, 3}, {6, 4}, {6, 5}, {1, 3}, {2, 4}, {3, 5}, {4, 6},
    {7, 0}, {7, 1}, {7, 2}, {7, 3}, {7, 4}, {7, 5}, {7, 6}, {7, 7},
    {8, 0}, {8, 1}, {8, 2}, {8, 3}, {8, 4}, {8, 5}, {8, 6}, {8, 7},
    {8, 8}, {0, 2}, {0, 3}, {0, 4}, {1, 4}, {1, 5}, {1, 6}, {2, 5},
    {2, 6}, {3, 6}, {3, 7}, {4, 7}, {4, 8}, {5, 7}, {5, 8}, {6, 8},
};

__constant__ Ab K_CFIELD[16] = {
    {0, 0}, {1, 1}, {2, 2}, {3, 3}, {0, 3}, {3, 0}, {1, 3}, {3, 1},
    {0, 4}, {4, 0}, {1, 4}, {4, 1}, {2, 4}, {4, 2}, {2, 0}, {4, 4},
};

__constant__ float K_LUMA_HEADER[21] = {
    70.5f, 61.9f, 53.5f, 42.3f, 43.9f, 34.7f, 94.9f, 41.1f, 25.9f, 20.9f, 14.2f,
    16.7f, 15.0f, 67.2f, 13.6f, 9.3f,  15.4f, 3.6f,  2.4f,  0.2f,  0.2f,
};

__constant__ float K_CHROMA_HEADER[10] = {
    51.7f, 41.6f, 22.9f, 13.7f, 11.2f, 26.1f, 4.5f, 3.1f, 0.1f, 0.1f,
};

// Orthonormal 8-point DCT-II basis: d[k][n] = sqrt(2/8) * cos(pi*(n+0.5)*k/8) / (k ? 1 : sqrt(2)),
// stored for n = 0..3 (columns 4..7 follow by symmetry: d[k][7-n] = (-1)^k * d[k][n]).
__constant__ float K_DCT_D[8][4] = {
    { 0.353553391f,  0.353553391f,  0.353553391f,  0.353553391f},
    { 0.490392640f,  0.415734806f,  0.277785117f,  0.097545161f},
    { 0.461939766f,  0.191341716f, -0.191341716f, -0.461939766f},
    { 0.415734806f, -0.097545161f, -0.490392640f, -0.277785117f},
    { 0.353553391f, -0.353553391f, -0.353553391f,  0.353553391f},
    { 0.277785117f, -0.490392640f,  0.097545161f,  0.415734806f},
    { 0.191341716f, -0.461939766f,  0.461939766f, -0.191341716f},
    { 0.097545161f, -0.277785117f,  0.415734806f, -0.490392640f},
};

// Chroma 16-pixel basis: d2[k][m] = basis(k, (m - 0.5) / 2), for k = 0..5 and m = 0..7
// (columns 8..15 follow by symmetry: d2[k][15-m] = (-1)^k * d2[k][m]).
__constant__ float K_DCT_D2[6][8] = {
    { 0.353553391f,  0.353553391f,  0.353553391f,  0.353553391f,  0.353553391f,  0.353553391f,  0.353553391f,  0.353553391f},
    { 0.497592363f,  0.478470168f,  0.440960632f,  0.386505227f,  0.317192910f,  0.235698368f,  0.145151923f,  0.049008570f},
    { 0.490392640f,  0.415734806f,  0.277785117f,  0.097545161f, -0.097545161f, -0.277785117f, -0.415734806f, -0.490392640f},
    { 0.478470168f,  0.317192910f,  0.049008570f, -0.235698368f, -0.440960632f, -0.497592363f, -0.386505227f, -0.145151923f},
    { 0.461939766f,  0.191341716f, -0.191341716f, -0.461939766f, -0.461939766f, -0.191341716f,  0.191341716f,  0.461939766f},
    { 0.440960632f,  0.049008570f, -0.386505227f, -0.478470168f, -0.145151923f,  0.317192910f,  0.497592363f,  0.235698368f},
};

struct Bits128 {
  uint64_t hi, lo;
  __device__ __forceinline__ uint64_t from(int p) const {
    if (p >= 128) return 0;
    if (p == 0) return hi;
    if (p < 64) return (hi << p) | (lo >> (64 - p));
    return lo << (p - 64);
  }
  __device__ __forceinline__ int at(int i) const { return int(from(i) >> 63); }
  __device__ __forceinline__ int num(int a, int w) const { return int((from(a) >> 1) >> (63 - w)); }
};

__device__ __forceinline__ Bits128 pack_block_cells(const uint8_t *buf, int N, int mode) {
  // mode: 0 = stream bits, 1 = symbol doubts (bits 4,5), 2 = symbol + carrier doubts (bits 4,5,6,7)
  uint64_t s = 0, m = 0;
  for (int c = 0; c < N; c++) {
    uint8_t v = buf[c];
    if (mode != 0) {
      if (mode == 2) v = uint8_t(v | (v >> 2));
      const uint8_t sb = (v & 0x10u) ? 3u : 0u;
      const uint8_t mb = (v & 0x20u) ? 3u : 0u;
      v = uint8_t(sb | (mb << 2));
    }
    s = (s << 2) | (uint64_t(v & 1u) << 1) | uint64_t((v >> 1) & 1u);
    m = (m << 2) | (uint64_t((v >> 2) & 1u) << 1) | uint64_t((v >> 3) & 1u);
  }
  uint64_t hi = s << (64 - 2 * N);
  uint64_t lo = 0;
  if (4 * N <= 64) {
    hi |= m << (64 - 4 * N);
  } else {
    hi |= m >> (4 * N - 64);
    lo = m << (128 - 4 * N);
  }
  return {hi, lo};
}

__device__ __forceinline__ int32_t hdz_value(int neg, int32_t mag, int32_t step, int32_t zp, int32_t zm) {
  const int32_t v = mag ? mag * step : (neg ? zm : zp);
  return neg ? -v : v;
}

__device__ __forceinline__ int32_t hdz_abs32(int32_t v) { return v < 0 ? -v : v; }

__device__ __forceinline__ int hdz_head(const Bits128 &x, const Bits128 &db, int count_dmg, int s, Lw lw,
                                        int32_t mean_step, int32_t step, int32_t zp, int32_t zm, int32_t *out,
                                        int32_t &dmg_sum) {
  const uint64_t d = count_dmg ? db.from(0) : 0;
  out[0] = hdz_value(x.at(s), x.num(s + 4, lw.L), mean_step, 0, 0);
  if (count_dmg) {
    dmg_sum += int32_t((d >> (63 - s)) & 1u) * 2 * hdz_abs32(out[0]) +
               int32_t(((d << (s + 4)) >> 1) >> (63 - lw.L)) * mean_step;
  }
  for (int k = 0; k < 3; k++) {
    const int at = s + 4 + lw.L + k * lw.w;
    out[1 + k] = hdz_value(x.at(s + 1 + k), x.num(at, lw.w), step, zp, zm);
    if (count_dmg) {
      dmg_sum += int32_t((d >> (63 - (s + 1 + k))) & 1u) * 2 * hdz_abs32(out[1 + k]) +
                 int32_t(((d << at) >> 1) >> (63 - lw.w)) * step;
    }
  }
  return s + 4 + lw.L + 3 * lw.w;
}

__device__ __forceinline__ int hdz_group(const Bits128 &x, const Bits128 &db, int count_dmg, int p, int32_t *out,
                                         int cnt, int a, int b, int32_t step, int32_t zp, int32_t zm,
                                         int32_t &dmg_sum) {
  if (a + b == 0) {
    for (int k = 0; k < cnt; k++) out[k] = 0;
    return p;
  }
  const uint64_t g = x.from(p);
  const uint64_t d = count_dmg ? db.from(p) : 0;
  for (int k = 0, at = cnt; k < cnt; k++) {
    const int w = k < (cnt >> 1) ? a : b;
    const int neg = int((g >> (63 - k)) & 1u);
    const int32_t mag = int32_t(((g << at) >> 1) >> (63 - w));
    out[k] = hdz_value(neg, mag, step, zp, zm);
    if (count_dmg) {
      dmg_sum += int32_t((d >> (63 - k)) & 1u) * 2 * hdz_abs32(out[k]) +
                 int32_t(((d << at) >> 1) >> (63 - w)) * step;
    }
    at += w;
  }
  return p + cnt + (cnt >> 1) * (a + b);
}

__device__ __forceinline__ float parse_luma(const Bits128 &x, const Bits128 &db, int count_dmg, int32_t out[32]) {
  constexpr int32_t LOW_1 = 256, LOW = 512, LOW_HIGH = 768;
  constexpr int32_t DC_STEP = 128;
  constexpr float LUMA_SCALE = 128.0f / 24576.0f;
  const int w4 = x.num(6, 3), w12 = x.num(13, 3), w16 = x.num(16, 3), w24 = x.num(19, 2);
  const Ab w8 = K_CFIELD[x.num(9, 4)];
  int32_t dsum = 0;
  int p = hdz_head(x, db, count_dmg, 21, K_LUMA_TAB[x.num(0, 6)], DC_STEP * 8, LOW_1 << 2, LOW_1 * 3 / 2, LOW_1 * 2,
                   out, dsum);
  p = hdz_group(x, db, count_dmg, p, out + 4, 4, w4, w4, LOW << 2, LOW * 3 / 2, LOW * 2, dsum);
  p = hdz_group(x, db, count_dmg, p, out + 8, 4, w8.a, w8.b, p > 64 ? LOW << 3 : LOW << 2, LOW * 3 / 2, LOW * 2, dsum);
  p = hdz_group(x, db, count_dmg, p, out + 12, 4, w12, w12, p > 64 ? LOW << 3 : LOW << 2, LOW * 3 / 2, LOW * 2, dsum);
  const int32_t s16 = p > 64 ? LOW_HIGH << 2 : (p > 48 ? LOW_HIGH << 1 : LOW_HIGH);
  p = hdz_group(x, db, count_dmg, p, out + 16, 8, w16, w16, s16, 0, 0, dsum);
  hdz_group(x, db, count_dmg, p, out + 24, 8, w24, w24, LOW_HIGH, 0, 0, dsum);
  if (!count_dmg) return 0.0f;
  float h = 0.0f;
  for (uint32_t b = uint32_t(db.hi >> (64 - 21)); b;) {
    const int t = 31 - HDZ_CLZ(b);
    h += K_LUMA_HEADER[21 - 1 - t];
    b ^= 1u << t;
  }
  return 0.2f * (float(dsum) * (LUMA_SCALE / 8.0f) + h);
}

__device__ __forceinline__ float parse_chroma(const Bits128 &x, const Bits128 &db, int count_dmg, int32_t out[16]) {
  constexpr int32_t CLOW = 40;
  constexpr int32_t CDC_STEP = 32;
  constexpr float CHROMA_SCALE = 127.0f / 1920.0f;
  const int code = x.num(0, 5), w4 = x.num(5, 3), w8 = x.num(8, 2);
  const int colour = code != 0;
  const Lw lw = colour ? K_LUMA_TAB[code] : Lw{0, 0};
  int32_t dsum = 0;
  int p = hdz_head(x, db, count_dmg, 10, lw, CDC_STEP * 8, CLOW << 2, colour ? CLOW * 3 / 2 : 0,
                   colour ? CLOW * 2 : 0, out, dsum);
  p = hdz_group(x, db, count_dmg, colour ? p : 10, out + 4, 4, w4, w4, CLOW << 1, CLOW / 2, CLOW, dsum);
  hdz_group(x, db, count_dmg, p, out + 8, 8, w8, w8, CLOW, 0, 0, dsum);
  if (!count_dmg) return 0.0f;
  float h = 0.0f;
  for (uint32_t b = uint32_t(db.hi >> (64 - 10)); b;) {
    const int t = 31 - HDZ_CLZ(b);
    h += K_CHROMA_HEADER[10 - 1 - t];
    b ^= 1u << t;
  }
  return 0.2f * (float(dsum) * (CHROMA_SCALE / 8.0f) + h);
}

__device__ __forceinline__ float chroma_apart(const int32_t a[16], const int32_t b[16]) {
  constexpr float CHROMA_SCALE = 127.0f / 1920.0f;
  float s = 0.0f;
  for (int k = 0; k < 16; k++) {
    const float d = float(a[k] - b[k]);
    s += d * d;
  }
  return HDZ_SQRTF(s) * (CHROMA_SCALE / 8.0f);
}

__device__ __forceinline__ int same_bits_buf(const uint8_t *a, const uint8_t *b, int n) {
  uint8_t d = 0;
  for (int i = 0; i < n; i++) d |= uint8_t(a[i] ^ b[i]);
  return (d & 0x0fu) == 0;
}

__device__ __forceinline__ uint32_t clamp_u8(float v) {
  if (v < 0.0f) v = 0.0f;
  if (v > 255.0f) v = 255.0f;
  return uint32_t(int32_t(v));
}

__device__ __forceinline__ uint32_t ycbcr_to_rgbx(float y, float cb, float cr) {
  const float L = y + 128.0f;
  const uint32_t r = clamp_u8(L + 1.402f * cr);
  const uint32_t g = clamp_u8(L - 0.344f * cb - 0.714f * cr);
  const uint32_t b = clamp_u8(L + 1.772f * cb);
  return r | (g << 8) | (b << 16) | 0xff000000u;
}

// 4 threads per 16x8 unit (128 threads/block = 32 units/block):
//   Phase 1: lane 0 = luma 0, lane 1 = luma 1, lane 2 = Cb, lane 3 = Cr (parse + optional Hide)
//   Phase 2: lane i (0..3) computes lines i and 7-i of the 16x8 unit (vertical+horizontal IDCT + RGBX store)
extern "C" __global__ void hdz_decode_blocks(
    const uint8_t *__restrict__ cells,
    uint32_t n_cells,
    uint8_t *__restrict__ rgbx,
    int w,
    int units_per_row,
    int row0,
    int n_rows,
    int LC,
    int CC,
    int use_hide,
    int hide_unit_offset,
    uint8_t *__restrict__ h_age,
    uint8_t *__restrict__ h_shown,
    uint8_t *__restrict__ h_came,
    uint8_t *__restrict__ h_damaged,
    float hide_limit,
    float hide_colour) {
  __shared__ float s_coef[32][96];  // 12 KB: per unit, [0..31]=Y0, [32..63]=Y1, [64..79]=Cb, [80..95]=Cr

  const int tid = int(HDZ_TID_X());
  const int u_in_blk = tid >> 2;
  const int lane = tid & 3;
  const int unit_local = int(HDZ_BID_X()) * 32 + u_in_blk;
  const int total_units = n_rows * units_per_row;
  if (unit_local >= total_units) return;

  const int base_lane = (tid & 31) & ~3;
  const uint32_t gmask = 0xFu << base_lane;

  const int r_rel = unit_local / units_per_row;
  const int r = row0 + r_rel;
  const int u = unit_local - r_rel * units_per_row;
  const int U = 2 * (LC + CC);
  const uint32_t unit_cell_base = uint32_t(r * units_per_row + u) * uint32_t(U);

  const int blk_off = (lane < 2) ? (LC * lane) : (2 * LC + CC * (lane - 2));
  const int blk_len = (lane < 2) ? LC : CC;
  const uint8_t pad_val = use_hide ? 0xf0u : 0x00u;

  uint8_t blk_cells[24];
  uint8_t any_d = 0, car_d = 0;
  for (int i = 0; i < blk_len; i++) {
    const uint32_t idx = unit_cell_base + uint32_t(blk_off + i);
    const uint8_t c = idx < n_cells ? cells[idx] : pad_val;
    blk_cells[i] = c;
    any_d |= c;
    car_d |= uint8_t((c >> 2) & ~c);
  }
  const int has_any_d = (any_d & 0xf0u) != 0;
  const int has_car_d = (car_d & 0x30u) != 0;

  // Phase 1: parse each block on its lane, with optional Hide.
  int32_t coef[32];
  float dmg = 0.0f;
  const Bits128 xb = pack_block_cells(blk_cells, blk_len, 0);
  Bits128 db{0, 0};
  const int do_dmg = use_hide && has_any_d;
  if (do_dmg) db = pack_block_cells(blk_cells, blk_len, 1);

  if (lane < 2) {
    dmg = parse_luma(xb, db, do_dmg, coef);
  } else {
    dmg = parse_chroma(xb, db, do_dmg, coef);
  }

  if (use_hide) {
    const float dmg0 = hdz_shfl_f(gmask, dmg, base_lane + 0);
    const float dmg1 = hdz_shfl_f(gmask, dmg, base_lane + 1);
    const float dmg2 = hdz_shfl_f(gmask, dmg, base_lane + 2);
    const float dmg3 = hdz_shfl_f(gmask, dmg, base_lane + 3);
    const float colour_dmg = dmg2 + dmg3;
    const int whole0 = (dmg0 + colour_dmg) > hide_limit ? 1 : 0;
    const int whole1 = (dmg1 + colour_dmg) > hide_limit ? 1 : 0;
    const int any_whole = whole0 | whole1;

    float own = dmg;
    if (lane >= 2 && has_car_d) {
      int32_t tmp_cv[16];
      const Bits128 dbc = pack_block_cells(blk_cells, blk_len, 2);
      own = parse_chroma(xb, dbc, 1, tmp_cv);
    }

    const int h_unit = hide_unit_offset + r * units_per_row + u;
    if (lane == 0) h_damaged[h_unit] = uint8_t(whole0 + whole1);

    uint8_t *const age_ptr = h_age + 4 * h_unit + lane;
    uint8_t *const was_ptr = h_shown + uint32_t(h_unit) * uint32_t(U) + blk_off;
    uint8_t *const came_ptr = h_came + uint32_t(h_unit) * uint32_t(U) + blk_off;

    const float own2 = hdz_shfl_f(gmask, own, base_lane + 2);
    const float own3 = hdz_shfl_f(gmask, own, base_lane + 3);
    const int any_action = any_whole || (own2 > hide_colour) || (own3 > hide_colour);

    if (!any_action) {
      for (int i = 0; i < blk_len; i++) was_ptr[i] = blk_cells[i];
      *age_ptr = 0;
    } else if (lane < 2) {
      const int whole_me = lane == 0 ? whole0 : whole1;
      const uint8_t cur_age = *age_ptr;
      const int keep_l = whole_me && (cur_age < 2);
      *age_ptr = uint8_t(keep_l ? cur_age + 1 : 0);
      if (!keep_l) {
        for (int i = 0; i < blk_len; i++) was_ptr[i] = blk_cells[i];
      } else {
        uint8_t was_buf[24];
        for (int i = 0; i < blk_len; i++) was_buf[i] = was_ptr[i];
        if (!same_bits_buf(blk_cells, was_buf, blk_len)) {
          const Bits128 wb = pack_block_cells(was_buf, blk_len, 0);
          const Bits128 zdb{0, 0};
          parse_luma(wb, zdb, 0, coef);
        }
      }
    } else {
      const uint8_t cur_age = *age_ptr;
      int keep_c = (any_whole || (own > hide_colour)) && (cur_age < 4);
      int32_t shown_c[16];
      if (keep_c) {
        uint8_t was_buf[12];
        for (int i = 0; i < blk_len; i++) was_buf[i] = was_ptr[i];
        keep_c = !same_bits_buf(blk_cells, was_buf, blk_len);
        if (keep_c) {
          const Bits128 wb = pack_block_cells(was_buf, blk_len, 0);
          const Bits128 zdb{0, 0};
          parse_chroma(wb, zdb, 0, shown_c);
          keep_c = chroma_apart(coef, shown_c) > 20.0f;
        }
        if (keep_c && cur_age > 0) {
          uint8_t came_buf[12];
          for (int i = 0; i < blk_len; i++) came_buf[i] = came_ptr[i];
          keep_c = !same_bits_buf(blk_cells, came_buf, blk_len);
          if (keep_c) {
            int32_t other[16];
            const Bits128 cb = pack_block_cells(came_buf, blk_len, 0);
            const Bits128 zdb{0, 0};
            parse_chroma(cb, zdb, 0, other);
            keep_c = chroma_apart(coef, other) > 20.0f;
          }
        }
        if (keep_c) {
          for (int i = 0; i < blk_len; i++) came_ptr[i] = blk_cells[i];
        }
      }
      *age_ptr = uint8_t(keep_c ? cur_age + 1 : 0);
      if (keep_c) {
        for (int k = 0; k < 16; k++) coef[k] = shown_c[k];
      } else {
        for (int i = 0; i < blk_len; i++) was_ptr[i] = blk_cells[i];
      }
    }
  }

  // Publish scaled coefficients into shared memory for the 4-lane group.
  constexpr float LUMA_SCALE = 128.0f / 24576.0f;
  constexpr float CHROMA_SCALE = 127.0f / 1920.0f;
  float *const sc = s_coef[u_in_blk];
  if (lane < 2) {
    float *const dst = sc + 32 * lane;
    for (int k = 0; k < 32; k++) dst[k] = float(coef[k]) * LUMA_SCALE;
  } else {
    float *const dst = sc + 64 + 16 * (lane - 2);
    for (int k = 0; k < 16; k++) dst[k] = float(coef[k]) * CHROMA_SCALE;
  }
  HDZ_SYNCWARP(gmask);

  // Phase 2: lane i (0..3) computes pixel lines i and 7-i for all 16 columns of this unit.
  const int i = lane;
  const float d0 = K_DCT_D[0][i], d1 = K_DCT_D[1][i], d2 = K_DCT_D[2][i], d3 = K_DCT_D[3][i];
  const float d4 = K_DCT_D[4][i], d5 = K_DCT_D[5][i], d6 = K_DCT_D[6][i];

  // Luma 0 and Luma 1 vertical -> horizontal IDCT
  float y_top[16], y_bot[16];
  for (int j = 0; j < 2; j++) {
    const float *const c = sc + 32 * j;
    float te[8], to[8], be[8], bo[8];
    {
      const float e0 = c[0] * d0 + c[3] * d2 + c[10] * d4 + c[21] * d6;
      const float o0 = c[2] * d1 + c[9] * d3 + c[20] * d5;
      te[0] = e0 + o0; be[0] = e0 - o0;
      const float e1 = c[1] * d0 + c[8] * d2 + c[19] * d4;
      const float o1 = c[4] * d1 + c[11] * d3 + c[22] * d5;
      to[1] = e1 + o1; bo[1] = e1 - o1;
      const float e2 = c[5] * d0 + c[12] * d2 + c[23] * d4;
      const float o2 = c[7] * d1 + c[18] * d3;
      te[2] = e2 + o2; be[2] = e2 - o2;
      const float e3 = c[6] * d0 + c[17] * d2;
      const float o3 = c[13] * d1 + c[24] * d3;
      to[3] = e3 + o3; bo[3] = e3 - o3;
      const float e4 = c[14] * d0 + c[25] * d2;
      const float o4 = c[16] * d1 + c[31] * d3;
      te[4] = e4 + o4; be[4] = e4 - o4;
      const float e5 = c[15] * d0 + c[30] * d2;
      const float o5 = c[26] * d1;
      to[5] = e5 + o5; bo[5] = e5 - o5;
      const float e6 = c[27] * d0;
      const float o6 = c[29] * d1;
      te[6] = e6 + o6; be[6] = e6 - o6;
      const float e7 = c[28] * d0;
      to[7] = e7; bo[7] = e7;
    }
    const int base_x = j * 8;
    for (int n = 0; n < 4; n++) {
      const float h0 = K_DCT_D[0][n], h1 = K_DCT_D[1][n], h2 = K_DCT_D[2][n], h3 = K_DCT_D[3][n];
      const float h4 = K_DCT_D[4][n], h5 = K_DCT_D[5][n], h6 = K_DCT_D[6][n], h7 = K_DCT_D[7][n];
      const float t_ev = te[0] * h0 + te[2] * h2 + te[4] * h4 + te[6] * h6;
      const float t_od = to[1] * h1 + to[3] * h3 + to[5] * h5 + to[7] * h7;
      y_top[base_x + n] = t_ev + t_od;
      y_top[base_x + 7 - n] = t_ev - t_od;
      const float b_ev = be[0] * h0 + be[2] * h2 + be[4] * h4 + be[6] * h6;
      const float b_od = bo[1] * h1 + bo[3] * h3 + bo[5] * h5 + bo[7] * h7;
      y_bot[base_x + n] = b_ev + b_od;
      y_bot[base_x + 7 - n] = b_ev - b_od;
    }
  }

  // Cb and Cr vertical -> horizontal 16-pixel IDCT + RGBX conversion
  float cb_top[6], cb_bot[6], cr_top[6], cr_bot[6];
  for (int ch = 0; ch < 2; ch++) {
    const float *const c = sc + 64 + 16 * ch;
    float *const ft = ch == 0 ? cb_top : cr_top;
    float *const fb = ch == 0 ? cb_bot : cr_bot;
    const float e0 = c[0] * d0 + c[3] * d2 + c[10] * d4, o0 = c[2] * d1 + c[9] * d3;
    ft[0] = e0 + o0; fb[0] = e0 - o0;
    const float e1 = c[1] * d0 + c[8] * d2, o1 = c[4] * d1 + c[11] * d3;
    ft[1] = e1 + o1; fb[1] = e1 - o1;
    const float e2 = c[5] * d0 + c[12] * d2, o2 = c[7] * d1;
    ft[2] = e2 + o2; fb[2] = e2 - o2;
    const float e3 = c[6] * d0, o3 = c[13] * d1;
    ft[3] = e3 + o3; fb[3] = e3 - o3;
    ft[4] = c[14] * d0; fb[4] = ft[4];
    ft[5] = c[15] * d0; fb[5] = ft[5];
  }

  uint32_t *const out_top = reinterpret_cast<uint32_t *>(rgbx) + size_t(r * 8 + i) * size_t(w) + size_t(u * 16);
  uint32_t *const out_bot = reinterpret_cast<uint32_t *>(rgbx) + size_t(r * 8 + 7 - i) * size_t(w) + size_t(u * 16);
  for (int m = 0; m < 8; m++) {
    const float h0 = K_DCT_D2[0][m], h1 = K_DCT_D2[1][m], h2 = K_DCT_D2[2][m];
    const float h3 = K_DCT_D2[3][m], h4 = K_DCT_D2[4][m], h5 = K_DCT_D2[5][m];
    const float cbt_e = cb_top[0] * h0 + cb_top[2] * h2 + cb_top[4] * h4;
    const float cbt_o = cb_top[1] * h1 + cb_top[3] * h3 + cb_top[5] * h5;
    const float crt_e = cr_top[0] * h0 + cr_top[2] * h2 + cr_top[4] * h4;
    const float crt_o = cr_top[1] * h1 + cr_top[3] * h3 + cr_top[5] * h5;
    out_top[m] = ycbcr_to_rgbx(y_top[m], cbt_e + cbt_o, crt_e + crt_o);
    out_top[15 - m] = ycbcr_to_rgbx(y_top[15 - m], cbt_e - cbt_o, crt_e - crt_o);

    const float cbb_e = cb_bot[0] * h0 + cb_bot[2] * h2 + cb_bot[4] * h4;
    const float cbb_o = cb_bot[1] * h1 + cb_bot[3] * h3 + cb_bot[5] * h5;
    const float crb_e = cr_bot[0] * h0 + cr_bot[2] * h2 + cr_bot[4] * h4;
    const float crb_o = cr_bot[1] * h1 + cr_bot[3] * h3 + cr_bot[5] * h5;
    out_bot[m] = ycbcr_to_rgbx(y_bot[m], cbb_e + cbb_o, crb_e + crb_o);
    out_bot[15 - m] = ycbcr_to_rgbx(y_bot[15 - m], cbb_e - cbb_o, crb_e - crb_o);
  }
}

// =================================================================================================
// 2. POLYPHASE RESAMPLER (40 MS/s int16 IQ -> 27 or 17 MS/s complex<float>, 1 or 2 antennas)
// =================================================================================================

struct ResampleDcState {
  int32_t sum_i;
  int32_t sum_q;
  int32_t dc_blocks;
  int32_t pad;
  double mean_i;
  double mean_q;
};

// Grid: (num_segs, ants), Block: 256. Computes raw int32 I,Q sums for each 4096-sample segment.
extern "C" __global__ void hdz_resample_dc(
    const int16_t *__restrict__ iq_all,
    uint32_t pairs,
    uint32_t ant_stride_i16,
    uint64_t n0,
    int32_t *__restrict__ seg_sum_i,
    int32_t *__restrict__ seg_sum_q,
    int num_segs) {
  __shared__ int32_t si[256], sq[256];
  const int seg = int(HDZ_BID_X());
  const int ant = int(HDZ_BID_Y());
  const int tid = int(HDZ_TID_X());
  const uint64_t first_blk = n0 >> 12;
  const uint64_t blk_start = (first_blk + uint64_t(seg)) << 12;
  const uint64_t blk_end = blk_start + 4096ull;
  const uint32_t i0 = blk_start > n0 ? uint32_t(blk_start - n0) : 0u;
  const uint32_t i1 = blk_end < n0 + uint64_t(pairs) ? uint32_t(blk_end - n0) : pairs;

  const int16_t *const iq = iq_all + size_t(ant) * size_t(ant_stride_i16);
  int32_t ai = 0, aq = 0;
  for (uint32_t i = i0 + uint32_t(tid); i < i1; i += 256u) {
    ai += int32_t(iq[2 * i]);
    aq += int32_t(iq[2 * i + 1]);
  }
  si[tid] = ai;
  sq[tid] = aq;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) {
      si[tid] += si[tid + step];
      sq[tid] += sq[tid + step];
    }
    HDZ_SYNCTHREADS();
  }
  if (tid == 0) {
    seg_sum_i[ant * num_segs + seg] = si[0];
    seg_sum_q[ant * num_segs + seg] = sq[0];
  }
}

__constant__ double K_INV_DC[65] = {
    0.0,        1.0 / 1.0,  1.0 / 2.0,  1.0 / 3.0,  1.0 / 4.0,  1.0 / 5.0,  1.0 / 6.0,  1.0 / 7.0,
    1.0 / 8.0,  1.0 / 9.0,  1.0 / 10.0, 1.0 / 11.0, 1.0 / 12.0, 1.0 / 13.0, 1.0 / 14.0, 1.0 / 15.0,
    1.0 / 16.0, 1.0 / 17.0, 1.0 / 18.0, 1.0 / 19.0, 1.0 / 20.0, 1.0 / 21.0, 1.0 / 22.0, 1.0 / 23.0,
    1.0 / 24.0, 1.0 / 25.0, 1.0 / 26.0, 1.0 / 27.0, 1.0 / 28.0, 1.0 / 29.0, 1.0 / 30.0, 1.0 / 31.0,
    1.0 / 32.0, 1.0 / 33.0, 1.0 / 34.0, 1.0 / 35.0, 1.0 / 36.0, 1.0 / 37.0, 1.0 / 38.0, 1.0 / 39.0,
    1.0 / 40.0, 1.0 / 41.0, 1.0 / 42.0, 1.0 / 43.0, 1.0 / 44.0, 1.0 / 45.0, 1.0 / 46.0, 1.0 / 47.0,
    1.0 / 48.0, 1.0 / 49.0, 1.0 / 50.0, 1.0 / 51.0, 1.0 / 52.0, 1.0 / 53.0, 1.0 / 54.0, 1.0 / 55.0,
    1.0 / 56.0, 1.0 / 57.0, 1.0 / 58.0, 1.0 / 59.0, 1.0 / 60.0, 1.0 / 61.0, 1.0 / 62.0, 1.0 / 63.0,
    1.0 / 64.0,
};

// Grid: (ants, 1), Block: 1. Updates running DC block means across segments identically to resample.cpp (zero FP64 div).
extern "C" __global__ void hdz_resample_dc_scan(
    ResampleDcState *__restrict__ states,
    const int32_t *__restrict__ seg_sum_i,
    const int32_t *__restrict__ seg_sum_q,
    float *__restrict__ seg_mean_i,
    float *__restrict__ seg_mean_q,
    uint64_t n0,
    int num_segs) {
  const int ant = int(HDZ_BID_X());
  ResampleDcState st = states[ant];
  const uint64_t first_blk = n0 >> 12;
  for (int seg = 0; seg < num_segs; seg++) {
    const uint64_t blk_start = (first_blk + uint64_t(seg)) << 12;
    const uint64_t seg_n = blk_start > n0 ? blk_start : n0;
    if ((seg_n & 4095ull) == 0 && seg_n > 0) {
      const int k = st.dc_blocks < 64 ? st.dc_blocks + 1 : 64;
      const double inv_k = K_INV_DC[k];
      st.mean_i += (double(st.sum_i) * (1.0 / 4096.0) - st.mean_i) * inv_k;
      st.mean_q += (double(st.sum_q) * (1.0 / 4096.0) - st.mean_q) * inv_k;
      st.sum_i = 0;
      st.sum_q = 0;
      st.dc_blocks = k;
    }
    seg_mean_i[ant * num_segs + seg] = float(st.mean_i);
    seg_mean_q[ant * num_segs + seg] = float(st.mean_q);
    st.sum_i += seg_sum_i[ant * num_segs + seg];
    st.sum_q += seg_sum_q[ant * num_segs + seg];
  }
  states[ant] = st;
}

// Grid: ((pairs + 255) / 256, ants), Block: 256. Removes DC, mixes by exact 64-bit DDS NCO (zero FP64!).
extern "C" __global__ void hdz_resample_mix(
    const int16_t *__restrict__ iq_all,
    uint32_t pairs,
    uint32_t ant_stride_i16,
    const float *__restrict__ seg_mean_i,
    const float *__restrict__ seg_mean_q,
    int num_segs,
    uint64_t n0,
    uint64_t ph0_u64,
    uint64_t dph_u64,
    int do_mix,
    float *__restrict__ mix_r_all,
    float *__restrict__ mix_i_all,
    uint32_t mix_stride) {
  const uint32_t idx = HDZ_BID_X() * 256u + HDZ_TID_X();
  if (idx >= pairs) return;
  const int ant = int(HDZ_BID_Y());
  const uint64_t n_abs = n0 + uint64_t(idx);
  const int seg = int((n_abs >> 12) - (n0 >> 12));
  const float di = seg_mean_i[ant * num_segs + seg];
  const float dq = seg_mean_q[ant * num_segs + seg];
  const int16_t *const iq = iq_all + size_t(ant) * size_t(ant_stride_i16);
  const float a = float(iq[2 * idx]) - di;
  const float b = float(iq[2 * idx + 1]) - dq;
  float xr = a, xi = b;
  if (do_mix) {
    const int32_t ps = int32_t(uint32_t((ph0_u64 + dph_u64 * uint64_t(idx)) >> 32));
    const float ang = float(ps) * 1.4629180792671596e-9f;
    float sn, cs;
    hdz_sincosf(ang, sn, cs);
    xr = a * cs - b * sn;
    xi = a * sn + b * cs;
  }
  float *const mr = mix_r_all + size_t(ant) * size_t(mix_stride);
  float *const mi = mix_i_all + size_t(ant) * size_t(mix_stride);
  mr[23u + idx] = xr;
  mi[23u + idx] = xi;
}

// Grid: ((n_out + 255) / 256, ants), Block: 256. 24-tap polyphase FIR filter.
extern "C" __global__ void hdz_resample_fir(
    const float *__restrict__ h,
    const float *__restrict__ mix_r_all,
    const float *__restrict__ mix_i_all,
    uint32_t mix_stride,
    float *__restrict__ out_all,
    uint32_t out_stride_f32,
    uint32_t n_out,
    int64_t t0,
    int up) {
  const uint32_t k = HDZ_BID_X() * 256u + HDZ_TID_X();
  if (k >= n_out) return;
  const int ant = int(HDZ_BID_Y());
  const int64_t tk = t0 + int64_t(k) * 40ll;
  const int b = int(tk / int64_t(up));
  const int ph = int(tk - int64_t(b) * int64_t(up));
  const int base = b - 23;
  const float *const hp = h + ph * 24;
  const float *const xr = mix_r_all + size_t(ant) * size_t(mix_stride) + base;
  const float *const xi = mix_i_all + size_t(ant) * size_t(mix_stride) + base;
  float re = 0.0f, im = 0.0f;
#pragma unroll
  for (int j = 0; j < 24; j++) {
    const float hj = hp[j];
    re += hj * xr[j];
    im += hj * xi[j];
  }
  float *const dst = out_all + size_t(ant) * size_t(out_stride_f32);
  dst[2 * k] = re;
  dst[2 * k + 1] = im;
}

// Grid: (ants, 1), Block: 32. Moves last 23 mixed samples to [0..22] for the next call (safe even when pairs < 23).
extern "C" __global__ void hdz_resample_copy_hist(
    float *__restrict__ mix_r_all,
    float *__restrict__ mix_i_all,
    uint32_t mix_stride,
    uint32_t pairs) {
  const int tid = int(HDZ_TID_X());
  const int ant = int(HDZ_BID_X());
  float *const mr = mix_r_all + size_t(ant) * size_t(mix_stride);
  float *const mi = mix_i_all + size_t(ant) * size_t(mix_stride);
  float vr = 0.0f, vi = 0.0f;
  if (tid < 23) {
    vr = mr[pairs + uint32_t(tid)];
    vi = mi[pairs + uint32_t(tid)];
  }
  HDZ_SYNCWARP(0xffffffffu);
  if (tid < 23) {
    mr[tid] = vr;
    mi[tid] = vi;
  }
}

// =================================================================================================
// 3. OFDM EQUALIZER + MRC + 16QAM DEMAPPER + SYMBOL DOUBTS
// =================================================================================================

// Continual pilots relative to B0 = bin(-444) = 69: pil_off[i] = PILOTS[i] + 444.
__constant__ int16_t K_PIL_OFF[24] = {
    0, 44, 84, 132, 164, 204, 220, 244, 276, 308, 348, 388,
    500, 548, 572, 604, 628, 660, 708, 724, 756, 808, 848, 888,
};

__constant__ int8_t K_PIL_SIGN[24] = {
    1, -1, 1, 1, 1, -1, -1, -1, -1, -1, 1, 1,
    1, -1, -1, -1, -1, 1, -1, -1, 1, 1, 1, -1,
};

struct EqFreshMeta {
  float dc;
  float noise0;
  float noise1;
  int32_t slot;  // gain slot index [0..cap-1]
};

struct EqSymMeta {
  uint64_t sym;
  int32_t gain_slot;
  int32_t fresh_idx;   // >= 0 if this symbol computed fresh gain, else -1
  uint8_t ph;
  uint8_t flags;       // bit 0: reset_signal (Lock event occurred before this symbol)
  uint16_t band_slot;  // ring slot in d_band_ring_ [0..511] (used by _fe kernels)
};

struct EqSymOut {
  float scale[2];
  float err;
  float inner_share;
  float axes_share;
  float t_own;
  float own_share;
  float dl[6];     // 3 complex floats (re, im)
  float agree[2];  // 2-antenna MRC half signs
};

struct EqPersistState {
  double pow_avg;
  float signal[2];
  float pad[2];
};

// Grid: (n_fresh, ants), Block: 128. Computes channel_gain for each fresh slot into g_re/g_im/a2/dl_info/sig_p.
extern "C" __global__ void hdz_eq_channel_gain(
    const float *__restrict__ h2r_in,   // [n_fresh * ants * 112]
    const float *__restrict__ h2i_in,   // [n_fresh * ants * 112]
    const float *__restrict__ cnt_in,   // [n_fresh * 112]
    const EqFreshMeta *__restrict__ meta,
    int n_fresh,
    int ants,
    int narrow,
    float *__restrict__ g_re_slots,     // [num_slots * ants * 896]
    float *__restrict__ g_im_slots,     // [num_slots * ants * 896]
    float *__restrict__ a2_slots,       // [num_slots * ants * 896] (used when ants == 2)
    float *__restrict__ dl_info_slots,  // [num_slots * ants * 3] = (amp[54], ur[54], ui[54])
    float *__restrict__ sig_p_out) {    // [n_fresh * ants]
  __shared__ float s_amp[113], s_ur[112], s_ui[112];

  const int f = int(HDZ_BID_X());
  const int ant = int(HDZ_BID_Y());
  const int tid = int(HDZ_TID_X());
  const int slot = meta[f].slot;

  const float *const h2r = h2r_in + (f * ants + ant) * 112;
  const float *const h2i = h2i_in + (f * ants + ant) * 112;
  const float *const cnt = cnt_in + f * 112;

  if (tid < 112) {
    const float cn = cnt[tid];
    const float hr = cn > 0.0f ? h2r[tid] / cn : 1.0f;
    const float hi = cn > 0.0f ? h2i[tid] / cn : 0.0f;
    const float m = HDZ_SQRTF(hr * hr + hi * hi);
    const float c = m > 0.0f ? hr / m : 1.0f;
    s_amp[tid] = HDZ_SQRTF(m);
    s_ur[tid] = HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f + c) * 0.5f));
    s_ui[tid] = hdz_copysignf(HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f - c) * 0.5f)), hi);
  }
  HDZ_SYNCTHREADS();

  if (tid == 0) {
    // dc_comb(dc)
    const float dc = meta[f].dc;
    const float vn = (dc + 444.0f) * 0.125f;
    const int dn = vn >= 0.0f ? int(vn + 0.5f) : int(vn - 0.5f);
    const int fill = (dn > 0 && dn < 111 && hdz_fabsf(float(-444 + 8 * dn) - dc) <= 1.5f) ? dn : -1;
    float tr = 1.0f, ti = 0.0f;
    if (narrow || fill >= 0) {
      float sr = 0.0f, si = 0.0f;
      for (int n = 0; n < 111; n++) {
        const float ar = s_ur[n + 1] * s_ur[n] + s_ui[n + 1] * s_ui[n];
        const float ai = s_ui[n + 1] * s_ur[n] - s_ur[n + 1] * s_ui[n];
        sr += ar * ar - ai * ai;
        si += 2.0f * ar * ai;
      }
      const float m = HDZ_SQRTF(sr * sr + si * si);
      const float c = m > 0.0f ? sr / m : 1.0f;
      tr = HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f + c) * 0.5f));
      ti = hdz_copysignf(HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f - c) * 0.5f)), si);
    }
    if (fill >= 0) {
      const int a = fill - 1, b = fill + 1;
      const float t2r = tr * tr - ti * ti, t2i = 2.0f * tr * ti;
      const float s = (s_ur[b] * (s_ur[a] * t2r - s_ui[a] * t2i) + s_ui[b] * (s_ur[a] * t2i + s_ui[a] * t2r)) < 0.0f
                          ? -1.0f : 1.0f;
      const float rr = s_ur[a] * tr - s_ui[a] * ti + s * (s_ur[b] * tr + s_ui[b] * ti);
      const float ri = s_ur[a] * ti + s_ui[a] * tr + s * (s_ui[b] * tr - s_ur[b] * ti);
      const float m = HDZ_SQRTF(rr * rr + ri * ri);
      if (m > 0.0f) s_ur[fill] = rr / m, s_ui[fill] = ri / m;
      s_amp[fill] = (s_amp[a] + s_amp[b]) * 0.5f;
    }
    s_amp[112] = s_amp[111];
    // unwrap
    const float utr = narrow ? tr : 1.0f, uti = narrow ? ti : 0.0f;
    float pr = s_ur[0], pi = s_ui[0], sign = 1.0f;
    for (int n = 1; n < 112; n++) {
      const float d = (s_ur[n] * pr + s_ui[n] * pi) * utr + (s_ui[n] * pr - s_ur[n] * pi) * uti;
      pr = s_ur[n];
      pi = s_ui[n];
      if (d < 0.0f) sign = -sign;
      s_ur[n] *= sign;
      s_ui[n] *= sign;
    }
    // Mean comb power for status signal_[ant]
    float p = 0.0f;
    for (int n = 0; n < 112; n++) p += s_amp[n] * s_amp[n];
    sig_p_out[f * ants + ant] = p * (1.0f / 112.0f);
    // Data-link reference comb carrier dl_n = 54
    float *const dli = dl_info_slots + (slot * ants + ant) * 3;
    dli[0] = s_amp[54];
    dli[1] = s_ur[54];
    dli[2] = s_ui[54];
  }
  HDZ_SYNCTHREADS();

  if (tid < 112) {
    float sr = 1.0f, si = 0.0f;
    if (tid < 111) {
      sr = s_ur[tid + 1] * s_ur[tid] + s_ui[tid + 1] * s_ui[tid];
      si = s_ui[tid + 1] * s_ur[tid] - s_ur[tid + 1] * s_ui[tid];
    }
    for (int k = 0; k < 3; k++) {
      const float c = sr;
      sr = HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f + c) * 0.5f));
      si = hdz_copysignf(HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f - c) * 0.5f)), si);
    }
    const float da = (s_amp[tid + 1] - s_amp[tid]) * 0.125f;
    const float s1r = sr, s1i = -si;
    float pr = s_ur[tid], pi = -s_ui[tid];
    float *const gr = g_re_slots + (slot * ants + ant) * 896 + 8 * tid;
    float *const gi = g_im_slots + (slot * ants + ant) * 896 + 8 * tid;
    float *const a2 = ants == 2 ? (a2_slots + (slot * 2 + ant) * 896 + 8 * tid) : nullptr;
    for (int i = 0; i < 8; i++) {
      const float amp_i = s_amp[tid] + da * float(i);
      const float inv = 1.0f / (amp_i + 1e-30f);
      gr[i] = pr * inv;
      gi[i] = pi * inv;
      if (a2) a2[i] = amp_i * amp_i;
      const float t = pr * s1r - pi * s1i;
      pi = pr * s1i + pi * s1r;
      pr = t;
    }
  }
}

// Grid: (n_fresh, 1), Block: 256. Two-antenna MRC weight computation (mrc.h weigh).
extern "C" __global__ void hdz_eq_mrc_weigh(
    const EqFreshMeta *__restrict__ meta,
    float *__restrict__ g_re_slots,   // in-place weighted: [num_slots * 2 * 896]
    float *__restrict__ g_im_slots,
    const float *__restrict__ a2_slots,
    float *__restrict__ sum2_slots,   // [num_slots * 896]
    float *__restrict__ mrc_w_slots) {  // [num_slots * 2]
  const int f = int(HDZ_BID_X());
  const int tid = int(HDZ_TID_X());
  const int slot = meta[f].slot;
  const float n0 = meta[f].noise0, n1 = meta[f].noise1;
  const float big = 1e9f / (hdz_fmaxf(n0, n1) + 1e-30f);
  const float w0 = n0 > 0.0f ? hdz_fminf(1.0f / n0, big) : big;
  const float w1 = n1 > 0.0f ? hdz_fminf(1.0f / n1, big) : big;
  if (tid == 0) {
    mrc_w_slots[slot * 2 + 0] = w0;
    mrc_w_slots[slot * 2 + 1] = w1;
  }
  float *const g0r = g_re_slots + (slot * 2 + 0) * 896;
  float *const g0i = g_im_slots + (slot * 2 + 0) * 896;
  float *const g1r = g_re_slots + (slot * 2 + 1) * 896;
  float *const g1i = g_im_slots + (slot * 2 + 1) * 896;
  const float *const a0 = a2_slots + (slot * 2 + 0) * 896;
  const float *const a1 = a2_slots + (slot * 2 + 1) * 896;
  float *const s2 = sum2_slots + slot * 896;
  for (int j = tid; j < 896; j += 256) {
    const float q0 = a0[j] * w0, q1 = a1[j] * w1;
    const float inv = 1.0f / (q0 + q1 + 1e-30f);
    const float k0 = q0 * inv, k1 = q1 * inv;
    g0r[j] *= k0; g0i[j] *= k0;
    g1r[j] *= k1; g1i[j] *= k1;
    s2[j] = (q0 + q1) * (q0 + q1);
  }
}

// Grid: (M, 1), Block: 256. Equalizes each symbol's 889 carriers (1 or 2 ants), computes pw, pilot votes, dl[0..2].
extern "C" __global__ void hdz_eq_combine(
    const float *__restrict__ bands,        // [M * ants * 896 * 2]
    const EqSymMeta *__restrict__ sym_meta,
    const float *__restrict__ scale_f,      // [889]
    const float *__restrict__ g_re_slots,
    const float *__restrict__ g_im_slots,
    const float *__restrict__ sum2_slots,
    const float *__restrict__ mrc_w_slots,
    const float *__restrict__ dl_info_slots,
    int ants,
    int n_scale,
    float *__restrict__ eq_out,             // [M * 896 * 2] (re, im pairs)
    float *__restrict__ sym_pw,             // [M]
    int32_t *__restrict__ sym_vote,         // [M * 2]
    float *__restrict__ sym_dl,             // [M * 6]
    float *__restrict__ sym_agree) {        // [M * 2]
  __shared__ float s_red0[256], s_red1[256];
  __shared__ float s_eq_re[896];

  const int k = int(HDZ_BID_X());
  const int tid = int(HDZ_TID_X());
  const int slot = sym_meta[k].gain_slot;
  float *const eo = eq_out + size_t(k) * 896u * 2u;

  float pw_acc = 0.0f;
  float ag0 = 1.0f, ag1 = 1.0f;

  if (ants == 1) {
    const float *const x = bands + size_t(k) * 896u * 2u;
    const float *const gr = g_re_slots + size_t(slot) * 896u;
    const float *const gi = g_im_slots + size_t(slot) * 896u;
    for (int j = tid; j < 889; j += 256) {
      const float a = x[2 * j], b = x[2 * j + 1];
      const float re = a * gr[j] - b * gi[j], im = a * gi[j] + b * gr[j];
      eo[2 * j] = re;
      eo[2 * j + 1] = im;
      s_eq_re[j] = re;
      pw_acc += scale_f[j] * (re * re + im * im);
    }
  } else {
    const float *const x0 = bands + size_t(k * 2 + 0) * 896u * 2u;
    const float *const x1 = bands + size_t(k * 2 + 1) * 896u * 2u;
    const float *const g0r = g_re_slots + size_t(slot * 2 + 0) * 896u;
    const float *const g0i = g_im_slots + size_t(slot * 2 + 0) * 896u;
    const float *const g1r = g_re_slots + size_t(slot * 2 + 1) * 896u;
    const float *const g1i = g_im_slots + size_t(slot * 2 + 1) * 896u;
    const float *const s2 = sum2_slots + size_t(slot) * 896u;
    float c0 = 0.0f, c1 = 0.0f;
    float y0r[4], y0i[4], y1r[4], y1i[4];
    int n_it = 0;
    for (int j = tid; j < 889; j += 256, n_it++) {
      const float ar = x0[2 * j], ai = x0[2 * j + 1];
      const float br = x1[2 * j], bi = x1[2 * j + 1];
      y0r[n_it] = ar * g0r[j] - ai * g0i[j];
      y0i[n_it] = ar * g0i[j] + ai * g0r[j];
      y1r[n_it] = br * g1r[j] - bi * g1i[j];
      y1i[n_it] = br * g1i[j] + bi * g1r[j];
      const float prod = (y0r[n_it] * y1r[n_it] + y0i[n_it] * y1i[n_it]) * s2[j];
      if (j < 444) c0 += prod;
      else c1 += prod;
    }
    s_red0[tid] = c0;
    s_red1[tid] = c1;
    HDZ_SYNCTHREADS();
    for (int step = 128; step > 0; step >>= 1) {
      if (tid < step) {
        s_red0[tid] += s_red0[tid + step];
        s_red1[tid] += s_red1[tid + step];
      }
      HDZ_SYNCTHREADS();
    }
    ag0 = s_red0[0] < 0.0f ? -1.0f : 1.0f;
    ag1 = s_red1[0] < 0.0f ? -1.0f : 1.0f;
    n_it = 0;
    for (int j = tid; j < 889; j += 256, n_it++) {
      const float sg = j < 444 ? ag0 : ag1;
      const float re = y0r[n_it] + sg * y1r[n_it];
      const float im = y0i[n_it] + sg * y1i[n_it];
      eo[2 * j] = re;
      eo[2 * j + 1] = im;
      s_eq_re[j] = re;
      pw_acc += scale_f[j] * (re * re + im * im);
    }
  }

  s_red0[tid] = pw_acc;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) s_red0[tid] += s_red0[tid + step];
    HDZ_SYNCTHREADS();
  }

  if (tid == 0) {
    sym_pw[k] = s_red0[0] / float(n_scale);
    sym_agree[2 * k + 0] = ag0;
    sym_agree[2 * k + 1] = ag1;
    int v0 = 0, v1 = 0;
    for (int i = 0; i < 12; i++) v0 += int(K_PIL_SIGN[i]) * (s_eq_re[K_PIL_OFF[i]] > 0.0f ? 1 : -1);
    for (int i = 12; i < 24; i++) v1 += int(K_PIL_SIGN[i]) * (s_eq_re[K_PIL_OFF[i]] > 0.0f ? 1 : -1);
    sym_vote[2 * k + 0] = v0;
    sym_vote[2 * k + 1] = v1;

    // Data-link carriers -9, -10, -11 -> offsets 435, 434, 433
    float *const dl = sym_dl + 6 * k;
    if (ants == 1) {
      const float *const x = bands + size_t(k) * 896u * 2u;
      const float *const dli = dl_info_slots + slot * 3;
      const float inv = 1.0f / (dli[0] + 1e-30f);
      const float hr = dli[1] * inv, hi = -dli[2] * inv;
      for (int i = 0; i < 3; i++) {
        const int j = 435 - i;
        const float ar = x[2 * j], ai = x[2 * j + 1];
        dl[2 * i] = ar * hr - ai * hi;
        dl[2 * i + 1] = ar * hi + ai * hr;
      }
    } else {
      const float *const x0 = bands + size_t(k * 2 + 0) * 896u * 2u;
      const float *const x1 = bands + size_t(k * 2 + 1) * 896u * 2u;
      const float *const dli0 = dl_info_slots + (slot * 2 + 0) * 3;
      const float *const dli1 = dl_info_slots + (slot * 2 + 1) * 3;
      const float w0 = mrc_w_slots[slot * 2 + 0], w1 = mrc_w_slots[slot * 2 + 1];
      const float k0 = dli0[0] * dli0[0] * w0;
      const float k1 = dli1[0] * dli1[0] * w1 * ag0;
      const float inv = 1.0f / (hdz_fabsf(k0) + hdz_fabsf(k1) + 1e-30f);
      const float c0 = k0 * inv / (dli0[0] + 1e-30f);
      const float c1 = k1 * inv / (dli1[0] + 1e-30f);
      const float h0r = dli0[1] * c0, h0i = -dli0[2] * c0;
      const float h1r = dli1[1] * c1, h1i = -dli1[2] * c1;
      for (int i = 0; i < 3; i++) {
        const int j = 435 - i;
        const float ar = x0[2 * j], ai = x0[2 * j + 1];
        const float br = x1[2 * j], bi = x1[2 * j + 1];
        dl[2 * i] = (ar * h0r - ai * h0i) + (br * h1r - bi * h1i);
        dl[2 * i + 1] = (ar * h0i + ai * h0r) + (br * h1i + bi * h1r);
      }
    }
  }
}

// Grid: (1, 1), Block: 1. Updates running pow_avg & signal_[2], computes scale[2] & t_own & scales dl[0..2].
extern "C" __global__ void hdz_eq_pow_scan(
    EqPersistState *__restrict__ st,
    const EqSymMeta *__restrict__ sym_meta,
    const float *__restrict__ sym_pw,
    const int32_t *__restrict__ sym_vote,
    const float *__restrict__ sig_p_in,
    const float *__restrict__ sym_dl,
    const float *__restrict__ sym_agree,
    int M,
    int ants,
    EqSymOut *__restrict__ sym_out) {
  double pow_avg = st->pow_avg;
  float sig0 = st->signal[0], sig1 = st->signal[1];
  for (int k = 0; k < M; k++) {
    const int fi = sym_meta[k].fresh_idx;
    if (fi >= 0) {
      const float p0 = sig_p_in[fi * ants + 0];
      sig0 = sig0 <= 0.0f ? p0 : sig0 + (p0 - sig0) * (1.0f / 64.0f);
      if (ants == 2) {
        const float p1 = sig_p_in[fi * ants + 1];
        sig1 = sig1 <= 0.0f ? p1 : sig1 + (p1 - sig1) * (1.0f / 64.0f);
      }
    }
    const double pw = double(sym_pw[k]);
    pow_avg = sym_meta[k].sym == 0 ? pw : pow_avg + (pw - pow_avg) * (1.0 / 64.0);
    const double inv_s = 1.0 / HDZ_SQRTD(pow_avg);
    const float sc0 = float((sym_vote[2 * k + 0] < 0 ? -1.0 : 1.0) * inv_s);
    const float sc1 = float((sym_vote[2 * k + 1] < 0 ? -1.0 : 1.0) * inv_s);
    sym_out[k].scale[0] = sc0;
    sym_out[k].scale[1] = sc1;
    sym_out[k].t_own = 0.67f * HDZ_SQRTF(float(pw / pow_avg));
    for (int i = 0; i < 6; i++) sym_out[k].dl[i] = sym_dl[6 * k + i] * sc0;
    sym_out[k].agree[0] = sym_agree[2 * k + 0];
    sym_out[k].agree[1] = sym_agree[2 * k + 1];
  }
  st->pow_avg = pow_avg;
  st->signal[0] = sig0;
  st->signal[1] = sig1;
}

// Grid: (M, 1), Block: 256. Computes inner/axes/err/own_share + 16QAM demap + XOR + optional symbol doubts.
extern "C" __global__ void hdz_eq_demap(
    const float *__restrict__ eq_in,        // [M * 896 * 2]
    const EqSymMeta *__restrict__ sym_meta,
    const float *__restrict__ all_data_f,   // [889]
    const uint8_t *__restrict__ gx_tab,     // [4 * 889]
    int n_all_data,
    int do_doubt,
    EqSymOut *__restrict__ sym_out,         // [M] (in: scale, t_own; out: err, inner/axes/own_share)
    uint8_t *__restrict__ cells_out) {      // [M * 896] (carrier j -> index 888 - j)
  __shared__ float s_in[256], s_ax[256], s_er[256];
  __shared__ int32_t s_own[256];

  const int k = int(HDZ_BID_X());
  const int tid = int(HDZ_TID_X());
  const float *const z = eq_in + size_t(k) * 896u * 2u;
  const float sc0 = sym_out[k].scale[0], sc1 = sym_out[k].scale[1], t_own = sym_out[k].t_own;
  const int ph = int(sym_meta[k].ph);
  const uint8_t *const gx = gx_tab + ph * 889;

  float inf = 0.0f, axf = 0.0f, err = 0.0f;
  int32_t own_cnt = 0;
  float r_re[4], r_im[4];
  int n_it = 0;
  for (int j = tid; j < 889; j += 256, n_it++) {
    const float sc = j < 444 ? sc0 : sc1;
    const float re = z[2 * j] * sc, im = z[2 * j + 1] * sc;
    r_re[n_it] = re;
    r_im[n_it] = im;
    const float m = all_data_f[j];
    const float ar = hdz_fabsf(re), ai = hdz_fabsf(im);
    const float hi = hdz_fmaxf(ar, ai), lo = hdz_fminf(ar, ai);
    if ((hi <= 0.67f) && (hdz_fminf(re, im) != -0.67f)) inf += m;
    if (lo < 0.41421356f * hi) axf += m;
    const float er = ar - (ar > 0.67f ? 0.894f : 0.447f);
    const float ei = ai - (ai > 0.67f ? 0.894f : 0.447f);
    err += m * (er * er + ei * ei);
    if (m > 0.0f && hi <= t_own) own_cnt++;
  }
  s_in[tid] = inf;
  s_ax[tid] = axf;
  s_er[tid] = err;
  s_own[tid] = own_cnt;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) {
      s_in[tid] += s_in[tid + step];
      s_ax[tid] += s_ax[tid + step];
      s_er[tid] += s_er[tid + step];
      s_own[tid] += s_own[tid + step];
    }
    HDZ_SYNCTHREADS();
  }

  const float total_err = s_er[0];
  if (tid == 0) {
    const float n = float(n_all_data);
    sym_out[k].err = total_err;
    sym_out[k].inner_share = s_in[0] / n;
    sym_out[k].axes_share = 2.0f * (s_ax[0] / n) - 1.0f;
    sym_out[k].own_share = float(s_own[0]) / n;
  }

  // Pass 2: 16QAM demap + XOR + optional symbol doubts using registers r_re/r_im
  const float inv_mean = float(n_all_data) / hdz_fmaxf(total_err, 1e-9f);
  const float u = 0.447f * inv_mean;
  const float ks = 4.0f * u, kl = 2.0f * u;
  uint8_t *const cout = cells_out + size_t(k) * 896u;
  n_it = 0;
  for (int j = tid; j < 889; j += 256, n_it++) {
    const float re = r_re[n_it], im = r_im[n_it];
    uint8_t b = uint8_t((re > 0.0f ? 1 : 0) | ((im > 0.0f ? 1 : 0) << 1) |
                        (((re <= -0.67f) || (re > 0.67f)) ? 4 : 0) |
                        (((im <= -0.67f) || (im > 0.67f)) ? 8 : 0)) ^ gx[j];
    if (do_doubt) {
      const float ar = hdz_fabsf(re), ai = hdz_fabsf(im);
      const uint8_t sd = (hdz_fminf(ar, ai) * ks < 3.0f) ? 0x10u : 0u;
      const uint8_t ld = (hdz_fminf(hdz_fabsf(ar - 0.67f), hdz_fabsf(ai - 0.67f)) * kl < 3.0f) ? 0x20u : 0u;
      const uint8_t f = uint8_t(sd | ld);
      b |= uint8_t(f | (f << 2));
    }
    cout[888 - j] = b;
  }
  if (tid < 7) cout[889 + tid] = 0;
}

// =================================================================================================
// 4. RING-BUFFER POLYPHASE RESAMPLER OUTPUT (writes directly into VRAM FrontEnd d_ring_)
// =================================================================================================

// Grid: ((n_out + 255) / 256, ants), Block: 256. Same 24-tap polyphase FIR as hdz_resample_fir,
// writing directly into circular VRAM ring_[ants][524288] at (ny0 + k) & 524287.
extern "C" __global__ void hdz_resample_fir_ring(
    const float *__restrict__ h,
    const float *__restrict__ mix_r_all,
    const float *__restrict__ mix_i_all,
    uint32_t mix_stride,
    float *__restrict__ ring_all,       // [ants * 524288 * 2]
    uint64_t ny0,
    uint32_t n_out,
    int64_t t0,
    int up) {
  const uint32_t k = HDZ_BID_X() * 256u + HDZ_TID_X();
  if (k >= n_out) return;
  const int ant = int(HDZ_BID_Y());
  const int64_t tk = t0 + int64_t(k) * 40ll;
  const int b = int(tk / int64_t(up));
  const int ph = int(tk - int64_t(b) * int64_t(up));
  const int base = b - 23;
  const float *const hp = h + ph * 24;
  const float *const xr = mix_r_all + size_t(ant) * size_t(mix_stride) + base;
  const float *const xi = mix_i_all + size_t(ant) * size_t(mix_stride) + base;
  float re = 0.0f, im = 0.0f;
#pragma unroll
  for (int j = 0; j < 24; j++) {
    const float hj = hp[j];
    re += hj * xr[j];
    im += hj * xi[j];
  }
  const uint32_t dst_idx = uint32_t((ny0 + uint64_t(k)) & 524287ull);
  float *const dst = ring_all + (size_t(ant) * 524288ull + size_t(dst_idx)) * 2ull;
  dst[0] = re;
  dst[1] = im;
}

// Per-chunk dynamic arguments uploaded once via H2D so the entire steady-state FrontEnd pipeline can run
// inside ONE single captured CUDA Graph (eliminating 15x per-kernel WDDM launch overhead across 9+ feeds!).
struct GpuFeChunkArgs {
  uint64_t n0;
  int64_t t0;
  uint64_t ny0;
  uint64_t ny_new;
  uint64_t ph0_u64;
  uint64_t dph_u64;
  uint64_t fb_frames;
  uint32_t pairs;
  uint32_t ant_stride_i16;
  uint32_t n_out;
  int32_t num_segs;
  int32_t do_mix;
  int32_t do_doubt;
  uint32_t fb_prefix_asks;
  uint32_t fb_moves_read;
};

// Graph-capturable Resampler kernels reading per-chunk scalars from GpuFeChunkArgs:
extern "C" __global__ void hdz_resample_dc_fe(
    const int16_t *__restrict__ iq_all,
    const GpuFeChunkArgs *__restrict__ args,
    int32_t *__restrict__ seg_sum_i,
    int32_t *__restrict__ seg_sum_q) {
  const int seg = int(HDZ_BID_X());
  const int num_segs = args->num_segs;
  if (seg >= num_segs) return;
  __shared__ int32_t si[256], sq[256];
  const int ant = int(HDZ_BID_Y());
  const int tid = int(HDZ_TID_X());
  const uint64_t n0 = args->n0;
  const uint32_t pairs = args->pairs;
  const uint64_t first_blk = n0 >> 12;
  const uint64_t blk_start = (first_blk + uint64_t(seg)) << 12;
  const uint64_t blk_end = blk_start + 4096ull;
  const uint32_t i0 = blk_start > n0 ? uint32_t(blk_start - n0) : 0u;
  const uint32_t i1 = blk_end < n0 + uint64_t(pairs) ? uint32_t(blk_end - n0) : pairs;

  const int16_t *const iq = iq_all + size_t(ant) * size_t(args->ant_stride_i16);
  int32_t ai = 0, aq = 0;
  for (uint32_t i = i0 + uint32_t(tid); i < i1; i += 256u) {
    ai += int32_t(iq[2 * i]);
    aq += int32_t(iq[2 * i + 1]);
  }
  si[tid] = ai;
  sq[tid] = aq;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) {
      si[tid] += si[tid + step];
      sq[tid] += sq[tid + step];
    }
    HDZ_SYNCTHREADS();
  }
  if (tid == 0) {
    seg_sum_i[ant * num_segs + seg] = si[0];
    seg_sum_q[ant * num_segs + seg] = sq[0];
  }
}

// Grid: (ants, 1), Block: 128. Shared-memory coalesced DC block mean scan (zero FP64 div).
extern "C" __global__ void hdz_resample_dc_scan_fe(
    ResampleDcState *__restrict__ states,
    const int32_t *__restrict__ seg_sum_i,
    const int32_t *__restrict__ seg_sum_q,
    float *__restrict__ seg_mean_i,
    float *__restrict__ seg_mean_q,
    const GpuFeChunkArgs *__restrict__ args) {
  __shared__ int32_t s_si[144], s_sq[144];
  __shared__ float s_mi[144], s_mq[144];
  const int ant = int(HDZ_BID_X());
  const int tid = int(HDZ_TID_X());
  const int num_segs = args->num_segs;
  const uint64_t n0 = args->n0;

  for (int seg = tid; seg < num_segs; seg += 128) {
    s_si[seg] = seg_sum_i[ant * num_segs + seg];
    s_sq[seg] = seg_sum_q[ant * num_segs + seg];
  }
  HDZ_SYNCTHREADS();

  if (tid == 0) {
    ResampleDcState st = states[ant];
    const uint64_t first_blk = n0 >> 12;
    for (int seg = 0; seg < num_segs; seg++) {
      const uint64_t blk_start = (first_blk + uint64_t(seg)) << 12;
      const uint64_t seg_n = blk_start > n0 ? blk_start : n0;
      if ((seg_n & 4095ull) == 0 && seg_n > 0) {
        const int k = st.dc_blocks < 64 ? st.dc_blocks + 1 : 64;
        const double inv_k = K_INV_DC[k];
        st.mean_i += (double(st.sum_i) * (1.0 / 4096.0) - st.mean_i) * inv_k;
        st.mean_q += (double(st.sum_q) * (1.0 / 4096.0) - st.mean_q) * inv_k;
        st.sum_i = 0;
        st.sum_q = 0;
        st.dc_blocks = k;
      }
      s_mi[seg] = float(st.mean_i);
      s_mq[seg] = float(st.mean_q);
      st.sum_i += s_si[seg];
      st.sum_q += s_sq[seg];
    }
    states[ant] = st;
  }
  HDZ_SYNCTHREADS();

  for (int seg = tid; seg < num_segs; seg += 128) {
    seg_mean_i[ant * num_segs + seg] = s_mi[seg];
    seg_mean_q[ant * num_segs + seg] = s_mq[seg];
  }
}

extern "C" __global__ void hdz_resample_mix_fe(
    const int16_t *__restrict__ iq_all,
    const float *__restrict__ seg_mean_i,
    const float *__restrict__ seg_mean_q,
    const GpuFeChunkArgs *__restrict__ args,
    float *__restrict__ mix_r_all,
    float *__restrict__ mix_i_all,
    uint32_t mix_stride) {
  const uint32_t idx = HDZ_BID_X() * 256u + HDZ_TID_X();
  if (idx >= args->pairs) return;
  const int ant = int(HDZ_BID_Y());
  const uint64_t n0 = args->n0;
  const int num_segs = args->num_segs;
  const uint64_t n_abs = n0 + uint64_t(idx);
  const int seg = int((n_abs >> 12) - (n0 >> 12));
  const float di = seg_mean_i[ant * num_segs + seg];
  const float dq = seg_mean_q[ant * num_segs + seg];
  const int16_t *const iq = iq_all + size_t(ant) * size_t(args->ant_stride_i16);
  const float a = float(iq[2 * idx]) - di;
  const float b = float(iq[2 * idx + 1]) - dq;
  float xr = a, xi = b;
  if (args->do_mix) {
    const int32_t ps = int32_t(uint32_t((args->ph0_u64 + args->dph_u64 * uint64_t(idx)) >> 32));
    float sn, cs;
    hdz_sincosf(float(ps) * 1.4629180792671596e-9f, sn, cs);
    xr = a * cs - b * sn;
    xi = a * sn + b * cs;
  }
  float *const mr = mix_r_all + size_t(ant) * size_t(mix_stride);
  float *const mi = mix_i_all + size_t(ant) * size_t(mix_stride);
  mr[23u + idx] = xr;
  mi[23u + idx] = xi;
}

extern "C" __global__ void hdz_resample_fir_ring_fe(
    const float *__restrict__ h,
    const float *__restrict__ mix_r_all,
    const float *__restrict__ mix_i_all,
    uint32_t mix_stride,
    float *__restrict__ ring_all,
    const GpuFeChunkArgs *__restrict__ args,
    int up) {
  const uint32_t k = HDZ_BID_X() * 256u + HDZ_TID_X();
  if (k >= args->n_out) return;
  const int ant = int(HDZ_BID_Y());
  const int64_t tk = args->t0 + int64_t(k) * 40ll;
  const int b = int(tk / int64_t(up));
  const int ph = int(tk - int64_t(b) * int64_t(up));
  const int base = b - 23;
  const float *const hp = h + ph * 24;
  const float *const xr = mix_r_all + size_t(ant) * size_t(mix_stride) + base;
  const float *const xi = mix_i_all + size_t(ant) * size_t(mix_stride) + base;
  float re = 0.0f, im = 0.0f;
#pragma unroll
  for (int j = 0; j < 24; j++) {
    const float hj = hp[j];
    re += hj * xr[j];
    im += hj * xi[j];
  }
  const uint32_t dst_idx = uint32_t((args->ny0 + uint64_t(k)) & 524287ull);
  float *const dst = ring_all + (size_t(ant) * 524288ull + size_t(dst_idx)) * 2ull;
  dst[0] = re;
  dst[1] = im;
}

extern "C" __global__ void hdz_resample_copy_hist_fe(
    float *__restrict__ mix_r_all,
    float *__restrict__ mix_i_all,
    uint32_t mix_stride,
    const GpuFeChunkArgs *__restrict__ args) {
  const int tid = int(HDZ_TID_X());
  const int ant = int(HDZ_BID_X());
  const uint32_t pairs = args->pairs;
  float *const mr = mix_r_all + size_t(ant) * size_t(mix_stride);
  float *const mi = mix_i_all + size_t(ant) * size_t(mix_stride);
  float vr = 0.0f, vi = 0.0f;
  if (tid < 23) {
    vr = mr[pairs + uint32_t(tid)];
    vi = mi[pairs + uint32_t(tid)];
  }
  HDZ_SYNCWARP(0xffffffffu);
  if (tid < 23) {
    mr[tid] = vr;
    mi[tid] = vi;
  }
}

// =================================================================================================
// 5. GPU SPLIT80 (MT7921AU 80 MS/s -> 2 x 40 MS/s half-band FIR + dual NCO + 12-bit pack)
// =================================================================================================

__device__ __forceinline__ double hdz_wrapd(double a) {
  constexpr double kTwoPi = 6.283185307179586476925286766559;
  constexpr double kPi = 3.1415926535897932384626433832795;
  return a - kTwoPi * HDZ_FLOORD((a + kPi) * (1.0 / kTwoPi));
}

__device__ __forceinline__ uint32_t hdz_s12(float v) {
  int r = int(v + 4096.5f) - 4096;
  if (r < -2048) r = -2048;
  else if (r > 2047) r = 2047;
  return uint32_t(r & 0xFFF);
}

// Grid: ((n + 255) / 256, 1), Block: 256. Unpacks low 24 bits (signed 12-bit I, Q) into buf_i/q + 54.
extern "C" __global__ void hdz_split80_unpack(
    const uint32_t *__restrict__ in_words,
    uint32_t n,
    float *__restrict__ buf_i,
    float *__restrict__ buf_q) {
  const uint32_t k = HDZ_BID_X() * 256u + HDZ_TID_X();
  if (k >= n) return;
  const uint32_t w = in_words[k];
  buf_i[54u + k] = float(int32_t(w << 20) >> 20);
  buf_q[54u + k] = float(int32_t((w >> 12) << 20) >> 20);
}

// Grid: ((out + 255) / 256, 1), Block: 256. 28-tap half-band FIR + +-90 deg shift + 64-bit DDS NCO (zero FP64!).
extern "C" __global__ void hdz_split80_fir(
    const float *__restrict__ h_rev,     // [28]: _h[27 - t]
    const float *__restrict__ buf_i,     // [54 + n]
    const float *__restrict__ buf_q,     // [54 + n]
    uint32_t out_n,
    int odd,
    uint64_t ph0_lo, uint64_t dph_lo, int mix_lo,
    uint64_t ph0_hi, uint64_t dph_hi, int mix_hi,
    uint32_t *__restrict__ out_lo,
    uint32_t *__restrict__ out_hi) {
  const uint32_t m = HDZ_BID_X() * 256u + HDZ_TID_X();
  if (m >= out_n) return;
  float ai = 0.0f, aq = 0.0f;
  const uint32_t base = 2u * m;
#pragma unroll
  for (int t = 0; t < 28; t++) {
    const float h = h_rev[t];
    ai += h * buf_i[base + uint32_t(2 * t)];
    aq += h * buf_q[base + uint32_t(2 * t)];
  }
  const float qi = 0.5f * buf_q[base + 27u];
  const float ii = 0.5f * buf_i[base + 27u];
  const float s = ((m & 1u) != uint32_t(odd)) ? -1.0f : 1.0f;

  // side 0 (low, t = -1)
  {
    const float oi = s * (ai - qi);
    const float oq = s * (aq + ii);
    float ws = 0.0f, wc = 1.0f;
    if (mix_lo) {
      const int32_t ps = int32_t(uint32_t((ph0_lo + dph_lo * uint64_t(m)) >> 32));
      hdz_sincosf(float(ps) * 1.4629180792671596e-9f, ws, wc);
    }
    const float ri = oi * wc - oq * ws;
    const float rq = oi * ws + oq * wc;
    out_lo[m] = hdz_s12(ri) | (hdz_s12(rq) << 12);
  }
  // side 1 (high, t = +1)
  {
    const float oi = s * (ai + qi);
    const float oq = s * (aq - ii);
    float ws = 0.0f, wc = 1.0f;
    if (mix_hi) {
      const int32_t ps = int32_t(uint32_t((ph0_hi + dph_hi * uint64_t(m)) >> 32));
      hdz_sincosf(float(ps) * 1.4629180792671596e-9f, ws, wc);
    }
    const float ri = oi * wc - oq * ws;
    const float rq = oi * ws + oq * wc;
    out_hi[m] = hdz_s12(ri) | (hdz_s12(rq) << 12);
  }
}

// Grid: (1, 1), Block: 64. Copies last 54 samples into [0..53] for next batch.
extern "C" __global__ void hdz_split80_copy_hist(
    float *__restrict__ buf_i,
    float *__restrict__ buf_q,
    uint32_t n) {
  const uint32_t tid = HDZ_TID_X();
  float vi = 0.0f, vq = 0.0f;
  if (tid < 54u) {
    vi = buf_i[n + tid];
    vq = buf_q[n + tid];
  }
  HDZ_SYNCTHREADS();
  if (tid < 54u) {
    buf_i[tid] = vi;
    buf_q[tid] = vq;
  }
}

// =================================================================================================
// 6. FUSED GPU FRONTEND: 1024-PT RADIX-4 FFT + ACQUIRE + TRACK + PLL + SCATTERED PILOTS
// =================================================================================================

__device__ __forceinline__ float hdz_atan2f(float y, float x) {
  const float ax = hdz_fabsf(x), ay = hdz_fabsf(y);
  const float t = hdz_fminf(ax, ay) / (hdz_fmaxf(ax, ay) + 1e-30f);
  const float u = t * t;
  float r = t * (0.999999328f + u * (-0.333263745f + u * (0.198798722f + u * (-0.134804056f +
            u * (0.0837415565f + u * (-0.0368986292f + u * 0.00782548295f))))));
  r = ay > ax ? 1.5707963267948966f - r : r;
  r = x < 0.0f ? 3.1415926535897932f - r : r;
  return hdz_copysignf(r, y);
}

__device__ __forceinline__ float hdz_wrapf(float a) {
  constexpr float kTwoPi = 6.2831853071795865f;
  constexpr float kInvTwoPi = 0.15915494309189535f;
  return a - kTwoPi * float(int(a * kInvTwoPi + (a < 0.0f ? -0.5f : 0.5f)));
}

// 256-thread in-shared-memory 1024-pt Radix-4 Stockham DIF FFT (matches native/dsp/hdz/fft.cpp).
// Input in (xr, xi), output in (yr, yi). Requires 256 threads in the block.
__device__ __forceinline__ void hdz_fft1024_smem(
    float *xr, float *xi, float *yr, float *yi,
    const float *__restrict__ tw_r,  // [3 * 340]
    const float *__restrict__ tw_i) {
  const int tid = int(HDZ_TID_X());
  // 5 Stockham passes: s = 1, 4, 16, 64, 256; s * m = 256 always!
  // Pass 0 (n=1024, s=1, tw=0): x -> y
  {
    const int p = tid;
    const float ar = xr[p], ai = xi[p];
    const float br = xr[p + 256], bi = xi[p + 256];
    const float cr = xr[p + 512], ci = xi[p + 512];
    const float dr = xr[p + 768], di = xi[p + 768];
    const float apcr = ar + cr, apci = ai + ci, amcr = ar - cr, amci = ai - ci;
    const float bpdr = br + dr, bpdi = bi + di, bmdr = br - dr, bmdi = bi - di;
    const float t1r = amcr + bmdi, t1i = amci - bmdr;
    const float t2r = apcr - bpdr, t2i = apci - bpdi;
    const float t3r = amcr - bmdi, t3i = amci + bmdr;
    const float w1r = tw_r[p], w1i = tw_i[p];
    const float w2r = tw_r[340 + p], w2i = tw_i[340 + p];
    const float w3r = tw_r[680 + p], w3i = tw_i[680 + p];
    const int o = 4 * p;
    yr[o] = apcr + bpdr; yi[o] = apci + bpdi;
    yr[o + 1] = w1r * t1r - w1i * t1i; yi[o + 1] = w1r * t1i + w1i * t1r;
    yr[o + 2] = w2r * t2r - w2i * t2i; yi[o + 2] = w2r * t2i + w2i * t2r;
    yr[o + 3] = w3r * t3r - w3i * t3i; yi[o + 3] = w3r * t3i + w3i * t3r;
  }
  HDZ_SYNCTHREADS();
  // Pass 1 (n=256, s=4, tw=256): y -> x
  {
    const int p = tid >> 2, q = tid & 3;
    const int i = q + 4 * p, o = q + 16 * p;
    const float ar = yr[i], ai = yi[i];
    const float br = yr[i + 256], bi = yi[i + 256];
    const float cr = yr[i + 512], ci = yi[i + 512];
    const float dr = yr[i + 768], di = yi[i + 768];
    const float apcr = ar + cr, apci = ai + ci, amcr = ar - cr, amci = ai - ci;
    const float bpdr = br + dr, bpdi = bi + di, bmdr = br - dr, bmdi = bi - di;
    const float t1r = amcr + bmdi, t1i = amci - bmdr;
    const float t2r = apcr - bpdr, t2i = apci - bpdi;
    const float t3r = amcr - bmdi, t3i = amci + bmdr;
    const int tw = 256 + p;
    const float w1r = tw_r[tw], w1i = tw_i[tw];
    const float w2r = tw_r[340 + tw], w2i = tw_i[340 + tw];
    const float w3r = tw_r[680 + tw], w3i = tw_i[680 + tw];
    xr[o] = apcr + bpdr; xi[o] = apci + bpdi;
    xr[o + 4] = w1r * t1r - w1i * t1i; xi[o + 4] = w1r * t1i + w1i * t1r;
    xr[o + 8] = w2r * t2r - w2i * t2i; xi[o + 8] = w2r * t2i + w2i * t2r;
    xr[o + 12] = w3r * t3r - w3i * t3i; xi[o + 12] = w3r * t3i + w3i * t3r;
  }
  HDZ_SYNCTHREADS();
  // Pass 2 (n=64, s=16, tw=320): x -> y
  {
    const int p = tid >> 4, q = tid & 15;
    const int i = q + 16 * p, o = q + 64 * p;
    const float ar = xr[i], ai = xi[i];
    const float br = xr[i + 256], bi = xi[i + 256];
    const float cr = xr[i + 512], ci = xi[i + 512];
    const float dr = xr[i + 768], di = xi[i + 768];
    const float apcr = ar + cr, apci = ai + ci, amcr = ar - cr, amci = ai - ci;
    const float bpdr = br + dr, bpdi = bi + di, bmdr = br - dr, bmdi = bi - di;
    const float t1r = amcr + bmdi, t1i = amci - bmdr;
    const float t2r = apcr - bpdr, t2i = apci - bpdi;
    const float t3r = amcr - bmdi, t3i = amci + bmdr;
    const int tw = 320 + p;
    const float w1r = tw_r[tw], w1i = tw_i[tw];
    const float w2r = tw_r[340 + tw], w2i = tw_i[340 + tw];
    const float w3r = tw_r[680 + tw], w3i = tw_i[680 + tw];
    yr[o] = apcr + bpdr; yi[o] = apci + bpdi;
    yr[o + 16] = w1r * t1r - w1i * t1i; yi[o + 16] = w1r * t1i + w1i * t1r;
    yr[o + 32] = w2r * t2r - w2i * t2i; yi[o + 32] = w2r * t2i + w2i * t2r;
    yr[o + 48] = w3r * t3r - w3i * t3i; yi[o + 48] = w3r * t3i + w3i * t3r;
  }
  HDZ_SYNCTHREADS();
  // Pass 3 (n=16, s=64, tw=336): y -> x
  {
    const int p = tid >> 6, q = tid & 63;
    const int i = q + 64 * p, o = q + 256 * p;
    const float ar = yr[i], ai = yi[i];
    const float br = yr[i + 256], bi = yi[i + 256];
    const float cr = yr[i + 512], ci = yi[i + 512];
    const float dr = yr[i + 768], di = yi[i + 768];
    const float apcr = ar + cr, apci = ai + ci, amcr = ar - cr, amci = ai - ci;
    const float bpdr = br + dr, bpdi = bi + di, bmdr = br - dr, bmdi = bi - di;
    const float t1r = amcr + bmdi, t1i = amci - bmdr;
    const float t2r = apcr - bpdr, t2i = apci - bpdi;
    const float t3r = amcr - bmdi, t3i = amci + bmdr;
    const int tw = 336 + p;
    const float w1r = tw_r[tw], w1i = tw_i[tw];
    const float w2r = tw_r[340 + tw], w2i = tw_i[340 + tw];
    const float w3r = tw_r[680 + tw], w3i = tw_i[680 + tw];
    xr[o] = apcr + bpdr; xi[o] = apci + bpdi;
    xr[o + 64] = w1r * t1r - w1i * t1i; xi[o + 64] = w1r * t1i + w1i * t1r;
    xr[o + 128] = w2r * t2r - w2i * t2i; xi[o + 128] = w2r * t2i + w2i * t2r;
    xr[o + 192] = w3r * t3r - w3i * t3i; xi[o + 192] = w3r * t3i + w3i * t3r;
  }
  HDZ_SYNCTHREADS();
  // Pass 4 (n=4, s=256, no twiddles): x -> y
  {
    const int q = tid;
    const float ar = xr[q], ai = xi[q];
    const float br = xr[q + 256], bi = xi[q + 256];
    const float cr = xr[q + 512], ci = xi[q + 512];
    const float dr = xr[q + 768], di = xi[q + 768];
    const float apcr = ar + cr, apci = ai + ci, amcr = ar - cr, amci = ai - ci;
    const float bpdr = br + dr, bpdi = bi + di, bmdr = br - dr, bmdi = bi - di;
    yr[q] = apcr + bpdr; yi[q] = apci + bpdi;
    yr[q + 256] = amcr + bmdi; yi[q + 256] = amci - bmdr;
    yr[q + 512] = apcr - bpdr; yi[q + 512] = apci - bpdi;
    yr[q + 768] = amcr - bmdi; yi[q + 768] = amci + bmdr;
  }
  HDZ_SYNCTHREADS();
}

// Unit-test kernel: Grid (batch, 1), Block 256. Runs hdz_fft1024_smem on batch of 1024-pt signals.
extern "C" __global__ void hdz_test_fft1024(
    const float *__restrict__ in_r,
    const float *__restrict__ in_i,
    const float *__restrict__ tw_r,
    const float *__restrict__ tw_i,
    float *__restrict__ out_r,
    float *__restrict__ out_i) {
  __shared__ float xr[1024], xi[1024], yr[1024], yi[1024];
  const int b = int(HDZ_BID_X());
  const int tid = int(HDZ_TID_X());
  for (int i = tid; i < 1024; i += 256) {
    xr[i] = in_r[b * 1024 + i];
    xi[i] = in_i[b * 1024 + i];
  }
  HDZ_SYNCTHREADS();
  hdz_fft1024_smem(xr, xi, yr, yi, tw_r, tw_i);
  for (int i = tid; i < 1024; i += 256) {
    out_r[b * 1024 + i] = yr[i];
    out_i[b * 1024 + i] = yi[i];
  }
}

struct GpuFeTables {
  float tw_r[3 * 340];
  float tw_i[3 * 340];
  int16_t pilots[24];     // carrier numbers PILOTS[0..23]
  int16_t pil_bin[24];    // bin numbers PILOTS[i] + 513
  int16_t comb_off[112];  // LAY.comb[n] - B0 (0..888)
  int16_t hole_off[16];   // bin(LAY.hole[i]) - B0
  int16_t hole_k[16];     // carrier numbers LAY.hole[i]
  int16_t occ_k[896];     // carrier numbers LAY.occupied[i]
  int32_t n_hole;
  int32_t n_occupied;
};

struct GpuFeState {
  uint64_t ny;
  uint64_t acq_from;
  uint64_t sym_in;
  uint64_t last_frame_sym;
  uint64_t seen_frames;
  uint64_t band_seq;
  double fs;
  double sp;
  double offset_hz;
  double sym_t;
  double drift;
  double cfo;
  double nco_phase;
  double nco_at;
  double last_c;
  double last_w;
  int32_t locked;
  int32_t have_ref;
  int32_t bad;
  int32_t ants;
  int32_t avg;
  int32_t look;
  int32_t eq_gain_ok;
  int32_t eq_reset_sig;
  uint32_t moves;
  uint32_t lock_moves;
  uint32_t asks_seen;
  int32_t h2_dirty;
  float noise[2];
  float ph_votes[4];
  float pref_r[2][24];
  float pref_i[2][24];
  uint16_t band_slot_ring[512];  // band_slot_ring[sym & 511] -> ring index in d_band_ring_ [0..511]
  uint8_t win_ph_ring[512];      // win_ph_ring[sym & 511] -> pilot phase [0..3]
  uint8_t win_ph[64];
  float sq_r[2][64 * 28];
  float sq_i[2][64 * 28];
  double h2_sum_r[2][112];
  double h2_sum_i[2][112];
  int32_t h2_cnt[112];
  // acquire() PrefixSums kept_
  uint64_t kept_at;
  double kept_power;
  int32_t kept_syms;
  int32_t pad1;
  float kept_re[1056];
  float kept_im[1056];
  double pow_bins[1024];  // scratch for acquire() SEARCH_SYMS
};

struct GpuFeFeedback {
  uint64_t frames;
  uint32_t prefix_asks;
  uint32_t moves_read;
};

struct GpuFeEvent {
  uint8_t kind;   // 0=Symbol, 1=Lock, 2=Unlock, 3=Moved
  uint8_t ph;     // pilot phase of equalized symbol (s = sym - look)
  uint8_t is_eq;  // 1 if equalized in this batch (has entry in eq_out[eq_idx])
  uint8_t pad;
  int32_t eq_idx;
  uint64_t sym;
  float band_power;
  float pad2;
};

struct GpuFeBatchHdr {
  int32_t n_events;
  int32_t n_eq;
  int32_t n_fresh;
  int32_t last_gain_slot;
  int32_t has_more;
  int32_t locked;
  double cfo;
  double drift;
  float noise[2];
  float out_signal[2];
  double out_pow_avg;
  int32_t any_carrier_bad;
  int32_t pad_hdr;
};

// Helper: computes prefix_sums(at, syms) into (out_re, out_im) [1056] and returns total power in *out_pow (shared).
__device__ void hdz_prefix_sums_block(
    const float *__restrict__ ring_all,
    int ants,
    uint64_t at,
    int syms,
    float *out_re,
    float *out_im,
    double *s_red_d,
    double *out_pow) {
  const int tid = int(HDZ_TID_X());
  double pw = 0.0;
  for (int n = tid; n < 1056; n += 256) {
    float fr = 0.0f, fi = 0.0f;
    for (int x = 0; x < ants; x++) {
      const float *const ring = ring_all + size_t(x) * (524288ull * 2ull);
      for (int k = 0; k < syms; k++) {
        const uint32_t i = uint32_t((at + uint64_t(k) * 1056ull + uint64_t(n)) & 524287ull);
        const uint32_t j = (i + 1024u) & 524287u;
        const float xr = ring[2u * i], xi = ring[2u * i + 1u];
        const float yr = ring[2u * j], yi = ring[2u * j + 1u];
        fr += xr * yr + xi * yi;
        fi += xi * yr - xr * yi;
        pw += double(xr * xr + xi * xi);
      }
    }
    out_re[n] = fr;
    out_im[n] = fi;
  }
  s_red_d[tid] = pw;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) s_red_d[tid] += s_red_d[tid + step];
    HDZ_SYNCTHREADS();
  }
  if (tid == 0) *out_pow = s_red_d[0];
  HDZ_SYNCTHREADS();
}

// Thread 0 executes sliding CP=32 search matching PrefixSums::search(line).
__device__ bool hdz_prefix_search_t0(
    const float *re, const float *im, double power, int syms, double line,
    int &best_i, double &best_wr, double &best_wi) {
  const double p = power / (double(syms) * 1056.0);
  double wr = 0.0, wi = 0.0;
  for (int m = 0; m < 32; m++) {
    wr += double(re[m]);
    wi += double(im[m]);
  }
  double best_m2 = -1.0;
  best_wr = 0.0;
  best_wi = 0.0;
  best_i = 0;
  for (int i = 0; i < 1056; i++) {
    const double m2 = wr * wr + wi * wi;
    if (m2 > best_m2) {
      best_m2 = m2;
      best_wr = wr;
      best_wi = wi;
      best_i = i;
    }
    const int add_i = i + 32 < 1056 ? i + 32 : i + 32 - 1056;
    wr += double(re[add_i]) - double(re[i]);
    wi += double(im[add_i]) - double(im[i]);
  }
  const double thresh = line * (32.0 * double(syms) * p + 1e-30);
  return best_m2 >= thresh * thresh;
}

// Helper: loads N=1024 samples at `start` + CP - BACK, applies NCO ramp, runs 1024-pt FFT per antenna.
__device__ void hdz_fft_symbol_block(
    const float *__restrict__ ring_all,
    const GpuFeTables *__restrict__ tab,
    GpuFeState *__restrict__ st,
    double start,
    float *s_sr, float *s_si,
    float *s_tr0, float *s_ti0,
    float *s_tr1, float *s_ti1,
    double *s_fft_ctl,  // [0]=i_u64_d, [1]=p0, [2]=dp, [3]=wph
    uint64_t *s_i0) {
  const int tid = int(HDZ_TID_X());
  if (tid == 0) {
    const double w = start + 24.0;  // CP(32) - BACK(8)
    const double fl = HDZ_FLOORD(w);
    const uint64_t i = uint64_t(fl);
    const double frac = w - fl;
    constexpr double kTwoPi = 6.283185307179586476925286766559;
    st->nco_phase = hdz_wrapd(st->nco_phase + kTwoPi * st->cfo * (fl - st->nco_at) / st->fs);
    st->nco_at = fl;
    *s_i0 = i;
    s_fft_ctl[1] = -st->nco_phase;
    s_fft_ctl[2] = -kTwoPi * st->cfo / st->fs;
    s_fft_ctl[3] = kTwoPi * (frac - 8.0) / 1024.0;
  }
  HDZ_SYNCTHREADS();
  const uint64_t i0 = *s_i0;
  const float p0_f = float(hdz_wrapd(s_fft_ctl[1])), dp_f = float(s_fft_ctl[2]);
  const int ants = st->ants;

  for (int a = 0; a < ants; a++) {
    const float *const ring = ring_all + size_t(a) * (524288ull * 2ull);
    for (int k = tid; k < 1024; k += 256) {
      const uint32_t idx = uint32_t((i0 + uint64_t(k)) & 524287ull);
      const float xr = ring[2u * idx], xi = ring[2u * idx + 1u];
      const float ang = hdz_wrapf(p0_f + dp_f * float(k));
      float sn, cs;
      hdz_sincosf(ang, sn, cs);
      s_sr[k] = xr * cs - xi * sn;
      s_si[k] = xr * sn + xi * cs;
    }
    HDZ_SYNCTHREADS();
    hdz_fft1024_smem(s_sr, s_si, a == 0 ? s_tr0 : s_tr1, a == 0 ? s_ti0 : s_ti1, tab->tw_r, tab->tw_i);
  }
}

// Grid: (1, 1), Block: 256. Fused FrontEnd Acquire + Track + FFT + Pilot PLL + Prefix Move + Scattered Pilots.
// Consumes samples in d_ring_ up to ny_new, writes bands into d_band_ring_, events into events_out,
// and equalizer metadata/h2 directly into VRAM for the immediately following _fe equalizer kernels.
extern "C" __global__ void hdz_fe_step(
    const float *__restrict__ ring_all,       // [ants * 524288 * 2]
    const GpuFeTables *__restrict__ tab,
    GpuFeState *__restrict__ st,
    const GpuFeFeedback *__restrict__ fb,
    uint64_t ny_new,
    int max_events,
    int max_eq,
    int max_fresh,
    float *__restrict__ band_ring,            // [512 * ants * 896 * 2]
    GpuFeEvent *__restrict__ events_out,      // [max_events]
    EqSymMeta *__restrict__ eq_sym_meta,      // [max_eq]
    EqFreshMeta *__restrict__ eq_fresh_meta,  // [max_fresh]
    float *__restrict__ eq_h2r,               // [max_fresh * ants * 112]
    float *__restrict__ eq_h2i,               // [max_fresh * ants * 112]
    float *__restrict__ eq_cnt,               // [max_fresh * 112]
    GpuFeBatchHdr *__restrict__ hdr) {
  __shared__ float s_sr[1056], s_si[1056];
  __shared__ float s_tr0[1024], s_ti0[1024];
  __shared__ float s_tr1[1024], s_ti1[1024];
  __shared__ float s_red_f[256];
  __shared__ double s_red_d[256];
  __shared__ float s_mg[24], s_phi[24];
  __shared__ float s_med[4];
  __shared__ double s_ctl_d[8];
  __shared__ int32_t s_ctl_i[16];
  __shared__ uint64_t s_ctl_u64[2];

  const int tid = int(HDZ_TID_X());
  const int ants = st->ants;

  if (tid == 0) {
    st->ny = ny_new;
    s_ctl_i[0] = 0;  // n_events
    s_ctl_i[1] = 0;  // n_eq
    s_ctl_i[2] = 0;  // n_fresh
    s_ctl_i[3] = 0;  // cur_gain_slot (0 = carried-over slot 0)
    s_ctl_i[4] = 0;  // has_more
    s_ctl_i[5] = 0;  // loop done flag
  }
  HDZ_SYNCTHREADS();

  // If speculative tracker ran previously, lazily rebuild h2_sum/h2_cnt/sq_r/sq_i/win_ph from band_ring in 112 threads.
  if (st->h2_dirty) {
    const uint64_t sym_in = st->sym_in;
    const int avg = st->avg;
    const uint64_t s0 = sym_in > uint64_t(avg) ? (sym_in - uint64_t(avg)) : 0ull;
    if (tid < 112) {
      double hr0 = 0.0, hi0 = 0.0, hr1 = 0.0, hi1 = 0.0;
      int32_t cnt = 0;
      const int off = int(tab->comb_off[tid]);
      const uint8_t want_ph = uint8_t(tid & 3);
      const int slot28 = tid >> 2;
      for (uint64_t s = s0; s < sym_in; s++) {
        const uint8_t ph = st->win_ph_ring[s & 511ull];
        const int wslot = int(s % uint64_t(avg));
        if (tid == 0) st->win_ph[wslot] = ph;
        if (ph == want_ph) {
          const int bslot = int(st->band_slot_ring[s & 511ull]);
          const float *const b0 = band_ring + size_t(bslot * ants + 0) * (896u * 2u);
          const float r0 = b0[2 * off], i0v = b0[2 * off + 1];
          const float sq0r = r0 * r0 - i0v * i0v, sq0i = 2.0f * r0 * i0v;
          st->sq_r[0][wslot * 28 + slot28] = sq0r;
          st->sq_i[0][wslot * 28 + slot28] = sq0i;
          hr0 += double(sq0r);
          hi0 += double(sq0i);
          if (ants == 2) {
            const float *const b1 = band_ring + size_t(bslot * ants + 1) * (896u * 2u);
            const float r1 = b1[2 * off], i1v = b1[2 * off + 1];
            const float sq1r = r1 * r1 - i1v * i1v, sq1i = 2.0f * r1 * i1v;
            st->sq_r[1][wslot * 28 + slot28] = sq1r;
            st->sq_i[1][wslot * 28 + slot28] = sq1i;
            hr1 += double(sq1r);
            hi1 += double(sq1i);
          }
          cnt++;
        }
      }
      st->h2_sum_r[0][tid] = hr0;
      st->h2_sum_i[0][tid] = hi0;
      if (ants == 2) {
        st->h2_sum_r[1][tid] = hr1;
        st->h2_sum_i[1][tid] = hi1;
      }
      st->h2_cnt[tid] = cnt;
    }
    HDZ_SYNCTHREADS();
    if (tid == 0) st->h2_dirty = 0;
    HDZ_SYNCTHREADS();
  }

  while (!s_ctl_i[5]) {
    if (!st->locked) {
      // ---- ACQUIRE ----
      if (tid == 0) {
        const uint64_t need = 200ull * 1056ull + 1056ull;
        if (st->ny > 262144ull && st->acq_from < st->ny - 262144ull) st->acq_from = st->ny - 262144ull;
        s_ctl_i[6] = (st->ny >= st->acq_from + need && s_ctl_i[0] < max_events) ? 1 : 0;
        s_ctl_u64[0] = st->acq_from;
      }
      HDZ_SYNCTHREADS();
      if (!s_ctl_i[6]) {
        if (tid == 0) s_ctl_i[5] = 1;
        HDZ_SYNCTHREADS();
        break;
      }

      const uint64_t a = s_ctl_u64[0];
      const uint64_t second = a + 100ull * 1056ull;
      if (tid == 0) {
        s_ctl_i[7] = (st->kept_at == a) ? 1 : 0;  // have kept_ matching a?
        s_ctl_i[8] = 1;                           // try full cp_start?
      }
      HDZ_SYNCTHREADS();

      if (s_ctl_i[7]) {
        hdz_prefix_sums_block(ring_all, ants, second, 100, s_sr, s_si, s_red_d, &s_ctl_d[0]);
        for (int n = tid; n < 1056; n += 256) {
          const float sr_new = s_sr[n], si_new = s_si[n];
          s_sr[n] = st->kept_re[n] + sr_new;
          s_si[n] = st->kept_im[n] + si_new;
          st->kept_re[n] = sr_new;
          st->kept_im[n] = si_new;
        }
        HDZ_SYNCTHREADS();
        if (tid == 0) {
          const double both_pow = st->kept_power + s_ctl_d[0];
          st->kept_at = second;
          st->kept_power = s_ctl_d[0];
          st->kept_syms = 100;
          int bi = 0;
          double bwr = 0.0, bwi = 0.0;
          if (!hdz_prefix_search_t0(s_sr, s_si, both_pow, 200, 0.49, bi, bwr, bwi)) {
            st->acq_from += 100ull * 1056ull;
            s_ctl_i[8] = 0;
          }
        }
        HDZ_SYNCTHREADS();
        if (!s_ctl_i[8]) continue;
      }

      // Full cp_start(a, 200, PREFIX_LINE = 0.5)
      hdz_prefix_sums_block(ring_all, ants, a, 200, s_sr, s_si, s_red_d, &s_ctl_d[0]);
      if (tid == 0) {
        int bi = 0;
        double bwr = 0.0, bwi = 0.0;
        if (hdz_prefix_search_t0(s_sr, s_si, s_ctl_d[0], 200, 0.5, bi, bwr, bwi)) {
          st->kept_at = ~0ull;
          s_ctl_i[9] = 1;
          s_ctl_i[10] = bi;
          s_ctl_d[4] = bwr;
          s_ctl_d[5] = bwi;
        } else {
          s_ctl_i[9] = 0;
          s_ctl_i[11] = (st->kept_at != second) ? 1 : 0;
        }
      }
      HDZ_SYNCTHREADS();
      if (!s_ctl_i[9]) {
        if (s_ctl_i[11]) {
          hdz_prefix_sums_block(ring_all, ants, second, 100, s_sr, s_si, s_red_d, &s_ctl_d[0]);
          for (int n = tid; n < 1056; n += 256) {
            st->kept_re[n] = s_sr[n];
            st->kept_im[n] = s_si[n];
          }
          if (tid == 0) {
            st->kept_at = second;
            st->kept_power = s_ctl_d[0];
            st->kept_syms = 100;
          }
        }
        if (tid == 0) st->acq_from += 100ull * 1056ull;
        HDZ_SYNCTHREADS();
        continue;
      }

      // Whole-carrier shift search over SEARCH_SYMS (64) symbols
      const int best_i = s_ctl_i[10];
      for (int n = tid; n < 1024; n += 256) st->pow_bins[n] = 0.0;
      if (tid == 0) {
        constexpr double kTwoPi = 6.283185307179586476925286766559;
        const double fine = -double(hdz_atan2f(float(s_ctl_d[5]), float(s_ctl_d[4]))) / kTwoPi * st->fs / 1024.0;
        s_ctl_d[6] = fine;
        s_ctl_d[7] = st->cfo;  // cfo_before
        st->cfo = fine;
        st->nco_at = double(a);
        st->nco_phase = 0.0;
      }
      HDZ_SYNCTHREADS();
      for (int s = 0; s < 64; s++) {
        hdz_fft_symbol_block(ring_all, tab, st, double(a + uint64_t(best_i) + uint64_t(s) * 1056ull),
                             s_sr, s_si, s_tr0, s_ti0, s_tr1, s_ti1, s_ctl_d, &s_ctl_u64[1]);
        for (int n = tid; n < 1024; n += 256) {
          double p = double(s_tr0[n] * s_tr0[n] + s_ti0[n] * s_ti0[n]);
          if (ants == 2) p += double(s_tr1[n] * s_tr1[n] + s_ti1[n] * s_ti1[n]);
          st->pow_bins[n] += p;
        }
        HDZ_SYNCTHREADS();
      }
      if (tid == 0) {
        st->cfo = s_ctl_d[7];
        int best_d = 0;
        double best_score = -1e300, occ = 0.0, hole = 0.0;
        const int n_occ = tab->n_occupied, n_hol = tab->n_hole;
        for (int d = -6; d <= 6; d++) {
          double o = 0.0, h = 0.0;
          for (int i = 0; i < n_occ; i++) o += st->pow_bins[(int(tab->occ_k[i]) + 1 + d) & 1023];
          for (int i = 0; i < n_hol; i++) h += st->pow_bins[(int(tab->hole_k[i]) + 1 + d) & 1023];
          o /= double(n_occ);
          h /= double(n_hol);
          if (o - h > best_score) {
            best_score = o - h;
            best_d = d;
            occ = o;
            hole = h;
          }
        }
        if (!(hole < 0.25 * occ)) {
          st->acq_from += 100ull * 1056ull;
          s_ctl_i[12] = 0;
        } else {
          st->locked = 1;
          st->cfo = s_ctl_d[6] + double(best_d) * st->sp;
          st->sym_t = double(a + uint64_t(best_i));
          st->drift = 0.0;
          st->nco_at = double(a);
          st->nco_phase = 0.0;
          st->have_ref = 0;
          st->ph_votes[0] = st->ph_votes[1] = st->ph_votes[2] = st->ph_votes[3] = 0.0f;
          st->bad = 0;
          st->sym_in = 0;
          st->last_frame_sym = 0;
          st->seen_frames = fb->frames;
          st->noise[0] = st->noise[1] = -1.0f;
          st->lock_moves = st->moves;
          st->eq_gain_ok = 0;
          st->eq_reset_sig = 1;
          const int ei = s_ctl_i[0]++;
          events_out[ei].kind = 1;  // Lock
          events_out[ei].ph = 0;
          events_out[ei].is_eq = 0;
          events_out[ei].pad = 0;
          events_out[ei].eq_idx = -1;
          events_out[ei].sym = 0;
          events_out[ei].band_power = 0.0f;
          s_ctl_i[12] = 1;
        }
      }
      HDZ_SYNCTHREADS();
      if (s_ctl_i[12]) {
        if (tid < 112) {
          st->h2_sum_r[0][tid] = 0.0;
          st->h2_sum_i[0][tid] = 0.0;
          if (ants == 2) {
            st->h2_sum_r[1][tid] = 0.0;
            st->h2_sum_i[1][tid] = 0.0;
          }
          st->h2_cnt[tid] = 0;
        }
        HDZ_SYNCTHREADS();
      }
      continue;
    }

    // ---- TRACK ----
    if (tid == 0) {
      const double w = st->sym_t + 24.0;
      if (double(st->ny) < w + 1025.0) {
        s_ctl_i[5] = 1;  // wait for more samples
      } else if (s_ctl_i[0] + 2 > max_events || s_ctl_i[1] >= max_eq || s_ctl_i[2] >= max_fresh) {
        s_ctl_i[4] = 1;  // has_more
        s_ctl_i[5] = 1;
      }
    }
    HDZ_SYNCTHREADS();
    if (s_ctl_i[5]) break;

    // Remove leaving symbol from channel window
    const uint64_t sym_in = st->sym_in;
    const int avg = st->avg;
    const int wslot = int(sym_in % uint64_t(avg));
    if (sym_in >= uint64_t(avg)) {
      const int old_ph = int(st->win_ph[wslot]);
      if (tid < 28) {
        const int n = old_ph + 4 * tid;
        st->h2_sum_r[0][n] -= double(st->sq_r[0][wslot * 28 + tid]);
        st->h2_sum_i[0][n] -= double(st->sq_i[0][wslot * 28 + tid]);
        if (ants == 2) {
          st->h2_sum_r[1][n] -= double(st->sq_r[1][wslot * 28 + tid]);
          st->h2_sum_i[1][n] -= double(st->sq_i[1][wslot * 28 + tid]);
        }
        st->h2_cnt[n]--;
      }
    }
    HDZ_SYNCTHREADS();

    // FFT of current symbol
    hdz_fft_symbol_block(ring_all, tab, st, st->sym_t, s_sr, s_si, s_tr0, s_ti0, s_tr1, s_ti1, s_ctl_d, &s_ctl_u64[1]);
    const double wph = s_ctl_d[3];

    // Continual pilots (threads 0..23)
    if (tid < 24) {
      const int j = int(tab->pil_bin[tid]);
      const int f = (j + 512) & 1023;
      const float r0 = s_tr0[f], i0 = s_ti0[f];
      const float r1 = ants == 2 ? s_tr1[f] : 0.0f;
      const float i1 = ants == 2 ? s_ti1[f] : 0.0f;
      if (!st->have_ref) {
        const float ang = float(hdz_wrapd(wph * double(j - 512)));
        float sn, cs;
        hdz_sincosf(ang, sn, cs);
        st->pref_r[0][tid] = r0 * cs - i0 * sn;
        st->pref_i[0][tid] = r0 * sn + i0 * cs;
        if (ants == 2) {
          st->pref_r[1][tid] = r1 * cs - i1 * sn;
          st->pref_i[1][tid] = r1 * sn + i1 * cs;
        }
      }
      const float pr = st->pref_r[0][tid], pi = st->pref_i[0][tid];
      float zr = r0 * pr + i0 * pi, zi = i0 * pr - r0 * pi, pp = pr * pr + pi * pi;
      if (ants == 2) {
        const float qr = st->pref_r[1][tid], qi = st->pref_i[1][tid];
        zr += r1 * qr + i1 * qi;
        zi += i1 * qr - r1 * qi;
        pp += qr * qr + qi * qi;
      }
      s_mg[tid] = HDZ_SQRTF(zr * zr + zi * zi) / (pp + 1e-30f);
      s_phi[tid] = hdz_atan2f(zi, zr) + float(wph) * float(j - 512);
    }
    HDZ_SYNCTHREADS();

    if (tid == 0) {
      st->have_ref = 1;
      float num = 0.0f;
      for (int i = 0; i < 23; i++) num += hdz_wrapf(s_phi[i + 1] - s_phi[i]);
      const float g0 = num / float(int(tab->pilots[23]) - int(tab->pilots[0]));
      float sre = 0.0f, sim = 0.0f, mag = 0.0f;
      for (int i = 0; i < 24; i++) {
        float sn, cs;
        const float ph_i = hdz_wrapf(s_phi[i] - g0 * float(tab->pilots[i]));
        s_phi[i] = ph_i;
        hdz_sincosf(ph_i, sn, cs);
        sre += s_mg[i] * cs;
        sim += s_mg[i] * sn;
        mag += s_mg[i];
      }
      const float c0 = hdz_atan2f(sim, sre);
      const float coherence = HDZ_SQRTF(sre * sre + sim * sim) / (mag + 1e-30f);
      float sk = 0.0f, sa = 0.0f, skk = 0.0f, ska = 0.0f;
      for (int i = 0; i < 24; i++) {
        const float k = float(tab->pilots[i]);
        const float an = hdz_wrapf(s_phi[i] - c0);
        sk += k; sa += an; skk += k * k; ska += k * an;
      }
      const float g1 = (24.0f * ska - sk * sa) / (24.0f * skk - sk * sk);
      const float c1 = (sa - g1 * sk) / 24.0f;
      const double c = double(c0) + double(c1);
      const double g = double(g0) + double(g1);
      const bool good = coherence >= 0.5f;
      const bool was_good = st->bad == 0;
      st->bad = good ? 0 : st->bad + 1;
      const uint32_t asks = fb->prefix_asks;
      const bool pilots_ask = st->bad >= 8 && (st->bad % 64) == 8;
      const bool eq_asks = (asks != st->asks_seen) && sym_in >= 8ull;
      st->asks_seen = asks;

      s_ctl_d[4] = c;
      s_ctl_d[5] = g;
      s_ctl_i[6] = good ? 1 : 0;
      s_ctl_i[7] = was_good ? 1 : 0;
      s_ctl_i[8] = (pilots_ask || eq_asks) ? 1 : 0;
      s_ctl_i[9] = pilots_ask ? 1 : 0;
      s_ctl_i[10] = 0;  // action: 0=continue symbol, 1=moved, 2=unlocked
    }
    HDZ_SYNCTHREADS();

    if (s_ctl_i[8]) {
      // prefix_move: cp_start over 8 symbols before sym_t
      const uint64_t p_at = uint64_t(st->sym_t) - 8ull * 1056ull;
      hdz_prefix_sums_block(ring_all, ants, p_at, 8, s_sr, s_si, s_red_d, &s_ctl_d[0]);
      if (tid == 0) {
        int at = 0;
        double bwr = 0.0, bwi = 0.0;
        if (hdz_prefix_search_t0(s_sr, s_si, s_ctl_d[0], 8, 0.5, at, bwr, bwi)) {
          const int move = at <= 528 ? at : at - 1056;
          const int abs_m = move < 0 ? -move : move;
          const int lim = s_ctl_i[9] ? 8 : 32;
          if (abs_m > lim) {
            const uint32_t ref_m = st->lock_moves > fb->moves_read ? st->lock_moves : fb->moves_read;
            if (st->moves - ref_m < 3u) {
              // move_window
              st->sym_t = HDZ_FLOORD(st->sym_t) + double(move);
              st->have_ref = 0;
              st->ph_votes[0] = st->ph_votes[1] = st->ph_votes[2] = st->ph_votes[3] = 0.0f;
              st->bad = 0;
              st->sym_in = 0;
              st->last_frame_sym = 0;
              st->seen_frames = fb->frames;
              st->eq_gain_ok = 0;
              const uint32_t mv = ++st->moves;
              const int ei = s_ctl_i[0]++;
              events_out[ei].kind = 3;  // Moved
              events_out[ei].ph = 0;
              events_out[ei].is_eq = 0;
              events_out[ei].pad = 0;
              events_out[ei].eq_idx = -1;
              events_out[ei].sym = uint64_t(mv);
              events_out[ei].band_power = 0.0f;
              s_ctl_i[10] = 1;
            } else {
              // unlock
              st->locked = 0;
              st->acq_from = uint64_t(st->sym_t > 0.0 ? st->sym_t : 0.0);
              st->eq_gain_ok = 0;
              const int ei = s_ctl_i[0]++;
              events_out[ei].kind = 2;  // Unlock
              events_out[ei].ph = 0;
              events_out[ei].is_eq = 0;
              events_out[ei].pad = 0;
              events_out[ei].eq_idx = -1;
              events_out[ei].sym = 0;
              events_out[ei].band_power = 0.0f;
              s_ctl_i[10] = 2;
            }
          } else if (s_ctl_i[9]) {
            st->have_ref = 0;
          }
        }
      }
      HDZ_SYNCTHREADS();
      if (s_ctl_i[10] == 1) {
        if (tid < 112) {
          st->h2_sum_r[0][tid] = 0.0;
          st->h2_sum_i[0][tid] = 0.0;
          if (ants == 2) {
            st->h2_sum_r[1][tid] = 0.0;
            st->h2_sum_i[1][tid] = 0.0;
          }
          st->h2_cnt[tid] = 0;
        }
        HDZ_SYNCTHREADS();
        continue;
      }
      if (s_ctl_i[10] == 2) continue;
    }

    if (st->bad >= 512) {
      if (tid == 0) {
        st->locked = 0;
        st->acq_from = uint64_t(st->sym_t > 0.0 ? st->sym_t : 0.0);
        st->eq_gain_ok = 0;
        const int ei = s_ctl_i[0]++;
        events_out[ei].kind = 2;  // Unlock
        events_out[ei].ph = 0;
        events_out[ei].is_eq = 0;
        events_out[ei].pad = 0;
        events_out[ei].eq_idx = -1;
        events_out[ei].sym = 0;
        events_out[ei].band_power = 0.0f;
      }
      HDZ_SYNCTHREADS();
      continue;
    }

    // Apply combined phase ramp exp(i (A + B j)) in pure FP32 and store band directly into band_ring[bslot]
    const double c = s_ctl_d[4], g = s_ctl_d[5];
    const double B = wph - g;
    const double A = -wph * 512.0 - c - g * (-513.0);
    if (tid == 0) {
      s_ctl_d[6] = hdz_wrapd(A + B * 69.0);
      s_ctl_d[7] = B;
    }
    HDZ_SYNCTHREADS();
    const float A_f = float(s_ctl_d[6]), B_f = float(s_ctl_d[7]);
    const uint16_t bslot = uint16_t(st->band_seq & 511ull);
    float *const b0_dst = band_ring + size_t(int(bslot) * ants + 0) * (896u * 2u);
    float *const b1_dst = ants == 2 ? (band_ring + size_t(int(bslot) * ants + 1) * (896u * 2u)) : nullptr;

    float bpw = 0.0f;
    for (int idx = tid; idx < 889; idx += 256) {
      const int fi = idx < 443 ? (581 + idx) : (idx - 443);  // N(1024) - lo(443) = 581
      const float ang = hdz_wrapf(A_f + B_f * float(idx));
      float sn, cs;
      hdz_sincosf(ang, sn, cs);
      const float r0 = s_tr0[fi] * cs - s_ti0[fi] * sn;
      const float i0 = s_tr0[fi] * sn + s_ti0[fi] * cs;
      b0_dst[2 * idx] = r0;
      b0_dst[2 * idx + 1] = i0;
      bpw += r0 * r0 + i0 * i0;
      if (ants == 2) {
        const float r1 = s_tr1[fi] * cs - s_ti1[fi] * sn;
        const float i1 = s_tr1[fi] * sn + s_ti1[fi] * cs;
        b1_dst[2 * idx] = r1;
        b1_dst[2 * idx + 1] = i1;
        bpw += r1 * r1 + i1 * i1;
      }
    }
    s_red_f[tid] = bpw;
    HDZ_SYNCTHREADS();
    for (int step = 128; step > 0; step >>= 1) {
      if (tid < step) s_red_f[tid] += s_red_f[tid + step];
      HDZ_SYNCTHREADS();
    }

    // Update pref_ (if good)
    if (s_ctl_i[6] && tid < 24) {
      const int off = int(tab->pil_bin[tid]) - 69;
      st->pref_r[0][tid] += (b0_dst[2 * off] - st->pref_r[0][tid]) * (1.0f / 64.0f);
      st->pref_i[0][tid] += (b0_dst[2 * off + 1] - st->pref_i[0][tid]) * (1.0f / 64.0f);
      if (ants == 2) {
        st->pref_r[1][tid] += (b1_dst[2 * off] - st->pref_r[1][tid]) * (1.0f / 64.0f);
        st->pref_i[1][tid] += (b1_dst[2 * off + 1] - st->pref_i[1][tid]) * (1.0f / 64.0f);
      }
    }

    // Scattered pilot phase vote (when ask = sym_in < 64 || sym_in % 8 == 0)
    const bool ask = (sym_in < 64ull) || ((sym_in & 7ull) == 0ull);
    if (ask) {
      if (tid < 112) {
        const int b = tid / 28, n = tid - b * 28;
        const int off = int(tab->comb_off[b + 4 * n]);
        float p = b0_dst[2 * off] * b0_dst[2 * off] + b0_dst[2 * off + 1] * b0_dst[2 * off + 1];
        if (ants == 2) p += b1_dst[2 * off] * b1_dst[2 * off] + b1_dst[2 * off + 1] * b1_dst[2 * off + 1];
        s_sr[tid] = p;
      }
      HDZ_SYNCTHREADS();
      if (tid < 4) {
        float med = 0.0f;
        const float *const pw = s_sr + tid * 28;
        for (int i = 0; i < 28; i++) {
          int rank = 0;
          const float pi = pw[i];
          for (int j = 0; j < 28; j++) rank += (pw[j] < pi) ? 1 : 0;
          if (rank == 13 || rank == 14) med += pi;
        }
        s_med[tid] = med;
      }
      HDZ_SYNCTHREADS();
    }

    if (tid == 0) {
      // Update noise_ over hole carriers
      const int nh = tab->n_hole;
      for (int x = 0; x < ants; x++) {
        const float *const bx = x == 0 ? b0_dst : b1_dst;
        float pw = 0.0f;
        for (int i = 0; i < nh; i++) {
          const int off = int(tab->hole_off[i]);
          pw += bx[2 * off] * bx[2 * off] + bx[2 * off + 1] * bx[2 * off + 1];
        }
        pw /= float(nh);
        st->noise[x] = st->noise[x] < 0.0f ? pw : st->noise[x] + (pw - st->noise[x]) * (1.0f / 64.0f);
      }
      // Carrier & timing loops
      constexpr double kTwoPi = 6.283185307179586476925286766559;
      const double w = st->sym_t + 24.0;
      if (sym_in > 0ull && s_ctl_i[6] && s_ctl_i[7]) {
        st->cfo += 0.02 * hdz_wrapd(c - st->last_c - kTwoPi * (w - st->last_w) / 1024.0) / kTwoPi * st->fs / 1056.0;
      }
      if (s_ctl_i[6]) {
        st->last_c = c;
        st->last_w = w;
      }
      const double delta = s_ctl_i[6] ? g * 1024.0 / kTwoPi : 0.0;
      st->drift -= 0.0025 * delta;
      st->sym_t += 1056.0 + st->drift - 0.1 * delta;

      // Pilot phase votes
      if (ask) {
        int meas = 0;
        float best = -1.0f;
        for (int b = 0; b < 4; b++) {
          if (s_med[b] > best) best = s_med[b], meas = b;
        }
        const int off = int((uint64_t(meas) + sym_in) & 3ull);
        if (s_ctl_i[6]) {
          for (int o = 0; o < 4; o++) st->ph_votes[o] = st->ph_votes[o] * 0.98f + (o == off ? 1.0f : 0.0f);
        }
      }
      int best_off = 0;
      for (int o = 1; o < 4; o++)
        if (st->ph_votes[o] > st->ph_votes[best_off]) best_off = o;
      const int ph = ((best_off - int(sym_in & 3ull)) % 4 + 4) % 4;
      st->win_ph[wslot] = uint8_t(ph);
      st->win_ph_ring[sym_in & 511ull] = uint8_t(ph);
      st->band_slot_ring[sym_in & 511ull] = bslot;
      st->band_seq++;
      st->sym_in = sym_in + 1ull;
      s_ctl_i[11] = ph;
    }
    HDZ_SYNCTHREADS();

    // Accumulate scattered pilot squares into h2_sum / h2_cnt (28 threads)
    const int cur_ph = s_ctl_i[11];
    if (tid < 28) {
      const int n = cur_ph + 4 * tid;
      const int off = int(tab->comb_off[n]);
      const float r0 = b0_dst[2 * off], i0 = b0_dst[2 * off + 1];
      const float sq0r = r0 * r0 - i0 * i0, sq0i = 2.0f * r0 * i0;
      st->sq_r[0][wslot * 28 + tid] = sq0r;
      st->sq_i[0][wslot * 28 + tid] = sq0i;
      st->h2_sum_r[0][n] += double(sq0r);
      st->h2_sum_i[0][n] += double(sq0i);
      if (ants == 2) {
        const float r1 = b1_dst[2 * off], i1 = b1_dst[2 * off + 1];
        const float sq1r = r1 * r1 - i1 * i1, sq1i = 2.0f * r1 * i1;
        st->sq_r[1][wslot * 28 + tid] = sq1r;
        st->sq_i[1][wslot * 28 + tid] = sq1i;
        st->h2_sum_r[1][n] += double(sq1r);
        st->h2_sum_i[1][n] += double(sq1i);
      }
      st->h2_cnt[n]++;
    }
    HDZ_SYNCTHREADS();

    // Emit Symbol event and optional Equalizer symbol + fresh gain metadata
    if (tid == 0) {
      const int ei = s_ctl_i[0]++;
      const uint64_t new_sym_in = sym_in + 1ull;
      const uint64_t look = uint64_t(st->look);
      events_out[ei].kind = 0;  // Symbol
      events_out[ei].sym = sym_in;
      events_out[ei].band_power = s_red_f[0];
      events_out[ei].pad = 0;
      s_ctl_i[12] = -1;  // fresh_idx to copy h2 for (or -1)

      uint64_t out_cnt = 0;
      if (new_sym_in > look) {
        out_cnt = new_sym_in - look;
        const uint64_t s_eq = out_cnt - 1ull;
        const uint8_t eq_ph = st->win_ph[s_eq % uint64_t(avg)];
        const int eq_i = s_ctl_i[1]++;
        const bool fresh = (!st->eq_gain_ok) || ((s_eq & 3ull) == 0ull);
        int fi = -1;
        if (fresh) {
          fi = s_ctl_i[2]++;
          const int slot = fi + 1;
          s_ctl_i[3] = slot;
          eq_fresh_meta[fi].dc = float(-(st->offset_hz + st->cfo + st->sp) / st->sp);
          eq_fresh_meta[fi].noise0 = st->noise[0];
          eq_fresh_meta[fi].noise1 = st->noise[1];
          eq_fresh_meta[fi].slot = slot;
          st->eq_gain_ok = 1;
          s_ctl_i[12] = fi;
        }
        eq_sym_meta[eq_i].sym = s_eq;
        eq_sym_meta[eq_i].gain_slot = s_ctl_i[3];
        eq_sym_meta[eq_i].fresh_idx = fi;
        eq_sym_meta[eq_i].ph = eq_ph;
        eq_sym_meta[eq_i].flags = uint8_t(st->eq_reset_sig ? 1u : 0u);
        eq_sym_meta[eq_i].band_slot = st->band_slot_ring[s_eq & 511ull];
        st->eq_reset_sig = 0;

        events_out[ei].ph = eq_ph;
        events_out[ei].is_eq = 1;
        events_out[ei].eq_idx = eq_i;
      } else {
        events_out[ei].ph = 0;
        events_out[ei].is_eq = 0;
        events_out[ei].eq_idx = -1;
      }

      // NO_FRAME watchdog (12800 symbols = 0.5 s)
      if (fb->frames != st->seen_frames) {
        st->seen_frames = fb->frames;
        st->last_frame_sym = out_cnt ? out_cnt - 1ull : 0ull;
      }
      if (out_cnt > st->last_frame_sym + 12800ull) {
        st->locked = 0;
        st->acq_from = uint64_t(st->sym_t > 0.0 ? st->sym_t : 0.0);
        st->eq_gain_ok = 0;
        const int ui = s_ctl_i[0]++;
        events_out[ui].kind = 2;  // Unlock
        events_out[ui].ph = 0;
        events_out[ui].is_eq = 0;
        events_out[ui].pad = 0;
        events_out[ui].eq_idx = -1;
        events_out[ui].sym = 0;
        events_out[ui].band_power = 0.0f;
      }
    }
    HDZ_SYNCTHREADS();

    // Copy h2_sum/h2_cnt for fresh gain slot (112 threads)
    const int fi = s_ctl_i[12];
    if (fi >= 0 && tid < 112) {
      eq_h2r[(fi * ants + 0) * 112 + tid] = float(st->h2_sum_r[0][tid]);
      eq_h2i[(fi * ants + 0) * 112 + tid] = float(st->h2_sum_i[0][tid]);
      if (ants == 2) {
        eq_h2r[(fi * ants + 1) * 112 + tid] = float(st->h2_sum_r[1][tid]);
        eq_h2i[(fi * ants + 1) * 112 + tid] = float(st->h2_sum_i[1][tid]);
      }
      eq_cnt[fi * 112 + tid] = float(st->h2_cnt[tid]);
    }
    HDZ_SYNCTHREADS();
  }

  if (tid == 0) {
    hdr->n_events = s_ctl_i[0];
    hdr->n_eq = s_ctl_i[1];
    hdr->n_fresh = s_ctl_i[2];
    hdr->last_gain_slot = s_ctl_i[3];
    hdr->has_more = s_ctl_i[4];
    hdr->locked = st->locked;
    hdr->cfo = st->cfo;
    hdr->drift = st->drift;
    hdr->noise[0] = st->noise[0];
    hdr->noise[1] = st->noise[1];
  }
}

// Lean steady-state track-only kernel (no acquire / prefix_move code inlined -> low register count, high occupancy).
// Dynamic shared memory: 0 bytes when ants == 1, 8192 bytes (s_tr1[1024], s_ti1[1024]) when ants == 2.
// If unlocked, pilots_ask, eq_asks, or bad >= HOLD occurs, exits cleanly with has_more=1 so hdz_fe_step handles it.
extern "C" __global__ void hdz_fe_track(
    const float *__restrict__ ring_all,
    const GpuFeTables *__restrict__ tab,
    GpuFeState *__restrict__ st,
    const GpuFeFeedback *__restrict__ fb,
    uint64_t ny_new,
    int max_events,
    int max_eq,
    int max_fresh,
    float *__restrict__ band_ring,
    GpuFeEvent *__restrict__ events_out,
    EqSymMeta *__restrict__ eq_sym_meta,
    EqFreshMeta *__restrict__ eq_fresh_meta,
    float *__restrict__ eq_h2r,
    float *__restrict__ eq_h2i,
    float *__restrict__ eq_cnt,
    GpuFeBatchHdr *__restrict__ hdr) {
  __shared__ float s_sr[1024], s_si[1024];
  __shared__ float s_tr0[1024], s_ti0[1024];
  __shared__ float s_red_f[256];
  __shared__ float s_mg[24], s_phi[24];
  __shared__ float s_med[4], s_pw_contrib[112];
  __shared__ float s_ramp[4];
  __shared__ double s_wph;
  __shared__ int32_t s_ctl[16];
  __shared__ uint64_t s_i0;
  extern __shared__ float dyn_smem[];

  const int tid = int(HDZ_TID_X());
  const int ants = st->ants;
  float *const s_tr1 = ants == 2 ? dyn_smem : s_tr0;
  float *const s_ti1 = ants == 2 ? (dyn_smem + 1024) : s_ti0;

  if (tid == 0) {
    st->ny = ny_new;
    s_ctl[0] = 0;  // n_events
    s_ctl[1] = 0;  // n_eq
    s_ctl[2] = 0;  // n_fresh
    s_ctl[3] = 0;  // cur_gain_slot
    s_ctl[4] = st->locked ? 0 : 1;  // has_more
    s_ctl[5] = st->locked ? 0 : 1;  // stop
  }
  HDZ_SYNCTHREADS();

  while (!s_ctl[5]) {
    if (tid == 0) {
      const double w = st->sym_t + 24.0;
      if (double(st->ny) < w + 1025.0) {
        s_ctl[5] = 1;
      } else if (s_ctl[0] + 2 > max_events || s_ctl[1] >= max_eq || s_ctl[2] >= max_fresh) {
        s_ctl[4] = 1;
        s_ctl[5] = 1;
      } else {
        const double fl = HDZ_FLOORD(w);
        const uint64_t i = uint64_t(fl);
        const double frac = w - fl;
        constexpr double kTwoPi = 6.283185307179586476925286766559;
        st->nco_phase = hdz_wrapd(st->nco_phase + kTwoPi * st->cfo * (fl - st->nco_at) / st->fs);
        st->nco_at = fl;
        s_i0 = i;
        s_ramp[0] = float(hdz_wrapd(-st->nco_phase));
        s_ramp[1] = float(-kTwoPi * st->cfo / st->fs);
        s_wph = kTwoPi * (frac - 8.0) / 1024.0;
      }
    }
    HDZ_SYNCTHREADS();
    if (s_ctl[5]) break;

    const uint64_t sym_in = st->sym_in;
    const int avg = st->avg;
    const int wslot = int(sym_in % uint64_t(avg));
    if (sym_in >= uint64_t(avg) && tid < 28) {
      const int old_ph = int(st->win_ph[wslot]);
      const int n = old_ph + 4 * tid;
      st->h2_sum_r[0][n] -= double(st->sq_r[0][wslot * 28 + tid]);
      st->h2_sum_i[0][n] -= double(st->sq_i[0][wslot * 28 + tid]);
      if (ants == 2) {
        st->h2_sum_r[1][n] -= double(st->sq_r[1][wslot * 28 + tid]);
        st->h2_sum_i[1][n] -= double(st->sq_i[1][wslot * 28 + tid]);
      }
      st->h2_cnt[n]--;
    }

    const uint64_t i0 = s_i0;
    const float p0_f = s_ramp[0], dp_f = s_ramp[1];
    for (int a = 0; a < ants; a++) {
      const float *const ring = ring_all + size_t(a) * (524288ull * 2ull);
      for (int k = tid; k < 1024; k += 256) {
        const uint32_t idx = uint32_t((i0 + uint64_t(k)) & 524287ull);
        const float xr = ring[2u * idx], xi = ring[2u * idx + 1u];
        const float ang = hdz_wrapf(p0_f + dp_f * float(k));
        float sn, cs;
        hdz_sincosf(ang, sn, cs);
        s_sr[k] = xr * cs - xi * sn;
        s_si[k] = xr * sn + xi * cs;
      }
      HDZ_SYNCTHREADS();
      hdz_fft1024_smem(s_sr, s_si, a == 0 ? s_tr0 : s_tr1, a == 0 ? s_ti0 : s_ti1, tab->tw_r, tab->tw_i);
    }
    const double wph = s_wph;

    if (tid < 24) {
      const int j = int(tab->pil_bin[tid]);
      const int f = (j + 512) & 1023;
      const float r0 = s_tr0[f], i0v = s_ti0[f];
      const float r1 = ants == 2 ? s_tr1[f] : 0.0f;
      const float i1v = ants == 2 ? s_ti1[f] : 0.0f;
      if (!st->have_ref) {
        const float ang = hdz_wrapf(float(wph) * float(j - 512));
        float sn, cs;
        hdz_sincosf(ang, sn, cs);
        st->pref_r[0][tid] = r0 * cs - i0v * sn;
        st->pref_i[0][tid] = r0 * sn + i0v * cs;
        if (ants == 2) {
          st->pref_r[1][tid] = r1 * cs - i1v * sn;
          st->pref_i[1][tid] = r1 * sn + i1v * cs;
        }
      }
      const float pr = st->pref_r[0][tid], pi = st->pref_i[0][tid];
      float zr = r0 * pr + i0v * pi, zi = i0v * pr - r0 * pi, pp = pr * pr + pi * pi;
      if (ants == 2) {
        const float qr = st->pref_r[1][tid], qi = st->pref_i[1][tid];
        zr += r1 * qr + i1v * qi;
        zi += i1v * qr - r1 * qi;
        pp += qr * qr + qi * qi;
      }
      s_mg[tid] = HDZ_SQRTF(zr * zr + zi * zi) / (pp + 1e-30f);
      s_phi[tid] = hdz_atan2f(zi, zr) + float(wph) * float(j - 512);
    }
    HDZ_SYNCTHREADS();

    if (tid == 0) {
      st->have_ref = 1;
      float num = 0.0f;
      for (int i = 0; i < 23; i++) num += hdz_wrapf(s_phi[i + 1] - s_phi[i]);
      const float g0 = num / float(int(tab->pilots[23]) - int(tab->pilots[0]));
      float sre = 0.0f, sim = 0.0f, mag = 0.0f;
      for (int i = 0; i < 24; i++) {
        float sn, cs;
        const float ph_i = hdz_wrapf(s_phi[i] - g0 * float(tab->pilots[i]));
        s_phi[i] = ph_i;
        hdz_sincosf(ph_i, sn, cs);
        sre += s_mg[i] * cs;
        sim += s_mg[i] * sn;
        mag += s_mg[i];
      }
      const float c0 = hdz_atan2f(sim, sre);
      const float coherence = HDZ_SQRTF(sre * sre + sim * sim) / (mag + 1e-30f);
      float sk = 0.0f, sa = 0.0f, skk = 0.0f, ska = 0.0f;
      for (int i = 0; i < 24; i++) {
        const float k = float(tab->pilots[i]);
        const float an = hdz_wrapf(s_phi[i] - c0);
        sk += k; sa += an; skk += k * k; ska += k * an;
      }
      const float g1 = (24.0f * ska - sk * sa) / (24.0f * skk - sk * sk);
      const float c1 = (sa - g1 * sk) / 24.0f;
      const double c = double(c0) + double(c1);
      const double g = double(g0) + double(g1);
      const bool good = coherence >= 0.5f;
      const int next_bad = good ? 0 : st->bad + 1;
      const uint32_t asks = fb->prefix_asks;
      const bool pilots_ask = next_bad >= 8 && (next_bad % 64) == 8;
      const bool eq_asks = (asks != st->asks_seen) && sym_in >= 8ull;
      if (pilots_ask || eq_asks || next_bad >= 512) {
        // Rare event: undo outgoing h2 removal? Wait: we already decremented h2_sum for sym_in >= avg!
        // Restore h2_sum before bailing so hdz_fe_step re-processes this exact symbol cleanly.
        s_ctl[6] = 1;  // bail_restore
      } else {
        s_ctl[6] = 0;
        const bool was_good = st->bad == 0;
        st->bad = next_bad;
        st->asks_seen = asks;
        const double B = wph - g;
        const double A = -wph * 512.0 - c - g * (-513.0);
        s_ramp[2] = float(hdz_wrapd(A + B * 69.0));
        s_ramp[3] = float(B);
        s_ctl[7] = good ? 1 : 0;
        // Carrier & timing loops
        constexpr double kTwoPi = 6.283185307179586476925286766559;
        const double w = st->sym_t + 24.0;
        if (sym_in > 0ull && good && was_good) {
          st->cfo += 0.02 * hdz_wrapd(c - st->last_c - kTwoPi * (w - st->last_w) / 1024.0) / kTwoPi * st->fs / 1056.0;
        }
        if (good) {
          st->last_c = c;
          st->last_w = w;
        }
        const double delta = good ? g * 1024.0 / kTwoPi : 0.0;
        st->drift -= 0.0025 * delta;
        st->sym_t += 1056.0 + st->drift - 0.1 * delta;
      }
    }
    HDZ_SYNCTHREADS();
    if (s_ctl[6]) {
      // Restore h2_sum if we removed the leaving symbol, then exit with has_more=1 for hdz_fe_step
      if (sym_in >= uint64_t(avg) && tid < 28) {
        const int old_ph = int(st->win_ph[wslot]);
        const int n = old_ph + 4 * tid;
        st->h2_sum_r[0][n] += double(st->sq_r[0][wslot * 28 + tid]);
        st->h2_sum_i[0][n] += double(st->sq_i[0][wslot * 28 + tid]);
        if (ants == 2) {
          st->h2_sum_r[1][n] += double(st->sq_r[1][wslot * 28 + tid]);
          st->h2_sum_i[1][n] += double(st->sq_i[1][wslot * 28 + tid]);
        }
        st->h2_cnt[n]++;
      }
      if (tid == 0) {
        s_ctl[4] = 1;
        s_ctl[5] = 1;
      }
      HDZ_SYNCTHREADS();
      break;
    }

    const float A_f = s_ramp[2], B_f = s_ramp[3];
    const uint16_t bslot = uint16_t(st->band_seq & 511ull);
    float *const b0_dst = band_ring + size_t(int(bslot) * ants + 0) * (896u * 2u);
    float *const b1_dst = ants == 2 ? (band_ring + size_t(int(bslot) * ants + 1) * (896u * 2u)) : nullptr;

    float bpw = 0.0f;
    for (int idx = tid; idx < 889; idx += 256) {
      const int fi = idx < 443 ? (581 + idx) : (idx - 443);
      const float ang = hdz_wrapf(A_f + B_f * float(idx));
      float sn, cs;
      hdz_sincosf(ang, sn, cs);
      const float r0 = s_tr0[fi] * cs - s_ti0[fi] * sn;
      const float i0v = s_tr0[fi] * sn + s_ti0[fi] * cs;
      b0_dst[2 * idx] = r0;
      b0_dst[2 * idx + 1] = i0v;
      bpw += r0 * r0 + i0v * i0v;
      if (ants == 2) {
        const float r1 = s_tr1[fi] * cs - s_ti1[fi] * sn;
        const float i1v = s_tr1[fi] * sn + s_ti1[fi] * cs;
        b1_dst[2 * idx] = r1;
        b1_dst[2 * idx + 1] = i1v;
        bpw += r1 * r1 + i1v * i1v;
      }
    }
    s_red_f[tid] = bpw;
    HDZ_SYNCTHREADS();
    for (int step = 128; step > 0; step >>= 1) {
      if (tid < step) s_red_f[tid] += s_red_f[tid + step];
      HDZ_SYNCTHREADS();
    }

    if (s_ctl[7] && tid < 24) {
      const int off = int(tab->pil_bin[tid]) - 69;
      st->pref_r[0][tid] += (b0_dst[2 * off] - st->pref_r[0][tid]) * (1.0f / 64.0f);
      st->pref_i[0][tid] += (b0_dst[2 * off + 1] - st->pref_i[0][tid]) * (1.0f / 64.0f);
      if (ants == 2) {
        st->pref_r[1][tid] += (b1_dst[2 * off] - st->pref_r[1][tid]) * (1.0f / 64.0f);
        st->pref_i[1][tid] += (b1_dst[2 * off + 1] - st->pref_i[1][tid]) * (1.0f / 64.0f);
      }
    }

    // Parallel 112-thread scattered pilot rank median
    const bool ask = (sym_in < 64ull) || ((sym_in & 7ull) == 0ull);
    if (ask) {
      if (tid < 112) {
        const int b = tid / 28, n = tid - b * 28;
        const int off = int(tab->comb_off[b + 4 * n]);
        float p = b0_dst[2 * off] * b0_dst[2 * off] + b0_dst[2 * off + 1] * b0_dst[2 * off + 1];
        if (ants == 2) p += b1_dst[2 * off] * b1_dst[2 * off] + b1_dst[2 * off + 1] * b1_dst[2 * off + 1];
        s_sr[tid] = p;
      }
      HDZ_SYNCTHREADS();
      if (tid < 112) {
        const int b = tid / 28;
        const float *const pw = s_sr + b * 28;
        const float pi = s_sr[tid];
        int rank = 0;
        for (int j = 0; j < 28; j++) rank += (pw[j] < pi) ? 1 : 0;
        s_pw_contrib[tid] = (rank == 13 || rank == 14) ? pi : 0.0f;
      }
      HDZ_SYNCTHREADS();
      if (tid < 4) {
        float med = 0.0f;
        const float *const pc = s_pw_contrib + tid * 28;
        for (int i = 0; i < 28; i++) med += pc[i];
        s_med[tid] = med;
      }
      HDZ_SYNCTHREADS();
    }

    if (tid == 0) {
      const int nh = tab->n_hole;
      for (int x = 0; x < ants; x++) {
        const float *const bx = x == 0 ? b0_dst : b1_dst;
        float pw = 0.0f;
        for (int i = 0; i < nh; i++) {
          const int off = int(tab->hole_off[i]);
          pw += bx[2 * off] * bx[2 * off] + bx[2 * off + 1] * bx[2 * off + 1];
        }
        pw /= float(nh);
        st->noise[x] = st->noise[x] < 0.0f ? pw : st->noise[x] + (pw - st->noise[x]) * (1.0f / 64.0f);
      }
      if (ask) {
        int meas = 0;
        float best = -1.0f;
        for (int b = 0; b < 4; b++)
          if (s_med[b] > best) best = s_med[b], meas = b;
        const int off = int((uint64_t(meas) + sym_in) & 3ull);
        if (s_ctl[7]) {
          for (int o = 0; o < 4; o++) st->ph_votes[o] = st->ph_votes[o] * 0.98f + (o == off ? 1.0f : 0.0f);
        }
      }
      int best_off = 0;
      for (int o = 1; o < 4; o++)
        if (st->ph_votes[o] > st->ph_votes[best_off]) best_off = o;
      const int ph = ((best_off - int(sym_in & 3ull)) % 4 + 4) % 4;
      st->win_ph[wslot] = uint8_t(ph);
      st->band_slot_ring[sym_in & 63ull] = bslot;
      st->band_seq++;
      st->sym_in = sym_in + 1ull;
      s_ctl[11] = ph;
    }
    HDZ_SYNCTHREADS();

    const int cur_ph = s_ctl[11];
    if (tid < 28) {
      const int n = cur_ph + 4 * tid;
      const int off = int(tab->comb_off[n]);
      const float r0 = b0_dst[2 * off], i0v = b0_dst[2 * off + 1];
      const float sq0r = r0 * r0 - i0v * i0v, sq0i = 2.0f * r0 * i0v;
      st->sq_r[0][wslot * 28 + tid] = sq0r;
      st->sq_i[0][wslot * 28 + tid] = sq0i;
      st->h2_sum_r[0][n] += double(sq0r);
      st->h2_sum_i[0][n] += double(sq0i);
      if (ants == 2) {
        const float r1 = b1_dst[2 * off], i1v = b1_dst[2 * off + 1];
        const float sq1r = r1 * r1 - i1v * i1v, sq1i = 2.0f * r1 * i1v;
        st->sq_r[1][wslot * 28 + tid] = sq1r;
        st->sq_i[1][wslot * 28 + tid] = sq1i;
        st->h2_sum_r[1][n] += double(sq1r);
        st->h2_sum_i[1][n] += double(sq1i);
      }
      st->h2_cnt[n]++;
    }
    HDZ_SYNCTHREADS();

    if (tid == 0) {
      const int ei = s_ctl[0]++;
      const uint64_t new_sym_in = sym_in + 1ull;
      const uint64_t look = uint64_t(st->look);
      events_out[ei].kind = 0;
      events_out[ei].sym = sym_in;
      events_out[ei].band_power = s_red_f[0];
      events_out[ei].pad = 0;
      s_ctl[12] = -1;

      uint64_t out_cnt = 0;
      if (new_sym_in > look) {
        out_cnt = new_sym_in - look;
        const uint64_t s_eq = out_cnt - 1ull;
        const uint8_t eq_ph = st->win_ph[s_eq % uint64_t(avg)];
        const int eq_i = s_ctl[1]++;
        const bool fresh = (!st->eq_gain_ok) || ((s_eq & 3ull) == 0ull);
        int fi = -1;
        if (fresh) {
          fi = s_ctl[2]++;
          const int slot = fi + 1;
          s_ctl[3] = slot;
          eq_fresh_meta[fi].dc = float(-(st->offset_hz + st->cfo + st->sp) / st->sp);
          eq_fresh_meta[fi].noise0 = st->noise[0];
          eq_fresh_meta[fi].noise1 = st->noise[1];
          eq_fresh_meta[fi].slot = slot;
          st->eq_gain_ok = 1;
          s_ctl[12] = fi;
        }
        eq_sym_meta[eq_i].sym = s_eq;
        eq_sym_meta[eq_i].gain_slot = s_ctl[3];
        eq_sym_meta[eq_i].fresh_idx = fi;
        eq_sym_meta[eq_i].ph = eq_ph;
        eq_sym_meta[eq_i].flags = uint8_t(st->eq_reset_sig ? 1u : 0u);
        eq_sym_meta[eq_i].band_slot = st->band_slot_ring[s_eq & 511ull];
        st->eq_reset_sig = 0;

        events_out[ei].ph = eq_ph;
        events_out[ei].is_eq = 1;
        events_out[ei].eq_idx = eq_i;
      } else {
        events_out[ei].ph = 0;
        events_out[ei].is_eq = 0;
        events_out[ei].eq_idx = -1;
      }

      if (fb->frames != st->seen_frames) {
        st->seen_frames = fb->frames;
        st->last_frame_sym = out_cnt ? out_cnt - 1ull : 0ull;
      }
      if (out_cnt > st->last_frame_sym + 12800ull) {
        st->locked = 0;
        st->acq_from = uint64_t(st->sym_t > 0.0 ? st->sym_t : 0.0);
        st->eq_gain_ok = 0;
        const int ui = s_ctl[0]++;
        events_out[ui].kind = 2;  // Unlock
        events_out[ui].ph = 0;
        events_out[ui].is_eq = 0;
        events_out[ui].pad = 0;
        events_out[ui].eq_idx = -1;
        events_out[ui].sym = 0;
        events_out[ui].band_power = 0.0f;
        s_ctl[4] = 1;  // let hdz_fe_step attempt re-acquire
        s_ctl[5] = 1;
      }
    }
    HDZ_SYNCTHREADS();

    const int fi = s_ctl[12];
    if (fi >= 0 && tid < 112) {
      eq_h2r[(fi * ants + 0) * 112 + tid] = float(st->h2_sum_r[0][tid]);
      eq_h2i[(fi * ants + 0) * 112 + tid] = float(st->h2_sum_i[0][tid]);
      if (ants == 2) {
        eq_h2r[(fi * ants + 1) * 112 + tid] = float(st->h2_sum_r[1][tid]);
        eq_h2i[(fi * ants + 1) * 112 + tid] = float(st->h2_sum_i[1][tid]);
      }
      eq_cnt[fi * 112 + tid] = float(st->h2_cnt[tid]);
    }
    HDZ_SYNCTHREADS();
  }

  if (tid == 0) {
    hdr->n_events = s_ctl[0];
    hdr->n_eq = s_ctl[1];
    hdr->n_fresh = s_ctl[2];
    hdr->last_gain_slot = s_ctl[3];
    hdr->has_more = s_ctl[4];
    hdr->locked = st->locked;
    hdr->cfo = st->cfo;
    hdr->drift = st->drift;
    hdr->noise[0] = st->noise[0];
    hdr->noise[1] = st->noise[1];
  }
}

// =================================================================================================
// 6b. PARALLEL SPECULATIVE TRACKER (ALL 128+ SYMBOLS' 1024-PT FFTs IN PARALLEL ACROSS ALL 16 SMs!)
// =================================================================================================

struct GpuSpecRamp {
  float A_f;
  float B_f;
  float dc;
  uint16_t bslot;
  uint8_t good;
  uint8_t pad;
  uint64_t sym_in;
};

// Kernel 1: Grid (max_spec, ants), Block 256.
// Runs ALL M_spec symbols' 1024-pt Radix-4 FFTs in parallel across all SMs (~0.058 ms for 128 symbols!),
// saving raw band bins [0..888] and the 24 continual pilot bins for the 8-warp parallel PLL scan.
extern "C" __global__ void hdz_spec_fft_pilots(
    const float *__restrict__ ring_all,
    const GpuFeTables *__restrict__ tab,
    const GpuFeState *__restrict__ st,
    const GpuFeChunkArgs *__restrict__ args,
    int max_spec,
    float *__restrict__ spec_fft,   // [max_spec * ants * 896 * 2]
    float *__restrict__ spec_pil,   // [max_spec * ants * 24 * 2]
    double *__restrict__ spec_wph,  // [max_spec]
    uint64_t *__restrict__ spec_i0) // [max_spec]
{
  const int k = int(HDZ_BID_X());
  if (!st->locked || k >= max_spec) return;
  const uint64_t ny_new = args->ny_new;
  const double sym_t_k = st->sym_t + double(k) * (1056.0 + st->drift);
  const double w = sym_t_k + 24.0;
  if (double(ny_new) < w + 1025.0) return;

  __shared__ float xr[1024], xi[1024], yr[1024], yi[1024];
  const int ant = int(HDZ_BID_Y());
  const int tid = int(HDZ_TID_X());
  const int ants = st->ants;

  const double fl = HDZ_FLOORD(w);
  const uint64_t i0 = uint64_t(fl);
  const double frac = w - fl;
  constexpr double kTwoPi = 6.283185307179586476925286766559;
  const double cfo0 = st->cfo;
  const double fs = st->fs;
  const double nco_k = hdz_wrapd(st->nco_phase + kTwoPi * cfo0 * (fl - st->nco_at) / fs);
  const float p0_f = float(-nco_k);
  const float dp_f = float(-kTwoPi * cfo0 / fs);

  if (ant == 0 && tid == 0) {
    spec_wph[k] = kTwoPi * (frac - 8.0) * (1.0 / 1024.0);
    spec_i0[k] = i0;
  }

  const float *const ring = ring_all + size_t(ant) * (524288ull * 2ull);
  for (int n = tid; n < 1024; n += 256) {
    const uint32_t idx = uint32_t((i0 + uint64_t(n)) & 524287ull);
    const float sr = ring[2u * idx], si = ring[2u * idx + 1u];
    const float ang = hdz_wrapf(p0_f + dp_f * float(n));
    float sn, cs;
    hdz_sincosf(ang, sn, cs);
    xr[n] = sr * cs - si * sn;
    xi[n] = sr * sn + si * cs;
  }
  HDZ_SYNCTHREADS();
  hdz_fft1024_smem(xr, xi, yr, yi, tab->tw_r, tab->tw_i);

  // Store active band bins [0..888] (already FFT-shifted: idx < 443 -> 581+idx, else idx-443)
  float *const dst = spec_fft + size_t(k * ants + ant) * (896u * 2u);
  for (int idx = tid; idx < 889; idx += 256) {
    const int fi = idx < 443 ? (581 + idx) : (idx - 443);
    dst[2 * idx] = yr[fi];
    dst[2 * idx + 1] = yi[fi];
  }
  if (tid < 24) {
    const int j = int(tab->pil_bin[tid]);
    const int f = (j + 512) & 1023;
    float *const pd = spec_pil + size_t(k * ants + ant) * 48u;
    pd[2 * tid] = yr[f];
    pd[2 * tid + 1] = yi[f];
  }
}

// Kernel 2: Grid (1, 1), Block 256 (8 WARPS IN PARALLEL!).
// Processes 8 consecutive symbols concurrently across all 4 SM warp schedulers (only 16 iterations for 128 symbols!),
// applying exact sequential PLL updates + exact 8-step continual-pilot EMA in shared memory (~0.06 ms!).
extern "C" __global__ void hdz_spec_pll_scan(
    const GpuFeTables *__restrict__ tab,
    GpuFeState *__restrict__ st,
    const GpuFeChunkArgs *__restrict__ args,
    int max_spec,
    int max_events,
    int max_eq,
    int max_fresh,
    const float *__restrict__ spec_pil,
    const double *__restrict__ spec_wph,
    const uint64_t *__restrict__ spec_i0,
    GpuSpecRamp *__restrict__ spec_ramp,
    int32_t *__restrict__ spec_acc_out,
    GpuFeBatchHdr *__restrict__ hdr) {
  __shared__ float s_pref[2][2][24];
  __shared__ float s_ex[8][2][2][24];
  __shared__ float s_c0[8], s_g0[8], s_c1[8], s_g1[8], s_coh[8];
  __shared__ float s_Af[8], s_Bf[8];
  __shared__ int32_t s_good[8];
  __shared__ int32_t s_ctl[4];  // [0]=nv, [1]=n_grp, [2]=stop_all, [3]=have_ref

  const int tid = int(HDZ_TID_X());
  const int warp = tid >> 5;
  const int lane = tid & 31;
  const int ants = st->ants;
  const uint64_t ny_new = args->ny_new;

  if (tid == 0) st->ny = ny_new;
  if (!st->locked) {
    if (tid == 0) {
      *spec_acc_out = 0;
      hdr->n_events = 0;
      hdr->n_eq = 0;
      hdr->n_fresh = 0;
      hdr->last_gain_slot = 0;
      hdr->has_more = 1;
      hdr->locked = 0;
    }
    return;
  }

  // Load pilot constants into registers for all 8 warps, and persistent pref_ into shared memory
  float fk = 0.0f, pil_jm512 = 0.0f, pil_off69 = 0.0f;
  if (lane < 24) {
    fk = float(tab->pilots[lane]);
    const int pil_j = int(tab->pil_bin[lane]);
    pil_jm512 = float(pil_j - 512);
    pil_off69 = float(pil_j - 69);
    if (warp == 0) {
      s_pref[0][0][lane] = st->pref_r[0][lane];
      s_pref[0][1][lane] = st->pref_i[0][lane];
      if (ants == 2) {
        s_pref[1][0][lane] = st->pref_r[1][lane];
        s_pref[1][1][lane] = st->pref_i[1][lane];
      }
    }
  }
  float sk = fk, skk = fk * fk;
  for (int off = 16; off > 0; off >>= 1) {
    sk += hdz_shfl_f(0xffffffffu, sk, lane ^ off);
    skk += hdz_shfl_f(0xffffffffu, skk, lane ^ off);
  }
  const float inv_reg = 1.0f / (24.0f * skk - sk * sk);
  const float w_g1 = lane < 24 ? (24.0f * fk - sk) * inv_reg : 0.0f;
  const float inv_pil_span = 1.0f / float(int(tab->pilots[23]) - int(tab->pilots[0]));

  // Thread 0 scalar double PLL state (zero FP64 divides inside loop!)
  constexpr double kTwoPi = 6.283185307179586476925286766559;
  constexpr double kTwoPiOver1024 = kTwoPi / 1024.0;
  constexpr double kGToDelta = 1024.0 / kTwoPi;
  double cfo0 = 0.0, two_pi_over_fs = 0.0, cfo_gain = 0.0, inv_sp = 0.0, off_plus_sp = 0.0;
  double step_k = 0.0, nco_phase0 = 0.0, nco_at0 = 0.0, ny_d = 0.0;
  double sym_t = 0.0, drift = 0.0, cfo = 0.0, last_c = 0.0, last_w = 0.0, last_i0 = 0.0, sym_t_k = 0.0;
  int have_ref = 0, bad = 0, n_acc = 0, has_more = 0, limit_syms = 0;
  uint64_t sym_in = 0, band_seq = 0;
  uint32_t asks_seen = 0, fb_asks = 0;

  if (tid == 0) {
    cfo0 = st->cfo;
    const double fs = st->fs;
    two_pi_over_fs = kTwoPi / fs;
    cfo_gain = (0.02 / kTwoPi) * fs * (1.0 / 1056.0);
    inv_sp = 1.0 / st->sp;
    off_plus_sp = st->offset_hz + st->sp;
    sym_t = st->sym_t;
    drift = st->drift;
    cfo = cfo0;
    step_k = 1056.0 + drift;
    nco_phase0 = st->nco_phase;
    nco_at0 = st->nco_at;
    last_c = st->last_c;
    last_w = st->last_w;
    last_i0 = nco_at0;
    sym_t_k = sym_t;
    have_ref = st->have_ref;
    bad = st->bad;
    sym_in = st->sym_in;
    band_seq = st->band_seq;
    asks_seen = st->asks_seen;
    fb_asks = args->fb_prefix_asks;
    limit_syms = max_spec;
    if (max_events - 2 < limit_syms) limit_syms = max_events - 2;
    if (max_eq < limit_syms) limit_syms = max_eq;
    if (max_fresh * 4 - 4 < limit_syms) limit_syms = max_fresh * 4 - 4;
    ny_d = double(ny_new);
    s_ctl[2] = 0;
    s_ctl[3] = have_ref;
  }
  HDZ_SYNCTHREADS();

  for (int k0 = 0; k0 < max_spec;) {
    if (tid == 0) {
      int nv = 0;
      const int max_g = have_ref ? 8 : 1;
      for (int w = 0; w < max_g && k0 + w < max_spec; w++) {
        const double stk = sym_t_k + double(w) * step_k;
        if (ny_d < stk + 1049.0) break;
        if (k0 + w >= limit_syms) {
          has_more = 1;
          break;
        }
        nv++;
      }
      s_ctl[0] = nv;
      if (nv == 0) s_ctl[2] = 1;
    }
    HDZ_SYNCTHREADS();
    if (s_ctl[2]) break;

    const int nv = s_ctl[0];
    float r0 = 0.0f, i0v = 0.0f, r1 = 0.0f, i1v = 0.0f;
    if (warp < nv) {
      const int k = k0 + warp;
      const float wph_f = float(spec_wph[k]);
      float mg = 0.0f, phi = 0.0f;
      if (lane < 24) {
        const float *const p0 = spec_pil + size_t(k * ants + 0) * 48u;
        r0 = p0[2 * lane];
        i0v = p0[2 * lane + 1];
        if (ants == 2) {
          const float *const p1 = spec_pil + size_t(k * ants + 1) * 48u;
          r1 = p1[2 * lane];
          i1v = p1[2 * lane + 1];
        }
        float p0r, p0i, p1r = 0.0f, p1i = 0.0f;
        if (!s_ctl[3]) {
          const float ang = hdz_wrapf(wph_f * pil_jm512);
          float sn, cs;
          hdz_sincosf(ang, sn, cs);
          p0r = r0 * cs - i0v * sn;
          p0i = r0 * sn + i0v * cs;
          s_pref[0][0][lane] = p0r;
          s_pref[0][1][lane] = p0i;
          if (ants == 2) {
            p1r = r1 * cs - i1v * sn;
            p1i = r1 * sn + i1v * cs;
            s_pref[1][0][lane] = p1r;
            s_pref[1][1][lane] = p1i;
          }
        } else {
          p0r = s_pref[0][0][lane];
          p0i = s_pref[0][1][lane];
          if (ants == 2) {
            p1r = s_pref[1][0][lane];
            p1i = s_pref[1][1][lane];
          }
        }
        float zr = r0 * p0r + i0v * p0i;
        float zi = i0v * p0r - r0 * p0i;
        float pp = p0r * p0r + p0i * p0i;
        if (ants == 2) {
          zr += r1 * p1r + i1v * p1i;
          zi += i1v * p1r - r1 * p1i;
          pp += p1r * p1r + p1i * p1i;
        }
        mg = HDZ_SQRTF(zr * zr + zi * zi) / (pp + 1e-30f);
        phi = hdz_atan2f(zi, zr) + wph_f * pil_jm512;
      }

      const float next_phi = hdz_shfl_f(0xffffffffu, phi, lane < 23 ? lane + 1 : 0);
      float dphi = lane < 23 ? hdz_wrapf(next_phi - phi) : 0.0f;
      for (int off = 16; off > 0; off >>= 1) dphi += hdz_shfl_f(0xffffffffu, dphi, lane ^ off);
      const float g0 = dphi * inv_pil_span;

      float phi_r = 0.0f, sre = 0.0f, sim = 0.0f, mag = 0.0f;
      if (lane < 24) {
        phi_r = hdz_wrapf(phi - g0 * fk);
        float sn, cs;
        hdz_sincosf(phi_r, sn, cs);
        sre = mg * cs;
        sim = mg * sn;
        mag = mg;
      }
      for (int off = 16; off > 0; off >>= 1) {
        sre += hdz_shfl_f(0xffffffffu, sre, lane ^ off);
        sim += hdz_shfl_f(0xffffffffu, sim, lane ^ off);
        mag += hdz_shfl_f(0xffffffffu, mag, lane ^ off);
      }
      const float c0 = hdz_atan2f(sim, sre);

      float sa = 0.0f, g1 = 0.0f;
      if (lane < 24) {
        const float an = hdz_wrapf(phi_r - c0);
        sa = an;
        g1 = w_g1 * an;
      }
      for (int off = 16; off > 0; off >>= 1) {
        sa += hdz_shfl_f(0xffffffffu, sa, lane ^ off);
        g1 += hdz_shfl_f(0xffffffffu, g1, lane ^ off);
      }

      if (lane == 0) {
        s_c0[warp] = c0;
        s_g0[warp] = g0;
        s_c1[warp] = (sa - g1 * sk) * (1.0f / 24.0f);
        s_g1[warp] = g1;
        s_coh[warp] = HDZ_SQRTF(sre * sre + sim * sim) / (mag + 1e-30f);
      }
    }
    HDZ_SYNCTHREADS();

    if (tid == 0) {
      int n_grp = 0;
      int stop_all = 0;
      for (int w = 0; w < nv; w++) {
        const double dt_err = sym_t - sym_t_k;
        const double df_err = cfo - cfo0;
        if ((dt_err > 3.5 || dt_err < -3.5) || (df_err > 150.0 || df_err < -150.0)) {
          has_more = 1;
          stop_all = 1;
          break;
        }
        const double c = double(s_c0[w]) + double(s_c1[w]);
        const double g = double(s_g0[w]) + double(s_g1[w]);
        const bool good = s_coh[w] >= 0.5f;
        const int next_bad = good ? 0 : bad + 1;
        const bool pilots_ask = next_bad >= 8 && (next_bad % 64) == 8;
        const bool eq_asks = (fb_asks != asks_seen) && sym_in >= 8ull;
        if (pilots_ask || eq_asks || next_bad >= 512) {
          has_more = 1;
          stop_all = 1;
          break;
        }
        have_ref = 1;
        const bool was_good = bad == 0;
        bad = next_bad;
        asks_seen = fb_asks;

        const int k = k0 + w;
        const double wph_d = spec_wph[k];
        const double B = wph_d - g;
        const double A = -wph_d * 512.0 - c - g * (-513.0);
        const float A_f = float(hdz_wrapd(A + B * 69.0));
        const float B_f = float(B);

        const double i0_d = double(spec_i0[k]);
        const double w_k = sym_t_k + 24.0;
        if (sym_in > 0ull && good && was_good) {
          const double nco_corr = two_pi_over_fs * (cfo - cfo0) * (i0_d - last_i0);
          cfo += cfo_gain * hdz_wrapd(c - last_c - kTwoPiOver1024 * (w_k - last_w) - nco_corr);
        }
        if (good) {
          last_c = c;
          last_w = w_k;
        }
        const double delta = good ? (g * kGToDelta - (sym_t_k - sym_t)) : 0.0;
        drift -= 0.0025 * delta;
        sym_t += 1056.0 + drift - 0.1 * delta;
        last_i0 = i0_d;

        spec_ramp[k].A_f = A_f;
        spec_ramp[k].B_f = B_f;
        spec_ramp[k].dc = float(-(off_plus_sp + cfo) * inv_sp);
        spec_ramp[k].bslot = uint16_t(band_seq & 511ull);
        spec_ramp[k].good = good ? 1u : 0u;
        spec_ramp[k].pad = 0u;
        spec_ramp[k].sym_in = sym_in;

        s_Af[w] = A_f;
        s_Bf[w] = B_f;
        s_good[w] = good ? 1 : 0;

        band_seq++;
        sym_in++;
        n_acc++;
        n_grp++;
        sym_t_k += step_k;
      }
      s_ctl[1] = n_grp;
      s_ctl[2] = stop_all;
      s_ctl[3] = have_ref;
    }
    HDZ_SYNCTHREADS();

    const int n_grp = s_ctl[1];
    if (warp < n_grp && s_good[warp] && lane < 24) {
      const float ang = hdz_wrapf(s_Af[warp] + s_Bf[warp] * pil_off69);
      float sn, cs;
      hdz_sincosf(ang, sn, cs);
      s_ex[warp][0][0][lane] = r0 * cs - i0v * sn;
      s_ex[warp][0][1][lane] = r0 * sn + i0v * cs;
      if (ants == 2) {
        s_ex[warp][1][0][lane] = r1 * cs - i1v * sn;
        s_ex[warp][1][1][lane] = r1 * sn + i1v * cs;
      }
    }
    HDZ_SYNCTHREADS();

    if (warp == 0 && lane < 24 && n_grp > 0) {
      float p0r = s_pref[0][0][lane], p0i = s_pref[0][1][lane];
      float p1r = ants == 2 ? s_pref[1][0][lane] : 0.0f;
      float p1i = ants == 2 ? s_pref[1][1][lane] : 0.0f;
      for (int m = 0; m < n_grp; m++) {
        if (s_good[m]) {
          p0r += (s_ex[m][0][0][lane] - p0r) * (1.0f / 64.0f);
          p0i += (s_ex[m][0][1][lane] - p0i) * (1.0f / 64.0f);
          if (ants == 2) {
            p1r += (s_ex[m][1][0][lane] - p1r) * (1.0f / 64.0f);
            p1i += (s_ex[m][1][1][lane] - p1i) * (1.0f / 64.0f);
          }
        }
      }
      s_pref[0][0][lane] = p0r;
      s_pref[0][1][lane] = p0i;
      if (ants == 2) {
        s_pref[1][0][lane] = p1r;
        s_pref[1][1][lane] = p1i;
      }
    }
    HDZ_SYNCTHREADS();
    k0 += nv;
    if (s_ctl[2]) break;
  }

  // Write back updated PLL state to VRAM
  if (warp == 0 && lane < 24) {
    st->pref_r[0][lane] = s_pref[0][0][lane];
    st->pref_i[0][lane] = s_pref[0][1][lane];
    if (ants == 2) {
      st->pref_r[1][lane] = s_pref[1][0][lane];
      st->pref_i[1][lane] = s_pref[1][1][lane];
    }
  }
  if (tid == 0) {
    if (n_acc > 0) {
      st->nco_phase = hdz_wrapd(nco_phase0 + two_pi_over_fs * cfo0 * (last_i0 - nco_at0));
      st->nco_at = last_i0;
    }
    st->sym_t = sym_t;
    st->drift = drift;
    st->cfo = cfo;
    st->last_c = last_c;
    st->last_w = last_w;
    st->have_ref = have_ref;
    st->bad = bad;
    st->asks_seen = asks_seen;
    *spec_acc_out = n_acc;
    hdr->has_more = has_more;
  }
}

// Kernel 3: Grid (max_spec, 1), Block 256.
// Applies exact combined ramp exp(i(A_f + B_f * idx)) to ALL accepted symbols in parallel across all 16 SMs,
// writing directly into band_ring[bslot], computing band_power, hole noise power, and scattered pilot median vote!
extern "C" __global__ void hdz_spec_band_ramp(
    const GpuFeTables *__restrict__ tab,
    const int32_t *__restrict__ spec_acc_in,
    int ants,
    const float *__restrict__ spec_fft,
    const GpuSpecRamp *__restrict__ spec_ramp,
    float *__restrict__ band_ring,
    float *__restrict__ spec_bpw,    // [max_spec]
    float *__restrict__ spec_hole,   // [max_spec * 2]
    int32_t *__restrict__ spec_meas) // [max_spec]
{
  const int k = int(HDZ_BID_X());
  if (k >= *spec_acc_in) return;
  __shared__ float s_red[256];
  __shared__ float s_pw[112];
  __shared__ float s_pc[112];

  const int tid = int(HDZ_TID_X());
  const float A_f = spec_ramp[k].A_f;
  const float B_f = spec_ramp[k].B_f;
  const int bslot = int(spec_ramp[k].bslot);
  const uint64_t sym_in = spec_ramp[k].sym_in;

  const float *const src0 = spec_fft + size_t(k * ants + 0) * (896u * 2u);
  const float *const src1 = ants == 2 ? (spec_fft + size_t(k * ants + 1) * (896u * 2u)) : nullptr;
  float *const b0 = band_ring + size_t(bslot * ants + 0) * (896u * 2u);
  float *const b1 = ants == 2 ? (band_ring + size_t(bslot * ants + 1) * (896u * 2u)) : nullptr;

  float bpw = 0.0f;
  for (int idx = tid; idx < 889; idx += 256) {
    const float ang = hdz_wrapf(A_f + B_f * float(idx));
    float sn, cs;
    hdz_sincosf(ang, sn, cs);
    const float r0 = src0[2 * idx] * cs - src0[2 * idx + 1] * sn;
    const float i0 = src0[2 * idx] * sn + src0[2 * idx + 1] * cs;
    b0[2 * idx] = r0;
    b0[2 * idx + 1] = i0;
    bpw += r0 * r0 + i0 * i0;
    if (ants == 2) {
      const float r1 = src1[2 * idx] * cs - src1[2 * idx + 1] * sn;
      const float i1 = src1[2 * idx] * sn + src1[2 * idx + 1] * cs;
      b1[2 * idx] = r1;
      b1[2 * idx + 1] = i1;
      bpw += r1 * r1 + i1 * i1;
    }
  }
  s_red[tid] = bpw;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) s_red[tid] += s_red[tid + step];
    HDZ_SYNCTHREADS();
  }
  if (tid == 0) {
    spec_bpw[k] = s_red[0];
    const int nh = tab->n_hole;
    for (int x = 0; x < ants; x++) {
      const float *const bx = x == 0 ? b0 : b1;
      float pw = 0.0f;
      for (int i = 0; i < nh; i++) {
        const int off = int(tab->hole_off[i]);
        pw += bx[2 * off] * bx[2 * off] + bx[2 * off + 1] * bx[2 * off + 1];
      }
      spec_hole[k * 2 + x] = pw / float(nh);
    }
  }

  // Parallel 112-thread scattered pilot rank median
  const bool ask = (sym_in < 64ull) || ((sym_in & 7ull) == 0ull);
  if (ask) {
    if (tid < 112) {
      const int b = tid / 28, n = tid - b * 28;
      const int off = int(tab->comb_off[b + 4 * n]);
      float p = b0[2 * off] * b0[2 * off] + b0[2 * off + 1] * b0[2 * off + 1];
      if (ants == 2) p += b1[2 * off] * b1[2 * off] + b1[2 * off + 1] * b1[2 * off + 1];
      s_pw[tid] = p;
    }
    HDZ_SYNCTHREADS();
    if (tid < 112) {
      const int b = tid / 28;
      const float *const pw = s_pw + b * 28;
      const float pi = s_pw[tid];
      int rank = 0;
      for (int j = 0; j < 28; j++) rank += (pw[j] < pi) ? 1 : 0;
      s_pc[tid] = (rank == 13 || rank == 14) ? pi : 0.0f;
    }
    HDZ_SYNCTHREADS();
    if (tid == 0) {
      int meas = 0;
      float best = -1.0f;
      for (int b = 0; b < 4; b++) {
        float med = 0.0f;
        for (int i = 0; i < 28; i++) med += s_pc[b * 28 + i];
        if (med > best) best = med, meas = b;
      }
      spec_meas[k] = meas;
    }
  }
}

// Kernel 4: Grid (1, 1), Block 256. Shared-memory coalesced metadata scan (~0.020 ms for 128 symbols!).
// All 256 threads load inputs into shared memory in parallel, thread 0 scans purely in shared memory,
// then all 256 threads write win_ph_ring/band_slot_ring/events_out/eq_sym_meta/eq_fresh_meta in parallel!
extern "C" __global__ void hdz_spec_meta_scan(
    GpuFeState *__restrict__ st,
    const GpuFeChunkArgs *__restrict__ args,
    const int32_t *__restrict__ spec_acc_in,
    const GpuSpecRamp *__restrict__ spec_ramp,
    const float *__restrict__ spec_bpw,
    const float *__restrict__ spec_hole,
    const int32_t *__restrict__ spec_meas,
    GpuFeEvent *__restrict__ events_out,
    EqSymMeta *__restrict__ eq_sym_meta,
    EqFreshMeta *__restrict__ eq_fresh_meta,
    uint64_t *__restrict__ fresh_sym_end,
    GpuFeBatchHdr *__restrict__ hdr) {
  __shared__ float s_h0[256], s_h1[256], s_bpw[256], s_dc[256];
  __shared__ float s_n0[256], s_n1[256];
  __shared__ int32_t s_meas[256], s_eq_i[256], s_fi[256], s_slot[256];
  __shared__ uint16_t s_bslot[256];
  __shared__ uint8_t s_good[256], s_ph[256], s_rst[256];
  __shared__ uint64_t s_sym_in0;
  __shared__ int32_t s_ctl[4];  // [0]=n_eff, [1]=unlocked

  const int tid = int(HDZ_TID_X());
  const int n_acc = *spec_acc_in;
  const int ants = st->ants;

  if (tid < n_acc) {
    s_h0[tid] = spec_hole[tid * 2 + 0];
    if (ants == 2) s_h1[tid] = spec_hole[tid * 2 + 1];
    s_bpw[tid] = spec_bpw[tid];
    s_meas[tid] = spec_meas[tid];
    s_bslot[tid] = spec_ramp[tid].bslot;
    s_good[tid] = spec_ramp[tid].good;
    s_dc[tid] = spec_ramp[tid].dc;
  }
  HDZ_SYNCTHREADS();

  if (tid == 0) {
    const uint64_t look = uint64_t(st->look);
    const uint64_t fb_frames = args->fb_frames;
    float noise0 = st->noise[0], noise1 = st->noise[1];
    float pv0 = st->ph_votes[0], pv1 = st->ph_votes[1], pv2 = st->ph_votes[2], pv3 = st->ph_votes[3];
    uint64_t sym_in = st->sym_in;
    s_sym_in0 = sym_in;
    uint64_t band_seq = st->band_seq;
    uint64_t seen_frames = st->seen_frames;
    uint64_t last_frame_sym = st->last_frame_sym;
    int eq_gain_ok = st->eq_gain_ok;
    int eq_reset_sig = st->eq_reset_sig;

    int n_eff = 0, n_eq = 0, n_fresh = 0, cur_slot = 0, unlocked = 0;

    for (int k = 0; k < n_acc; k++) {
      const float h0 = s_h0[k];
      noise0 = noise0 < 0.0f ? h0 : noise0 + (h0 - noise0) * (1.0f / 64.0f);
      if (ants == 2) {
        const float h1 = s_h1[k];
        noise1 = noise1 < 0.0f ? h1 : noise1 + (h1 - noise1) * (1.0f / 64.0f);
      }
      const bool ask = (sym_in < 64ull) || ((sym_in & 7ull) == 0ull);
      if (ask && s_good[k]) {
        const int off = int((uint64_t(s_meas[k]) + sym_in) & 3ull);
        pv0 = pv0 * 0.98f + (off == 0 ? 1.0f : 0.0f);
        pv1 = pv1 * 0.98f + (off == 1 ? 1.0f : 0.0f);
        pv2 = pv2 * 0.98f + (off == 2 ? 1.0f : 0.0f);
        pv3 = pv3 * 0.98f + (off == 3 ? 1.0f : 0.0f);
      }
      int best_off = 0;
      float best_v = pv0;
      if (pv1 > best_v) best_v = pv1, best_off = 1;
      if (pv2 > best_v) best_v = pv2, best_off = 2;
      if (pv3 > best_v) best_v = pv3, best_off = 3;
      const uint8_t ph = uint8_t((best_off - int(sym_in & 3ull)) & 3);
      s_ph[k] = ph;
      band_seq++;

      const uint64_t new_sym_in = sym_in + 1ull;
      uint64_t out_cnt = 0;
      if (new_sym_in > look) {
        out_cnt = new_sym_in - look;
        const uint64_t s_eq = out_cnt - 1ull;
        const int eq_i = n_eq++;
        const bool fresh = (!eq_gain_ok) || ((s_eq & 3ull) == 0ull);
        int fi = -1;
        if (fresh) {
          fi = n_fresh++;
          cur_slot = fi + 1;
          s_n0[k] = noise0;
          s_n1[k] = noise1;
          eq_gain_ok = 1;
        }
        s_eq_i[k] = eq_i;
        s_fi[k] = fi;
        s_slot[k] = cur_slot;
        s_rst[k] = uint8_t(eq_reset_sig ? 1u : 0u);
        eq_reset_sig = 0;
      } else {
        s_eq_i[k] = -1;
        s_fi[k] = -1;
        s_slot[k] = cur_slot;
        s_rst[k] = 0;
      }

      sym_in = new_sym_in;
      n_eff++;

      if (fb_frames != seen_frames) {
        seen_frames = fb_frames;
        last_frame_sym = out_cnt ? out_cnt - 1ull : 0ull;
      }
      if (out_cnt > last_frame_sym + 12800ull) {
        st->locked = 0;
        st->acq_from = uint64_t(st->sym_t > 0.0 ? st->sym_t : 0.0);
        eq_gain_ok = 0;
        hdr->has_more = 1;
        unlocked = 1;
        break;
      }
    }

    st->noise[0] = noise0;
    st->noise[1] = noise1;
    st->ph_votes[0] = pv0;
    st->ph_votes[1] = pv1;
    st->ph_votes[2] = pv2;
    st->ph_votes[3] = pv3;
    st->sym_in = sym_in;
    st->band_seq = band_seq;
    st->seen_frames = seen_frames;
    st->last_frame_sym = last_frame_sym;
    st->eq_gain_ok = eq_gain_ok;
    st->eq_reset_sig = eq_reset_sig;
    if (n_eff > 0) st->h2_dirty = 1;

    hdr->n_events = n_eff + unlocked;
    hdr->n_eq = n_eq;
    hdr->n_fresh = n_fresh;
    hdr->last_gain_slot = cur_slot;
    hdr->locked = st->locked;
    hdr->cfo = st->cfo;
    hdr->drift = st->drift;
    hdr->noise[0] = noise0;
    hdr->noise[1] = noise1;
    s_ctl[0] = n_eff;
    s_ctl[1] = unlocked;
  }
  HDZ_SYNCTHREADS();

  const int n_eff = s_ctl[0];
  const uint64_t sym_in0 = s_sym_in0;
  if (tid < n_eff) {
    const uint64_t si = sym_in0 + uint64_t(tid);
    st->win_ph_ring[si & 511ull] = s_ph[tid];
    st->band_slot_ring[si & 511ull] = s_bslot[tid];
  }
  HDZ_SYNCTHREADS();

  if (tid < n_eff) {
    const uint64_t si = sym_in0 + uint64_t(tid);
    const uint64_t new_si = si + 1ull;
    const int eq_i = s_eq_i[tid];
    events_out[tid].kind = 0;
    events_out[tid].sym = si;
    events_out[tid].band_power = s_bpw[tid];
    events_out[tid].pad = 0;
    if (eq_i >= 0) {
      const uint64_t s_eq = new_si - uint64_t(st->look) - 1ull;
      const uint8_t eq_ph = st->win_ph_ring[s_eq & 511ull];
      const int fi = s_fi[tid];
      if (fi >= 0) {
        eq_fresh_meta[fi].dc = s_dc[tid];
        eq_fresh_meta[fi].noise0 = s_n0[tid];
        eq_fresh_meta[fi].noise1 = s_n1[tid];
        eq_fresh_meta[fi].slot = s_slot[tid];
        fresh_sym_end[fi] = new_si;
      }
      eq_sym_meta[eq_i].sym = s_eq;
      eq_sym_meta[eq_i].gain_slot = s_slot[tid];
      eq_sym_meta[eq_i].fresh_idx = fi;
      eq_sym_meta[eq_i].ph = eq_ph;
      eq_sym_meta[eq_i].flags = s_rst[tid];
      eq_sym_meta[eq_i].band_slot = st->band_slot_ring[s_eq & 511ull];
      events_out[tid].ph = eq_ph;
      events_out[tid].is_eq = 1;
      events_out[tid].eq_idx = eq_i;
    } else {
      events_out[tid].ph = 0;
      events_out[tid].is_eq = 0;
      events_out[tid].eq_idx = -1;
    }
  }
  if (tid == 0 && s_ctl[1]) {
    events_out[n_eff].kind = 2;  // Unlock
    events_out[n_eff].ph = 0;
    events_out[n_eff].is_eq = 0;
    events_out[n_eff].pad = 0;
    events_out[n_eff].eq_idx = -1;
    events_out[n_eff].sym = 0;
    events_out[n_eff].band_power = 0.0f;
  }
}

// =================================================================================================
// 7. FUSED FRONTEND EQUALIZER KERNELS (dynamic counts from GpuFeBatchHdr, zero intermediate PCIe!)
// =================================================================================================

// Grid: (max_fresh, ants), Block: 128.
// When from_ring == 1 (fast speculative path), computes the 8-symbol comb sum directly in parallel from band_ring!
extern "C" __global__ void hdz_eq_channel_gain_fe(
    const GpuFeBatchHdr *__restrict__ hdr,
    const GpuFeTables *__restrict__ tab,
    const GpuFeState *__restrict__ st,
    const float *__restrict__ band_ring,
    const uint64_t *__restrict__ fresh_sym_end,
    int from_ring,
    const float *__restrict__ h2r_in,
    const float *__restrict__ h2i_in,
    const float *__restrict__ cnt_in,
    const EqFreshMeta *__restrict__ meta,
    int ants,
    int narrow,
    float *__restrict__ g_re_slots,
    float *__restrict__ g_im_slots,
    float *__restrict__ a2_slots,
    float *__restrict__ dl_info_slots,
    float *__restrict__ sig_p_out) {
  const int f = int(HDZ_BID_X());
  if (f >= hdr->n_fresh) return;
  __shared__ float s_amp[113], s_ur[112], s_ui[112];
  const int ant = int(HDZ_BID_Y());
  const int tid = int(HDZ_TID_X());
  const int slot = meta[f].slot;

  if (tid < 112) {
    float hr_s = 0.0f, hi_s = 0.0f, cn = 0.0f;
    if (from_ring) {
      const uint64_t sym_end = fresh_sym_end[f];
      const uint64_t avg_u = uint64_t(st->avg);
      const uint64_t s0 = sym_end > avg_u ? (sym_end - avg_u) : 0ull;
      const int off = int(tab->comb_off[tid]);
      const uint8_t want_ph = uint8_t(tid & 3);
      for (uint64_t s = s0; s < sym_end; s++) {
        if (st->win_ph_ring[s & 511ull] == want_ph) {
          const int bslot = int(st->band_slot_ring[s & 511ull]);
          const float *const bx = band_ring + size_t(bslot * ants + ant) * (896u * 2u);
          const float r = bx[2 * off], iv = bx[2 * off + 1];
          hr_s += r * r - iv * iv;
          hi_s += 2.0f * r * iv;
          cn += 1.0f;
        }
      }
    } else {
      const float *const h2r = h2r_in + (f * ants + ant) * 112;
      const float *const h2i = h2i_in + (f * ants + ant) * 112;
      const float *const cnt = cnt_in + f * 112;
      hr_s = h2r[tid];
      hi_s = h2i[tid];
      cn = cnt[tid];
    }
    const float hr = cn > 0.0f ? hr_s / cn : 1.0f;
    const float hi = cn > 0.0f ? hi_s / cn : 0.0f;
    const float m = HDZ_SQRTF(hr * hr + hi * hi);
    const float c = m > 0.0f ? hr / m : 1.0f;
    s_amp[tid] = HDZ_SQRTF(m);
    s_ur[tid] = HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f + c) * 0.5f));
    s_ui[tid] = hdz_copysignf(HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f - c) * 0.5f)), hi);
  }
  HDZ_SYNCTHREADS();

  if (tid == 0) {
    const float dc = meta[f].dc;
    const float vn = (dc + 444.0f) * 0.125f;
    const int dn = vn >= 0.0f ? int(vn + 0.5f) : int(vn - 0.5f);
    const int fill = (dn > 0 && dn < 111 && hdz_fabsf(float(-444 + 8 * dn) - dc) <= 1.5f) ? dn : -1;
    float tr = 1.0f, ti = 0.0f;
    if (narrow || fill >= 0) {
      float sr = 0.0f, si = 0.0f;
      for (int n = 0; n < 111; n++) {
        const float ar = s_ur[n + 1] * s_ur[n] + s_ui[n + 1] * s_ui[n];
        const float ai = s_ui[n + 1] * s_ur[n] - s_ur[n + 1] * s_ui[n];
        sr += ar * ar - ai * ai;
        si += 2.0f * ar * ai;
      }
      const float m = HDZ_SQRTF(sr * sr + si * si);
      const float c = m > 0.0f ? sr / m : 1.0f;
      tr = HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f + c) * 0.5f));
      ti = hdz_copysignf(HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f - c) * 0.5f)), si);
    }
    if (fill >= 0) {
      const int a = fill - 1, b = fill + 1;
      const float t2r = tr * tr - ti * ti, t2i = 2.0f * tr * ti;
      const float s = (s_ur[b] * (s_ur[a] * t2r - s_ui[a] * t2i) + s_ui[b] * (s_ur[a] * t2i + s_ui[a] * t2r)) < 0.0f
                          ? -1.0f : 1.0f;
      const float rr = s_ur[a] * tr - s_ui[a] * ti + s * (s_ur[b] * tr + s_ui[b] * ti);
      const float ri = s_ur[a] * ti + s_ui[a] * tr + s * (s_ui[b] * tr - s_ur[b] * ti);
      const float m = HDZ_SQRTF(rr * rr + ri * ri);
      if (m > 0.0f) s_ur[fill] = rr / m, s_ui[fill] = ri / m;
      s_amp[fill] = (s_amp[a] + s_amp[b]) * 0.5f;
    }
    s_amp[112] = s_amp[111];
    const float utr = narrow ? tr : 1.0f, uti = narrow ? ti : 0.0f;
    float pr = s_ur[0], pi = s_ui[0], sign = 1.0f;
    for (int n = 1; n < 112; n++) {
      const float d = (s_ur[n] * pr + s_ui[n] * pi) * utr + (s_ui[n] * pr - s_ur[n] * pi) * uti;
      pr = s_ur[n];
      pi = s_ui[n];
      if (d < 0.0f) sign = -sign;
      s_ur[n] *= sign;
      s_ui[n] *= sign;
    }
    float p = 0.0f;
    for (int n = 0; n < 112; n++) p += s_amp[n] * s_amp[n];
    sig_p_out[f * ants + ant] = p * (1.0f / 112.0f);
    float *const dli = dl_info_slots + (slot * ants + ant) * 3;
    dli[0] = s_amp[54];
    dli[1] = s_ur[54];
    dli[2] = s_ui[54];
  }
  HDZ_SYNCTHREADS();

  if (tid < 112) {
    float sr = 1.0f, si = 0.0f;
    if (tid < 111) {
      sr = s_ur[tid + 1] * s_ur[tid] + s_ui[tid + 1] * s_ui[tid];
      si = s_ui[tid + 1] * s_ur[tid] - s_ur[tid + 1] * s_ui[tid];
    }
    for (int k = 0; k < 3; k++) {
      const float c = sr;
      sr = HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f + c) * 0.5f));
      si = hdz_copysignf(HDZ_SQRTF(hdz_fmaxf(0.0f, (1.0f - c) * 0.5f)), si);
    }
    const float da = (s_amp[tid + 1] - s_amp[tid]) * 0.125f;
    const float s1r = sr, s1i = -si;
    float pr = s_ur[tid], pi = -s_ui[tid];
    float *const gr = g_re_slots + (slot * ants + ant) * 896 + 8 * tid;
    float *const gi = g_im_slots + (slot * ants + ant) * 896 + 8 * tid;
    float *const a2 = ants == 2 ? (a2_slots + (slot * 2 + ant) * 896 + 8 * tid) : nullptr;
    for (int i = 0; i < 8; i++) {
      const float amp_i = s_amp[tid] + da * float(i);
      const float inv = 1.0f / (amp_i + 1e-30f);
      gr[i] = pr * inv;
      gi[i] = pi * inv;
      if (a2) a2[i] = amp_i * amp_i;
      const float t = pr * s1r - pi * s1i;
      pi = pr * s1i + pi * s1r;
      pr = t;
    }
  }
}

// Grid: (max_fresh, 1), Block: 256. Reads n_fresh from hdr.
extern "C" __global__ void hdz_eq_mrc_weigh_fe(
    const GpuFeBatchHdr *__restrict__ hdr,
    const EqFreshMeta *__restrict__ meta,
    float *__restrict__ g_re_slots,
    float *__restrict__ g_im_slots,
    const float *__restrict__ a2_slots,
    float *__restrict__ sum2_slots,
    float *__restrict__ mrc_w_slots) {
  const int f = int(HDZ_BID_X());
  if (f >= hdr->n_fresh) return;
  const int tid = int(HDZ_TID_X());
  const int slot = meta[f].slot;
  const float n0 = meta[f].noise0, n1 = meta[f].noise1;
  const float big = 1e9f / (hdz_fmaxf(n0, n1) + 1e-30f);
  const float w0 = n0 > 0.0f ? hdz_fminf(1.0f / n0, big) : big;
  const float w1 = n1 > 0.0f ? hdz_fminf(1.0f / n1, big) : big;
  if (tid == 0) {
    mrc_w_slots[slot * 2 + 0] = w0;
    mrc_w_slots[slot * 2 + 1] = w1;
  }
  float *const g0r = g_re_slots + (slot * 2 + 0) * 896;
  float *const g0i = g_im_slots + (slot * 2 + 0) * 896;
  float *const g1r = g_re_slots + (slot * 2 + 1) * 896;
  float *const g1i = g_im_slots + (slot * 2 + 1) * 896;
  const float *const a0 = a2_slots + (slot * 2 + 0) * 896;
  const float *const a1 = a2_slots + (slot * 2 + 1) * 896;
  float *const s2 = sum2_slots + slot * 896;
  for (int j = tid; j < 896; j += 256) {
    const float q0 = a0[j] * w0, q1 = a1[j] * w1;
    const float inv = 1.0f / (q0 + q1 + 1e-30f);
    const float k0 = q0 * inv, k1 = q1 * inv;
    g0r[j] *= k0; g0i[j] *= k0;
    g1r[j] *= k1; g1i[j] *= k1;
    s2[j] = (q0 + q1) * (q0 + q1);
  }
}

// Grid: (max_eq, 1), Block: 256. Reads bands directly from VRAM band_ring[sym_meta[k].band_slot]!
extern "C" __global__ void hdz_eq_combine_fe(
    const GpuFeBatchHdr *__restrict__ hdr,
    const float *__restrict__ band_ring,    // [512 * ants * 896 * 2]
    const EqSymMeta *__restrict__ sym_meta,
    const float *__restrict__ scale_f,
    const float *__restrict__ g_re_slots,
    const float *__restrict__ g_im_slots,
    const float *__restrict__ sum2_slots,
    const float *__restrict__ mrc_w_slots,
    const float *__restrict__ dl_info_slots,
    int ants,
    int n_scale,
    float *__restrict__ eq_out,
    float *__restrict__ sym_pw,
    int32_t *__restrict__ sym_vote,
    float *__restrict__ sym_dl,
    float *__restrict__ sym_agree) {
  const int k = int(HDZ_BID_X());
  if (k >= hdr->n_eq) return;
  __shared__ float s_red0[256], s_red1[256];
  __shared__ float s_eq_re[896];

  const int tid = int(HDZ_TID_X());
  const int slot = sym_meta[k].gain_slot;
  const int bslot = int(sym_meta[k].band_slot);
  float *const eo = eq_out + size_t(k) * 896u * 2u;

  float pw_acc = 0.0f;
  float ag0 = 1.0f, ag1 = 1.0f;

  if (ants == 1) {
    const float *const x = band_ring + size_t(bslot) * 896u * 2u;
    const float *const gr = g_re_slots + size_t(slot) * 896u;
    const float *const gi = g_im_slots + size_t(slot) * 896u;
    for (int j = tid; j < 889; j += 256) {
      const float a = x[2 * j], b = x[2 * j + 1];
      const float re = a * gr[j] - b * gi[j], im = a * gi[j] + b * gr[j];
      eo[2 * j] = re;
      eo[2 * j + 1] = im;
      s_eq_re[j] = re;
      pw_acc += scale_f[j] * (re * re + im * im);
    }
  } else {
    const float *const x0 = band_ring + size_t(bslot * 2 + 0) * 896u * 2u;
    const float *const x1 = band_ring + size_t(bslot * 2 + 1) * 896u * 2u;
    const float *const g0r = g_re_slots + size_t(slot * 2 + 0) * 896u;
    const float *const g0i = g_im_slots + size_t(slot * 2 + 0) * 896u;
    const float *const g1r = g_re_slots + size_t(slot * 2 + 1) * 896u;
    const float *const g1i = g_im_slots + size_t(slot * 2 + 1) * 896u;
    const float *const s2 = sum2_slots + size_t(slot) * 896u;
    float c0 = 0.0f, c1 = 0.0f;
    float y0r[4], y0i[4], y1r[4], y1i[4];
    int n_it = 0;
    for (int j = tid; j < 889; j += 256, n_it++) {
      const float ar = x0[2 * j], ai = x0[2 * j + 1];
      const float br = x1[2 * j], bi = x1[2 * j + 1];
      y0r[n_it] = ar * g0r[j] - ai * g0i[j];
      y0i[n_it] = ar * g0i[j] + ai * g0r[j];
      y1r[n_it] = br * g1r[j] - bi * g1i[j];
      y1i[n_it] = br * g1i[j] + bi * g1r[j];
      const float prod = (y0r[n_it] * y1r[n_it] + y0i[n_it] * y1i[n_it]) * s2[j];
      if (j < 444) c0 += prod;
      else c1 += prod;
    }
    s_red0[tid] = c0;
    s_red1[tid] = c1;
    HDZ_SYNCTHREADS();
    for (int step = 128; step > 0; step >>= 1) {
      if (tid < step) {
        s_red0[tid] += s_red0[tid + step];
        s_red1[tid] += s_red1[tid + step];
      }
      HDZ_SYNCTHREADS();
    }
    ag0 = s_red0[0] < 0.0f ? -1.0f : 1.0f;
    ag1 = s_red1[0] < 0.0f ? -1.0f : 1.0f;
    n_it = 0;
    for (int j = tid; j < 889; j += 256, n_it++) {
      const float sg = j < 444 ? ag0 : ag1;
      const float re = y0r[n_it] + sg * y1r[n_it];
      const float im = y0i[n_it] + sg * y1i[n_it];
      eo[2 * j] = re;
      eo[2 * j + 1] = im;
      s_eq_re[j] = re;
      pw_acc += scale_f[j] * (re * re + im * im);
    }
  }

  s_red0[tid] = pw_acc;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) s_red0[tid] += s_red0[tid + step];
    HDZ_SYNCTHREADS();
  }

  if (tid == 0) {
    sym_pw[k] = s_red0[0] / float(n_scale);
    sym_agree[2 * k + 0] = ag0;
    sym_agree[2 * k + 1] = ag1;
    int v0 = 0, v1 = 0;
    for (int i = 0; i < 12; i++) v0 += int(K_PIL_SIGN[i]) * (s_eq_re[K_PIL_OFF[i]] > 0.0f ? 1 : -1);
    for (int i = 12; i < 24; i++) v1 += int(K_PIL_SIGN[i]) * (s_eq_re[K_PIL_OFF[i]] > 0.0f ? 1 : -1);
    sym_vote[2 * k + 0] = v0;
    sym_vote[2 * k + 1] = v1;

    float *const dl = sym_dl + 6 * k;
    if (ants == 1) {
      const float *const x = band_ring + size_t(bslot) * 896u * 2u;
      const float *const dli = dl_info_slots + slot * 3;
      const float inv = 1.0f / (dli[0] + 1e-30f);
      const float hr = dli[1] * inv, hi = -dli[2] * inv;
      for (int i = 0; i < 3; i++) {
        const int j = 435 - i;
        const float ar = x[2 * j], ai = x[2 * j + 1];
        dl[2 * i] = ar * hr - ai * hi;
        dl[2 * i + 1] = ar * hi + ai * hr;
      }
    } else {
      const float *const x0 = band_ring + size_t(bslot * 2 + 0) * 896u * 2u;
      const float *const x1 = band_ring + size_t(bslot * 2 + 1) * 896u * 2u;
      const float *const dli0 = dl_info_slots + (slot * 2 + 0) * 3;
      const float *const dli1 = dl_info_slots + (slot * 2 + 1) * 3;
      const float w0 = mrc_w_slots[slot * 2 + 0], w1 = mrc_w_slots[slot * 2 + 1];
      const float k0 = dli0[0] * dli0[0] * w0;
      const float k1 = dli1[0] * dli1[0] * w1 * ag0;
      const float inv = 1.0f / (hdz_fabsf(k0) + hdz_fabsf(k1) + 1e-30f);
      const float c0 = k0 * inv / (dli0[0] + 1e-30f);
      const float c1 = k1 * inv / (dli1[0] + 1e-30f);
      const float h0r = dli0[1] * c0, h0i = -dli0[2] * c0;
      const float h1r = dli1[1] * c1, h1i = -dli1[2] * c1;
      for (int i = 0; i < 3; i++) {
        const int j = 435 - i;
        const float ar = x0[2 * j], ai = x0[2 * j + 1];
        const float br = x1[2 * j], bi = x1[2 * j + 1];
        dl[2 * i] = (ar * h0r - ai * h0i) + (br * h1r - bi * h1i);
        dl[2 * i + 1] = (ar * h0i + ai * h0r) + (br * h1i + bi * h1r);
      }
    }
  }
}

// Grid: (1, 1), Block: 256. Parallelized running pow_avg & signal scan (zero FP64 sqrt/div -> ~0.008 ms!).
extern "C" __global__ void hdz_eq_pow_scan_fe(
    GpuFeBatchHdr *__restrict__ hdr,
    EqPersistState *__restrict__ st,
    const EqSymMeta *__restrict__ sym_meta,
    const float *__restrict__ sym_pw,
    const int32_t *__restrict__ sym_vote,
    const float *__restrict__ sig_p_in,
    const float *__restrict__ sym_dl,
    const float *__restrict__ sym_agree,
    int ants,
    EqSymOut *__restrict__ sym_out) {
  __shared__ float s_pw[256];
  __shared__ float s_pavg[256];
  __shared__ float s_sigp0[128], s_sigp1[128];
  __shared__ int32_t s_fi[256];
  __shared__ uint8_t s_flags[256];  // bit 0: reset_sig, bit 1: sym == 0

  const int M = hdr->n_eq;
  const int NF = hdr->n_fresh;
  if (M <= 0) {
    if (HDZ_TID_X() == 0) {
      hdr->out_signal[0] = st->signal[0];
      hdr->out_signal[1] = st->signal[1];
      hdr->out_pow_avg = st->pow_avg;
    }
    return;
  }
  const int tid = int(HDZ_TID_X());
  if (tid < M) {
    s_pw[tid] = sym_pw[tid];
    s_fi[tid] = sym_meta[tid].fresh_idx;
    s_flags[tid] = uint8_t((sym_meta[tid].flags & 1u) | (sym_meta[tid].sym == 0ull ? 2u : 0u));
  }
  if (tid < NF && tid < 128) {
    s_sigp0[tid] = sig_p_in[tid * ants + 0];
    if (ants == 2) s_sigp1[tid] = sig_p_in[tid * ants + 1];
  }
  HDZ_SYNCTHREADS();

  if (tid == 0) {
    double pow_avg = st->pow_avg;
    float sig0 = st->signal[0], sig1 = st->signal[1];
    for (int k = 0; k < M; k++) {
      const uint8_t fl = s_flags[k];
      if (fl & 1u) sig0 = 0.0f, sig1 = 0.0f;
      const int fi = s_fi[k];
      if (fi >= 0) {
        const float p0 = fi < 128 ? s_sigp0[fi] : sig_p_in[fi * ants + 0];
        sig0 = sig0 <= 0.0f ? p0 : sig0 + (p0 - sig0) * (1.0f / 64.0f);
        if (ants == 2) {
          const float p1 = fi < 128 ? s_sigp1[fi] : sig_p_in[fi * ants + 1];
          sig1 = sig1 <= 0.0f ? p1 : sig1 + (p1 - sig1) * (1.0f / 64.0f);
        }
      }
      const double pw = double(s_pw[k]);
      pow_avg = (fl & 2u) ? pw : pow_avg + (pw - pow_avg) * (1.0 / 64.0);
      s_pavg[k] = float(pow_avg);
    }
    st->pow_avg = pow_avg;
    st->signal[0] = sig0;
    st->signal[1] = sig1;
    hdr->out_signal[0] = sig0;
    hdr->out_signal[1] = sig1;
    hdr->out_pow_avg = pow_avg;
  }
  HDZ_SYNCTHREADS();

  if (tid < M) {
    const float pa = s_pavg[tid];
    const float inv_s = 1.0f / HDZ_SQRTF(pa);
    const float sc0 = (sym_vote[2 * tid + 0] < 0 ? -inv_s : inv_s);
    const float sc1 = (sym_vote[2 * tid + 1] < 0 ? -inv_s : inv_s);
    sym_out[tid].scale[0] = sc0;
    sym_out[tid].scale[1] = sc1;
    sym_out[tid].t_own = 0.67f * HDZ_SQRTF(s_pw[tid] / pa);
    for (int i = 0; i < 6; i++) sym_out[tid].dl[i] = sym_dl[6 * tid + i] * sc0;
    sym_out[tid].agree[0] = sym_agree[2 * tid + 0];
    sym_out[tid].agree[1] = sym_agree[2 * tid + 1];
  }
}

// Grid: (max_eq, 1), Block: 256. Reads M from hdr and do_doubt from args.
extern "C" __global__ void hdz_eq_demap_fe(
    const GpuFeBatchHdr *__restrict__ hdr,
    const float *__restrict__ eq_in,
    const EqSymMeta *__restrict__ sym_meta,
    const float *__restrict__ all_data_f,
    const uint8_t *__restrict__ gx_tab,
    int n_all_data,
    const GpuFeChunkArgs *__restrict__ args,
    EqSymOut *__restrict__ sym_out,
    uint8_t *__restrict__ cells_out) {
  const int k = int(HDZ_BID_X());
  if (k >= hdr->n_eq) return;
  const int do_doubt = args->do_doubt;
  __shared__ float s_in[256], s_ax[256], s_er[256];
  __shared__ int32_t s_own[256];

  const int tid = int(HDZ_TID_X());
  const float *const z = eq_in + size_t(k) * 896u * 2u;
  const float sc0 = sym_out[k].scale[0], sc1 = sym_out[k].scale[1], t_own = sym_out[k].t_own;
  const int ph = int(sym_meta[k].ph);
  const uint8_t *const gx = gx_tab + ph * 889;

  float inf = 0.0f, axf = 0.0f, err = 0.0f;
  int32_t own_cnt = 0;
  float r_re[4], r_im[4];
  int n_it = 0;
  for (int j = tid; j < 889; j += 256, n_it++) {
    const float sc = j < 444 ? sc0 : sc1;
    const float re = z[2 * j] * sc, im = z[2 * j + 1] * sc;
    r_re[n_it] = re;
    r_im[n_it] = im;
    const float m = all_data_f[j];
    const float ar = hdz_fabsf(re), ai = hdz_fabsf(im);
    const float hi = hdz_fmaxf(ar, ai), lo = hdz_fminf(ar, ai);
    if ((hi <= 0.67f) && (hdz_fminf(re, im) != -0.67f)) inf += m;
    if (lo < 0.41421356f * hi) axf += m;
    const float er = ar - (ar > 0.67f ? 0.894f : 0.447f);
    const float ei = ai - (ai > 0.67f ? 0.894f : 0.447f);
    err += m * (er * er + ei * ei);
    if (m > 0.0f && hi <= t_own) own_cnt++;
  }
  s_in[tid] = inf;
  s_ax[tid] = axf;
  s_er[tid] = err;
  s_own[tid] = own_cnt;
  HDZ_SYNCTHREADS();
  for (int step = 128; step > 0; step >>= 1) {
    if (tid < step) {
      s_in[tid] += s_in[tid + step];
      s_ax[tid] += s_ax[tid + step];
      s_er[tid] += s_er[tid + step];
      s_own[tid] += s_own[tid + step];
    }
    HDZ_SYNCTHREADS();
  }

  const float total_err = s_er[0];
  if (tid == 0) {
    const float n = float(n_all_data);
    sym_out[k].err = total_err;
    sym_out[k].inner_share = s_in[0] / n;
    sym_out[k].axes_share = 2.0f * (s_ax[0] / n) - 1.0f;
    sym_out[k].own_share = float(s_own[0]) / n;
  }

  const float inv_mean = float(n_all_data) / hdz_fmaxf(total_err, 1e-9f);
  const float u = 0.447f * inv_mean;
  const float ks = 4.0f * u, kl = 2.0f * u;
  uint8_t *const cout = cells_out + size_t(k) * 896u;
  n_it = 0;
  for (int j = tid; j < 889; j += 256, n_it++) {
    const float re = r_re[n_it], im = r_im[n_it];
    uint8_t b = uint8_t((re > 0.0f ? 1 : 0) | ((im > 0.0f ? 1 : 0) << 1) |
                        (((re <= -0.67f) || (re > 0.67f)) ? 4 : 0) |
                        (((im <= -0.67f) || (im > 0.67f)) ? 8 : 0)) ^ gx[j];
    if (do_doubt) {
      const float ar = hdz_fabsf(re), ai = hdz_fabsf(im);
      const uint8_t sd = (hdz_fminf(ar, ai) * ks < 3.0f) ? 0x10u : 0u;
      const uint8_t ld = (hdz_fminf(hdz_fabsf(ar - 0.67f), hdz_fabsf(ai - 0.67f)) * kl < 3.0f) ? 0x20u : 0u;
      const uint8_t f = uint8_t(sd | ld);
      b |= uint8_t(f | (f << 2));
    }
    cout[888 - j] = b;
  }
  if (tid < 7) cout[889 + tid] = 0;
}

// Grid: (1, 1), Block: 256. Fast GPU-resident CarrierNoise update: parallel picture-flag preload into shared mem,
// ONLY reads eq_in on the ~1 in 9 picture symbols where carrier_err updates!
extern "C" __global__ void hdz_eq_carrier_err_fe(
    GpuFeBatchHdr *__restrict__ hdr,
    const float *__restrict__ eq_in,
    const EqSymMeta *__restrict__ sym_meta,
    const EqSymOut *__restrict__ sym_out,
    const uint8_t *__restrict__ data_cell_tab,
    int n_all_data,
    const GpuFeChunkArgs *__restrict__ args,
    float *__restrict__ carrier_err,      // [889]
    uint32_t *__restrict__ carrier_tick,  // [1]
    float *__restrict__ ce_snaps,         // [32 * 896]
    int16_t *__restrict__ sym_ce_slot) {  // [max_eq]: -1 or snapshot [0..31]
  __shared__ float s_ce[896];
  __shared__ int16_t s_meas_k[32];
  __shared__ int16_t s_sym_snap[256];
  __shared__ uint8_t s_pic[256];
  __shared__ uint32_t s_wb[8];
  __shared__ uint8_t s_snap_bad[32];
  __shared__ int32_t s_ctl[4];  // [0]=n_meas, [1]=any_bad_ever

  const int tid = int(HDZ_TID_X());
  const int lane = tid & 31;
  const int warp = tid >> 5;
  const int M = hdr->n_eq;
  if (!args->do_doubt || M <= 0) {
    if (tid == 0) hdr->any_carrier_bad = 0;
    return;
  }

  if (tid < 32) s_snap_bad[tid] = 0;
  if (tid == 0) s_ctl[0] = 0, s_ctl[1] = 0;

  if (tid < M) {
    const float ax = sym_out[tid].axes_share;
    const float inn = sym_out[tid].inner_share;
    s_pic[tid] = (ax < -0.15f || (ax <= 0.20f && inn >= 0.10f)) ? 1u : 0u;
  }

  uint32_t loc_bad = 0u;
  for (int j = tid; j < 889; j += 256) {
    const float ce = carrier_err[j];
    s_ce[j] = ce;
    if (ce > 1.5f) loc_bad = 1u;
  }
  for (int off = 16; off > 0; off >>= 1) loc_bad |= HDZ_SHFL_IDX(0xffffffffu, loc_bad, lane ^ off);
  if (lane == 0) s_wb[warp] = loc_bad;
  HDZ_SYNCTHREADS();

  if (tid == 0) {
    uint32_t tick = *carrier_tick;
    int n_meas = 0;
    int cur_snap = 0;
    for (int k = 0; k < M; k++) {
      if (!s_pic[k]) {
        s_sym_snap[k] = -1;
        continue;
      }
      if ((tick % 9u) == 0u && n_meas < 31) {
        s_meas_k[n_meas] = int16_t(k);
        n_meas++;
        cur_snap = n_meas;
      }
      tick++;
      s_sym_snap[k] = int16_t(cur_snap);
    }
    *carrier_tick = tick;
    s_ctl[0] = n_meas;
  }
  HDZ_SYNCTHREADS();

  if ((s_wb[0] | s_wb[1] | s_wb[2] | s_wb[3] | s_wb[4] | s_wb[5] | s_wb[6] | s_wb[7]) != 0u) {
    if (tid == 0) s_ctl[1] = 1, s_snap_bad[0] = 1;
    for (int j = tid; j < 889; j += 256) ce_snaps[j] = s_ce[j];
  }
  HDZ_SYNCTHREADS();

  const int n_meas = s_ctl[0];
  for (int m = 0; m < n_meas; m++) {
    const int k = int(s_meas_k[m]);
    const float sc0 = sym_out[k].scale[0], sc1 = sym_out[k].scale[1];
    const float inv_mean = float(n_all_data) / hdz_fmaxf(sym_out[k].err, 1e-9f);
    const int ph = int(sym_meta[k].ph);
    const uint8_t *const dc = data_cell_tab + ph * 889;
    const float *const z = eq_in + size_t(k) * 896u * 2u;

    uint32_t bad_m = 0u;
    for (int j = tid; j < 889; j += 256) {
      float ce = s_ce[j];
      if (dc[j]) {
        const float sc = j < 444 ? sc0 : sc1;
        const float ar = hdz_fabsf(z[2 * j] * sc);
        const float ai = hdz_fabsf(z[2 * j + 1] * sc);
        const float er = ar - (ar > 0.67f ? 0.894f : 0.447f);
        const float ei = ai - (ai > 0.67f ? 0.894f : 0.447f);
        ce += (1.0f / 64.0f) * ((er * er + ei * ei) * inv_mean - ce);
        s_ce[j] = ce;
      }
      if (ce > 1.5f) bad_m = 1u;
    }
    for (int off = 16; off > 0; off >>= 1) bad_m |= HDZ_SHFL_IDX(0xffffffffu, bad_m, lane ^ off);
    if (lane == 0) s_wb[warp] = bad_m;
    HDZ_SYNCTHREADS();

    if ((s_wb[0] | s_wb[1] | s_wb[2] | s_wb[3] | s_wb[4] | s_wb[5] | s_wb[6] | s_wb[7]) != 0u) {
      const int snap = m + 1;
      if (tid == 0) s_ctl[1] = 1, s_snap_bad[snap] = 1;
      float *const dst = ce_snaps + size_t(snap) * 896u;
      for (int j = tid; j < 889; j += 256) dst[j] = s_ce[j];
    }
    HDZ_SYNCTHREADS();
  }

  for (int j = tid; j < 889; j += 256) carrier_err[j] = s_ce[j];
  for (int k = tid; k < M; k += 256) {
    const int16_t sn = s_sym_snap[k];
    sym_ce_slot[k] = (sn >= 0 && s_snap_bad[sn]) ? sn : int16_t(-1);
  }
  if (tid == 0) hdr->any_carrier_bad = s_ctl[1];
}

// Grid: (max_eq, 1), Block: 256. Applies carrier doubts to ALL symbols in parallel across all 16 SMs
// (exits immediately in ~2 us when no carrier exceeds 1.5x mean noise!).
extern "C" __global__ void hdz_eq_carrier_apply_fe(
    const GpuFeBatchHdr *__restrict__ hdr,
    const float *__restrict__ eq_in,
    const EqSymOut *__restrict__ sym_out,
    const float *__restrict__ ce_snaps,
    const int16_t *__restrict__ sym_ce_slot,
    int n_all_data,
    uint8_t *__restrict__ cells_out) {
  if (!hdr->any_carrier_bad) return;
  const int k = int(HDZ_BID_X());
  if (k >= hdr->n_eq) return;
  const int snap = int(sym_ce_slot[k]);
  if (snap < 0) return;

  const int tid = int(HDZ_TID_X());
  const float sc0 = sym_out[k].scale[0], sc1 = sym_out[k].scale[1];
  const float inv_mean = float(n_all_data) / hdz_fmaxf(sym_out[k].err, 1e-9f);
  const float u = 0.447f * inv_mean;
  const float ks = 4.0f * u, kl = 2.0f * u;
  const float *const ce_tab = ce_snaps + size_t(snap) * 896u;
  const float *const z = eq_in + size_t(k) * 896u * 2u;
  uint8_t *const cout = cells_out + size_t(k) * 896u;

  for (int j = tid; j < 889; j += 256) {
    const float ce = ce_tab[j];
    if (ce > 1.5f) {
      const float sc = j < 444 ? sc0 : sc1;
      const float ar = hdz_fabsf(z[2 * j] * sc);
      const float ai = hdz_fabsf(z[2 * j + 1] * sc);
      const float w = 1.0f / ce;
      const uint8_t sd = (hdz_fminf(ar, ai) * ks * w < 3.0f) ? 0x40u : 0u;
      const uint8_t ld = (hdz_fminf(hdz_fabsf(ar - 0.67f), hdz_fabsf(ai - 0.67f)) * kl * w < 3.0f) ? 0x80u : 0u;
      if (sd | ld) cout[888 - j] |= uint8_t(sd | ld);
    }
  }
}

// Grid: (1, 1), Block: 256. Copies last used gain slot into slot 0 for carryover to next batch.
extern "C" __global__ void hdz_eq_carry_slot0_fe(
    const GpuFeBatchHdr *__restrict__ hdr,
    int ants,
    float *__restrict__ g_re_slots,
    float *__restrict__ g_im_slots,
    float *__restrict__ dl_info_slots,
    float *__restrict__ sum2_slots,
    float *__restrict__ mrc_w_slots) {
  const int slot = hdr->last_gain_slot;
  if (slot <= 0) return;
  const int tid = int(HDZ_TID_X());
  const int ng = ants * 896;
  for (int j = tid; j < ng; j += 256) {
    g_re_slots[j] = g_re_slots[slot * ng + j];
    g_im_slots[j] = g_im_slots[slot * ng + j];
  }
  if (tid < ants * 3) {
    dl_info_slots[tid] = dl_info_slots[slot * ants * 3 + tid];
  }
  if (ants == 2) {
    for (int j = tid; j < 896; j += 256) {
      sum2_slots[j] = sum2_slots[slot * 896 + j];
    }
    if (tid < 2) mrc_w_slots[tid] = mrc_w_slots[slot * 2 + tid];
  }
}
