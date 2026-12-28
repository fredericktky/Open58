// The host's recordings (native/race/rec_store.h)
async function call(method, path, body) {
  const r = await fetch(`./api/${path}`, { method, body, cache: 'no-store' });
  const j = await r.json().catch(() => ({}));
  if (!r.ok || j.ok === false) throw new Error(j.error || `the host said ${r.status}`);
  return j;
}
const qs = (o) => new URLSearchParams(o).toString();

export const recActive = () => call('GET', 'rec');
export const recList = () => call('GET', 'rec/list');
/** feeds: [{ slot, name }] */
export const recStart = (title, feeds, quality, race) => call('POST',
  `rec/start?${qs({ title, quality, feeds: feeds.map((f) => `${f.slot}:${encodeURIComponent(f.name ?? '')}`).join(',') })}`, JSON.stringify(race ?? {}));
export const recStop = (id = '') => call('POST', `rec/stop?${qs({ id })}`);
export const recSaveRace = (id, race) => call('PUT', `rec/race?${qs({ id })}`, JSON.stringify(race));
export const recDelete = (id) => call('POST', `rec/delete?${qs({ id })}`);
export const recReveal = (id = '') => call('POST', `rec/reveal?${qs({ id })}`);
export const recUrl = (id, file) => `./rec/${encodeURIComponent(id)}/${encodeURIComponent(file)}`;
/** The same for a file still being written: held at the length it has now (the host's serve_recording) */
export async function recUrlNow(id, file) {
  const r = await fetch(recUrl(id, file), { headers: { Range: 'bytes=0-0' }, cache: 'no-store' });
  const n = Number(r.headers.get('content-range')?.split('/')[1]);
  return n > 0 ? `${recUrl(id, file)}?upto=${n}` : recUrl(id, file);
}
export const lanGet = () => call('GET', 'lan');
export const lanSet = (on) => call('POST', `lan?on=${on ? 1 : 0}`);

export const fmtBytes = (b) => (b >= 1e9 ? `${(b / 1e9).toFixed(1)} GB` : `${Math.max(1, Math.round(b / 1e6))} MB`);
/** About how long the disk lasts: bits per second as the recorder sets them (quality x pixels x frames). */
export const minutesLeft = (free, feeds, quality) => Math.floor(Math.max(0, free - 1e9) / (((quality * 960 * 720 * 60) / 8) * Math.max(1, feeds)) / 60);

/** The HDZero OSD beside a recording: [{ t, osd }], [] if it has none. */
export async function loadOsd(id, file) {
  try {
    const r = await fetch(recUrl(id, file), { cache: 'no-store' });
    if (!r.ok) return [];
    // (the last line may be half written)
    return (await r.text()).split('\n').flatMap((l) => { try { return l ? [JSON.parse(l)] : []; } catch { return []; } });
  } catch { return []; }
}
/** The OSD shown at `t` ms (binary search), null before the first */
export function osdAt(list, t) {
  let a = 0, b = list.length;
  while (a < b) { const m = (a + b) >> 1; if (list[m].t <= t) a = m + 1; else b = m; }
  return a ? list[a - 1].osd : null;
}
