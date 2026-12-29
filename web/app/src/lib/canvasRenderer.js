// Shared WebGL + 2D canvas renderer for KPFR binary frames from kepyur-host.exe.
// Uploads RGBA pixels straight from the WebSocket ArrayBuffer (no copy in JS) and survives WebGL context loss.

const VERTEX_SRC = `
  attribute vec2 a_pos;
  varying vec2 v_uv;
  void main() {
    v_uv = vec2(a_pos.x * 0.5 + 0.5, 0.5 - a_pos.y * 0.5);
    gl_Position = vec4(a_pos, 0.0, 1.0);
  }
`;
const FRAGMENT_SRC = `
  precision mediump float;
  uniform sampler2D u_tex;
  varying vec2 v_uv;
  void main() {
    gl_FragColor = vec4(texture2D(u_tex, v_uv).rgb, 1.0);
  }
`;

import { createHdzBlocks } from './hdzBlocks.js';

export function createWebGLRenderer(c) {
  const opts = { alpha: false, antialias: false, depth: false, stencil: false, preserveDrawingBuffer: false,
    powerPreference: 'high-performance' };
  const gl = c.getContext('webgl2', opts) || c.getContext('webgl', opts);
  if (!gl) return null;

  let prog = null, vbo = null, tex = null;
  let strips = null; // what draw() or drawCoded() left for present(): 'pixels' (tex) or 'coded' (hdz.picture)
  let hdz = null; // draws coded HDZero pictures (null: this context cannot)
  let texW = 0, texH = 0;
  let ready = false;

  const compile = (type, src) => {
    const s = gl.createShader(type);
    gl.shaderSource(s, src);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) {
      console.error('kepyur: WebGL shader failed to compile:', gl.getShaderInfoLog(s));
      gl.deleteShader(s);
      return null;
    }
    return s;
  };

  function setup() {
    ready = false;
    texW = texH = 0;
    const vs = compile(gl.VERTEX_SHADER, VERTEX_SRC);
    const fs = compile(gl.FRAGMENT_SHADER, FRAGMENT_SRC);
    if (!vs || !fs) {
      if (vs) gl.deleteShader(vs);
      if (fs) gl.deleteShader(fs);
      return false;
    }
    prog = gl.createProgram();
    gl.attachShader(prog, vs);
    gl.attachShader(prog, fs);
    gl.bindAttribLocation(prog, 0, 'a_pos'); // (hdzBlocks.js draws with the same triangle)
    gl.linkProgram(prog);
    gl.deleteShader(vs);
    gl.deleteShader(fs);
    if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
      console.error('kepyur: WebGL program failed to link:', gl.getProgramInfoLog(prog));
      gl.deleteProgram(prog);
      prog = null;
      return false;
    }
    gl.useProgram(prog);

    vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);

    tex = gl.createTexture();
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, tex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
    hdz = createHdzBlocks(gl);
    gl.useProgram(prog);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, tex);
    ready = true;
    return true;
  }

  const onLost = (e) => {
    e.preventDefault();
    ready = false;
    console.warn('kepyur: WebGL context lost; frames are skipped until it is restored');
  };
  const onRestored = () => {
    if (!setup()) console.error('kepyur: WebGL context restored, but the renderer could not be set up again');
  };
  c.addEventListener('webglcontextlost', onLost);
  c.addEventListener('webglcontextrestored', onRestored);

  if (!setup()) {
    c.removeEventListener('webglcontextlost', onLost);
    c.removeEventListener('webglcontextrestored', onRestored);
    console.error('kepyur: WebGL renderer could not be set up; this feed cannot be drawn');
    return null;
  }

  return {
    /** Whether drawCoded works here: then the host may send HDZero coded ("pixels 0"). */
    get coded() { return hdz !== null; },
    // show = false: a strip goes into its picture and present() puts that on the canvas, once a refresh for all that came
    drawCoded(buf, pkt, show = true) {
      if (!ready || !hdz || gl.isContextLost()) return false;
      const { w, h } = pkt;
      if (c.width !== w || c.height !== h) {
        c.width = w;
        c.height = h;
      }
      if (!hdz.draw(buf, w, h, pkt.y0, pkt.y1, pkt.offset, pkt.units)) return false;
      texW = 0; // (the pixel path sets its own size up again)
      const whole = pkt.y0 === 0 && pkt.y1 === h; // (on the canvas already)
      gl.viewport(0, 0, w, h);
      gl.useProgram(prog);
      gl.bindTexture(gl.TEXTURE_2D, tex);
      strips = whole ? null : 'coded';
      if (show) this.present();
      return true;
    },
    present() {
      if (!strips || !ready || gl.isContextLost()) return;
      if (strips === 'coded') gl.bindTexture(gl.TEXTURE_2D, hdz.picture);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
      gl.bindTexture(gl.TEXTURE_2D, tex);
      strips = null;
    },
    draw(buf, w, h, y0 = 0, y1 = h, offset = 16, show = true) {
      if (!ready || gl.isContextLost()) return false;
      const stripH = y1 - y0;
      if (stripH <= 0) return false;
      const pixels = new Uint8Array(buf, offset, w * stripH * 4);
      if (c.width !== w || c.height !== h) {
        c.width = w;
        c.height = h;
      }
      if (texW !== w || texH !== h) {
        gl.viewport(0, 0, w, h);
        if (y0 === 0 && stripH === h) {
          gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
        } else {
          // Allocate full texture storage first, then upload this strip's rows.
          gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
          gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, y0, w, stripH, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
        }
        texW = w;
        texH = h;
      } else {
        gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, y0, w, stripH, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
      }
      strips = 'pixels';
      if (show) this.present();
      return true;
    },
    destroy() {
      c.removeEventListener('webglcontextlost', onLost);
      c.removeEventListener('webglcontextrestored', onRestored);
      ready = false;
      if (gl.isContextLost()) return;
      hdz?.destroy();
      gl.deleteTexture(tex);
      gl.deleteBuffer(vbo);
      gl.deleteProgram(prog);
    },
  };
}

export function create2DRenderer(c) {
  const ctx = c.getContext('2d', { alpha: false });
  if (!ctx) return null;
  return {
    draw(buf, w, h, y0 = 0, y1 = h, offset = 16) {
      const stripH = y1 - y0;
      if (stripH <= 0) return false;
      if (c.width !== w || c.height !== h) {
        c.width = w;
        c.height = h;
      }
      const pixels = new Uint8ClampedArray(buf, offset, w * stripH * 4);
      ctx.putImageData(new ImageData(pixels, w, stripH), 0, y0);
      return true;
    },
    present() {},
    destroy() {},
  };
}

export function createCanvasRenderer(c) {
  return createWebGLRenderer(c) || create2DRenderer(c);
}
