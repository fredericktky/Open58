// The race's message board (native/race/race_bus.h) from a page: on(topic, fn), pub (kept for pages that come later),
// evt (once), rh... (the host's RotorHazard connection). Connects again by itself.
export function createBus() {
  let ws = null, timer = 0, dead = false;
  const subs = [];
  const queued = new Map(); // pub topics posted while away: the last of each
  const stateSubs = [];

  function open() {
    ws = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/ws/race`);
    ws.onopen = () => {
      for (const l of queued.values()) ws.send(l);
      queued.clear();
      for (const f of stateSubs) f(true);
    };
    ws.onmessage = (e) => {
      let m;
      try { m = JSON.parse(e.data); } catch { return; }
      for (const [t, f] of subs) if (t === '*' || t === m.topic) f(m.data, m.topic);
    };
    ws.onclose = () => {
      for (const f of stateSubs) f(false);
      if (!dead) timer = setTimeout(open, 1500);
    };
  }
  const send = (line) => (ws?.readyState === WebSocket.OPEN ? (ws.send(line), true) : false);
  const word = (s) => (s ? encodeURIComponent(s) : '-');
  open();
  return {
    on(topic, f) { subs.push([topic, f]); },
    onState(f) { stateSubs.push(f); },
    pub(topic, data) {
      const l = `pub ${topic} ${JSON.stringify(data)}`;
      if (!send(l)) queued.set(topic, l);
    },
    evt(topic, data) { send(`evt ${topic} ${JSON.stringify(data)}`); },
    rhConnect: (host, port, user, pass) => send(`rhconnect ${word(host)} ${port} ${word(user)} ${word(pass)}`),
    rhClose: () => send('rhclose'),
    rhEmit: (args, id = -1) => send(`rhemit ${id} ${JSON.stringify(args)}`),
    close() { dead = true; clearTimeout(timer); ws?.close(); },
  };
}
