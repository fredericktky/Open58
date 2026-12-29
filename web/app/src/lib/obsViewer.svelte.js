// Read-only WebSocket viewer client for OBS Browser Source (/ws/view).
import { parseStatus, pictureAspect } from './status.js';
import { HDZERO } from './kinds.js';
import { createCanvasRenderer } from './canvasRenderer.js';
import { parseKpFrame } from './kpFrame.js';
import { createLatestFrame } from './latestFrame.js';

export function createObsViewer(target = {}) {
  let ws = null;
  let renderer = null;
  let pendingAck = false;
  let reconnectTimer = null;
  let destroyed = false;

  const viewer = $state({
    state: 'connecting', // 'connecting' | 'waiting' | 'attached' | 'disconnected'
    hasFrame: false,
    slot: target.slot ?? -1,
    bus: target.bus ?? -1,
    port: target.port ?? '',
    status: null,
    osd: null,
    osdVisible: false,
    aspect: 4 / 3,
    watched: null,
    locked: false,
    attachCanvas,
    connect,
    destroy,
  });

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
      if (renderer && pendingAck && ws && ws.readyState === WebSocket.OPEN) {
        pendingAck = false;
        ws.send('ack');
      }
    }
  }

  function buildWsUrl() {
    const proto = location.protocol === 'https:' ? 'wss' : 'ws';
    const params = new URLSearchParams();
    if (target.slot != null && target.slot >= 0) {
      params.set('slot', String(target.slot));
    } else {
      if (target.bus != null && target.bus >= 0) params.set('bus', String(target.bus));
      if (target.port) params.set('port', String(target.port));
    }
    const qs = params.toString();
    return `${proto}://${location.host}/ws/view${qs ? `?${qs}` : ''}`;
  }

  const latest = createLatestFrame((buf, pkt, show) => {
    if (!renderer) return;
    const drawn = pkt.kind === 'coded' ? !!renderer.drawCoded?.(buf, pkt, show) : renderer.draw(buf, pkt.w, pkt.h, pkt.y0, pkt.y1, pkt.offset, show);
    if (drawn) viewer.hasFrame = true;
  }, () => renderer?.present());

  function paintBinaryFrame(buf) {
    const pkt = parseKpFrame(buf);
    if (!pkt) return;

    if (!renderer) {
      pendingAck = true;
      return;
    }
    latest.put(buf, pkt);
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send('ack');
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
    if (msg.ev === 'waiting') {
      viewer.state = 'waiting';
      viewer.locked = false;
      viewer.osdVisible = false;
    } else if (msg.ev === 'attached') {
      viewer.state = 'attached';
      if (msg.slot != null) viewer.slot = msg.slot;
      if (msg.bus != null) viewer.bus = msg.bus;
      if (msg.port != null) viewer.port = msg.port;
    } else if (msg.ev === 'status' && msg.st) {
      const st = msg.st;
      const rs = parseStatus(st);
      viewer.status = rs;
      viewer.aspect = pictureAspect(rs, viewer.aspect);
      const watching = rs.mode === 'watch' && rs.watch ? { hz: st.watch_hz || rs.watch.mhz * 1e6, kind: rs.watch.kind } : null;
      viewer.watched = watching;
      viewer.locked = rs.mode === 'watch' && rs.watch?.locked === true;
      viewer.osdVisible = rs.mode === 'watch' && watching?.kind === HDZERO && viewer.locked;
    } else if (msg.ev === 'osd') {
      viewer.osd = msg;
    }
  }

  function scheduleReconnect() {
    if (destroyed || reconnectTimer) return;
    reconnectTimer = setTimeout(() => {
      reconnectTimer = null;
      connect();
    }, 1500);
  }

  function connect() {
    if (destroyed) return;
    if (reconnectTimer) {
      clearTimeout(reconnectTimer);
      reconnectTimer = null;
    }
    if (ws) {
      ws.onclose = null;
      ws.onerror = null;
      ws.onmessage = null;
      try { ws.close(); } catch {}
      ws = null;
    }
    pendingAck = false;
    viewer.state = 'connecting';
    ws = new WebSocket(buildWsUrl());
    ws.binaryType = 'arraybuffer';
    ws.onmessage = onMessage;
    ws.onopen = tellPixels;
    ws.onclose = () => {
      if (destroyed) return;
      viewer.state = 'disconnected';
      viewer.locked = false;
      viewer.osdVisible = false;
      scheduleReconnect();
    };
    ws.onerror = () => {
      try { ws?.close(); } catch {}
    };
  }

  function destroy() {
    destroyed = true;
    if (reconnectTimer) {
      clearTimeout(reconnectTimer);
      reconnectTimer = null;
    }
    if (ws) {
      ws.onclose = null;
      ws.onerror = null;
      ws.onmessage = null;
      try { ws.close(); } catch {}
      ws = null;
    }
    if (renderer) {
      renderer.destroy();
      renderer = null;
    }
  }

  return viewer;
}
