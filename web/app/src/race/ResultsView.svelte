<script>
  // Results on a phone: read only, over the event's Wi-Fi.
  import { onMount, onDestroy } from 'svelte';
  import { createBus } from '../lib/bus.js';
  import { emptyRace, raceClock, fmtLap, raceTitle, IDLE, STAGING, RACING, DONE } from '../lib/race.js';

  let race = $state.raw(emptyRace()), event = $state.raw({ name: 'Open58' });
  let up = $state(false), got = $state(false), off = $state(0), now = $state(Date.now()), timer;
  const rows = $derived(race.board.map((b) => ({ ...b, s: race.seats[b.seat] })).filter((b) => b.s?.name));
  const says = { [IDLE]: 'Next up', [STAGING]: 'Starting', [RACING]: 'Racing', [DONE]: 'Finished' };

  const bus = createBus();
  bus.onState((s) => (up = s));
  bus.on('event', (e) => (event = e));
  bus.on('race', (r) => { off = Date.now() - r.sentAt; race = r; got = true; }); // the phone's clock is not the laptop's
  onMount(() => {
    document.title = 'Results';
    document.documentElement.style.overflow = document.body.style.overflow = 'auto';
    timer = setInterval(() => (now = Date.now()), 250);
  });
  onDestroy(() => { clearInterval(timer); bus.close(); });
</script>

<main>
  <header><h1>{event.name}</h1>{#if !up}<p class="lost">Connecting…</p>{/if}</header>
  {#if got}
    <section>
      <div class="top"><div><p>{says[race.status]}</p><h2>{raceTitle(race)}</h2></div><div class="time">{raceClock(race, now - off)}</div></div>
      <ul>{#each rows as r (r.seat)}
        <li style:--seat={r.s.color}><b>{race.status === IDLE ? '' : (r.pos ?? '-')}</b><span class="n">{r.s.name}</span>
          {#if race.status !== IDLE}<span class="l">{r.laps} {r.laps === 1 ? 'lap' : 'laps'}</span><span class="t">{fmtLap(r.best)}</span>{/if}</li>
      {:else}<li class="none">No pilots yet</li>{/each}</ul>
      {#if race.next?.names.length}<p class="next">Then {race.next.title}: {race.next.names.join(', ')}</p>{/if}
    </section>
    {#if race.standings?.length}
      <section><h2>Best laps today</h2>
        <ul>{#each race.standings as r, i}<li style:--seat={r.color ?? 'transparent'}><b>{r.pos ?? i + 1}</b><span class="n">{r.name}</span><span class="t">{fmtLap(r.best)}</span></li>{/each}</ul></section>
    {/if}
  {/if}
</main>

<style>
  main { max-width: 560px; margin: 0 auto; padding: 20px 16px 60px; }
  h1 { margin: 0 0 20px; font-size: 24px; font-weight: 600; }
  h2 { margin: 0; font-size: 19px; font-weight: 600; }
  .lost { color: var(--caution); margin: -12px 0 16px; font-size: 14px; }
  section { margin-bottom: 36px; }
  .top { display: flex; justify-content: space-between; align-items: flex-end; margin-bottom: 10px; }
  .top p { margin: 0; color: var(--text2); font-size: 14px; }
  .time { font: 500 38px/1 var(--mono); letter-spacing: -0.03em; }
  ul { list-style: none; margin: 8px 0 0; padding: 0; }
  li { display: flex; align-items: center; gap: 12px; min-height: 50px; border-bottom: 1px solid var(--row-line); border-left: 4px solid var(--seat, transparent); padding-left: 12px; font-size: 16px; }
  li b { min-width: 16px; }
  li b:empty { display: none; }
  .n { flex: 1; font-weight: 600; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .l { color: var(--text2); font-size: 14px; }
  .t { font-family: var(--mono); font-size: 15px; min-width: 62px; text-align: right; }
  .none, .next { color: var(--text2); font-size: 14px; }
</style>
