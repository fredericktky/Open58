// RotorHazard's Socket.IO messages (4.x) as a race of lib/race.js. Kept apart from the page: `rh` is the last
// message of each event, as the host passes them on.
import { IDLE, STAGING, RACING, DONE, SEAT_COLORS, emptyRace } from './race.js';

const STATUS = { 0: IDLE, 3: STAGING, 1: RACING, 2: DONE }; // RHRace.RaceStatus

export const RH_TOPICS = ['race_status', 'current_heat', 'frequency_data', 'leaderboard', 'current_laps', 'heat_data',
  'class_data', 'pilot_data', 'result_data'];

const colorOf = (n, seat) => (typeof n === 'number' && n > 0 ? `#${n.toString(16).padStart(6, '0').slice(-6)}` : SEAT_COLORS[seat % 8]);
const ms = (v) => (typeof v === 'number' && Number.isFinite(v) && v > 0 ? Math.round(v) : null);

/** clockOffset: Date.now() minus the timer's own clock (ms), null while not known. */
export function raceFromRh(rh, { clockOffset = null, kind = 0, endAt = null } = {}) {
  const race = emptyRace('rh');
  const st = rh.race_status ?? {}, heat = rh.current_heat ?? {}, freq = rh.frequency_data?.fdata ?? [];
  const lb = rh.leaderboard?.current ?? {};
  race.status = STATUS[st.race_status] ?? IDLE;
  race.heatId = st.race_heat_id ?? heat.current_heat ?? null;
  const h = rh.heat_data?.heats?.find((x) => x.id === race.heatId);
  race.title = h?.displayname ?? lb.displayname ?? 'Practice';
  race.round = heat.next_round ?? st.next_round ?? 0;
  race.limitMs = st.unlimited_time ? 0 : (st.race_time_sec ?? 0) * 1000;
  race.message = lb.status_msg ?? '';
  // (while it stages, the timer already knows the start and hides it: so do we)
  if ((race.status === RACING || race.status === DONE) && clockOffset != null && st.pi_starts_at_s)
    race.startAt = Math.round(st.pi_starts_at_s * 1000 + clockOffset);
  race.endAt = race.status === DONE ? endAt : null;

  const nodes = heat.heatNodes ?? {};
  race.seats = Object.keys(nodes).map(Number).sort((a, b) => a - b).map((seat) => {
    const n = nodes[seat];
    const pilot = rh.pilot_data?.pilots?.find((p) => p.pilot_id === n.pilot_id);
    const mhz = freq[seat]?.frequency || null;
    return {
      seat, name: mhz || n.pilot_id ? n.callsign ?? '' : '', full: pilot?.name ?? '', pilotId: n.pilot_id || null,
      color: colorOf(n.activeColor, seat), mhz, kind, slot: -1,
    };
  });

  race.laps = (rh.current_laps?.current?.node_index ?? []).map((n) => (n.laps ?? [])
    .filter((l) => !l.deleted && !l.late_lap)
    .map((l) => ({ n: l.lap_number ?? 0, at: Math.round(l.lap_time_stamp), ms: Math.round(l.lap_time) })));

  const boards = lb.leaderboard ?? {};
  const rows = boards[boards.meta?.primary_leaderboard ?? 'by_race_time'] ?? boards.by_race_time ?? [];
  race.board = rows.filter((r) => race.seats[r.node]?.name).map((r) => ({
    seat: r.node, pos: r.position ?? null, laps: r.laps ?? 0, total: ms(r.total_time_raw), best: ms(r.fastest_lap_raw),
    last: ms(r.last_lap_raw), behind: r.behind ?? 0,
  }));

  const next = nextHeat(rh, race.heatId);
  race.next = next ? { id: next.id, title: next.displayname, names: heatPilots(rh, next) } : null;
  return race;
}

export function heatPilots(rh, heat) {
  return (heat.slots ?? []).filter((s) => s.pilot_id).map((s) => rh.pilot_data?.pilots?.find((p) => p.pilot_id === s.pilot_id)?.callsign ?? '?');
}

export function heatList(rh) {
  return (rh.heat_data?.heats ?? []).filter((h) => h.active !== false).slice()
    .sort((a, b) => (a.class_id ?? 1e9) - (b.class_id ?? 1e9) || (a.group_id ?? 0) - (b.group_id ?? 0) || (a.order ?? 1e9) - (b.order ?? 1e9) || a.id - b.id);
}

export function nextHeat(rh, id) {
  const l = heatList(rh), i = l.findIndex((h) => h.id === id);
  return i >= 0 ? l.slice(i + 1).find((h) => h.class_id === l[i].class_id) ?? null : null;
}

/** The whole event's ranking, or the current class's: [{ pos, name, laps, best }] */
export function rhStandings(rh, classId) {
  const res = rh.result_data;
  if (!res) return [];
  const boards = (classId != null && res.classes?.[classId]?.leaderboard) || res.event_leaderboard;
  if (!boards) return [];
  const rows = boards[boards.meta?.primary_leaderboard ?? 'by_race_time'] ?? [];
  return rows.map((r) => ({ pos: r.position ?? null, name: r.callsign, laps: r.laps ?? 0, best: ms(r.fastest_lap_raw) ?? Infinity }));
}
