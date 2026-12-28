// The race day's state on the laptop: the race (by hand or from RotorHazard), and what follows from it by itself:
// tuning the feeds, recording, what the TV shows. The TV and the phones only draw what this publishes.
import { createBus } from './bus.js';
import { recActive, recStart, recStop, recSaveRace, recList, lanGet, lanSet } from './recApi.js';
import { raceFromRh, heatList, rhStandings, RH_TOPICS } from './rotorhazard.js';
import { IDLE, STAGING, RACING, DONE, SEAT_COLORS, emptyRace, boardOf, addLap, undoLap, parseHeats, assignFeeds, recordingStep,
  autoScene, eventStandings, channelName } from './race.js';
import { ANALOG } from './kinds.js';

const KEY = 'open58:race';
const TAIL_MS = 4000; // the recording goes on this long after the race: the last pilot's landing, the crash
const DEFAULTS = {
  source: 'manual', kind: ANALOG, autoTune: true, autoRecord: true, quality: 0.15, limitS: 120, countdownS: 3, fromLine: false,
  heatsText: '', heatIndex: 0, seats: [], feedOf: {}, rhHost: 'rotorhazard.local', rhPort: 5000, rhUser: 'admin',
  event: 'Race day', breakText: 'Back soon', scene: 'auto', layout: 'auto', osd: true,
};
const load = () => { try { return { ...DEFAULTS, ...JSON.parse(localStorage.getItem(KEY) ?? '{}') }; } catch { return { ...DEFAULTS }; } };

// The race going on, so that a page loaded again in the middle of it goes on with it
const NOW = 'open58:race-now';
function loadNow() {
  try {
    const k = JSON.parse(localStorage.getItem(NOW) ?? 'null');
    return k && Date.now() - k.at < 3600e3 ? k : null;
  } catch { return null; }
}

