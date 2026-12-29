<script>
  import { onMount, onDestroy } from 'svelte';
  import FeedTile from './FeedTile.svelte';
  import ObsModal from './ObsModal.svelte';
  import SpectrumModal from './SpectrumModal.svelte';
  import HostSettings from './HostSettings.svelte';
  import { createHostFeed } from './lib/hostFeed.svelte.js';
  import { loadSetup, saveAntennasForAll } from './lib/antennaPref.js';
  import { antennasFor, dualTooFar, fillScreens, isDual, loadDual, loadDecoder, loadFpsPref, loadUsbPref, maxFps, saveDual, saveDecoder, newerDecoder, saveFpsPref, saveUsbPref, showsPilot, usbChoice } from './lib/setup.js';
  import { bandGrid, hdzeroUses, channelLabel } from './lib/channels.js';
  import { ANALOG, HDZERO } from './lib/kinds.js';

  const MAX_FEEDS = 9; // (what one PC decodes is fewer: docs/WINDOWS-PERFORMANCE.md)

  let adapters = $state([]);
  let channels = $state([]);
  let feeds = $state([]); // array of reactive hostFeed objects (1..MAX_FEEDS)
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
  let hostGpu = $state('');

  // One choice for all feeds; Automatic follows the number of adapters. A feed's own (Tune) goes before it.
  const cores = navigator.hardwareConcurrency || 8;
  let settingsOpen = $state(false);
  let setup = $state(loadSetup());
  let usbPref = $state(loadUsbPref());
  let fpsPref = $state(loadFpsPref());
  let decoder = $state(loadDecoder());
  $effect(() => {
    const all = antennasFor(setup, feeds.length, cores);
    for (const f of feeds) {
      f.setDiversity(f.ownAntennas || all).catch(() => {});
      f.setLight(usbChoice(usbPref, f, feeds)).catch(() => {});
      f.setMaxFps(maxFps(fpsPref, feeds.length, soloSlot === f.slot, !!hostGpu)).catch(() => {});
      f.setNewer(newerDecoder(decoder, f.slot)).catch(() => {});
    }
  });
  function chooseSetup(id) {
    saveAntennasForAll(id);
    for (const f of feeds) f.ownAntennas = '';
    setup = id;
  }
  function chooseUsb(v) {
    saveUsbPref(v);
    usbPref = v;
  }
  // The MT7921AU's dual mode: its feeds go, and it comes back as two (or one)
  let dual = $state(loadDual());
  let dualBusy = $state(false);
  async function chooseDual(on) {
    if (dualBusy) return;
    dualBusy = true;
    saveDual(on);
    dual = on;
    try {
      for (const f of feeds.filter((f) => /mt7921/i.test(f.model))) removeFeed(f.slot);
      await new Promise((r) => setTimeout(r, 1500)); // (the app lets go of the adapter)
      await refreshAdapters(true);
    } finally {
      dualBusy = false;
    }
  }
  function chooseFps(v) {
    saveFpsPref(v);
    fpsPref = v;
  }
  function chooseDecoder(v) {
    saveDecoder(v);
    decoder = v;
  }
  function resetSettings() {
    chooseSetup('auto');
    chooseFps('auto');
    chooseDecoder('fpvdroid');
    if (feeds.some(isDual)) chooseDual(false);
    chooseUsb('auto');
    for (const f of feeds) { f.setComb(true); f.setSmooth(true); f.setHide(false); f.setLowLatency(false); }
    showStats = false;
    obsOnly = false;
  }

  const totalObsViewers = $derived(feeds.reduce((sum, f) => sum + (f.viewers ?? 0), 0));

  $effect(() => {
    const paused = obsOnly;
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

  const visibleFeeds = $derived(soloSlot >= 0 ? feeds.filter((f) => f.slot === soloSlot) : feeds);
  // The grid fits the feeds: 1, 2 side by side, 2 x 2, 3 x 2, 3 x 3
  const cols = $derived(Math.ceil(Math.sqrt(visibleFeeds.length || 1)));
  const rows = $derived(Math.ceil((visibleFeeds.length || 1) / cols));

  function keyOf(a) {
    return `${a.bus}:${a.port ?? ''}`;
  }

  async function refreshAdapters(autoAttach = true) {
    busyRefresh = true;
    try {
      const r = await fetch(`./api/adapters${dual === null ? '' : `?dual=${dual ? 1 : 0}`}`, { cache: 'no-store' });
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
    const ready = feeds.filter((f) => f.state === 'running');
    const first = ready.find((f) => !isDual(f)) ?? ready[0]; // (a dual feed's scan pauses its other half)
    if (!first) return;
    pilotsOpen = true;
    first.scan(3);
  }

  function assignPilot(pilot, slot) {
    const f = feeds.find((x) => x.slot === slot);
    if (!f || f.state !== 'running') return;
    f.watch(pilot.mhz * 1e6, pilot.kind);
  }
  function showAll() {
    for (const { slot, pilot } of fillScreens(feeds.filter((f) => f.state === 'running'), allPilots)) assignPilot(pilot, slot);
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
    if (e.target?.closest?.('input, textarea')) return;
    const k = e.key.toLowerCase();
    if (k === 'escape') {
      if (settingsOpen) settingsOpen = false;
      else if (spectrumOpen) spectrumOpen = false;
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
    } else if (k === 'g') {
      soloSlot = -1;
    } else if (/^[1-9]$/.test(k)) {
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
        if (info?.gpu) hostGpu = info.gpu;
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
        <span class="host-pill" title={[hostArch ? `Build: ${hostArch}` : '', hostGpu ? `GPU: ${hostGpu}` : ''].filter(Boolean).join(' · ')}>{feeds.length} screen{feeds.length === 1 ? '' : 's'}</span>
        {#if hostGpu}<span class="host-pill" title={`NVIDIA CUDA: ${hostGpu}`}>CUDA</span>{/if}
      </div>

      <div class="controls">
        <button class="tbtn" onclick={scanOnce} disabled={!feeds.some((f) => f.state === 'running')}>
          Scan
        </button>
        <button class="tbtn" class:active={spectrumOpen} onclick={() => openSpectrum(soloSlot >= 0 ? soloSlot : null)} disabled={!feeds.some((f) => f.state === 'running')} title="5.8 GHz RF Spectrum Analyzer (A)">
          Spectrum
        </button>
        {#if allPilots.length || pilotsOpen}
          <button class="tbtn" class:active={pilotsOpen} onclick={() => (pilotsOpen = !pilotsOpen)}>
            Pilots found ({allPilots.length})
          </button>
        {/if}
        <button class="tbtn" class:active={settingsOpen} onclick={() => (settingsOpen = true)}>Settings</button>
        <button class="tbtn" onclick={toggleFullscreen} title="Full screen (F)">
          {fs ? 'Exit full screen' : 'Full screen'}
        </button>
      </div>
    </header>
  {:else}
    <button class="reveal-bar" onclick={() => (headerHidden = false)} title="Show toolbar">Menu</button>
  {/if}

  <main class="grid" class:pair={visibleFeeds.length === 2} style:--cols={cols} style:--rows={rows}>
    {#if feeds.length === 0}
      <div class="empty">
        <h2>No supported adapters connected</h2>
        <p>Plug in your adapters, then press Refresh. New adapter? Give it the WinUSB driver once with Zadig.</p>
        <button class="primary-btn" onclick={() => refreshAdapters(true)}>Refresh adapters</button>
      </div>
    {:else}
      {#each visibleFeeds as feed (feed.slot)}
        <FeedTile
          {feed}
          {channels}
          tooFar={dualTooFar(feed, feeds)}
          solo={soloSlot === feed.slot}
          {showStats}
          {obsOnly}
          ontune={() => openTune(feed.slot)}
          onresume={() => (obsOnly = false)}
          onsolo={() => (soloSlot = soloSlot === feed.slot ? -1 : feed.slot)}
          onremove={() => removeFeed(feed.slot)}
        />
      {/each}
    {/if}
  </main>

  <!-- Pilots assignment drawer (a scan's, each to a screen) -->
  {#if pilotsOpen}
    <aside class="drawer">
      <div class="drawer-head">
        <h3>Pilots found</h3>
        <button class="tbtn" onclick={() => (pilotsOpen = false)}>Close</button>
      </div>
      {#if allPilots.length === 0}
        <p class="drawer-empty">{#if feeds.some((f) => f.status?.mode === 'scan')}Looking for pilots…{:else}No pilots found. Is a video transmitter on? Press <strong>Scan</strong> to look again.{/if}</p>
      {:else}
        {#if feeds.length > 1}
          <button class="show-all" onclick={showAll}>Show all</button>
          <p class="drawer-empty">Puts a pilot on each screen, the strongest first. Or choose the screen yourself:</p>
        {/if}
        <div class="pilot-list">
          {#each allPilots as p}
            <div class="pilot-row">
              <div class="pilot-info">
                <span class="pilot-name">{channelLabel(p.name, p.mhz)}</span>
                <span class="pilot-meta">{p.kind === HDZERO ? 'HDZero' : 'Analog'} · {'●'.repeat(p.bars)}{'○'.repeat(4 - p.bars)}</span>
              </div>
              <div class="pilot-assign">
                {#if feeds.length > 2}<span class="on-screen">Screen</span>{/if}
                {#each feeds as f}
                  {@const on = showsPilot(f, p)}
                  <button
                    class="assign-btn"
                    class:on
                    aria-pressed={on}
                    disabled={f.state !== 'running'}
                    onclick={() => assignPilot(p, f.slot)}
                    title={on ? `On screen ${f.slot + 1} now` : `Show on screen ${f.slot + 1}`}
                  >
                    {feeds.length === 1 ? (on ? 'Watching' : 'Watch') : feeds.length === 2 ? `Screen ${f.slot + 1}` : f.slot + 1}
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
      <div class="modal" tabindex="-1" onclick={(e) => e.stopPropagation()} onkeydown={(e) => e.stopPropagation()} role="dialog" aria-label="Tune screen {tuneFeed.slot + 1}">
        <div class="modal-head">
          <div>
            <h3>{feeds.length > 1 ? `Tune screen ${tuneFeed.slot + 1}` : 'Tune'}</h3>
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

        <details class="own">
          <summary>Only for this screen</summary>
          <div class="modal-foot">
            <div class="opt">
              <span>Antennas</span>
              <div class="seg">
                <button class:active={!tuneFeed.ownAntennas} onclick={() => tuneFeed.setOwnAntennas('')}>As Settings</button>
                <button class:active={tuneFeed.ownAntennas === 'one'} onclick={() => tuneFeed.setOwnAntennas('one')}>One</button>
                <button class:active={tuneFeed.ownAntennas === 'best'} onclick={() => tuneFeed.setOwnAntennas('best')}>Better one</button>
                <button class:active={tuneFeed.ownAntennas === 'combine'} onclick={() => tuneFeed.setOwnAntennas('combine')}>Both</button>
              </div>
            </div>
            <button class="tbtn" title="Streams at full speed for 15 seconds and shows what was lost" onclick={() => { tuneFeed.streamTest(1, 15); tuningSlot = -1; }}>
              Test the USB link (15 s)
            </button>
          </div>
        </details>
      </div>
    </div>
  {/if}

  {#if settingsOpen}
    <HostSettings {feeds} {setup} {cores} {usbPref} {fpsPref} onfps={chooseFps} {decoder} ondecoder={chooseDecoder} {dualBusy} dualWanted={!!dual} ondual={chooseDual} bind:showStats bind:obsOnly busy={busyRefresh}
      onsetup={chooseSetup} onusb={chooseUsb} onreset={resetSettings} onrefresh={() => refreshAdapters(true)} viewers={totalObsViewers}
      onobs={() => { settingsOpen = false; openObs(soloSlot >= 0 ? soloSlot : null); }} onclose={() => (settingsOpen = false)} />
  {/if}

  {#if obsOpen}
    <ObsModal {feeds} initialSlot={obsInitialSlot} onclose={() => (obsOpen = false)} />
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
  .tbtn:disabled { opacity: 0.45; cursor: not-allowed; }

  .reveal-bar {
    position: fixed; top: 8px; left: 50%; transform: translateX(-50%); z-index: 20;
    padding: 4px 12px; font-size: 11px; border-radius: 999px;
    background: rgb(15 19 22 / 75%); border: 1px solid var(--line); color: var(--text2); cursor: pointer;
    opacity: 0.35; transition: opacity 200ms;
  }
  .reveal-bar:hover { opacity: 1; }

  .grid { flex: 1; min-height: 0; display: grid; gap: 2px; background: var(--void);
    grid-template-columns: repeat(var(--cols), minmax(0, 1fr)); grid-template-rows: repeat(var(--rows), minmax(0, 1fr)); }
  @media (max-aspect-ratio: 1/1) {
    .grid.pair { --cols: 1 !important; --rows: 2 !important; }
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
  .pilot-assign { display: flex; flex-wrap: wrap; justify-content: flex-end; gap: 4px; }
  .assign-btn {
    font-family: var(--mono); font-size: 11px; padding: 4px 7px; border-radius: 6px;
    background: var(--selected); border: 1px solid rgb(92 200 255 / 45%); color: var(--accent); cursor: pointer;
  }
  .assign-btn.on { background: var(--accent); color: var(--on-accent); }
  .on-screen { font-size: 11px; color: var(--text2); align-self: center; }
  .show-all { padding: 9px 12px; border-radius: 8px; border: 0; background: var(--accent); color: var(--on-accent); font-size: 13px; font-weight: 600; cursor: pointer; }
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
  .own summary { cursor: pointer; font-size: 12px; color: var(--text2); }
  .own .modal-foot { margin-top: 10px; }
</style>
