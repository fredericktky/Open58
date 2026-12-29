// Draws HDZero pictures that open58-host sends still coded (KPHZ: kpFrame.js), on the GPU: a tenth of the data that their
// pixels are, which is what lets six feeds and more through the browser. WebGL 2 only (whole-number textures).
// The same sums as native/dsp/hdz/blocks.cpp luma, chroma, idct and colour_line; tests: native/tests/hdz_coded_tests.cpp
// writes pictures and their pixels, web/app/test/hdzBlocks.mjs has a real browser draw them and compares.
//
// Three steps: each unit's bits (3 texels) -> its 96 DCT coefficients (24) -> for each of its lines the inverse DCT's sums
// down the columns (8) -> pixels, 6 texels read for each. The sums in two steps and half floats are for a laptop's built-in
// GPU, which shares the memory with everything else: with all 32 + 16 coefficients read for every pixel six feeds kept one
// 70 % busy, and slowed the host's copying down to a third.

const VERTEX = `#version 300 es
in vec2 a_pos;
void main() { gl_Position = vec4(a_pos, 0.0, 1.0); }`;

// Four coefficients, in levels: x / 24 is the unit, x % 24 which four: 0-7 and 8-15 its luma blocks', 16-19 Cb's, 20-23 Cr's.
const PARSE = `#version 300 es
precision highp float; precision highp int; precision highp usampler2D;
uniform usampler2D u_bits;
out vec4 o;
uvec4 B;
// widths of the mean and of the three level-1 values (blocks.cpp LUMA_TAB), 16 L + w; and CFIELD, 16 a + b
const int LT[64] = int[64](0,17,34,51,68,85,102,16,32,33,48,49,50,64,65,66,67,80,81,82,83,84,96,97,98,99,100,101,19,36,53,70,
  112,113,114,115,116,117,118,119,128,129,130,131,132,133,134,135,136,2,3,4,20,21,22,37,38,54,55,71,72,87,88,104);
const int CF[16] = int[16](0,17,34,51,3,48,19,49,4,64,20,65,36,66,32,68);
int num(int p, int w) {  // w bits (under 32) from bit p; past the end every bit is 0
  if (w == 0 || p > 127) return 0;
  int i = p >> 5, s = p & 31;
  uint v = B[i] << s;
  if (s > 0 && i < 3) v |= B[i + 1] >> (32 - s);
  return int(v >> (32 - w));
}
int value(int neg, int mag, int step, int plus, int minus) {
  int v = mag != 0 ? mag * step : neg != 0 ? minus : plus;
  return neg != 0 ? -v : v;
}
int head(int k, int s, int L, int w, int mean, int step, int plus, int minus) {
  if (k == 0) return value(num(s, 1), num(s + 4, L), mean, 0, 0);
  return value(num(s + k, 1), num(s + 4 + L + (k - 1) * w, w), step, plus, minus);
}
int group(int p, int n, int k, int a, int b, int step, int plus, int minus) {
  if (a + b == 0) return 0;
  int h = n >> 1;
  return value(num(p + k, 1), num(p + n + (k < h ? k * a : h * a + (k - h) * b), k < h ? a : b), step, plus, minus);
}
int len(int n, int a, int b) { return a + b == 0 ? 0 : n + (n >> 1) * (a + b); }
int luma(int k) {
  int t = LT[num(0, 6)], L = t >> 4, w = t & 15;
  if (k < 4) return head(k, 21, L, w, 1024, 1024, 384, 512);
  int p = 25 + L + 3 * w, w4 = num(6, 3);
  if (k < 8) return group(p, 4, k - 4, w4, w4, 2048, 768, 1024);
  p += len(4, w4, w4);
  int c = CF[num(9, 4)], a = c >> 4, b = c & 15;
  if (k < 12) return group(p, 4, k - 8, a, b, p > 64 ? 4096 : 2048, 768, 1024);
  p += len(4, a, b);
  int w12 = num(13, 3);
  if (k < 16) return group(p, 4, k - 12, w12, w12, p > 64 ? 4096 : 2048, 768, 1024);
  p += len(4, w12, w12);
  int w16 = num(16, 3);
  if (k < 24) return group(p, 8, k - 16, w16, w16, p > 64 ? 3072 : p > 48 ? 1536 : 768, 0, 0);
  p += len(8, w16, w16);
  int w24 = num(19, 2);
  return group(p, 8, k - 24, w24, w24, 768, 0, 0);
}
int chroma(int k) {
  int code = num(0, 5), t = code != 0 ? LT[code] : 0, L = t >> 4, w = t & 15, w4 = num(5, 3);
  if (k < 4) return code != 0 ? head(k, 10, L, w, 256, 160, 60, 80) : 0;
  int p = code != 0 ? 14 + L + 3 * w : 10;
  if (k < 8) return group(p, 4, k - 4, w4, w4, 80, 20, 40);
  p += len(4, w4, w4);
  int w8 = num(8, 2);
  return group(p, 8, k - 8, w8, w8, 40, 0, 0);
}
void main() {
  ivec2 P = ivec2(gl_FragCoord.xy);
  int u = P.x / 24, t = P.x - u * 24;
  if (t < 16) {
    B = texelFetch(u_bits, ivec2(u * 3 + (t >> 3), P.y), 0);
    int k = (t & 7) * 4;
    o = vec4(luma(k), luma(k + 1), luma(k + 2), luma(k + 3)) * (128.0 / 24576.0);
  } else {
    uvec4 c = texelFetch(u_bits, ivec2(u * 3 + 2, P.y), 0);
    B = uvec4(t < 20 ? c.xy : c.zw, 0u, 0u);
    int k = (t & 3) * 4;
    o = vec4(chroma(k), chroma(k + 1), chroma(k + 2), chroma(k + 3)) * (127.0 / 1920.0);
  }
}`;