export function createDirector({ getFeeds, getChannels }) {
  const bus = createBus();
  const rhLast = {}; // the timer's last message of each event
  let clockOffset = null, clockRtt = Infinity, ackId = 0;
  const askedAt = new Map();
  let endAt = null, stopTimer = 0, goTimer = 0, saveTimer = 0, starting = false, replayN = 0;
  let lastTuneKey = '', encoderSaid = null;
  const kept = loadNow();
  let resumed = !!kept?.rec; // the recording found is this race's: not to be started again

  const d = $state({
    set: load(),
    race: kept?.race?.source === 'manual' ? kept.race : emptyRace(),
    leads: false, // one tab runs the race; another one open only looks
    rh: { state: 'off', text: '' },
    rhHeats: [],
    rec: kept?.rec ?? null, // { id, t0, own }: the recording going on; own: started for this race
    recFeeds: [], // the host's word on it
    recError: '',
    free: null,
    scene: 'break', // what the TV shows now
    standings: [],
    lan: { on: false, urls: [] },
    note: '', // the last thing that went wrong, for the panel
    now: Date.now(),
    ready: {}, // checked in, by seat
    hostUp: false,
    save, start, stop, reset, lap, undo, nextHeat, prevHeat, setHeats, selectHeat, record, stopRecord, setScene, replay, connectRh, disconnectRh,
    rhSave, rhDiscard, setSeat, setLan, tuneAll, chooseFeed, refreshStandings, destroy, update, bus,
  });

  const feeds = () => getFeeds().filter((f) => f.state === 'running');
  const slots = () => getFeeds().map((f) => f.slot).sort((a, b) => a - b);
  const heats = () => parseHeats(d.set.heatsText, getChannels());

  function save() { try { localStorage.setItem(KEY, JSON.stringify(d.set)); } catch {} update(); }
  function say(e) { d.note = e?.message ?? String(e); }

  // --- the race as it is now -----------------------------------------------------------------------------------
  function manualSeats() {
    const n = Math.max(4, d.set.seats.length);
    return Array.from({ length: n }, (_, i) => {
      const s = d.set.seats[i] ?? {};
      return { seat: i, name: s.name ?? '', full: '', pilotId: null, color: SEAT_COLORS[i % 8], mhz: s.mhz ?? null, kind: d.set.kind, slot: -1 };
    });
  }

  /** `status`: a race by hand goes to it; RotorHazard's own comes with its messages. */
  function update(status) {
    const before = d.race.status;
    let r;
    if (d.set.source === 'rh') {
      r = raceFromRh(rhLast, { clockOffset, kind: d.set.kind, endAt });
      if (r.status === DONE && !endAt) r.endAt = endAt = Date.now();
      if (r.status !== DONE) endAt = null;
      d.rhHeats = heatList(rhLast).map((h) => ({ id: h.id, title: h.displayname }));
    } else {
      const list = heats(), next = list[d.set.heatIndex + 1];
      r = { ...d.race, status: status ?? d.race.status, source: 'manual', heatId: null, round: 0, message: '', limitMs: d.set.limitS * 1000,
        title: list[d.set.heatIndex]?.title ?? 'Race', seats: manualSeats(), next: next ? { title: next.title, names: next.pilots.map((p) => p.name) } : null };
      r.board = boardOf(r.seats, r.laps);
    }
    r.seats = assignFeeds(r.seats, slots(), d.set.feedOf).map((s) => ({ ...s, ch: channelName(getChannels(), s.mhz) }));
    d.race = r;
    if (!d.leads) return;
    if (d.set.autoTune && (r.status === IDLE)) tuneAll(false);
    const step = recordingStep(before, r.status);
    if (step === 'start') {
      d.ready = {};
      if (d.set.autoRecord && !(resumed && d.rec)) record();
      resumed = false;
    }
    if (step === 'stop') stopSoon();
    publish();
    if (d.rec?.own) saveRace(d.rec.id);
  }

  const running = () => d.race.status === STAGING || d.race.status === RACING;
  function stopSoon() {
    if (!d.rec?.own || stopTimer) return;
    stopTimer = setTimeout(() => { stopTimer = 0; stopRecord(); }, TAIL_MS);
  }

  function publish() {
    if (!d.leads) return;
    try {
      localStorage.setItem(NOW, JSON.stringify({ at: Date.now(), race: d.set.source === 'manual' ? $state.snapshot(d.race) : null, rec: $state.snapshot(d.rec) }));
    } catch {}
    const scene = d.set.scene === 'auto' ? autoScene(d.race, Date.now()) : d.set.scene;
    if (scene !== d.scene) { d.scene = scene; if (scene === 'standings') refreshStandings(); }
    bus.pub('race', { ...$state.snapshot(d.race), sentAt: Date.now(), standings: $state.snapshot(d.standings).slice(0, 20) });
    bus.pub('event', { name: d.set.event, text: d.set.breakText, urls: $state.snapshot(d.lan.urls) });
    bus.pub('tv', { scene, layout: d.set.layout, osd: d.set.osd });
  }

  // --- tuning --------------------------------------------------------------------------------------------------
  function tuneAll(force = true) {
    const key = JSON.stringify(d.race.seats.map((s) => [s.slot, s.mhz, s.kind])) + feeds().map((f) => f.slot).join();
    if (!force && key === lastTuneKey) return; // (once per change: a feed tuned by hand afterwards stays)
    lastTuneKey = key;
    for (const s of d.race.seats) {
      const f = s.slot >= 0 && s.mhz ? feeds().find((x) => x.slot === s.slot) : null;
      if (f && !(f.watched && f.watched.kind === s.kind && Math.abs(f.watched.hz / 1e6 - s.mhz) < 1)) f.watch(s.mhz * 1e6, s.kind).catch(say);
    }
  }
  function chooseFeed(seat, slot) {
    const f = {};
    for (const [k, v] of Object.entries(d.set.feedOf)) if (v !== slot || slot < 0) f[k] = v; // a feed has one pilot
    f[seat] = slot;
    d.set.feedOf = f;
    save();
  }

  // --- recording -----------------------------------------------------------------------------------------------
  const raceOnDisk = () => { const { next, ...r } = $state.snapshot(d.race); return { ...r, event: d.set.event }; };

  async function record(own = true) {
    clearTimeout(stopTimer);
    stopTimer = 0;
    if (starting) return;
    starting = true;
    d.recError = '';
    try {
      if (d.rec) await stopRecord(); // the last race's, still in its last seconds
      const on = getFeeds().filter((f) => f.state === 'running' && f.watched);
      if (!on.length) throw new Error('Not recording: no feed is tuned to a channel.');
      const list = on.map((f) => ({ slot: f.slot, name: d.race.seats.find((s) => s.slot === f.slot)?.name
        || channelName(getChannels(), f.watched.hz / 1e6) }));
      const r = await recStart([d.race.title, d.race.round ? `R${d.race.round}` : ''].filter(Boolean).join(' '), list, d.set.quality, raceOnDisk());
      d.rec = { id: r.id, t0: r.t0, own };
      if (own) saveRace(r.id);
    } catch (e) { d.recError = e.message; } finally { starting = false; }
    pollRec();
  }

  async function stopRecord() {
    clearTimeout(stopTimer);
    stopTimer = 0;
    const rec = d.rec;
    if (!rec) return;
    d.rec = null;
    try {
      if (rec.own) await recSaveRace(rec.id, raceOnDisk());
      await recStop(rec.id);
      refreshStandings();
    } catch (e) { d.recError = e.message; }
    pollRec();
  }

  function saveRace(id) { // laps as they come, twice a second at most: a crash loses nothing
    if (saveTimer) return;
    saveTimer = setTimeout(() => { saveTimer = 0; if (d.rec?.id === id) recSaveRace(id, raceOnDisk()).catch(() => {}); }, 500);
  }

  async function pollRec() {
    try {
      const a = await recActive();
      d.hostUp = true;
      d.free = a.free;
      if (a.error) d.recError = a.error;
      // a race that ended while the page was away: its recording ends too
      if (d.rec?.own && !running() && (d.set.source === 'manual' || rhLast.race_status)) stopSoon();
      const mine = d.rec && a.active.find((x) => x.id === d.rec.id);
      if (d.rec && !mine && !starting) d.rec = null; // the host closed it (disk full)
      if (!d.rec && !starting && a.active.length) d.rec = { id: a.active[0].id, t0: a.active[0].t0, own: false }; // the page was loaded again
      d.recFeeds = (mine ?? a.active[0])?.feeds ?? [];
      const bad = d.recFeeds.find((f) => f.error);
      if (d.recFeeds.some((f) => f.parts?.length) && encoderSaid !== d.rec?.id) {
        encoderSaid = d.rec?.id;
        d.recError = 'The graphics chip\'s video encoder got stuck. Recording goes on with the processor instead; about a second may be missing.';
      }
      if (bad) d.recError = `Feed ${bad.slot + 1}: ${bad.error}`;
    } catch { d.hostUp = false; }
  }

  async function refreshStandings() {
    if (d.set.source === 'rh') {
      const s = rhStandings(rhLast, rhLast.current_heat?.heat_class);
      if (s.length) { d.standings = s; publish(); return; }
    }
    try {
      const today = new Date().toDateString();
      const list = await recList();
      d.standings = eventStandings(list.filter((x) => new Date(x.video.t0).toDateString() === today).map((x) => x.race));
      publish();
    } catch {}
  }

  // --- the race by hand ----------------------------------------------------------------------------------------
  function start() {
    if (d.set.source === 'rh') { rh('stage_race'); return; }
    if (d.race.status !== IDLE) return;
    const wait = d.set.countdownS * 1000;
    d.race.laps = [];
    d.race.startAt = Date.now() + wait;
    d.race.endAt = null;
    setStatus(wait > 0 ? STAGING : RACING);
    clearTimeout(goTimer);
    if (wait > 0) goTimer = setTimeout(() => setStatus(RACING), wait);
  }
  function setStatus(s) { update(s); }
  function stop() {
    if (d.set.source === 'rh') { rh('stop_race'); return; }
    clearTimeout(goTimer);
    if (d.race.status === STAGING) { d.race.startAt = null; setStatus(IDLE); return; }
    if (d.race.status !== RACING) return;
    d.race.endAt = Date.now();
    setStatus(DONE);
  }
  function reset() {
    if (d.set.source === 'rh' || d.race.status === RACING || d.race.status === STAGING) return;
    d.race = { ...emptyRace(), seats: d.race.seats };
    update();
  }
  function lap(seat) {
    if (d.set.source === 'rh' || d.race.status !== RACING || !d.race.seats[seat]?.name) return;
    const at = Date.now() - d.race.startAt;
    const l = d.race.laps[seat];
    if (l?.length && at - l[l.length - 1].at < 1500) return; // a key held down, a double tap
    d.race.laps = addLap(d.race.laps, seat, at, d.set.fromLine);
    update();
  }
  function undo(seat) {
    if (d.set.source === 'rh') return;
    d.race.laps = undoLap(d.race.laps, seat);
    update();
  }
  function loadHeat(i) {
    const h = heats()[i];
    if (!h) return;
    d.set.heatIndex = i;
    d.set.seats = h.pilots.map((p, k) => ({ name: p.name, mhz: p.mhz ?? d.set.seats[k]?.mhz ?? null }));
    d.ready = {};
    d.race = emptyRace();
    save();
  }
  const canMove = () => d.race.status === IDLE || d.race.status === DONE;
  function setHeats(text) { d.set.heatsText = text; if (canMove() && heats().length) loadHeat(Math.min(d.set.heatIndex, heats().length - 1)); else save(); }
  function selectHeat(i) {
    if (d.set.source === 'rh') { if (d.race.status === IDLE) rh('set_current_heat', { heat: i }); return; }
    if (canMove()) loadHeat(i);
  }
  function nextHeat() {
    if (d.set.source === 'rh') { if (d.race.next) selectHeat(d.race.next.id); } else if (heats()[d.set.heatIndex + 1]) selectHeat(d.set.heatIndex + 1);
    else reset();
  }
  function prevHeat() { if (d.set.source !== 'rh' && d.set.heatIndex > 0) selectHeat(d.set.heatIndex - 1); }
  function setSeat(i, part) {
    const s = manualSeats().map(({ name, mhz }) => ({ name, mhz }));
    s[i] = { ...s[i], ...part };
    d.set.seats = s;
    save();
  }

  // --- RotorHazard ---------------------------------------------------------------------------------------------
  function connectRh(pass) {
    d.note = '';
    save();
    bus.rhConnect(d.set.rhHost, d.set.rhPort, d.set.rhUser, pass);
  }
  function disconnectRh() { bus.rhClose(); }
  function rh(ev, data) {
    if (d.rh.state !== 'on') { d.note = 'Not connected to RotorHazard.'; return; }
    d.note = '';
    bus.rhEmit(data === undefined ? [ev] : [ev, data]);
  }
  function rhSave() { rh('save_laps'); }
  function rhDiscard() { rh('discard_laps'); }
  function askClock() {
    if (d.rh.state !== 'on') return;
    askedAt.set(++ackId, Date.now());
    bus.rhEmit(['get_server_time'], ackId);
  }
  bus.on('rh', (s) => {
    const was = d.rh.state;
    d.rh = s;
    if (s.state === 'on' && was !== 'on') {
      clockRtt = Infinity;
      clockOffset = null;
      askClock();
      bus.rhEmit(['load_data', { load_types: RH_TOPICS }]);
    }
  });
  bus.on('rh-ack', ({ id, data }) => {
    const sent = askedAt.get(id), t = data?.[0]?.server_time_s;
    askedAt.delete(id);
    if (sent == null || typeof t !== 'number') return;
    const now = Date.now(), rtt = now - sent;
    if (rtt > clockRtt + 5) return; // the quickest answer is the most exact one
    clockRtt = rtt;
    clockOffset = (sent + now) / 2 - t * 1000;
    if (d.set.source === 'rh') update();
  });
  bus.on('*', (data, topic) => {
    if (!topic.startsWith('rh:')) return;
    const ev = topic.slice(3);
    if (ev === 'priority_message') { if (d.set.source === 'rh' && data?.message) d.note = `RotorHazard: ${data.message}`; return; }
    if (ev === 'stop_timer' && !endAt) endAt = Date.now();
    if (!RH_TOPICS.includes(ev)) return;
    rhLast[ev] = data;
    if (d.set.source !== 'rh') return;
    update();
    if (ev === 'result_data') refreshStandings();
  });

  // --- the TV --------------------------------------------------------------------------------------------------
  function setScene(s) { d.set.scene = s; save(); if (s === 'standings') refreshStandings(); }
  /** The last seconds again, from the recording: every feed, or one. */
  function replay(seconds = 10, slot = -1, rate = 0.5) {
    if (!d.rec || !d.recFeeds.length) { d.note = 'A replay needs a recording going on.'; return; }
    const list = d.recFeeds.filter((f) => slot < 0 || f.slot === slot);
    const to = Date.now() - d.rec.t0 - 1200; // (the newest second is not in the file yet)
    if (to < 2000) { d.note = 'A replay needs a few seconds of recording.'; return; }
    bus.evt('replay', { n: ++replayN, id: d.rec.id, t0: d.rec.t0, feeds: $state.snapshot(list), from: Math.max(0, to - seconds * 1000), to, rate });
  }
  async function setLan(on) { try { d.lan = await lanSet(on); publish(); } catch (e) { say(e); } }

  const clock = setInterval(() => {
    d.now = Date.now();
    if (d.set.scene === 'auto' && autoScene(d.race, d.now) !== d.scene) publish();
  }, 200);
  const slow = setInterval(() => { pollRec(); askClock(); publish(); }, 2000);
  const unwatch = $effect.root(() => {
    $effect(() => { // adapters that come, go or start running: who watches whom may change
      getFeeds().map((f) => f.slot + f.state).join();
      getChannels().length;
      queueMicrotask(() => update());
    });
  });
  // (the lock goes with the tab: a page loaded again gets it back at once)
  let letGo = () => {};
  const lead = () => {
    d.leads = true;
    if (d.set.source === 'manual' && d.race.status === STAGING) goTimer = setTimeout(() => setStatus(RACING), Math.max(0, d.race.startAt - Date.now()));
    update();
  };
  if (navigator.locks) navigator.locks.request('open58-race', () => { lead(); return new Promise((r) => (letGo = r)); });
  else lead();
  pollRec();
  lanGet().then((l) => (d.lan = l)).catch(() => {});
  refreshStandings();

  function destroy() { letGo(); unwatch(); clearInterval(clock); clearInterval(slow); clearTimeout(stopTimer); clearTimeout(goTimer); bus.close(); }
  return d;
}
