<script>
  // The TV: full-screen scenes drawn from what the laptop's race panel publishes. Sizes in vh, read from across a room.
  import { onMount, onDestroy } from 'svelte';
  import ObsTile from '../ObsTile.svelte';
  import RecTile from './RecTile.svelte';
  import { createObsViewer } from '../lib/obsViewer.svelte.js';
  import { createPlayer } from '../lib/player.svelte.js';
  import { createBus } from '../lib/bus.js';
  import { emptyRace, raceClock, fmtLap, raceTitle, STAGING, RACING, DONE } from '../lib/race.js';

  let race = $state.raw(emptyRace()), tv = $state.raw({ scene: 'break', osd: true }), event = $state.raw({ name: '', text: '', urls: [] });
  let now = $state(Date.now()), standings = $state.raw([]);
  let viewers = $state.raw([]); // [{ slot, v }]
  let again = $state.raw(null), player = $state.raw(null); // the replay
  let idle = $state(false), idleTimer = 0;

  const pilots = $derived(race.seats.filter((s) => s.name));
  const tiles = $derived(pilots.filter((s) => s.slot >= 0).slice(0, 4));
  const slots = $derived(tiles.map((s) => s.slot).join());
  const rows = $derived(race.board.map((b) => ({ ...b, s: race.seats[b.seat] })).filter((b) => b.s?.name));
  const of = (s) => race.board.find((b) => b.seat === s.seat);
  const live = $derived(tv.scene === 'live');
  const count = $derived(race.status === STAGING && race.startAt ? Math.ceil((race.startAt - now) / 1000) : 0);

  // the feeds are only received while they are shown
  $effect(() => {
    const want = live ? slots.split(',').filter(Boolean).map(Number) : [];
    const have = viewers;
    const next = want.map((slot) => have.find((x) => x.slot === slot) ?? { slot, v: null });
    for (const x of have) if (!want.includes(x.slot)) x.v.destroy();
    for (const x of next) if (!x.v) { x.v = createObsViewer({ slot: x.slot }); x.v.connect(); }
    if (next.length !== have.length || next.some((x, i) => x !== have[i])) viewers = next;
  });

  const bus = createBus();
  bus.on('race', (r) => {
    if (again && r.status === STAGING && race.status !== STAGING) endReplay(); // the next race goes first
    race = r;
    standings = r.standings ?? [];
  });
  bus.on('tv', (t) => (tv = t));
  bus.on('event', (e) => (event = e));
  bus.on('replay', (r) => {
    player?.destroy();
    const p = createPlayer();
    player = p; again = r;
    // the tiles come up first; then all of them from the same moment
    let tries = 0;
    const go = () => {
      if (player !== p) return;
      const all = [...document.querySelectorAll('.tile video')];
      if ((all.length === r.feeds.length && all.every((v) => v.readyState >= 1)) || ++tries > 40) { if (p.dur) p.playRange(r.from / 1000, Math.min(r.to / 1000, p.dur - 0.1), r.rate, endReplay); else endReplay(); }
      else setTimeout(go, 100);
    };
    setTimeout(go, 150);
  });
  function endReplay() { player?.destroy(); player = null; again = null; }

  function key(e) { if (e.key.toLowerCase() === 'f') full(); else if (e.key === 'Escape' && again) endReplay(); }
  const full = () => (document.fullscreenElement ? document.exitFullscreen() : document.documentElement.requestFullscreen());
  function wake() { idle = false; clearTimeout(idleTimer); idleTimer = setTimeout(() => (idle = true), 3000); }

  let timer, lock;
  onMount(() => {
    document.title = 'Open58 TV';
    timer = setInterval(() => (now = Date.now()), 100);
    navigator.wakeLock?.request('screen').then((l) => (lock = l)).catch(() => {});
    wake();
  });
  onDestroy(() => { clearInterval(timer); lock?.release?.(); for (const x of viewers) x.v.destroy(); player?.destroy(); bus.close(); });
</script>

<svelte:window onkeydown={key} onpointermove={wake} ondblclick={full} />

