import { describe, it, expect } from 'vitest';
import { fmtLap, fmtClock, raceClock, boardOf, addLap, undoLap, parseHeats, assignFeeds, recordingStep, autoScene, eventStandings,
  lapMarkers, IDLE, STAGING, RACING, DONE } from './race.js';
import { raceFromRh, nextHeat, rhStandings } from './rotorhazard.js';

const CH = [{ name: 'R1', mhz: 5658 }, { name: 'R3', mhz: 5732 }, { name: 'F2', mhz: 5760 }];
const seats = [0, 1, 2].map((seat) => ({ seat, name: ['Ann', 'Bob', ''][seat], color: '#fff' }));

describe('times', () => {
  it('formats laps and clocks', () => {
    expect(fmtLap(23456)).toBe('23.46');
    expect(fmtLap(59999)).toBe('1:00.00');
    expect(fmtLap(83450)).toBe('1:23.45');
    expect(fmtLap(null)).toBe('-');
    expect(fmtClock(125900)).toBe('2:05');
  });
  it('counts down, then past the limit', () => {
    const r = { status: RACING, startAt: 1000, limitMs: 120000 };
    expect(raceClock({ ...r, status: STAGING }, 5000)).toBe('2:00');
    expect(raceClock(r, 1000)).toBe('2:00');
    expect(raceClock(r, 1500)).toBe('2:00');
    expect(raceClock(r, 2500)).toBe('1:59');
    expect(raceClock(r, 121000)).toBe('+0:00');
    expect(raceClock(r, 126000)).toBe('+0:05');
    expect(raceClock({ ...r, limitMs: 0 }, 11000)).toBe('0:10');
    expect(raceClock({ ...r, status: DONE, endAt: 31000 }, 999999)).toBe('1:30');
  });
});

describe('laps by hand', () => {
  it('takes the first crossing as the holeshot', () => {
    let l = addLap([], 1, 2000);
    l = addLap(l, 1, 22000);
    l = addLap(l, 1, 40000);
    expect(l[1]).toEqual([{ n: 0, at: 2000, ms: 2000 }, { n: 1, at: 22000, ms: 20000 }, { n: 2, at: 40000, ms: 18000 }]);
    expect(undoLap(l, 1)[1]).toHaveLength(2);
    expect(addLap([], 0, 20000, true)[0][0].n).toBe(1);
  });
  it('ranks by laps, then by who was first', () => {
    let l = [];
    for (const [s, at] of [[0, 2000], [1, 3000], [1, 21000], [0, 22000], [0, 41000]]) l = addLap(l, s, at);
    const b = boardOf(seats, l);
    expect(b.map((r) => [r.seat, r.pos, r.laps, r.best, r.behind])).toEqual([[0, 1, 2, 19000, 0], [1, 2, 1, 18000, 1]]);
    expect(boardOf(seats, []).every((r) => r.pos === null)).toBe(true);
  });
});

describe('heats and feeds', () => {
  it('reads a heat list', () => {
    expect(parseHeats('Heat A: Ann R1, Big Bob r3, Cat\n\nDee 5760, Eve', CH)).toEqual([
      { title: 'Heat A', pilots: [{ name: 'Ann', mhz: 5658 }, { name: 'Big Bob', mhz: 5732 }, { name: 'Cat', mhz: null }] },
      { title: 'Heat 2', pilots: [{ name: 'Dee', mhz: 5760 }, { name: 'Eve', mhz: null }] },
    ]);
  });
  it('gives feeds to pilots, the chosen ones first', () => {
    const slots = (chosen) => assignFeeds(seats.map((s) => ({ ...s, name: s.name || 'Cat' })), [0, 1], chosen).map((s) => s.slot);
    expect(slots({})).toEqual([0, 1, -1]);
    expect(slots({ 2: 0 })).toEqual([1, -1, 0]);
    expect(slots({ 0: -1 })).toEqual([-1, 0, 1]);
    expect(assignFeeds(seats, [0, 1, 2]).map((s) => s.slot)).toEqual([0, 1, -1]); // an empty seat takes none
  });
});

