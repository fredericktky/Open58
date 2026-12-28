// Several recordings of one race, played as one. The first video leads; the others are put back on it when they drift.
const DRIFT_S = 0.05;

export function createPlayer() {
  const videos = new Map(); // key -> <video>. Its data-next: where its next file begins (s), see RecTile
  let known = 0; // the length the host gives: a feed in several files has it in none of them until the last
  let raf = 0, end = null, onend = null;

  const p = $state({
    t: 0, dur: 0, playing: false, rate: 1,
    add, play, pause, toggle, seek, step, setRate, playRange, destroy,
    lead: () => lead(),
  });
  const all = () => [...videos.values()];
  const lead = () => all()[0] ?? null;

  function add(key, v, seconds = 0) {
    known = Math.max(known, seconds);
    videos.set(key, v);
    v.muted = true;
    v.preload = 'auto';
    const meta = () => {
      p.dur = Math.max(known, ...all().map((x) => (Number.isFinite(x.duration) ? x.duration : 0)));
      v.playbackRate = p.rate;
      if (p.t > 0) v.currentTime = p.t;
      if (p.playing) v.play().catch(() => {});
    };
    v.addEventListener('loadedmetadata', meta);
    if (v.readyState >= 1) meta();
    if (!raf) raf = requestAnimationFrame(tick);
    return () => { videos.delete(key); };
  }

  function tick() {
    raf = requestAnimationFrame(tick);
    const a = lead();
    if (!a || !p.playing) return;
    if (!a.seeking && a.readyState >= 2) p.t = a.currentTime;
    if (a.ended && Number(a.dataset.next) > p.t) { seek(Number(a.dataset.next)); return; } // on in its next file
    for (const v of all()) {
      if (v === a || v.seeking || a.seeking || v.readyState < 2) continue;
      const off = v.currentTime - a.currentTime;
      if (Math.abs(off) > 0.4) v.currentTime = a.currentTime;
      else v.playbackRate = Math.abs(off) > DRIFT_S ? p.rate * (off > 0 ? 0.92 : 1.08) : p.rate;
    }
    if (end != null && a.currentTime >= end) { const f = onend; pause(); end = onend = null; f?.(); }
    else if (a.ended) { const f = onend; pause(); end = onend = null; f?.(); }
  }

  function play() {
    if (!videos.size) return;
    if (p.dur && p.t >= p.dur - 0.05) seek(0);
    p.playing = true;
    for (const v of all()) { v.playbackRate = p.rate; v.play().catch(() => {}); }
  }
  function pause() {
    p.playing = false;
    for (const v of all()) v.pause();
    const a = lead();
    if (a && a.readyState >= 1) { p.t = a.currentTime; for (const v of all()) if (v !== a && Math.abs(v.currentTime - p.t) > 0.01) v.currentTime = p.t; }
  }
  function toggle() { if (p.playing) pause(); else play(); }
  function seek(s) {
    p.t = Math.max(0, Math.min(p.dur || s, s));
    for (const v of all()) v.currentTime = p.t;
  }
  function step(frames, fps = 60) { if (p.playing) pause(); seek(p.t + frames / fps + (frames > 0 ? 0.001 : -0.001)); }
  function setRate(r) { p.rate = r; for (const v of all()) v.playbackRate = r; }
  function playRange(from, to, rate, done) { setRate(rate); seek(from); end = to; onend = done; play(); }
  function destroy() { cancelAnimationFrame(raf); raf = 0; for (const v of all()) { v.pause(); v.removeAttribute('src'); v.load(); } videos.clear(); }
  return p;
}
