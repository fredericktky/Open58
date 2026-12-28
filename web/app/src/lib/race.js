// A race as every page shows it, whether a RotorHazard timer runs it or the laptop's own clock:
//   { source, title, round, heatId, status, startAt, limitMs, endAt, message,
//     seats: [{ seat, name, pilotId, color, mhz, ch, kind, slot }], ch: the channel's name; slot: the feed that watches, -1 none
//     laps:  [[{ n, at, ms }]],                                     by seat; at: ms from the start, n 0: the holeshot
//     board: [{ seat, pos, laps, total, best, last, behind }],
//     next:  { title, names } | null }
import { ANALOG } from './kinds.js';
import { nearestChannel } from './channels.js';

export const IDLE = 'idle', STAGING = 'staging', RACING = 'racing', DONE = 'done';
export const SEAT_COLORS = ['#4f8cff', '#ff8a3d', '#3ed686', '#ff5c9a', '#ffd23f', '#b9a6ff', '#4fd8e8', '#e8eef2'];

export const emptyRace = (source = 'manual') => ({
  source, title: '', round: 0, heatId: null, status: IDLE, startAt: null, endAt: null, limitMs: 120000, message: '',
  seats: [], laps: [], board: [], next: null,
});

/** 83456 -> "1:23.45"; under a minute "23.45" */
export function fmtLap(ms) {
  if (!Number.isFinite(ms) || ms < 0) return '-';
  const c = Math.round(ms / 10);
  const m = Math.floor(c / 6000), s = Math.floor((c % 6000) / 100), h = c % 100;
  return `${m ? `${m}:${String(s).padStart(2, '0')}` : s}.${String(h).padStart(2, '0')}`;
}

/** 83456 -> "1:23" */
export function fmtClock(ms) {
  const s = Math.max(0, Math.floor(ms / 1000));
  return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;
}

/** The race clock: counts down to the limit, then on past it with a "+"; without a limit it counts up. */
export function raceClock(race, now) {
  if (!race) return '0:00';
  if (race.status === IDLE || race.status === STAGING || !race.startAt) return fmtClock(race.limitMs || 0);
  const t = (race.status === DONE && race.endAt ? race.endAt : now) - race.startAt;
  if (!race.limitMs) return fmtClock(t);
  // (rounded up, so the clock reads 0:00 when the time is up and not a second before)
  return t < race.limitMs ? fmtClock(Math.ceil((race.limitMs - t) / 1000) * 1000) : `+${fmtClock(t - race.limitMs)}`;
}

/** Standings of a race from its laps: most laps, then who got there first. Seats without a name are left out. */
export function boardOf(seats, laps) {
  const rows = seats.filter((s) => s.name).map((s) => {
    const l = laps[s.seat] ?? [];
    const flown = l.filter((x) => x.n > 0);
    return {
      seat: s.seat, pos: null, laps: flown.length, total: l.length ? l[l.length - 1].at : null,
      best: flown.length ? Math.min(...flown.map((x) => x.ms)) : null,
      last: flown.length ? flown[flown.length - 1].ms : null, behind: 0,
    };
  });
  rows.sort((a, b) => b.laps - a.laps || (a.total ?? Infinity) - (b.total ?? Infinity) || a.seat - b.seat);
  rows.forEach((r, i) => {
    r.pos = r.total == null ? null : i + 1;
    r.behind = rows[0].laps - r.laps;
  });
  return rows;
}

/** A lap by hand. The first crossing is the holeshot (n 0) unless the race starts on the line. */
export function addLap(laps, seat, at, fromLine = false) {
  const out = laps.slice();
  while (out.length <= seat) out.push([]);
  const l = out[seat], last = l[l.length - 1];
  const n = last ? last.n + 1 : fromLine ? 1 : 0;
  out[seat] = [...l, { n, at, ms: at - (last?.at ?? 0) }];
  return out;
}