// Down the columns: x / 8 is the unit, y the line; x % 8: columns 0-3 and 4-7 of luma block 0, of block 1, of Cb, of Cr. The
// coefficients come in zigzag order; those past the last one sent are left out.
const LINES = `#version 300 es
precision highp float; precision highp int; precision highp sampler2D;
uniform sampler2D u_coef;
uniform vec4 u_down[16];  // each line's 8 weights
out vec4 o;
void main() {
  ivec2 P = ivec2(gl_FragCoord.xy);
  int t = P.x & 7, r = P.y >> 3, l = (P.y & 7) * 2;
  int c = (P.x >> 3) * 24 + (t < 4 ? (t >> 1) * 8 : t < 6 ? 16 : 20);
  vec4 a = u_down[l], b = u_down[l + 1];
#define C(i) texelFetch(u_coef, ivec2(c + i, r), 0)
  vec4 c3 = C(3);
  if ((t & 1) == 0) {
    vec4 c0 = C(0), c1 = C(1), c2 = C(2);
    o = vec4(dot(vec4(c0.x, c0.z, c0.w, c2.y), a) + c2.z * b.x, dot(vec4(c0.y, c1.x, c2.x, c2.w), a),
             dot(vec3(c1.y, c1.w, c3.x), a.xyz), dot(vec2(c1.z, c3.y), a.xy));
    if (t < 4) {
      vec4 c4 = C(4), c5 = C(5);
      o += vec4(c5.x * b.y + c5.y * b.z, c4.w * b.x + c5.z * b.y, c4.z * a.w + c5.w * b.x, c4.y * a.z + C(6).x * a.w);
    }
  } else if (t < 4) {
    vec4 c6 = C(6), c7 = C(7);
    o = vec4(dot(vec4(c3.z, C(4).x, c6.y, c7.w), a), dot(vec3(c3.w, c6.z, c7.z), a.xyz), dot(vec2(c6.w, c7.y), a.xy), c7.x * a.x);
  } else {
    o = vec4(c3.zw * a.x, 0.0, 0.0);
  }
}`;

// Along the line, then YCbCr -> RGB. The colour at the luma's width: blocks.cpp Dct d2.
const PIXELS = `#version 300 es
precision highp float; precision highp int; precision highp sampler2D;
uniform sampler2D u_lines;
uniform vec4 u_luma[16], u_colour[32];  // each column's 8 weights
uniform int u_flip;                     // onto the canvas, whose first line is its last: the picture's lines - 1; else -1
out vec4 o;
void main() {
  ivec2 P = ivec2(gl_FragCoord.xy);
  if (u_flip >= 0) P.y = u_flip - P.y;
  int u = (P.x >> 4) * 8, j = u + ((P.x >> 3) & 1) * 2, x = (P.x & 7) * 2, X = (P.x & 15) * 2;
#define L(i) texelFetch(u_lines, ivec2(i, P.y), 0)
  float y = 128.0 + dot(L(j), u_luma[x]) + dot(L(j + 1), u_luma[x + 1]);
  float cb = dot(L(u + 4), u_colour[X]) + dot(L(u + 5).xy, u_colour[X + 1].xy);
  float cr = dot(L(u + 6), u_colour[X]) + dot(L(u + 7).xy, u_colour[X + 1].xy);
  vec3 rgb = vec3(y + 1.402 * cr, y - 0.344 * cb - 0.714 * cr, y + 1.772 * cb);
  o = vec4(floor(clamp(rgb, 0.0, 255.0)) / 255.0, 1.0);
}`;

/** The 8 DCT patterns at each of n places of a block, 8 numbers a place. */
export const patterns = (n) => Float32Array.from({ length: 8 * n }, (_, i) =>
  (i % 8 ? 0.5 : Math.SQRT1_2 / 2) * Math.cos((Math.PI * (i % 8) * ((i >> 3) + 0.5)) / n));

/** A drawer of coded pictures on this WebGL 2 context, or null where it has none. Attribute 0 must hold a triangle over
 *  the whole target. draw() puts a whole picture onto the canvas; strips it puts into a texture, left bound to unit 0
 *  (line 0 first), for the caller to draw. The canvas is the target again after it. */
