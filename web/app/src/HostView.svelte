<script>
  import { onMount, onDestroy } from 'svelte';
  import FeedTile from './FeedTile.svelte';
  import ObsModal from './ObsModal.svelte';
  import SpectrumModal from './SpectrumModal.svelte';
  import RacePanel from './race/RacePanel.svelte';
  import Recordings from './race/Recordings.svelte';
  import { createDirector } from './lib/director.svelte.js';
  import { RACING } from './lib/race.js';
  import { createHostFeed } from './lib/hostFeed.svelte.js';
  import { bandGrid, hdzeroUses, channelLabel } from './lib/channels.js';
  import { ANALOG, HDZERO } from './lib/kinds.js';

  const MAX_FEEDS = 4;

  let adapters = $state([]);
  let channels = $state([]);
  let feeds = $state([]); // array of reactive hostFeed objects (1..4)
  let layout = $state('auto'); // 'auto' | 1 | 2 | 4
  let soloSlot = $state(-1); // >= 0 when one feed is expanded full-window
  let showStats = $state(false);
  let fs = $state(false);
  let headerHidden = $state(false);
  let tuningSlot = $state(-1); // >= 0 when Tune modal is open for that feed
  let tuneKind = $state(ANALOG);
  let customMhz = $state('');
  let pilotsOpen = $state(false);
  let obsOpen = $state(false);
  let obsInitialSlot = $state(null);
  let spectrumOpen = $state(false);
  let spectrumInitialSlot = $state(null);
  let obsOnly = $state(false);
  let busyRefresh = $state(false);
  let hostArch = $state('');
  let raceOpen = $state((() => { try { return localStorage.getItem('open58:race-open') !== '0'; } catch { return true; } })());
  let recOpen = $state(null); // null, or what to open: {} the list, { id, seat, t } a place in a recording

  const race = createDirector({ getFeeds: () => feeds, getChannels: () => channels });
  function toggleRace() {
    raceOpen = !raceOpen;
    try { localStorage.setItem('open58:race-open', raceOpen ? '1' : '0'); } catch {}
  }
  // A lap in the recording going on: from two seconds before the gate
  function reviewLap(seat, lap) {
    if (race.rec && race.race.startAt) recOpen = { id: race.rec.id, seat, t: Math.max(0, (race.race.startAt - race.rec.t0 + lap.at) / 1000 - 2) };
  }
  // On the second screen at once where the browser may place windows; else beside this one, to be dragged over
  async function openTv() {
    let at = 'width=1280,height=720';
    try {
      const all = window.getScreenDetails ? await window.getScreenDetails() : null;
      const tv = all?.screens.find((s) => s !== all.currentScreen);
      if (tv) at = `left=${tv.availLeft},top=${tv.availTop},width=${tv.availWidth},height=${tv.availHeight}`;
    } catch {}
    if (!window.open('./?tv=1', 'open58-tv', `popup,${at}`)) race.note = 'The browser blocked the TV window. Allow pop-ups for this page.';
  }

  const totalObsViewers = $derived(feeds.reduce((sum, f) => sum + (f.viewers ?? 0), 0));

  $effect(() => {
    const paused = obsOnly || recOpen != null; // (nothing behind the recordings needs drawing)
    for (const f of feeds) f.setPreviewPaused(paused);
  });

  const tuneFeed = $derived(tuningSlot >= 0 ? feeds.find((f) => f.slot === tuningSlot) ?? null : null);
  const bands = $derived(bandGrid(channels));
  const lowband = $derived(channels.filter((c) => c.name.startsWith('L')).sort((a, b) => a.mhz - b.mhz));

  // Aggregate pilots discovered across any feed (especially feed #1's "Scan Once")
  const allPilots = $derived.by(() => {
    const out = [];
    for (const f of feeds) {
      for (const p of f.pilots ?? []) {
        if (!out.some((x) => x.kind === p.kind && Math.abs(x.mhz - p.mhz) <= 4)) out.push(p);
      }
    }
    return out;
  });

  const gridCount = $derived.by(() => {
    if (soloSlot >= 0) return 1;
    if (layout !== 'auto') return layout;
    if (feeds.length <= 1) return 1;
    if (feeds.length === 2) return 2;
    return 4;
  });

  const visibleFeeds = $derived(
    soloSlot >= 0 ? feeds.filter((f) => f.slot === soloSlot) : feeds.slice(0, gridCount)
  );

  function keyOf(a) {
    return `${a.bus}:${a.port ?? ''}`;
  }

  async function refreshAdapters(autoAttach = true) {
    busyRefresh = true;
    try {
      const r = await fetch('./api/adapters', { cache: 'no-store' });
      if (!r.ok) return;
      adapters = await r.json();

      if (autoAttach) {
        const q = new URLSearchParams(location.search);
        const only = q.get('adapter'); // optional ?adapter=1:5.4 for single-window mode
        const list = only ? adapters.filter((a) => keyOf(a) === only || a.port === only) : adapters;

        for (const a of list) {
          if (feeds.length >= MAX_FEEDS) break;
          if (feeds.some((f) => f.bus === a.bus && f.port === (a.port ?? ''))) continue;
          const usedSlots = new Set(feeds.map((f) => f.slot));
          let slot = 0;
          while (usedSlots.has(slot)) slot++;
          const f = createHostFeed(a, slot);
          feeds = [...feeds, f];
          f.connect();
        }
      }
    } finally {
      busyRefresh = false;
    }
  }

  function removeFeed(slot) {
    const f = feeds.find((x) => x.slot === slot);
    if (f) f.destroy();
    feeds = feeds.filter((x) => x.slot !== slot);
    if (soloSlot === slot) soloSlot = -1;
    if (tuningSlot === slot) tuningSlot = -1;
  }

  function openTune(slot) {
    const f = feeds.find((x) => x.slot === slot);
    if (!f) return;
    tuneKind = f.watched?.kind ?? ANALOG;
    customMhz = f.watched ? String(Math.round(f.watched.hz / 1e6)) : '';
    tuningSlot = slot;
  }

  function tuneTo(mhz) {
    if (!tuneFeed) return;
    tuneFeed.watch(mhz * 1e6, tuneKind);
    tuningSlot = -1;
  }

  function submitCustomMhz() {
    const m = Number(customMhz);
    if (Number.isFinite(m) && m >= 5000 && m <= 6100) tuneTo(m);
  }

  function scanOnce() {
    const first = feeds.find((f) => f.state === 'running');
    if (!first) return;
    pilotsOpen = true;
    first.scan(3);
  }

  function assignPilot(pilot, slot) {
    const f = feeds.find((x) => x.slot === slot);
    if (!f || f.state !== 'running') return;
    f.watch(pilot.mhz * 1e6, pilot.kind);
  }

  function toggleFullscreen() {
    if (document.fullscreenElement) document.exitFullscreen();
    else document.documentElement.requestFullscreen();
  }

  function openObs(slot = null) {
    obsInitialSlot = slot;
    obsOpen = true;
  }

  function openSpectrum(slot = null) {
    if (!feeds.some((f) => f.state === 'running')) return;
    spectrumInitialSlot = slot;
    spectrumOpen = true;
  }

  function onKeydown(e) {
    if (recOpen || e.target?.closest?.('input, textarea, select') || e.ctrlKey || e.altKey || e.metaKey) return;
    const k = e.key.toLowerCase();
    // while a race by hand is on, the number keys are its laps
    if (race.set.source === 'manual' && race.race.status === RACING && /^[1-8]$/.test(k)) {
      if (!e.repeat) race.lap(Number(k) - 1);
      return;
    }
    if (k === 'escape') {
      if (spectrumOpen) spectrumOpen = false;
      else if (obsOpen) obsOpen = false;
      else if (tuningSlot >= 0) tuningSlot = -1;
      else if (pilotsOpen) pilotsOpen = false;
      else if (soloSlot >= 0) soloSlot = -1;
    } else if (k === 'a') {
      if (spectrumOpen) spectrumOpen = false;
      else openSpectrum(soloSlot >= 0 ? soloSlot : null);
    } else if (k === 'f') {
      toggleFullscreen();
    } else if (k === 's') {
      showStats = !showStats;
    } else if (k === 'r') {
      toggleRace();
    } else if (k === 'g') {
      soloSlot = -1;
    } else if (['1', '2', '3', '4'].includes(k)) {
      const idx = Number(k) - 1;
      const target = feeds.find((f) => f.slot === idx);
      if (target) soloSlot = soloSlot === idx ? -1 : idx;
    }
  }

  onMount(async () => {
    try {
      const r = await fetch('./api/info', { cache: 'no-store' });
      if (r.ok) {
        const info = await r.json();
        if (info?.arch) hostArch = info.arch;
      }
    } catch (e) {
      console.warn('kepyur: /api/info unavailable; the build type is not shown', e);
    }
    try {
      const r = await fetch('./api/channels', { cache: 'no-store' });
      if (r.ok) channels = await r.json();
    } catch {}
    await refreshAdapters(true);
  });

  onDestroy(() => {
    race.destroy();
    for (const f of feeds) f.destroy();
  });
