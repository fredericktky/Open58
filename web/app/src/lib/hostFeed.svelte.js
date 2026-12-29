// Reactive state + WebSocket client for a single adapter feed served by kepyur-host.exe.
import { parseStatus, pictureAspect } from './status.js';
import { ANALOG, HDZERO, DIV_ONE, DIV_COMBINE, DIV_BEST } from './kinds.js';
import { createCanvasRenderer } from './canvasRenderer.js';
import { parseKpFrame } from './kpFrame.js';
import { createLatestFrame } from './latestFrame.js';
import { loadAntennas, saveAntennas } from './antennaPref.js';

function loadLowLatPref() {
  try { return localStorage.getItem('kepyur-host:lowlat') === '1'; } catch { return false; }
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
    model: adapter.model ?? 'Adapter',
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
    diversity: 'best', // 'one' | 'best' | 'combine': in use now (HostView sets it: setup.js)
    ownAntennas: loadAntennas(adapter.bus, adapter.port ?? ''), // this adapter's own choice, '' = as all feeds
    maxFps: 0, // HDZero pictures a second, 0 = all (setup.js maxFps)
    light: true, // HDZero on an RTL8812BU: half the USB data (setup.js usbChoice)
    comb: true,
    smooth: true,
    hide: false, // HDZero block hiding (Open58's decoder)
    newer: true, // HDZero: fpvDROID's newer decoder (setup.js newerDecoder)
    lowLatency: loadLowLatPref(), // strip-by-strip low latency mode (KPST)
    paintedFps: 0,
    viewers: 0,
    previewPaused: false,
    testLine: null,
    spectrum: null,
    attachCanvas,
    setPreviewPaused,
    connect,
    disconnect,
    watch,
    scan,
    stopScan,
    startSpectrum,
    idle,
    setDiversity,
    setOwnAntennas,
    setLight,
    setMaxFps,
    setNewer,
    setComb,
    setSmooth,
    setHide,
    setLowLatency,
    streamTest,
    destroy,
  });

  // HDZero coded where this page's GPU can draw it (hdzBlocks.js), else pixels
  function tellPixels() {
    if (renderer && ws && ws.readyState === WebSocket.OPEN) ws.send(`pixels ${renderer.coded ? 0 : 1}`);
  }

  function attachCanvas(c) {
    if (renderer) {
      renderer.destroy();
      renderer = null;
    }
    if (c) {
      renderer = createCanvasRenderer(c);
      tellPixels();
      if (renderer && !feed.previewPaused && pendingAck && ws && ws.readyState === WebSocket.OPEN) {
        pendingAck = false;
        ws.send('ack 0.10');
      }
    }
  }

  function setPreviewPaused(paused) {
    feed.previewPaused = !!paused;
    if (!feed.previewPaused && renderer && pendingAck && ws && ws.readyState === WebSocket.OPEN) {
      pendingAck = false;
      ws.send('ack 0.10');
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

  const latest = createLatestFrame((buf, pkt, show) => {
    if (!renderer) return;
    const drawn = pkt.kind === 'coded' ? !!renderer.drawCoded?.(buf, pkt, show) : renderer.draw(buf, pkt.w, pkt.h, pkt.y0, pkt.y1, pkt.offset, show);
    if (drawn && pkt.isFrameEnd) paintedCount++;
  }, () => renderer?.present());

  function paintBinaryFrame(buf) {
    const pkt = parseKpFrame(buf);
    if (!pkt) return;

    // Tile hidden (e.g. Solo mode) or OBS-only mode: defer ack so open58-host pauses sending frames to this tab.
    if (!renderer || feed.previewPaused) {
      pendingAck = true;
      return;
    }

    const t0 = performance.now();
    latest.put(buf, pkt); // (acknowledged at once: the next is on its way while this one waits for the screen)
    const paintMs = Math.max(0.1, performance.now() - t0);
    const e2eMs = pkt.ts > 0 ? Date.now() - pkt.ts : paintMs;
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
      if (msg.viewers != null) feed.viewers = msg.viewers;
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
    } else if (msg.ev === 'spectrum') {
      feed.spectrum = msg;
    }
  }

  async function connect() {
    if (destroyed) return;
    disconnect();
    feed.state = 'connecting';
    feed.error = '';

    const proto = location.protocol === 'https:' ? 'wss' : 'ws';
    const url = `${proto}://${location.host}/ws/adapter?bus=${encodeURIComponent(feed.bus)}&port=${encodeURIComponent(feed.port)}&slot=${encodeURIComponent(feed.slot)}`;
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
          feed.error = 'connection to Open58 host closed';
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
      await sendCmd(`light ${feed.light ? 1 : 0}`);
      await sendCmd(`maxfps ${feed.maxFps}`);
      await sendCmd(`decoder ${feed.newer ? 1 : 0}`);
      await sendCmd(`comb ${feed.comb ? 1 : 0}`);
      await sendCmd(`smooth ${feed.smooth ? 1 : 0}`);
      await sendCmd(`hide ${feed.hide ? 1 : 0}`);
      await sendCmd(`lowlat ${feed.lowLatency ? 1 : 0}`);
      tellPixels();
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
    latest.clear();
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
    feed.viewers = 0;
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

  async function startSpectrum(startMhz = 5640, endMhz = 5960) {
    if (feed.state !== 'running') return { ok: false, text: 'adapter not running' };
    feed.spectrum = null;
    return await sendCmd(`spectrum ${Math.round(startMhz * 1e6)} ${Math.round(endMhz * 1e6)}`);
  }

  async function idle() {
    if (feed.state !== 'running') return;
    await sendCmd('idle');
  }

  function setOwnAntennas(d) {
    feed.ownAntennas = d;
    saveAntennas(feed.bus, feed.port, d);
  }

  async function setLight(on) {
    if (on === feed.light) return;
    feed.light = on;
    if (feed.state !== 'running') return;
    await sendCmd(`light ${on ? 1 : 0}`);
    if (feed.watched?.kind === HDZERO) await watch(feed.watched.hz, HDZERO);
  }

  async function setMaxFps(fps) {
    if (fps === feed.maxFps) return;
    feed.maxFps = fps;
    if (feed.state === 'running') await sendCmd(`maxfps ${fps}`);
  }

  async function setNewer(on) {
    if (on === feed.newer) return;
    feed.newer = on;
    if (feed.state === 'running') await sendCmd(`decoder ${on ? 1 : 0}`);
  }

  async function setDiversity(d) {
    if (d === feed.diversity) return;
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

  async function setLowLatency(on) {
    feed.lowLatency = !!on;
    try { localStorage.setItem('kepyur-host:lowlat', feed.lowLatency ? '1' : '0'); } catch {}
    if (feed.state !== 'running') return;
    await sendCmd(`lowlat ${feed.lowLatency ? 1 : 0}`);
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
