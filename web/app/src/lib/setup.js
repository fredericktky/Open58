// What Automatic picks, from how many adapters are plugged in and where. One choice for the whole app; an adapter's
// own choice (antennaPref.js) goes before it.
export const SETUPS = [
  { id: 'auto', title: 'Automatic', note: 'Picks for you from the number of adapters. Recommended.' },
  { id: 'combine', title: 'Best picture', note: 'Both antennas together on every feed. Holds up best when the signal fades, and works the PC hardest.' },
  { id: 'best', title: 'Balanced', note: 'Each feed uses its better antenna. HDZero can glitch for a moment when it changes over.' },
  { id: 'one', title: 'Easy on the PC', note: 'One antenna per feed. For slower PCs, or three feeds and more.' },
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
/** Whether the other half's channel is out of this one's reach: they must be the same or 34 to 46 MHz apart. */
export function dualTooFar(f, feeds) {
  const o = isDual(f) && feeds.find((x) => x !== f && x.slot !== f.slot && isDual(x) && x.bus === f.bus && String(x.port).slice(0, -1) === String(f.port).slice(0, -1));
  if (!o || !f.watched || !o.watched) return false;
  const d = Math.abs(f.watched.hz - o.watched.hz) / 1e6;
  return d > 7 && (d < 33 || d > 47);
}
export const hasRtl = (feeds) => feeds.some(isRtl);
export const hasMt = (feeds) => feeds.some((f) => !isRtl(f));

/** Packed mode (half the data, HDZero on RTL8812BU): when the adapter shares its way into the PC with something else. */
export function lightUsb(feed, feeds) {
  if (!isRtl(feed)) return false;
  return String(feed.port).includes('.') || feeds.some((f) => f !== feed && f.slot !== feed.slot && f.bus === feed.bus);
}

export const usbChoice = (pref, feed, feeds) => (pref === 'light' ? isRtl(feed) : pref === 'full' ? false : lightUsb(feed, feeds));

const WORDS = { combine: 'both antennas together', best: 'the better antenna on each feed', one: 'one antenna per feed' };

/** What is in use now, in a sentence. */
export function describe(setup, feeds, cores) {
  const n = feeds.length;
  if (!n) return 'Plug in an adapter and Open58 sets itself up.';
  const what = WORDS[antennasFor(setup, n, cores)];
  return `${n} adapter${n === 1 ? '' : 's'}: using ${what}.`;
}

/** HDZero pictures a second for a feed, 0 = all: with three feeds and more side by side 30 is enough, and saves a lot. */
export const maxFps = (pref, count, solo) => (pref === 'full' ? 0 : pref === '30' ? 30 : count >= 3 && !solo ? 30 : 0);

export const FPS_KEY = 'kepyur-host:fps';
export function loadFpsPref(store = globalThis.localStorage) {
  try { const v = store.getItem(FPS_KEY); return v === '30' || v === 'full' ? v : 'auto'; } catch { return 'auto'; }
}
export function saveFpsPref(v, store = globalThis.localStorage) {
  try { store.setItem(FPS_KEY, v); } catch {}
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
