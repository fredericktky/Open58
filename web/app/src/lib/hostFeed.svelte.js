// Reactive state + WebSocket client for a single adapter feed served by kepyur-host.exe.
import { parseStatus, pictureAspect } from './status.js';
import { ANALOG, HDZERO, DIV_ONE, DIV_COMBINE, DIV_BEST } from './kinds.js';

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

// Frames uploaded to a WebGL texture straight from the WebSocket buffer (no copy in JavaScript). Survives a lost
// GPU context: frames are skipped while it is lost and the resources are made again when the browser restores it.
// Returns null when WebGL is not available (the caller falls back to 2D).
function createWebGLRenderer(c) {
  const opts = { alpha: false, antialias: false, depth: false, stencil: false, preserveDrawingBuffer: false,
    powerPreference: 'high-performance' };
  const gl = c.getContext('webgl2', opts) || c.getContext('webgl', opts);
  if (!gl) return null;

  let prog = null, vbo = null, tex = null;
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

  // The program, the full-screen triangle and the texture; again after a context restore.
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
    const loc = gl.getAttribLocation(prog, 'a_pos');
    gl.enableVertexAttribArray(loc);
    gl.vertexAttribPointer(loc, 2, gl.FLOAT, false, 0, 0);

    tex = gl.createTexture();
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, tex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
    ready = true;
    return true;
  }

  const onLost = (e) => {
    e.preventDefault(); // (tells the browser a restore is wanted)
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
    // (this canvas now has a WebGL context, so a 2D one cannot be had from it: the tile stays blank)
    console.error('kepyur: WebGL renderer could not be set up; this feed cannot be drawn');
    return null;
  }

  return {
    draw(buf, w, h) {
      if (!ready || gl.isContextLost()) return false;
      const pixels = new Uint8Array(buf, 16, w * h * 4);
      if (c.width !== w || c.height !== h) {
        c.width = w;
        c.height = h;
      }
      if (texW !== w || texH !== h) {
        gl.viewport(0, 0, w, h);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
        texW = w;
        texH = h;
      } else {
        gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, w, h, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
      }
      gl.drawArrays(gl.TRIANGLES, 0, 3);
      return true;
    },
    // Frees the GPU resources; the context itself is left as it is, so the same canvas can be attached again.
    destroy() {
      c.removeEventListener('webglcontextlost', onLost);
      c.removeEventListener('webglcontextrestored', onRestored);
      ready = false;
      if (gl.isContextLost()) return;
      gl.deleteTexture(tex);
      gl.deleteBuffer(vbo);
      gl.deleteProgram(prog);
    },
  };
}

// Without WebGL: ImageData over the WebSocket buffer (no copy in JavaScript) to a 2D canvas.
function create2DRenderer(c) {
  const ctx = c.getContext('2d', { alpha: false });
  if (!ctx) return null;
  return {
    draw(buf, w, h) {
      if (c.width !== w || c.height !== h) {
        c.width = w;
        c.height = h;
      }
      const pixels = new Uint8ClampedArray(buf, 16, w * h * 4);
      ctx.putImageData(new ImageData(pixels, w, h), 0, 0);
      return true;
    },
    destroy() {},
  };
}

