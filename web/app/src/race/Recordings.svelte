<script>
  // The recordings on disk: the list, and one of them open: every pilot side by side, in step, with the laps to jump to.
  import { onMount, onDestroy, tick } from 'svelte';
  import RecTile from './RecTile.svelte';
  import { createPlayer } from '../lib/player.svelte.js';
  import { recList, recDelete, recReveal, recSaveRace, recUrl, fmtBytes } from '../lib/recApi.js';
  import { fmtLap, lapMarkers, SEAT_COLORS } from '../lib/race.js';
  import { makeClip, download } from '../lib/clip.js';

  let { open = null, onclose = () => {} } = $props(); // open: { id, seat, t } to go to at once

  let list = $state.raw([]), loaded = $state(false), error = $state('');
  let cur = $state.raw(null), player = $state.raw(null);
  let solo = $state(-1), osd = $state(true);
  let inS = $state(null), outS = $state(null);
  let making = $state(null); // the clip being made: its AbortController
  let asking = $state(false), title = $state(''), editing = $state(false);
  let grid = $state();

  const race = $derived(cur?.race ?? null);
  const feeds = $derived((cur?.video.feeds ?? []).filter((f) => f.frames > 0 || !cur.video.complete));
  const shown = $derived(solo >= 0 ? feeds.filter((f) => f.slot === solo) : feeds);
  const marks = $derived(cur ? lapMarkers(race, cur.video.t0) : []);
  const seatOf = (f) => race?.seats?.find((s) => s.slot === f.slot) ?? null;
  const seats = $derived((race?.seats ?? []).filter((s) => s.name && race.laps?.[s.seat]?.length));
  const startS = $derived(race?.startAt ? (race.startAt - cur.video.t0) / 1000 : null);

  const nameOf = (r) => [r.race?.title || 'Recording', r.race?.round ? `round ${r.race.round}` : ''].filter(Boolean).join(' · ');
  const when = (r) => new Date(r.video.t0).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  const day = (r) => new Date(r.video.t0).toLocaleDateString([], { weekday: 'long', day: 'numeric', month: 'long' });
  const length = (r) => Math.max(0, ...r.video.feeds.map((f) => f.dur_ms));
  const mmss = (s) => `${Math.floor(s / 60)}:${(s % 60).toFixed(2).padStart(5, '0')}`;
  const days = $derived.by(() => {
    const out = [];
    for (const r of list) { const d = day(r); if (out.at(-1)?.d !== d) out.push({ d, items: [] }); out.at(-1).items.push(r); }
    return out;
  });

  async function load() {
    try { list = await recList(); error = ''; } catch (e) { error = e.message; }
    loaded = true;
  }
  async function pick(r, at = null, seat = null) {
    making?.abort();
    player?.destroy();
    cur = null; player = null; solo = -1; inS = outS = null; asking = false; editing = false;
    await tick();
    player = createPlayer();
    cur = r;
    title = nameOf(r);
    if (seat != null) { const s = r.race?.seats?.find((x) => x.seat === seat); if (s && r.video.feeds.some((f) => f.slot === s.slot)) solo = s.slot; }
    player.seek(at ?? Math.max(0, r.race?.startAt ? (r.race.startAt - r.video.t0) / 1000 - 1 : 0));
  }
  const goLap = (m) => { player.seek(Math.max(0, m.t / 1000 - 2)); player.play(); }; // two seconds before the gate

  async function rename() {
    editing = false;
    const next = { ...(cur.race ?? {}), title: title.trim() || 'Recording', round: 0 };
    try { await recSaveRace(cur.id, next); cur = { ...cur, race: next }; await load(); } catch (e) { error = e.message; }
  }
  async function remove() {
    asking = false;
    const id = cur.id;
    player?.destroy();
    cur = null; player = null;
    await new Promise((r) => setTimeout(r, 300)); // the player lets go of the files
    try { await recDelete(id); } catch (e) { error = e.message; }
    await load();
  }
  async function clip() {
    const from = inS ?? player.t, to = outS ?? Math.min(player.dur, from + 15);
    if (to - from < 0.5) { error = 'The clip ends before it starts. Set its start and end again.'; return; }
    error = '';
    making = new AbortController();
    try {
      const { blob, ext } = await makeClip({ player, tiles: [...grid.querySelectorAll('.tile')], race, t0: cur.video.t0, from, to, signal: making.signal });
      download(blob, `${cur.id}_clip.${ext}`);
    } catch (e) { if (e.message !== 'stopped') error = e.message; }
    making = null;
  }

  function key(e) {
    if (e.target.closest?.('input, textarea')) return;
    const k = e.key.toLowerCase();
    if (k === 'escape') { e.stopPropagation(); if (cur) back(); else onclose(); return; }
    if (!player || making) return;
    const acts = { ' ': () => player.toggle(), arrowleft: () => player.seek(player.t - (e.shiftKey ? 1 : 5)), arrowright: () => player.seek(player.t + (e.shiftKey ? 1 : 5)),
      ',': () => player.step(-1), '.': () => player.step(1), i: () => (inS = player.t), o: () => (outS = player.t) };
    if (acts[k]) { e.preventDefault(); acts[k](); }
  }
  function back() { making?.abort(); player?.destroy(); player = null; cur = null; load(); }

  onMount(async () => {
    await load();
    if (open) { const r = list.find((x) => x.id === open.id); if (r) pick(r, open.t, open.seat); }
  });
  onDestroy(() => { making?.abort(); player?.destroy(); });