export function createHdzBlocks(gl) {
  if (typeof WebGL2RenderingContext === 'undefined' || !(gl instanceof WebGL2RenderingContext)) return null;
  const program = (src) => {
    const p = gl.createProgram();
    for (const [type, s] of [[gl.VERTEX_SHADER, VERTEX], [gl.FRAGMENT_SHADER, src]]) {
      const sh = gl.createShader(type);
      gl.shaderSource(sh, s);
      gl.compileShader(sh);
      if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) console.error('open58: HDZero shader:', gl.getShaderInfoLog(sh));
      gl.attachShader(p, sh);
      gl.deleteShader(sh);
    }
    gl.bindAttribLocation(p, 0, 'a_pos');
    gl.linkProgram(p);
    if (gl.getProgramParameter(p, gl.LINK_STATUS)) return p;
    console.error('open58: HDZero program:', gl.getProgramInfoLog(p));
    gl.deleteProgram(p);
    return null;
  };
  if (!gl.getExtension('EXT_color_buffer_float') && !gl.getExtension('EXT_color_buffer_half_float')) return null;
  const parse = program(PARSE), lines = program(LINES), pixels = program(PIXELS);
  if (!parse || !lines || !pixels) return null;
  const texture = (format, w, h, filter = gl.NEAREST) => {
    const t = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texStorage2D(gl.TEXTURE_2D, 1, format, w, h);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    return t;
  };
  const target = (t) => {
    const f = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, f);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);
    return f;
  };
  gl.activeTexture(gl.TEXTURE0);
  gl.useProgram(lines);
  gl.uniform4fv(gl.getUniformLocation(lines, 'u_down'), patterns(8));
  gl.useProgram(pixels);
  gl.uniform4fv(gl.getUniformLocation(pixels, 'u_luma'), patterns(8));
  gl.uniform4fv(gl.getUniformLocation(pixels, 'u_colour'), patterns(16));
  const flip = gl.getUniformLocation(pixels, 'u_flip');
  let size = null; // { w, h, units, bits, coef, sums, picture, toCoef, toSums, toPicture }
  const drop = () => {
    if (!size) return;
    for (const t of [size.bits, size.coef, size.sums, size.picture]) gl.deleteTexture(t);
    for (const f of [size.toCoef, size.toSums, size.toPicture]) gl.deleteFramebuffer(f);
    size = null;
  };
  const fit = (w, h, units) => {
    drop();
    const rows = Math.ceil(h / 8);
    const s = { w, h, units, bits: texture(gl.RGBA32UI, units * 3, rows), coef: texture(gl.RGBA16F, units * 24, rows),
      sums: texture(gl.RGBA16F, units * 8, rows * 8),
      picture: texture(gl.RGBA8, w, h, gl.LINEAR) };
    s.toCoef = target(s.coef);
    s.toSums = target(s.sums);
    const whole = gl.checkFramebufferStatus(gl.FRAMEBUFFER) === gl.FRAMEBUFFER_COMPLETE;
    s.toPicture = target(s.picture);
    size = s;
    return whole;
  };
  const works = fit(16, 8, 1) && gl.getError() === gl.NO_ERROR;
  gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  if (!works) { drop(); return null; }

  return {
    get picture() { return size.picture; }, // the strips' texture
    draw(buf, w, h, y0, y1, offset, units) {
      if ((!size || size.w !== w || size.h !== h || size.units !== units) && !fit(w, h, units)) return false;
      const r0 = y0 >> 3, rows = ((y1 + 7) >> 3) - r0;
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, size.bits);
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, r0, units * 3, rows, gl.RGBA_INTEGER, gl.UNSIGNED_INT,
        new Uint32Array(buf, offset, units * rows * 12));
      const step = (prog, from, to, width, height, y, lines_) => {
        gl.bindTexture(gl.TEXTURE_2D, from);
        gl.bindFramebuffer(gl.FRAMEBUFFER, to);
        gl.viewport(0, 0, width, height);
        gl.scissor(0, y, width, lines_);
        gl.useProgram(prog);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
      };
      const all = y0 === 0 && y1 === h;
      gl.enable(gl.SCISSOR_TEST);
      step(parse, size.bits, size.toCoef, units * 24, Math.ceil(h / 8), r0, rows);
      step(lines, size.coef, size.toSums, units * 8, Math.ceil(h / 8) * 8, r0 * 8, rows * 8);
      gl.useProgram(pixels);
      gl.uniform1i(flip, all ? h - 1 : -1);
      step(pixels, size.sums, all ? null : size.toPicture, w, h, y0, y1 - y0);
      gl.disable(gl.SCISSOR_TEST);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      gl.bindTexture(gl.TEXTURE_2D, size.picture);
      return true;
    },
    /** The strips' picture (RGBA, line 0 first): for the check against the native decoder. */
    read() {
      const p = new Uint8Array(size.w * size.h * 4);
      gl.bindFramebuffer(gl.FRAMEBUFFER, size.toPicture);
      gl.readPixels(0, 0, size.w, size.h, gl.RGBA, gl.UNSIGNED_BYTE, p);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      return p;
    },
    destroy() {
      drop();
      gl.deleteProgram(parse);
      gl.deleteProgram(lines);
      gl.deleteProgram(pixels);
    },
  };
}
