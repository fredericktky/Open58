// What each feed does with its adapter's two antennas, kept across reloads: 'one' (antenna A alone, the least CPU),
// 'best' (the better one at a time) or 'combine' (both, the most CPU). An adapter's own choice (by USB port) goes
// before the choice for all feeds, which is 'auto' until chosen: by the number of adapters (setup.js).
export const ANTENNA_MODES = ['one', 'best', 'combine'];
const ALL = 'kepyur-host:antennas';
const own = (bus, port) => `${ALL}:${bus}:${port}`;
const known = (v) => (ANTENNA_MODES.includes(v) ? v : null);

/** The adapter's own choice, or '' when it follows the one for all feeds. */
export function loadAntennas(bus, port, store = globalThis.localStorage) {
  try { return known(store.getItem(own(bus, port))) ?? ''; } catch { return ''; }
}

/** The choice for all feeds: a mode, or 'auto'. */
export function loadSetup(store = globalThis.localStorage) {
  try { return known(store.getItem(ALL)) ?? 'auto'; } catch { return 'auto'; }
}

export function saveAntennas(bus, port, mode, store = globalThis.localStorage) {
  try { store.setItem(own(bus, port), mode); } catch {}
}

/** The choice for all feeds, those of adapters plugged in later too: every adapter's own is forgotten. */
export function saveAntennasForAll(mode, store = globalThis.localStorage) {
  try {
    const keys = Array.from({ length: store.length }, (_, i) => store.key(i));
    for (const k of keys) if (k?.startsWith(`${ALL}:`)) store.removeItem(k);
    store.setItem(ALL, mode);
  } catch {}
}