</script>

<svelte:window onkeydowncapture={key} />

<section class="page" aria-label="Recordings">
  <header>
    {#if cur}
      <button class="b" onclick={back}>All recordings</button>
      {#if editing}
        <form onsubmit={(e) => { e.preventDefault(); rename(); }}><!-- svelte-ignore a11y_autofocus -->
          <input class="title" bind:value={title} maxlength="60" autofocus onblur={rename} aria-label="Title" /></form>
      {:else}
        <h2>{nameOf(cur)}</h2><button class="b quiet" onclick={() => (editing = true)}>Rename</button>
      {/if}
      <span class="spacer"></span>
      <button class="b quiet" onclick={() => recReveal(cur.id).catch((e) => (error = e.message))}>Open folder</button>
      {#if asking}
        <span class="ask">Move it to the Recycle Bin?</span>
        <button class="b danger" onclick={remove}>Delete</button><button class="b" onclick={() => (asking = false)}>Keep</button>
      {:else}
        <button class="b quiet" onclick={() => (asking = true)}>Delete</button>
      {/if}
    {:else}
      <h2>Recordings</h2>
      <span class="spacer"></span>
      <button class="b quiet" onclick={() => recReveal().catch((e) => (error = 'No recordings folder yet: it is made with the first one.'))}>Open folder</button>
    {/if}
    <button class="b" onclick={onclose}>Back to live</button>
  </header>
  {#if error}<p class="error" role="alert">{error}</p>{/if}

  {#if cur && player}
    <div class="open">
      <div class="grid n{shown.length}" bind:this={grid}>
        {#each shown as f (f.slot)}
          <RecTile id={cur.id} feed={f} {player} growing={!cur.video.complete} showOsd={osd} color={seatOf(f)?.color ?? SEAT_COLORS[f.slot % 8]} name={seatOf(f)?.name || f.name}
            ondblclick={() => (solo = solo >= 0 ? -1 : f.slot)} />
        {:else}
          <p class="none">No picture was received while this was recorded.</p>
        {/each}
      </div>

      {#if seats.length}
        <aside class="laps">
          {#each seats as s}
            <div class="who" style:--seat={s.color}>
              <h3>{s.name}</h3>
              {#each marks.filter((m) => m.seat === s.seat) as m}
                <button class="lap" class:best={m.n > 0 && m.ms === Math.min(...marks.filter((x) => x.seat === s.seat && x.n > 0).map((x) => x.ms))} onclick={() => goLap(m)}>
                  <span>{m.n ? `Lap ${m.n}` : 'Start gate'}</span><span class="t">{fmtLap(m.ms)}</span>
                </button>
              {/each}
            </div>
          {/each}
        </aside>
      {/if}
    </div>

    <div class="bar">
      <div class="track">
        <input type="range" min="0" max={player.dur || 1} step="0.01" value={player.t} oninput={(e) => player.seek(Number(e.currentTarget.value))} aria-label="Position" disabled={!!making} />
        {#if player.dur}
          {#if startS != null}<i class="go" style:left="{(startS / player.dur) * 100}%" title="Race start"></i>{/if}
          {#each marks as m}<i style:left="{(m.t / 1000 / player.dur) * 100}%" style:background={race.seats[m.seat]?.color}></i>{/each}
          {#if inS != null}<b class="range" style:left="{(inS / player.dur) * 100}%" style:width="{(Math.max(0, (outS ?? player.dur) - inS) / player.dur) * 100}%"></b>{/if}
        {/if}
      </div>
      <div class="row">
        <button class="b main" onclick={player.toggle} disabled={!!making}>{player.playing ? 'Pause' : 'Play'}</button>
        <button class="b" onclick={() => player.seek(player.t - 10)} disabled={!!making}>Back 10 s</button>
        <button class="b" onclick={() => player.step(-1)} title="One frame back (,)" disabled={!!making}>Frame −</button>
        <button class="b" onclick={() => player.step(1)} title="One frame on (.)" disabled={!!making}>Frame +</button>
        <div class="seg" role="group" aria-label="Speed">
          {#each [0.1, 0.25, 0.5, 1, 2] as r}<button class:on={player.rate === r} onclick={() => player.setRate(r)} disabled={!!making}>{r}×</button>{/each}
        </div>
        <span class="time">{mmss(player.t)} / {mmss(player.dur)}</span>
        <span class="spacer"></span>
        <label class="check"><input type="checkbox" bind:checked={osd} /> OSD</label>
        {#if making}
          <span class="ask">Making the clip…</span><button class="b" onclick={() => making.abort()}>Stop</button>
        {:else}
          <button class="b" onclick={() => (inS = player.t)} title="Clip start (I)">{inS == null ? 'Clip start' : `From ${mmss(inS)}`}</button>
          <button class="b" onclick={() => (outS = player.t)} title="Clip end (O)">{outS == null ? 'Clip end' : `To ${mmss(outS)}`}</button>
          <button class="b" onclick={clip}>Save clip</button>
        {/if}
      </div>
    </div>
  {:else}
    <div class="list">
      {#each days as d}
        <h3 class="day">{d.d}</h3>
        {#each d.items as r (r.id)}
          <button class="item" onclick={() => pick(r)}>
            <span class="at">{when(r)}</span>
            <span class="nm">{nameOf(r)}{#if !r.video.complete}<em>not closed properly, still plays</em>{/if}</span>
            <span class="pilots">{#each r.video.feeds as f}{@const s = r.race?.seats?.find((x) => x.slot === f.slot)}<span style:--seat={s?.color ?? SEAT_COLORS[f.slot % 8]}>{s?.name || f.name || `Feed ${f.slot + 1}`}</span>{/each}</span>
            <span class="len">{mmss(length(r) / 1000).split('.')[0]}</span><span class="size">{fmtBytes(r.bytes)}</span>
          </button>
        {/each}
      {:else}
        {#if loaded && !error}<div class="none"><p>No recordings yet.</p><p>Press Record in the Race panel, or let a race start it.</p></div>{/if}
      {/each}
    </div>
  {/if}
</section>

<style>
  .page { position: fixed; inset: 0; z-index: 50; display: flex; flex-direction: column; background: var(--card-ground); }
  header { display: flex; align-items: center; gap: 8px; padding: 10px 16px; background: var(--surface); border-bottom: 1px solid var(--row-line); }
  h2 { margin: 0 4px; font-size: 17px; font-weight: 600; }
  .spacer { flex: 1; }
  .b { padding: 7px 12px; border-radius: 7px; border: 1px solid var(--button-line); background: var(--raised); color: var(--text); font-size: 13px; cursor: pointer; white-space: nowrap; }
  .b:hover:not(:disabled) { border-color: var(--text2); }
  .b:disabled { opacity: 0.45; cursor: default; }
  .b.quiet { background: none; border-color: transparent; color: var(--text2); }
  .b.main { background: var(--text); color: var(--on-light); border-color: var(--text); font-weight: 600; min-width: 74px; }
  .b.danger { border-color: var(--critical); color: var(--critical); }
  .b:focus-visible, .item:focus-visible, .lap:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
  .title { font: 600 17px var(--sans); color: var(--text); background: var(--card-ground); border: 1px solid var(--button-line); border-radius: 7px; padding: 5px 9px; width: 300px; }
  .ask { font-size: 13px; color: var(--caution); }
  .error { margin: 0; padding: 9px 20px; background: #2a1512; color: #ffb3a8; font-size: 13px; }

  .list { flex: 1; overflow: auto; padding: 8px 16px 40px; width: 100%; max-width: 1100px; margin: 0 auto; }
  .day { margin: 24px 12px 6px; font-size: 13px; font-weight: 500; color: var(--text2); }
  .item { display: grid; grid-template-columns: 74px minmax(160px, 1fr) minmax(200px, 1.4fr) 56px 76px; gap: 14px; align-items: center; width: 100%; text-align: left;
    padding: 13px 12px; background: none; border: 0; border-bottom: 1px solid var(--row-line); cursor: pointer; }
  .item:hover { background: var(--surface); }
  .at, .len, .size { font: 400 13px var(--mono); color: var(--text2); }
  .len, .size { text-align: right; }
  .nm { font-weight: 600; font-size: 15px; }
  .nm em { display: block; font: 400 12px var(--sans); color: var(--caution); }
  .pilots { display: flex; flex-wrap: wrap; gap: 4px 12px; font-size: 13px; color: var(--text2); }
  .pilots span { border-left: 3px solid var(--seat); padding-left: 6px; }
  .none { margin: auto; text-align: center; color: var(--text2); font-size: 14px; padding: 60px 0; }
  .none p { margin: 4px; }

  .open { flex: 1; min-height: 0; display: flex; }
  .grid { flex: 1; min-width: 0; display: grid; gap: 2px; background: #000; }
  .grid.n2 { grid-template-columns: 1fr 1fr; }
  .grid.n3, .grid.n4 { grid-template-columns: 1fr 1fr; grid-template-rows: 1fr 1fr; }
  .laps { width: 230px; overflow: auto; padding: 12px; background: var(--surface); border-left: 1px solid var(--row-line); }
  .who { margin-bottom: 18px; border-left: 3px solid var(--seat); padding-left: 9px; }
  .who h3 { margin: 0 0 4px; font-size: 14px; }
  .lap { display: flex; justify-content: space-between; width: 100%; padding: 5px 7px; border: 0; border-radius: 5px; background: none; font-size: 13px; color: var(--text2); cursor: pointer; }
  .lap:hover { background: var(--raised); color: var(--text); }
  .lap .t { font-family: var(--mono); color: var(--text); }
  .lap.best .t { color: #5ce89e; }

  .bar { padding: 10px 16px 14px; background: var(--surface); border-top: 1px solid var(--row-line); }
  .track { position: relative; height: 28px; }
  .track input { position: absolute; inset: 0; width: 100%; margin: 0; accent-color: var(--accent); cursor: pointer; }
  .track i { position: absolute; top: 20px; width: 3px; height: 8px; margin-left: -1px; border-radius: 1px; pointer-events: none; }
  .track i.go { background: var(--text); height: 10px; }
  .track .range { position: absolute; top: 0; height: 4px; background: var(--caution); pointer-events: none; }
  .row { display: flex; align-items: center; gap: 8px; margin-top: 8px; flex-wrap: wrap; }
  .time { font: 500 13px var(--mono); color: var(--text2); margin-left: 6px; }
  .seg { display: inline-flex; border: 1px solid var(--button-line); border-radius: 7px; overflow: hidden; }
  .seg button { padding: 7px 9px; border: 0; background: var(--raised); color: var(--text2); font-size: 12px; cursor: pointer; }
  .seg button.on { background: var(--selected); color: var(--accent); }
  .check { display: inline-flex; align-items: center; gap: 6px; font-size: 13px; color: var(--text2); cursor: pointer; }
  @media (max-width: 900px) { .item { grid-template-columns: 60px 1fr 50px; } .item .pilots, .item .size { display: none; } .laps { display: none; } }
</style>
