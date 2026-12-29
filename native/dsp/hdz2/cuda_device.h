// What the kernels (cuda_kernels.cu) need of the device: Clang's names for it, arithmetic, HDZero's block format and
// a 1024-point FFT. From dsp/hdz/cuda_kernels.cu, whose first half says how both are compiled.
#pragma once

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


// The inverse DCT's patterns (block_pixels.h Dct): d[k][n]; d2[k][m], the same at the luma's width for the colour.
__constant__ float K_D[8][8] = {
    {0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f},
    {0.490392640f, 0.415734806f, 0.277785117f, 0.097545161f, -0.097545161f, -0.277785117f, -0.415734806f, -0.490392640f},
    {0.461939766f, 0.191341716f, -0.191341716f, -0.461939766f, -0.461939766f, -0.191341716f, 0.191341716f, 0.461939766f},
    {0.415734806f, -0.097545161f, -0.490392640f, -0.277785117f, 0.277785117f, 0.490392640f, 0.097545161f, -0.415734806f},
    {0.353553391f, -0.353553391f, -0.353553391f, 0.353553391f, 0.353553391f, -0.353553391f, -0.353553391f, 0.353553391f},
    {0.277785117f, -0.490392640f, 0.097545161f, 0.415734806f, -0.415734806f, -0.097545161f, 0.490392640f, -0.277785117f},
    {0.191341716f, -0.461939766f, 0.461939766f, -0.191341716f, -0.191341716f, 0.461939766f, -0.461939766f, 0.191341716f},
    {0.097545161f, -0.277785117f, 0.415734806f, -0.490392640f, 0.490392640f, -0.415734806f, 0.277785117f, -0.097545161f},
};
__constant__ float K_D2[8][16] = {
    {0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f},
    {0.497592363f, 0.478470168f, 0.440960632f, 0.386505227f, 0.317196642f, 0.235698368f, 0.145142339f, 0.049008570f, -0.049008570f, -0.145142339f, -0.235698368f, -0.317196642f, -0.386505227f, -0.440960632f, -0.478470168f, -0.497592363f},
    {0.490392640f, 0.415734806f, 0.277785117f, 0.097545161f, -0.097545161f, -0.277785117f, -0.415734806f, -0.490392640f, -0.490392640f, -0.415734806f, -0.277785117f, -0.097545161f, 0.097545161f, 0.277785117f, 0.415734806f, 0.490392640f},
    {0.478470168f, 0.317196642f, 0.049008570f, -0.235698368f, -0.440960632f, -0.497592363f, -0.386505227f, -0.145142339f, 0.145142339f, 0.386505227f, 0.497592363f, 0.440960632f, 0.235698368f, -0.049008570f, -0.317196642f, -0.478470168f},
    {0.461939766f, 0.191341716f, -0.191341716f, -0.461939766f, -0.461939766f, -0.191341716f, 0.191341716f, 0.461939766f, 0.461939766f, 0.191341716f, -0.191341716f, -0.461939766f, -0.461939766f, -0.191341716f, 0.191341716f, 0.461939766f},
    {0.440960632f, 0.049008570f, -0.386505227f, -0.478470168f, -0.145142339f, 0.317196642f, 0.497592363f, 0.235698368f, -0.235698368f, -0.497592363f, -0.317196642f, 0.145142339f, 0.478470168f, 0.386505227f, -0.049008570f, -0.440960632f},
    {0.415734806f, -0.097545161f, -0.490392640f, -0.277785117f, 0.277785117f, 0.490392640f, 0.097545161f, -0.415734806f, -0.415734806f, 0.097545161f, 0.490392640f, 0.277785117f, -0.277785117f, -0.490392640f, -0.097545161f, 0.415734806f},
    {0.386505227f, -0.235698368f, -0.478470168f, 0.049008570f, 0.497592363f, 0.145142339f, -0.440960632f, -0.317196642f, 0.317196642f, 0.440960632f, -0.145142339f, -0.497592363f, -0.049008570f, 0.478470168f, 0.235698368f, -0.386505227f},
};
// The zigzag place of vertical frequency v, horizontal u (block_pixels.h ZIGZAG_AT), known when compiled.
__device__ constexpr int zigzag_at(int v, int u) {
  constexpr uint8_t at[8][8] = {
      {0, 1, 5, 6, 14, 15, 27, 28},
      {2, 4, 7, 13, 16, 26, 29, 42},
      {3, 8, 12, 17, 25, 30, 41, 43},
      {9, 11, 18, 24, 31, 40, 44, 53},
      {10, 19, 23, 32, 39, 45, 52, 54},
      {20, 22, 33, 38, 46, 51, 55, 60},
      {21, 34, 37, 47, 50, 56, 59, 61},
      {35, 36, 48, 49, 57, 58, 62, 63},
  };
  return at[v][u];
}