describe('what follows by itself', () => {
  it('records from staging to the end', () => {
    expect(recordingStep(IDLE, STAGING)).toBe('start');
    expect(recordingStep(IDLE, RACING)).toBe('start');
    expect(recordingStep(STAGING, RACING)).toBe(null);
    expect(recordingStep(RACING, DONE)).toBe('stop');
    expect(recordingStep(STAGING, IDLE)).toBe('stop');
    expect(recordingStep(DONE, IDLE)).toBe(null);
  });
  it('picks the scene', () => {
    expect(autoScene({ status: IDLE, seats }, 0)).toBe('next');
    expect(autoScene({ status: IDLE, seats: [] }, 0)).toBe('break');
    expect(autoScene({ status: DONE, seats, endAt: 1000 }, 2000)).toBe('live');
    expect(autoScene({ status: DONE, seats, endAt: 1000 }, 7000)).toBe('results');
  });
  it('puts laps on the recording and ranks the event', () => {
    const laps = addLap(addLap([], 0, 2000), 0, 20000);
    const race = { startAt: 10000, seats, laps, board: boardOf(seats, laps) };
    expect(lapMarkers(race, 7000).map((m) => m.t)).toEqual([5000, 23000]);
    expect(eventStandings([race, null, race])).toMatchObject([{ name: 'Ann', best: 18000, laps: 1, races: 2, wins: 2 }]);
  });
});

describe('RotorHazard', () => {
  const rh = {
    race_status: { race_status: 1, race_heat_id: 7, unlimited_time: 0, race_time_sec: 120, pi_starts_at_s: 50 },
    current_heat: { current_heat: 7, next_round: 2, heatNodes: {
      0: { pilot_id: 3, callsign: 'Ann', activeColor: 8959 }, 1: { pilot_id: 0, callsign: null, activeColor: 16733440 } } },
    frequency_data: { fdata: [{ frequency: 5658 }, { frequency: 0 }] },
    current_laps: { current: { node_index: [{ laps: [
      { lap_number: 0, lap_time: 2000.4, lap_time_stamp: 2000.4, deleted: false, late_lap: false },
      { lap_number: null, lap_time: 9, lap_time_stamp: 3000, deleted: true, late_lap: false },
      { lap_number: 1, lap_time: 20000, lap_time_stamp: 22000.4, deleted: false, late_lap: false }] }, { laps: [] }] } },
    leaderboard: { current: { status_msg: 'x', leaderboard: { meta: { primary_leaderboard: 'by_race_time' },
      by_race_time: [{ node: 0, position: 1, laps: 1, total_time_raw: 22000, fastest_lap_raw: 20000, last_lap_raw: 20000, behind: 0 }] } } },
    heat_data: { heats: [{ id: 7, displayname: 'Heat 7', class_id: 1, order: 1, active: true, slots: [] }, { id: 9, displayname: 'Other', class_id: 2, active: true, slots: [] },
      { id: 8, displayname: 'Heat 8', class_id: 1, order: 2, active: true, slots: [{ pilot_id: 3 }] }] },
    pilot_data: { pilots: [{ pilot_id: 3, callsign: 'Ann', name: 'Ann Lee' }] },
  };
  it('becomes a race', () => {
    const r = raceFromRh(rh, { clockOffset: 1000 });
    expect(r).toMatchObject({ status: RACING, title: 'Heat 7', round: 2, startAt: 51000, limitMs: 120000, next: { title: 'Heat 8', names: ['Ann'] } });
    expect(r.seats.map((s) => [s.name, s.mhz, s.color])).toEqual([['Ann', 5658, '#0022ff'], ['', null, '#ff5500']]);
    expect(r.laps[0].map((l) => l.n)).toEqual([0, 1]);
    expect(r.board).toHaveLength(1);
  });
  it('does not give away the start while it stages, and takes no message as empty', () => {
    expect(raceFromRh({ ...rh, race_status: { ...rh.race_status, race_status: 3 } }, { clockOffset: 0 }).startAt).toBe(null);
    expect(raceFromRh({}).seats).toEqual([]);
    expect(nextHeat({}, 1)).toBe(null);
    expect(rhStandings({}, 1)).toEqual([]);
  });
});
