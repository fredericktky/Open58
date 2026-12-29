// What Automatic picks, from how many adapters are plugged in and where. One choice for the whole app; an adapter's
// own choice (antennaPref.js) goes before it.
export const SETUPS = [
  { id: 'auto', title: 'Automatic', note: 'Picks for you from the number of adapters. Recommended.' },
  { id: 'combine', title: 'Best picture', note: 'Both antennas together on every screen. Holds up best when the signal fades, and works the PC hardest.' },
  { id: 'best', title: 'Balanced', note: 'Each screen uses its better antenna. HDZero can glitch for a moment when it changes over.' },
  { id: 'one', title: 'Easy on the PC', note: 'One antenna per screen. For slower PCs, or three screens and more.' },
];

/** Antennas for this many adapters. Combine costs about twice the CPU of the others (docs/WINDOWS-PERFORMANCE.md). */
export function autoAntennas(count, cores = 8) {
  const steps = ['combine', 'best', 'one'];
  const i = count <= 1 ? 0 : count === 2 ? 1 : 2;
  return steps[Math.min(i + (cores < 8 ? 1 : 0), 2)];
}

export const antennasFor = (setup, count, cores) => (setup === 'auto' || !setup ? autoAntennas(count, cores) : setup);

const isRtl = (f) => !/mt7921/i.test(f.model ?? '');

/** Half of an MT7921AU in dual mode: one tuner for both halves, so a scan with one pauses the other. */
export const isDual = (f) => /mt7921/i.test(f.model ?? '') && /[ab]$/.test(String(f.port));
const otherHalf = (f, feeds) => feeds.find((x) => x.slot !== f.slot && isDual(x) && x.bus === f.bus && String(x.port).slice(0, -1) === String(f.port).slice(0, -1));
/** Whether the other half's channel is out of this one's reach: they must be the same or 34 to 46 MHz apart. */
export function dualTooFar(f, feeds) {
  const o = isDual(f) && otherHalf(f, feeds);
  if (!o || !f.watched || !o.watched) return false;
  const d = Math.abs(f.watched.hz - o.watched.hz) / 1e6;
  return !fitsDual(d);
}
const fitsDual = (mhzApart) => mhzApart <= 7 || (mhzApart >= 33 && mhzApart <= 47);

/** Whether a screen is on this pilot. */
export const showsPilot = (f, p) => !!f.watched && f.watched.kind === p.kind && Math.abs(f.watched.hz / 1e6 - p.mhz) <= 4;

/** "Show all": a pilot for each screen, the strongest first: [{ slot, pilot }], only the screens that change. */
export function fillScreens(feeds, pilots) {
  const left = [...pilots].sort((a, b) => b.bars - a.bars);
  const on = new Map(); // slot -> pilot
  const top = left.slice(0, feeds.length);
  for (const f of feeds) { // who is on already stays there
    const p = top.find((x) => left.includes(x) && showsPilot(f, x));
    if (p) on.set(f.slot, p), left.splice(left.indexOf(p), 1);
  }
  const out = [];
  for (const f of feeds) {
    if (on.has(f.slot)) continue;
    const o = isDual(f) ? otherHalf(f, feeds) : null, with_ = o ? on.get(o.slot) : null;
    const p = left.find((x) => !with_ || fitsDual(Math.abs(x.mhz - with_.mhz)));
    if (!p) continue;
    on.set(f.slot, p), left.splice(left.indexOf(p), 1);
    out.push({ slot: f.slot, pilot: p });
  }
  return out;
}
export const hasRtl = (feeds) => feeds.some(isRtl);
export const hasMt = (feeds) => feeds.some((f) => !isRtl(f));

/** Packed mode (half the data, HDZero on RTL8812BU): when the adapter shares its way into the PC with something else. */
export function lightUsb(feed, feeds) {
  if (!isRtl(feed)) return false;
  return String(feed.port).includes('.') || feeds.some((f) => f !== feed && f.slot !== feed.slot && f.bus === feed.bus);
}

export const usbChoice = (pref, feed, feeds) => (pref === 'light' ? isRtl(feed) : pref === 'full' ? false : lightUsb(feed, feeds));

const WORDS = { combine: 'both antennas together', best: 'the better antenna on each screen', one: 'one antenna per screen' };

/** What is in use now, in a sentence. */
export function describe(setup, feeds, cores) {
  const n = feeds.length;
  if (!n) return 'Plug in an adapter and Open58 sets itself up.';
  const what = WORDS[antennasFor(setup, n, cores)];
  return `${n} adapter${n === 1 ? '' : 's'}: using ${what}.`;
}

/** HDZero pictures a second for a feed, 0 = all: with three feeds and more side by side 30 is enough, and saves a lot. Not
 *  with an NVIDIA card doing the decoding (gpu): then the pictures cost next to nothing more (docs/WINDOWS-PERFORMANCE.md). */
export const maxFps = (pref, count, solo, gpu = false) => (pref === 'full' ? 0 : pref === '30' ? 30 : count >= 3 && !solo && !gpu ? 30 : 0);

export const FPS_KEY = 'kepyur-host:fps';
export function loadFpsPref(store = globalThis.localStorage) {
  try { const v = store.getItem(FPS_KEY); return v === '30' || v === 'full' ? v : 'auto'; } catch { return 'auto'; }
}
export function saveFpsPref(v, store = globalThis.localStorage) {
  try { store.setItem(FPS_KEY, v); } catch {}
}

/** HDZero's decoder: fpvDROID's newer one ('fpvdroid', the default), Open58's ('open58'), or one screen each to compare them ('both'). */
export const DECODERS = [
  { id: 'fpvdroid', title: 'fpvDROID (newer)' },
  { id: 'open58', title: 'Open58' },
  { id: 'both', title: 'Side by side' },
];
/** Whether a screen uses the newer one: side by side, every second screen does. */
export const newerDecoder = (pref, slot) => pref === 'fpvdroid' || (pref === 'both' && slot % 2 === 1);
export const DECODER_KEY = 'kepyur-host:decoder';
export function loadDecoder(store = globalThis.localStorage) {
  try { const v = store.getItem(DECODER_KEY); return DECODERS.some((d) => d.id === v) ? v : 'fpvdroid'; } catch { return 'fpvdroid'; }
}
export function saveDecoder(v, store = globalThis.localStorage) {
  try { store.setItem(DECODER_KEY, v); } catch {}
}

export const DUAL_KEY = 'kepyur-host:dual';
/** The MT7921AU's dual mode as chosen here: true, false, or null when never chosen (the app's own start setting holds). */
export function loadDual(store = globalThis.localStorage) {
  try { const v = store.getItem(DUAL_KEY); return v === '1' ? true : v === '0' ? false : null; } catch { return null; }
}
export function saveDual(on, store = globalThis.localStorage) {
  try { store.setItem(DUAL_KEY, on ? '1' : '0'); } catch {}
}

export const USB_KEY = 'kepyur-host:usb';
export function loadUsbPref(store = globalThis.localStorage) {
  try { const v = store.getItem(USB_KEY); return v === 'light' || v === 'full' ? v : 'auto'; } catch { return 'auto'; }
}
export function saveUsbPref(v, store = globalThis.localStorage) {
  try { store.setItem(USB_KEY, v); } catch {}
}