export function createHostFeed(adapter, slotIndex) {
  let ws = null;
  let renderer = null;
  let pendingAck = false;
  const waiting = new Map();
  let destroyed = false;
  let paintedCount = 0;
  let paintedTimer = null;

  const storageKey = () => `kepyur-host:last:${feed.bus}:${feed.port}`;

  const feed = $state({
    slot: slotIndex,
    bus: adapter.bus,
    port: adapter.port ?? '',
    id: adapter.id ?? '',
    model: adapter.model ?? 'RTL8812BU',
    usb: adapter.usb ?? 3,
    mac: '',
    state: 'idle', // 'connecting' | 'opening' | 'running' | 'error' | 'closed'
    error: '',
    status: null,
    raw: null,
    osd: null,
    osdVisible: false,
    aspect: 4 / 3,
    watched: null, // { hz, kind }
    pilots: [],
    diversity: 'combine', // 'one' | 'best' | 'combine' (fpvDROID's defaults: Combine, comb filter and Smooth lines on)
    comb: true,
    smooth: true,
    hide: true, // HDZero block hiding
    paintedFps: 0,
    testLine: null,
    attachCanvas,
    connect,
    disconnect,
    watch,
    scan,
    stopScan,
    setDiversity,
    setComb,
    setSmooth,
    setHide,
    streamTest,
    destroy,
  });

  function attachCanvas(c) {
    if (renderer) {
      renderer.destroy();
      renderer = null;
    }
    if (c) {
      renderer = createWebGLRenderer(c) || create2DRenderer(c);
      if (renderer && pendingAck && ws && ws.readyState === WebSocket.OPEN) {
        pendingAck = false;
        ws.send('ack 0.10');
      }
    }
  }

  function sendCmd(text, timeoutMs = 20000) {
    if (!ws || ws.readyState !== WebSocket.OPEN) {
      return Promise.reject(new Error('not connected'));
    }
    const op = text.split(' ')[0];
    return new Promise((resolve, reject) => {
      const entry = { resolve, reject, timer: 0 };
      entry.timer = setTimeout(() => {
        const q = waiting.get(op);
        if (q) {
          const idx = q.indexOf(entry);
          if (idx >= 0) q.splice(idx, 1);
        }
        reject(new Error(`timeout: ${op}`));
      }, timeoutMs);
      if (!waiting.has(op)) waiting.set(op, []);
      waiting.get(op).push(entry);
      ws.send(text);
    });
  }

  function rejectPending(msg) {
    for (const q of waiting.values()) {
      for (const w of q) {
        clearTimeout(w.timer);
        w.reject(new Error(msg));
      }
    }
    waiting.clear();
  }

  function paintBinaryFrame(buf) {
    if (buf.byteLength < 16) return;
    const dv = new DataView(buf);
    // Magic 'K','P','F','R'
    if (dv.getUint8(0) !== 0x4b || dv.getUint8(1) !== 0x50 || dv.getUint8(2) !== 0x46 || dv.getUint8(3) !== 0x52) return;
    const w = dv.getUint16(4, true);
    const h = dv.getUint16(6, true);
    const expected = 16 + w * h * 4;
    if (w === 0 || h === 0 || buf.byteLength < expected) return;

    // Tile hidden (e.g. another feed is soloed): defer ack so kepyur-host pauses WebSocket frame sends.
    if (!renderer) {
      pendingAck = true;
      return;
    }

    const t0 = performance.now();
    if (renderer.draw(buf, w, h)) paintedCount++;
    const paintMs = Math.max(0.1, performance.now() - t0);
    const ts = Number(dv.getBigInt64(8, true));
    const e2eMs = ts > 0 ? Date.now() - ts : paintMs;
    const ms = e2eMs >= paintMs && e2eMs < 5000 ? e2eMs : paintMs;
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send(`ack ${ms.toFixed(2)}`);
    }
  }

  function onMessage(ev) {
    if (ev.data instanceof ArrayBuffer) {
      paintBinaryFrame(ev.data);
      return;
    }
    if (typeof ev.data !== 'string') return;
    let msg;
    try {
      msg = JSON.parse(ev.data);
    } catch {
      return;
    }
    if (msg.ev === 'reply') {
      const q = waiting.get(msg.cmd);
      const w = q?.shift();
      if (w) {
        clearTimeout(w.timer);
        w.resolve(msg);
      }
    } else if (msg.ev === 'status' && msg.st) {
      const st = msg.st;
      feed.raw = st;
      if (st.mac) feed.mac = st.mac;
      if (st.bus != null) feed.bus = st.bus;
      if (st.port) feed.port = st.port;
      feed.usb = st.usb3 ? 3 : 2;
      const rs = parseStatus(st);
      feed.status = rs;
      feed.pilots = rs.pilots ?? [];
      feed.aspect = pictureAspect(rs, feed.aspect);
      const watching = rs.mode === 'watch' && rs.watch ? { hz: st.watch_hz || rs.watch.mhz * 1e6, kind: rs.watch.kind } : null;
      feed.watched = watching;
      feed.osdVisible = rs.mode === 'watch' && watching?.kind === HDZERO && rs.watch?.locked === true;
      const t = st.test;
      feed.testLine = rs.mode === 'test' && t
        ? `${(t.rate_msps ?? 0).toFixed(0)} MS/s · ${t.banks}/${t.expected} banks · gaps ${t.seq_gaps} · restarts ${t.restarts}`
        : null;
      if (st.rx_state === 'error' && feed.state === 'running') {
        feed.state = 'error';
        feed.error = st.rx_error || 'adapter error';
      }
    } else if (msg.ev === 'osd') {
      feed.osd = msg;
    }
  }

  async function connect() {
    if (destroyed) return;
    disconnect();
    feed.state = 'connecting';
    feed.error = '';

    const proto = location.protocol === 'https:' ? 'wss' : 'ws';
    const url = `${proto}://${location.host}/ws/adapter?bus=${encodeURIComponent(feed.bus)}&port=${encodeURIComponent(feed.port)}`;
    ws = new WebSocket(url);
    ws.binaryType = 'arraybuffer';
    ws.onmessage = onMessage;

    if (!paintedTimer) {
      paintedTimer = setInterval(() => {
        feed.paintedFps = paintedCount;
        paintedCount = 0;
      }, 1000);
    }

    try {
      await new Promise((resolve, reject) => {
        ws.onopen = () => resolve();
        ws.onerror = () => reject(new Error('WebSocket connection failed'));
      });
      if (destroyed) return;
      ws.onclose = () => {
        rejectPending('connection closed');
        if (!destroyed && feed.state !== 'closed') {
          feed.state = 'error';
          feed.error = 'connection to kepyur-host closed';
        }
      };
      feed.state = 'opening';
      const op = await sendCmd('open', 25000);
      if (destroyed) return;
      if (!op.ok) {
        feed.state = 'error';
        feed.error = op.text || 'failed to open adapter';
        return;
      }
      if (op.bus != null) feed.bus = op.bus;
      if (op.port) feed.port = op.port;
      feed.usb = op.text === 'USB 3' ? 3 : 2;
      await sendCmd(`diversity ${feed.diversity === 'best' ? DIV_BEST : feed.diversity === 'combine' ? DIV_COMBINE : DIV_ONE}`);
      await sendCmd(`comb ${feed.comb ? 1 : 0}`);
      await sendCmd(`smooth ${feed.smooth ? 1 : 0}`);
      await sendCmd(`hide ${feed.hide ? 1 : 0}`);
      feed.state = 'running';

      // Restore last watched channel for this adapter port if saved
      try {
        const saved = localStorage.getItem(storageKey());
        if (saved) {
          const { hz, kind } = JSON.parse(saved);
          if (hz > 5e9) await watch(hz, kind ?? ANALOG);
        }
      } catch {}
    } catch (e) {
      if (!destroyed) {
        feed.state = 'error';
        feed.error = e?.message || String(e);
      }
    }
  }

  function disconnect() {
    rejectPending('disconnected');
    pendingAck = false;
    if (ws) {
      ws.onclose = null;
      ws.onmessage = null;
      try {
        if (ws.readyState === WebSocket.OPEN) ws.send('close');
        ws.close();
      } catch {}
      ws = null;
    }
    feed.state = 'closed';
    feed.watched = null;
    feed.osdVisible = false;
  }

  async function watch(hz, kind = ANALOG) {
    if (feed.state !== 'running') return;
    feed.watched = { hz, kind };
    try {
      localStorage.setItem(storageKey(), JSON.stringify({ hz, kind }));
    } catch {}
    await sendCmd(`watch ${Math.round(hz)} ${kind}`);
  }

  async function scan(systems = 3) {
    if (feed.state !== 'running') return;
    await sendCmd(`scan ${systems} 0 0`);
  }

  async function stopScan() {
    if (feed.state !== 'running') return;
    await sendCmd('stop');
  }

  async function setDiversity(d) {
    feed.diversity = d;
    if (feed.state !== 'running') return;
    await sendCmd(`diversity ${d === 'best' ? DIV_BEST : d === 'combine' ? DIV_COMBINE : DIV_ONE}`);
    if (feed.watched) await watch(feed.watched.hz, feed.watched.kind);
  }

  async function setComb(on) {
    feed.comb = !!on;
    if (feed.state !== 'running') return;
    await sendCmd(`comb ${on ? 1 : 0}`);
    if (feed.watched) await watch(feed.watched.hz, feed.watched.kind);
  }

  // Smooth lines: the decoder takes it at the next line, so no new watch
  async function setSmooth(on) {
    feed.smooth = !!on;
    if (feed.state !== 'running') return;
    await sendCmd(`smooth ${on ? 1 : 0}`);
  }

  async function setHide(on) {
    feed.hide = !!on;
    if (feed.state !== 'running') return;
    await sendCmd(`hide ${on ? 1 : 0}`);
  }

  async function streamTest(rate = 1, secs = 15) {
    if (feed.state !== 'running') return;
    await sendCmd(`test ${rate} ${secs}`);
  }

  function destroy() {
    destroyed = true;
    if (paintedTimer) {
      clearInterval(paintedTimer);
      paintedTimer = null;
    }
    disconnect();
  }

  return feed;
}