</script>

<svelte:window onkeydown={onKeydown} />
<svelte:document onfullscreenchange={() => { fs = !!document.fullscreenElement; headerHidden = fs; }} />

<div class="shell" class:fs>
  {#if !headerHidden}
    <header class="topbar">
      <div class="brand">
        <span class="logo">Open58</span>
        <span class="host-pill">HOST{hostArch ? ` · ${hostArch}` : ''} · {feeds.length}/{MAX_FEEDS}</span>
      </div>

      <div class="controls">
        <div class="seg" role="group" aria-label="Grid layout">
          <button class:active={layout === 'auto' && soloSlot < 0} onclick={() => { layout = 'auto'; soloSlot = -1; }}>Auto</button>
          <button class:active={layout === 1 && soloSlot < 0} onclick={() => { layout = 1; soloSlot = -1; }}>1</button>
          <button class:active={layout === 2 && soloSlot < 0} onclick={() => { layout = 2; soloSlot = -1; }}>2</button>
          <button class:active={layout === 4 && soloSlot < 0} onclick={() => { layout = 4; soloSlot = -1; }}>4</button>
        </div>

        <button class="tbtn" onclick={scanOnce} disabled={!feeds.some((f) => f.state === 'running')}>
          Scan once
        </button>
        <button class="tbtn" class:active={spectrumOpen} onclick={() => openSpectrum(soloSlot >= 0 ? soloSlot : null)} disabled={!feeds.some((f) => f.state === 'running')} title="5.8 GHz RF Spectrum Analyzer (A)">
          Spectrum
        </button>
        <button class="tbtn" class:active={pilotsOpen} onclick={() => (pilotsOpen = !pilotsOpen)}>
          Pilots ({allPilots.length})
        </button>
        <button class="tbtn" class:active={showStats} onclick={() => (showStats = !showStats)} title="Toggle stats (S)">
          Stats
        </button>
        <button class="tbtn" class:active={raceOpen} onclick={toggleRace} title="Race panel (R)">
          {race.rec ? 'Race · recording' : 'Race'}
        </button>
        <button class="tbtn" onclick={() => (recOpen = {})}>Recordings</button>
        <button class="tbtn" class:active={obsOpen || totalObsViewers > 0} onclick={() => openObs(soloSlot >= 0 ? soloSlot : null)} title="Stream to OBS Browser Source">
          OBS{totalObsViewers > 0 ? ` (${totalObsViewers})` : ''}
        </button>
        <button class="tbtn" class:obs-only={obsOnly} onclick={() => (obsOnly = !obsOnly)} title="Pause video rendering in this tab to save CPU/GPU while OBS receives frames">
          {obsOnly ? 'OBS only: ON' : 'OBS only'}
        </button>
        <button class="tbtn" onclick={() => refreshAdapters(true)} disabled={busyRefresh}>
          {busyRefresh ? 'Refreshing…' : 'Refresh'}
        </button>
        <button class="tbtn" onclick={toggleFullscreen} title="Full screen (F)">
          {fs ? 'Exit FS' : 'Fullscreen'}
        </button>
      </div>
    </header>
  {:else}
    <button class="reveal-bar" onclick={() => (headerHidden = false)} title="Show toolbar">Menu</button>
  {/if}

  <div class="work">
  <main
    class="grid"
    class:g1={gridCount === 1}
    class:g2={gridCount === 2}
    class:g4={gridCount === 4}
  >
    {#if feeds.length === 0}
      <div class="empty">
        <h2>No supported adapters connected</h2>
        <p>Plug in 1 to 4 adapters with the WinUSB driver (Zadig), then click Refresh.</p>
        <button class="primary-btn" onclick={() => refreshAdapters(true)}>Refresh adapters</button>
      </div>
    {:else}
      {#each visibleFeeds as feed (feed.slot)}
        <FeedTile
          {feed}
          {channels}
          solo={soloSlot === feed.slot}
          {showStats}
          {obsOnly}
          ontune={() => openTune(feed.slot)}
          onresume={() => (obsOnly = false)}
          onsolo={() => (soloSlot = soloSlot === feed.slot ? -1 : feed.slot)}
          onremove={() => removeFeed(feed.slot)}
        />
      {/each}

      {#if soloSlot < 0 && visibleFeeds.length < gridCount}
        {#each Array(gridCount - visibleFeeds.length) as _, idx}
          <div class="empty-slot">
            <div class="empty-label">Feed #{visibleFeeds.length + idx + 1}</div>
            <div class="empty-sub">Plug in another adapter & click Refresh</div>
            <button class="tbtn" onclick={() => refreshAdapters(true)}>Refresh</button>
          </div>
        {/each}
      {/if}
    {/if}
  </main>
  {#if raceOpen && !headerHidden}
    <RacePanel d={race} {feeds} {channels} onopentv={openTv} onreview={reviewLap} onrecordings={() => (recOpen = {})} onclose={toggleRace} />
  {/if}
  </div>

  <!-- Pilots assignment drawer (Scan once, assign to any feed 1..4) -->
  {#if pilotsOpen}
    <aside class="drawer">
      <div class="drawer-head">
        <h3>Discovered Pilots</h3>
        <button class="tbtn" onclick={() => (pilotsOpen = false)}>Close</button>
      </div>
      {#if allPilots.length === 0}
        <p class="drawer-empty">No pilots found yet. Click <strong>Scan once</strong> to sweep analog & HDZero on Feed #1.</p>
      {:else}
        <div class="pilot-list">
          {#each allPilots as p}
            <div class="pilot-row">
              <div class="pilot-info">
                <span class="pilot-name">{channelLabel(p.name, p.mhz)}</span>
                <span class="pilot-meta">{p.kind === HDZERO ? 'HDZero' : 'Analog'} · {'●'.repeat(p.bars)}{'○'.repeat(4 - p.bars)}</span>
              </div>
              <div class="pilot-assign">
                {#each feeds as f}
                  <button
                    class="assign-btn"
                    disabled={f.state !== 'running'}
                    onclick={() => assignPilot(p, f.slot)}
                    title="Watch on Feed #{f.slot + 1}"
                  >
                    #{f.slot + 1}
                  </button>
                {/each}
              </div>
            </div>
          {/each}
        </div>
      {/if}
    </aside>
  {/if}

  <!-- Per-feed Tune modal -->
  {#if tuneFeed}
    <div class="modal-backdrop" onclick={() => (tuningSlot = -1)} role="presentation">
      <div class="modal" tabindex="-1" onclick={(e) => e.stopPropagation()} onkeydown={(e) => e.stopPropagation()} role="dialog" aria-label="Tune Feed {tuneFeed.slot + 1}">
        <div class="modal-head">
          <div>
            <h3>Tune Feed #{tuneFeed.slot + 1}</h3>
            <div class="modal-sub">bus {tuneFeed.bus}, port {tuneFeed.port || '-'} · {tuneFeed.model}</div>
          </div>
          <button class="tbtn" onclick={() => (tuningSlot = -1)}>Close</button>
        </div>

        <div class="tune-row">
          <div class="seg">
            <button class:active={tuneKind === ANALOG} onclick={() => (tuneKind = ANALOG)}>Analog</button>
            <button class:active={tuneKind === HDZERO} onclick={() => (tuneKind = HDZERO)}>HDZero</button>
          </div>

          <form class="mhz-form" onsubmit={(e) => { e.preventDefault(); submitCustomMhz(); }}>
            <input type="number" min="5000" max="6100" placeholder="MHz (e.g. 5769)" bind:value={customMhz} />
            <button class="tbtn" type="submit">Go</button>
          </form>
        </div>

        <div class="band-grid">
          {#each bands as [band, list]}
            <div class="band-row">
              <span class="band-label">{band}</span>
              {#each list as c}
                {@const ok = tuneKind === ANALOG || hdzeroUses(c.name)}
                <button
                  class="ch-cell"
                  class:current={tuneFeed.watched && Math.abs(tuneFeed.watched.hz / 1e6 - c.mhz) <= 1 && tuneFeed.watched.kind === tuneKind}
                  disabled={!ok}
                  onclick={() => tuneTo(c.mhz)}
                >
                  <span class="cn">{c.name}</span>
                  <span class="cm">{c.mhz}</span>
                </button>
              {/each}
            </div>
          {/each}
          {#if lowband.length}
            <div class="band-row">
              <span class="band-label">L</span>
              {#each lowband as c}
                <button
                  class="ch-cell"
                  class:current={tuneFeed.watched && Math.abs(tuneFeed.watched.hz / 1e6 - c.mhz) <= 1 && tuneFeed.watched.kind === tuneKind}
                  onclick={() => tuneTo(c.mhz)}
                >
                  <span class="cn">{c.name}</span>
                  <span class="cm">{c.mhz}</span>
                </button>
              {/each}
            </div>
          {/if}
        </div>

        <div class="modal-foot">
          <div class="opt">
            <span>Antennas:</span>
            <div class="seg">
              <button class:active={tuneFeed.diversity === 'one'} onclick={() => tuneFeed.setDiversity('one')}>1 (A)</button>
              <button class:active={tuneFeed.diversity === 'best'} onclick={() => tuneFeed.setDiversity('best')}>Best</button>
              <button class:active={tuneFeed.diversity === 'combine'} onclick={() => tuneFeed.setDiversity('combine')}>Combine</button>
            </div>
          </div>
          <label class="opt check">
            <input type="checkbox" checked={tuneFeed.comb} onchange={(e) => tuneFeed.setComb(e.currentTarget.checked)} />
            <span>NTSC Comb filter</span>
          </label>
          <label class="opt check">
            <input type="checkbox" checked={tuneFeed.smooth} onchange={(e) => tuneFeed.setSmooth(e.currentTarget.checked)} />
            <span>Smooth lines</span>
          </label>
          <label class="opt check">
            <input type="checkbox" checked={tuneFeed.hide} onchange={(e) => tuneFeed.setHide(e.currentTarget.checked)} />
            <span>HDZero: hide broken blocks</span>
          </label>
          <label class="opt check" title="Send video strips as they decode (~15 ms lower latency; fast motion may show a horizontal seam)">
            <input type="checkbox" checked={tuneFeed.lowLatency} onchange={(e) => tuneFeed.setLowLatency(e.currentTarget.checked)} />
            <span>Low latency (strips)</span>
          </label>
          <button class="tbtn" onclick={() => { tuneFeed.streamTest(1, 15); tuningSlot = -1; }}>
            40 MS/s test (15s)
          </button>
        </div>
      </div>
    </div>
  {/if}

  {#if obsOpen}
    <ObsModal {feeds} initialSlot={obsInitialSlot} onclose={() => (obsOpen = false)} />
  {/if}

  {#if recOpen}
    <Recordings open={recOpen.id ? recOpen : null} onclose={() => (recOpen = null)} />
  {/if}

  {#if spectrumOpen}
    <SpectrumModal {feeds} {channels} initialSlot={spectrumInitialSlot} onclose={() => (spectrumOpen = false)} />
  {/if}
</div>

<style>
  .shell { display: flex; flex-direction: column; width: 100vw; height: 100vh; background: var(--void); }
  .topbar {
    flex: 0 0 44px;
    display: flex; align-items: center; justify-content: space-between; gap: 12px;
    padding: 0 12px;
    background: var(--surface); border-bottom: 1px solid var(--row-line);
    z-index: 10;
  }
  .brand { display: flex; align-items: center; gap: 8px; }
  .logo { font-weight: 600; font-size: 15px; letter-spacing: 0.01em; }
  .host-pill {
    font-family: var(--mono); font-size: 11px; padding: 2px 7px; border-radius: 999px;
    background: rgb(92 200 255 / 14%); color: var(--accent); border: 1px solid rgb(92 200 255 / 35%);
  }
  .controls { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
  .seg { display: inline-flex; border: 1px solid var(--button-line); border-radius: 7px; overflow: hidden; }
  .seg button {
    padding: 4px 10px; font-size: 12px; background: var(--raised); border: none; color: var(--text2); cursor: pointer;
  }
  .seg button + button { border-left: 1px solid var(--row-line); }
  .seg button.active { background: var(--selected); color: var(--accent); font-weight: 600; }

  .tbtn {
    padding: 5px 10px; font-size: 12px; font-weight: 500;
    border-radius: 7px; background: var(--raised); border: 1px solid var(--button-line); color: var(--text);
    cursor: pointer;
  }
  .tbtn:hover:not(:disabled) { border-color: var(--text2); }
  .tbtn.active { background: var(--selected); border-color: var(--accent); color: var(--accent); }
  .tbtn.obs-only { background: rgb(62 214 134 / 16%); border-color: rgb(62 214 134 / 50%); color: #5ce89e; }
  .tbtn:disabled { opacity: 0.45; cursor: not-allowed; }

  .reveal-bar {
    position: fixed; top: 8px; left: 50%; transform: translateX(-50%); z-index: 20;
    padding: 4px 12px; font-size: 11px; border-radius: 999px;
    background: rgb(15 19 22 / 75%); border: 1px solid var(--line); color: var(--text2); cursor: pointer;
    opacity: 0.35; transition: opacity 200ms;
  }
  .reveal-bar:hover { opacity: 1; }

  .work { flex: 1; min-height: 0; display: flex; }
  .grid { flex: 1; min-width: 0; min-height: 0; display: grid; gap: 2px; background: var(--void); }
  .grid.g1 { grid-template-columns: 1fr; grid-template-rows: 1fr; }
  .grid.g2 { grid-template-columns: 1fr 1fr; grid-template-rows: 1fr; }
  .grid.g4 { grid-template-columns: 1fr 1fr; grid-template-rows: 1fr 1fr; }
  @media (max-aspect-ratio: 1/1) {
    .grid.g2 { grid-template-columns: 1fr; grid-template-rows: 1fr 1fr; }
  }

  .empty {
    grid-column: 1 / -1; grid-row: 1 / -1;
    display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 10px;
    text-align: center; color: var(--text2);
  }
  .empty h2 { margin: 0; font-size: 18px; color: var(--text); }
  .empty p { margin: 0; font-size: 13px; }
  .primary-btn {
    margin-top: 6px; padding: 8px 16px; border-radius: 8px; border: none;
    background: var(--accent); color: var(--on-accent); font-weight: 600; cursor: pointer;
  }

  .empty-slot {
    display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 8px;
    border: 1px dashed var(--row-line); background: #050709; color: var(--text3);
  }
  .empty-label { font-family: var(--mono); font-size: 13px; color: var(--text2); }
  .empty-sub { font-size: 12px; }

  .drawer {
    position: fixed; top: 52px; right: 12px; bottom: 12px; width: 340px; max-width: calc(100vw - 24px);
    background: var(--surface); border: 1px solid var(--line); border-radius: 12px;
    padding: 12px; display: flex; flex-direction: column; gap: 10px; z-index: 30;
    box-shadow: 0 12px 36px rgb(0 0 0 / 60%);
  }
  .drawer-head { display: flex; align-items: center; justify-content: space-between; }
  .drawer-head h3 { margin: 0; font-size: 14px; }
  .drawer-empty { font-size: 12px; color: var(--text2); margin: 4px 0; }
  .pilot-list { display: flex; flex-direction: column; gap: 6px; overflow: auto; }
  .pilot-row {
    display: flex; align-items: center; justify-content: space-between; gap: 8px;
    padding: 8px 10px; border-radius: 8px; background: var(--raised); border: 1px solid var(--row-line);
  }
  .pilot-info { display: flex; flex-direction: column; gap: 2px; }
  .pilot-name { font-family: var(--mono); font-size: 12px; font-weight: 600; }
  .pilot-meta { font-size: 11px; color: var(--text2); }
  .pilot-assign { display: flex; gap: 4px; }
  .assign-btn {
    font-family: var(--mono); font-size: 11px; padding: 4px 7px; border-radius: 6px;
    background: var(--selected); border: 1px solid rgb(92 200 255 / 45%); color: var(--accent); cursor: pointer;
  }
  .assign-btn:hover:not(:disabled) { background: var(--accent); color: var(--on-accent); }
  .assign-btn:disabled { opacity: 0.4; cursor: not-allowed; }

  .modal-backdrop {
    position: fixed; inset: 0; background: rgb(0 0 0 / 70%); z-index: 40;
    display: grid; place-items: center; padding: 16px;
  }
  .modal {
    width: 680px; max-width: 100%; max-height: 90vh; overflow: auto;
    background: var(--surface); border: 1px solid var(--line); border-radius: 14px;
    padding: 16px; display: flex; flex-direction: column; gap: 14px;
  }
  .modal-head { display: flex; align-items: flex-start; justify-content: space-between; gap: 12px; }
  .modal-head h3 { margin: 0; font-size: 16px; }
  .modal-sub { font-family: var(--mono); font-size: 11px; color: var(--text3); margin-top: 2px; }

  .tune-row { display: flex; align-items: center; justify-content: space-between; gap: 12px; flex-wrap: wrap; }
  .mhz-form { display: flex; gap: 6px; }
  .mhz-form input {
    width: 150px; padding: 5px 8px; border-radius: 7px;
    background: var(--card-ground); border: 1px solid var(--button-line); color: var(--text);
    font-family: var(--mono); font-size: 12px;
  }

  .band-grid { display: flex; flex-direction: column; gap: 6px; }
  .band-row { display: grid; grid-template-columns: 22px repeat(8, 1fr); gap: 5px; align-items: center; }
  .band-label { font-family: var(--mono); font-size: 12px; font-weight: 600; color: var(--text3); text-align: center; }
  .ch-cell {
    display: flex; flex-direction: column; align-items: center; padding: 6px 2px;
    border-radius: 7px; background: var(--raised); border: 1px solid var(--row-line); cursor: pointer;
  }
  .ch-cell:hover:not(:disabled) { border-color: var(--accent); background: var(--selected); }
  .ch-cell.current { border-color: var(--accent); background: var(--selected); }
  .ch-cell:disabled { opacity: 0.25; cursor: not-allowed; }
  .cn { font-family: var(--mono); font-size: 12px; font-weight: 600; color: var(--text); }
  .cm { font-family: var(--mono); font-size: 10px; color: var(--text3); }

  .modal-foot {
    display: flex; align-items: center; justify-content: space-between; gap: 12px; flex-wrap: wrap;
    padding-top: 8px; border-top: 1px solid var(--row-line);
  }
  .opt { display: flex; align-items: center; gap: 8px; font-size: 12px; color: var(--text2); }
  .opt.check { cursor: pointer; }
</style>