<main class:idle>
  {#if again && player}
    <div class="grid n{again.feeds.length}">
      {#each again.feeds as f (again.n + ':' + f.slot)}
        {@const s = race.seats.find((x) => x.slot === f.slot)}
        <RecTile id={again.id} feed={f} {player} growing showOsd={tv.osd} big color={s?.color} name={s?.name || f.name} />
      {/each}
    </div>
    <div class="tag">Replay{again.rate !== 1 ? `, ${again.rate}× speed` : ''}</div>

  {:else if live}
    <div class="grid n{viewers.length}">
      {#each viewers as x (x.slot)}
        {@const s = race.seats.find((p) => p.slot === x.slot)}
        <div class="cell">
          <ObsTile viewer={x.v} showOsd={tv.osd} />
          {#if s?.name}
            {@const b = of(s)}
            <div class="plate" style:--seat={s.color}>
              {#if b?.pos && race.status !== STAGING}<span class="pos">{b.pos}</span>{/if}
              <span class="nm">{s.name}</span>
              {#if race.status === RACING || race.status === DONE}
                <span class="lp">{b?.laps ?? 0} {b?.laps === 1 ? 'lap' : 'laps'}</span>{#if b?.last}<span class="lt">{fmtLap(b.last)}</span>{/if}
              {/if}
            </div>
          {/if}
        </div>
      {:else}
        <div class="cell none">No feed is on the air</div>
      {/each}
    </div>
    <div class="clock"><span class="ttl">{raceTitle(race)}</span><span class="tm" class:late={raceClock(race, now)[0] === '+'}>{raceClock(race, now)}</span></div>
    {#if race.status === STAGING}<div class="count">{count > 0 ? count : 'Get ready'}</div>{/if}

  {:else if tv.scene === 'next'}
    <section>
      <p class="over">Next up</p>
      <h1>{raceTitle(race)}</h1>
      <ol class="line">{#each pilots as s}<li style:--seat={s.color}><span>{s.name}</span>{#if s.ch}<small>{s.ch}</small>{/if}</li>{/each}</ol>
      {#if race.next?.names.length}<p class="after">Then {race.next.title}: {race.next.names.join(', ')}</p>{/if}
    </section>

  {:else if tv.scene === 'results'}
    <section>
      <p class="over">Results</p>
      <h1>{raceTitle(race)}</h1>
      <table><thead><tr><th></th><th></th><th>Laps</th><th>Time</th><th>Best lap</th></tr></thead>
        <tbody>{#each rows as r}<tr class:first={r.pos === 1}><td class="p">{r.pos ?? '-'}</td><td class="n" style:--seat={r.s.color}>{r.s.name}</td><td>{r.laps}</td><td>{fmtLap(r.total)}</td><td>{fmtLap(r.best)}</td></tr>{/each}</tbody></table>
      {#if race.next?.names.length}<p class="after">Next: {race.next.title}, {race.next.names.join(', ')}</p>{/if}
    </section>

  {:else if tv.scene === 'standings'}
    <section>
      <p class="over">Standings</p>
      <h1>{event.name}</h1>
      <table><thead><tr><th></th><th></th><th>Best lap</th><th>Most laps</th></tr></thead>
        <tbody>{#each standings.slice(0, 10) as r, i}<tr class:first={i === 0}><td class="p">{r.pos ?? i + 1}</td><td class="n" style:--seat={r.color ?? 'transparent'}>{r.name}</td><td>{fmtLap(r.best)}</td><td>{r.laps}</td></tr>
        {:else}<tr><td colspan="4" class="nothing">No finished races yet</td></tr>{/each}</tbody></table>
    </section>

  {:else}
    <section class="break">
      <h1>{event.name || 'Open58'}</h1>
      <p class="text">{event.text}</p>
      {#if event.urls?.length}<p class="after">Results on your phone: {event.urls[0].replace('http://', '')}</p>{/if}
    </section>
  {/if}
  {#if !idle}<button class="fs" onclick={full}>Full screen (F)</button>{/if}
</main>

<style>
  main { position: fixed; inset: 0; background: #07090b; color: var(--text); overflow: hidden; }
  main.idle { cursor: none; }
  .grid { position: absolute; inset: 0; display: grid; gap: 0.4vh; background: #000; }
  .grid.n2 { grid-template-columns: 1fr 1fr; }
  .grid.n3, .grid.n4 { grid-template-columns: 1fr 1fr; grid-template-rows: 1fr 1fr; }
  .cell { position: relative; min-width: 0; min-height: 0; background: #000; }
  .cell.none { display: grid; place-items: center; font-size: 3vh; color: var(--text2); }
  .plate { position: absolute; left: 1.6vh; bottom: 1.6vh; display: flex; align-items: center; height: 5.4vh; background: rgb(6 9 12 / 88%); border-left: 0.8vh solid var(--seat); font-size: 2.6vh; }
  .plate span { padding: 0 1.4vh; }
  .plate .pos { font-weight: 600; font-size: 3.6vh; padding-right: 0; }
  .plate .nm { font-weight: 600; max-width: 34vh; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .plate .lp { color: var(--text2); padding-left: 0; white-space: nowrap; }
  .plate .lt { font-family: var(--mono); padding-left: 0; }
  .clock { position: absolute; top: 0; left: 50%; transform: translateX(-50%); display: flex; align-items: center; gap: 2vh; padding: 0.8vh 2.4vh 1vh; background: rgb(6 9 12 / 90%); border-radius: 0 0 1vh 1vh; }
  .clock .ttl { font-size: 2.2vh; color: var(--text2); white-space: nowrap; }
  .clock .tm { font: 500 4.6vh/1 var(--mono); letter-spacing: -0.03em; }
  .clock .tm.late { color: var(--caution); }
  .count { position: absolute; inset: 0; display: grid; place-items: center; font: 600 22vh var(--sans); text-shadow: 0 0 4vh #000; pointer-events: none; }
  .tag { position: absolute; top: 2.4vh; left: 2.4vh; padding: 0.8vh 2vh; background: var(--caution); color: #1c1200; font-size: 2.8vh; font-weight: 600; border-radius: 0.5vh; }

  section { position: absolute; inset: 0; padding: 8vh 9vw; display: flex; flex-direction: column; justify-content: center; }
  .over { margin: 0; font-size: 3.4vh; color: var(--text2); }
  h1 { margin: 0 0 4vh; font-size: 8.4vh; line-height: 1.05; font-weight: 600; letter-spacing: -0.02em; text-wrap: balance; }
  .line { list-style: none; margin: 0; padding: 0; display: grid; grid-template-columns: repeat(2, 1fr); gap: 2.4vh 5vw; }
  .line li { display: flex; align-items: baseline; justify-content: space-between; gap: 2vh; border-left: 1.1vh solid var(--seat); padding: 0.6vh 0 0.6vh 2.4vh; font-size: 5.6vh; font-weight: 600; }
  .line span { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .line small { font: 500 4vh var(--mono); color: var(--text2); }
  .after { margin: 6vh 0 0; font-size: 3vh; color: var(--text2); }
  table { border-collapse: collapse; width: 100%; font-size: 4.2vh; }
  th { text-align: right; font-size: 2.4vh; font-weight: 400; color: var(--text2); padding: 0 2vh 1vh; }
  td { padding: 1.3vh 2vh; text-align: right; font-family: var(--mono); border-top: 1px solid var(--line); }
  td.p { width: 9vh; font-family: var(--sans); font-weight: 600; text-align: left; }
  td.n { font-family: var(--sans); font-weight: 600; text-align: left; box-shadow: inset 0.9vh 0 0 -0.1vh var(--seat); padding-left: 2.6vh; }
  tr.first td { font-size: 5.4vh; }
  .nothing { text-align: left; font-family: var(--sans); color: var(--text2); }
  .break { align-items: flex-start; }
  .break h1 { font-size: 13vh; margin-bottom: 3vh; }
  .text { margin: 0; font-size: 5vh; color: var(--text2); }
  .fs { position: absolute; right: 2vh; top: 2vh; padding: 8px 14px; border-radius: 7px; border: 1px solid var(--button-line); background: rgb(6 9 12 / 85%); font-size: 13px; cursor: pointer; }
</style>