export const undoLap = (laps, seat) => laps.map((l, i) => (i === seat ? l.slice(0, -1) : l));

/** "Heat 1: Ann R1, Bob R3, Cat" a line each; channels as names (R1) or MHz, or left out. */
export function parseHeats(text, channels) {
  const out = [];
  for (const line of text.split('\n')) {
    if (!line.trim()) continue;
    const c = line.indexOf(':');
    const title = (c >= 0 ? line.slice(0, c) : `Heat ${out.length + 1}`).trim() || `Heat ${out.length + 1}`;
    const pilots = (c >= 0 ? line.slice(c + 1) : line).split(',').map((p) => p.trim()).filter(Boolean).slice(0, 8).map((p) => {
      const words = p.split(/\s+/), tail = words[words.length - 1];
      const ch = words.length > 1 ? channels.find((x) => x.name.toUpperCase() === tail.toUpperCase()) : null;
      const mhz = ch ? ch.mhz : words.length > 1 && /^5[0-9]{3}$/.test(tail) ? Number(tail) : null;
      return { name: mhz ? words.slice(0, -1).join(' ') : p, mhz };
    });
    if (pilots.length) out.push({ title, pilots });
  }
  return out;
}

export const channelName = (channels, mhz) => (mhz ? nearestChannel(channels, mhz)?.name ?? `${Math.round(mhz)}` : '');

/** Which feed watches which seat: the user's own choice first, then the free feeds in order to the pilots left. */
export function assignFeeds(seats, slots, chosen = {}) {
  const used = new Set();
  const out = seats.map((s) => {
    const c = s.name ? chosen[s.seat] : -1;
    if (c == null) return null;
    if (c >= 0 && slots.includes(c) && !used.has(c)) { used.add(c); return c; }
    return -1;
  });
  const free = slots.filter((x) => !used.has(x));
  return seats.map((s, i) => ({ ...s, slot: out[i] ?? free.shift() ?? -1 }));
}

/** Changes of a race that matter to recording: 'start', 'stop' or null. */
export function recordingStep(before, after) {
  const live = (s) => s === STAGING || s === RACING;
  if (!live(before) && live(after)) return 'start';
  if (live(before) && !live(after)) return 'stop';
  return null;
}

/** The scene the TV shows by itself. */
export function autoScene(race, now) {
  if (race.status === STAGING || race.status === RACING) return 'live';
  if (race.status === DONE) return race.endAt && now - race.endAt < 5000 ? 'live' : 'results';
  return race.seats.some((s) => s.name) ? 'next' : 'break';
}

/** Best lap and most laps of each pilot over the event's recorded races. */
export function eventStandings(races) {
  const by = new Map();
  for (const r of races) {
    for (const row of r?.board ?? []) {
      const s = r.seats?.find((x) => x.seat === row.seat);
      if (!s?.name || !row.laps) continue;
      const e = by.get(s.name) ?? { name: s.name, color: s.color, best: Infinity, laps: 0, races: 0, wins: 0 };
      e.best = Math.min(e.best, row.best ?? Infinity);
      e.laps = Math.max(e.laps, row.laps);
      e.races++;
      e.wins += row.pos === 1 ? 1 : 0;
      by.set(s.name, e);
    }
  }
  return [...by.values()].sort((a, b) => a.best - b.best);
}

/** Lap markers of a race on its recording's time line (ms). */
export function lapMarkers(race, t0) {
  if (!race?.startAt) return [];
  const out = [];
  (race.laps ?? []).forEach((l, seat) => {
    for (const x of l) out.push({ seat, n: x.n, ms: x.ms, t: race.startAt - t0 + x.at });
  });
  return out.sort((a, b) => a.t - b.t);
}

export const raceTitle = (race) => [race?.title || 'Race', race?.round ? `round ${race.round}` : ''].filter(Boolean).join(' · ');
export const defaultKind = ANALOG;
