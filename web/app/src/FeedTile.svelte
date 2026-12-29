<script>
  import { onMount } from 'svelte';
  import OsdView from './stage/OsdView.svelte';
  import { HDZERO } from './lib/kinds.js';
  import { nearestChannel } from './lib/channels.js';

  let {
    feed,
    channels = [],
    solo = false,
    showStats = false,
    obsOnly = false,
    tooFar = false, // dual mode: the other half's channel is out of reach
    ontune = () => {},
    onresume = () => {},
    onsolo = () => {},
    onremove = () => {},
  } = $props();

  let canvas;
  let w = $state(0), h = $state(0);

  const pw = $derived(Math.min(w, h * feed.aspect));
  const ph = $derived(pw / feed.aspect);

  const rs = $derived(feed.status);
  const watchInfo = $derived(rs?.watch ?? null);
  const locked = $derived(rs?.mode === 'watch' && watchInfo?.locked === true);
  const scanning = $derived(rs?.mode === 'scan');
  const testing = $derived(rs?.mode === 'test');
  const analyzing = $derived(rs?.mode === 'spectrum');
  const bars = $derived(watchInfo?.bars ?? 0);
  const isHdz = $derived((feed.watched?.kind ?? watchInfo?.kind) === HDZERO);

  const channelText = $derived.by(() => {
    const hz = feed.watched?.hz ?? (watchInfo?.mhz ? watchInfo.mhz * 1e6 : 0);
    if (!hz) return 'Idle';
    const mhz = Math.round(hz / 1e6);
    const ch = nearestChannel(channels, mhz);
    return ch ? `${ch.name} · ${mhz}` : `${mhz} MHz`;
  });

  onMount(() => {
    feed.attachCanvas(canvas);
    return () => feed.attachCanvas(null);
  });
</script>

<div
  class="tile"
  class:locked
  class:error={feed.state === 'error'}
  bind:clientWidth={w}
  bind:clientHeight={h}
  ondblclick={onsolo}
  role="region"
  aria-label="Screen {feed.slot + 1}"
>
  <canvas
    bind:this={canvas}
    width="720"
    height="484"
    class="video"
    class:dim={!locked}
    class:paused={obsOnly}
    style:width="{pw}px"
    style:height="{ph}px"
  ></canvas>

  {#if !obsOnly && feed.osdVisible && feed.osd}
    <div class="osd-wrap">
      <OsdView osd={feed.osd} width={w} height={h} pictureHeight={ph} />
    </div>
  {/if}

  <!-- Top overlay bar -->
  <div class="hud-top" class:quiet={locked}>
    <div class="hud-left">
      <span class="slot-badge">{feed.slot + 1}</span>
      <span class="port-tag">bus {feed.bus}:{feed.port || '-'}</span>
      {#if feed.state === 'running'}
        <span class="ch-tag">{channelText}</span>
        {#if feed.watched}
          <span class="sys-pill" class:hdz={isHdz}>{isHdz ? 'HDZ' : 'ANA'}</span>
        {/if}
        {#if feed.lowLatency}
          <span class="ll-pill" title="Low latency strip mode active">LL</span>
        {/if}
        {#if locked}
          <span class="bars" aria-label="Signal {bars} of 4">
            {#each [1, 2, 3, 4] as b}
              <i class="bar" class:on={b <= bars} style:height="{4 + b * 2.5}px"></i>
            {/each}
          </span>
          <span class="fps">{Math.round(watchInfo?.fps ?? feed.paintedFps)} fps</span>
        {/if}
        {#if feed.viewers > 0}
          <span class="obs-live" title="{feed.viewers} OBS viewer{feed.viewers === 1 ? '' : 's'} connected">
            OBS · {feed.viewers}
          </span>
        {/if}
      {/if}
    </div>
    <div class="hud-right">
      {#if feed.state === 'running'}
        {#if scanning}
          <button class="chip warn" onclick={() => feed.stopScan()}>Stop scan</button>
        {:else}
          <button class="chip" onclick={() => feed.scan(3)}>Scan</button>
        {/if}
        <button class="chip accent" onclick={ontune}>Tune</button>
      {:else if feed.state === 'error' || feed.state === 'closed'}
        <button class="chip accent" onclick={() => feed.connect()}>Reconnect</button>
      {/if}
      <button class="chip" onclick={onsolo} title={solo ? 'Back to grid (Esc)' : 'Show only this screen (double-click)'}>
        {solo ? 'Grid' : 'Solo'}
      </button>
      <button class="chip icon" onclick={onremove} title="Take this screen away">×</button>
    </div>
  </div>

  <!-- Center state messages -->
  {#if feed.state === 'connecting' || feed.state === 'opening'}
    <div class="center-card">
      <div class="spinner"></div>
      <div class="title">{feed.state === 'connecting' ? 'Connecting…' : 'Bringing up adapter…'}</div>
      <div class="sub">bus {feed.bus}, port {feed.port || '-'} · {feed.model}</div>
    </div>
  {:else if feed.state === 'error'}
    <div class="center-card err">
      <div class="title">Adapter error</div>
      <div class="sub">{feed.error}</div>
      <button class="btn" onclick={() => feed.connect()}>Retry</button>
    </div>
  {:else if feed.state === 'running' && scanning}
    <div class="center-card">
      <div class="spinner"></div>
      <div class="title">Scanning… ({rs?.scanStep ?? 0}/{rs?.scanSteps ?? 0})</div>
      <div class="sub">{feed.pilots.length} pilot{feed.pilots.length === 1 ? '' : 's'} found so far</div>
      <button class="btn" onclick={() => feed.stopScan()}>Stop & Watch</button>
    </div>
  {:else if feed.state === 'running' && analyzing}
    <div class="center-card subtle">
      <div class="title">Spectrum Analyzer active</div>
      <div class="sub">Sweeping 5.8 GHz on screen {feed.slot + 1}</div>
    </div>
  {:else if feed.state === 'running' && testing}
    <div class="center-card">
      <div class="title">Stream test</div>
      <div class="sub mono">{feed.testLine ?? 'Starting…'}</div>
    </div>
  {:else if feed.state === 'running' && obsOnly}
    <div class="center-card subtle">
      <div class="title">OBS only · preview paused</div>
      <div class="sub">
        {channelText} · {feed.viewers > 0 ? `${feed.viewers} OBS viewer${feed.viewers === 1 ? '' : 's'} live` : 'Waiting for OBS viewer'}
      </div>
      <div class="actions">
        <button class="btn primary" onclick={onresume}>Resume preview</button>
        <button class="btn" onclick={ontune}>Tune</button>
      </div>
    </div>
  {:else if feed.state === 'running' && !locked}
    <div class="center-card subtle">
      <div class="title">{feed.watched ? `Waiting for signal on ${channelText}` : 'Ready'}</div>
      <div class="sub">
        {tooFar ? 'Dual mode: the two channels must be 34 to 46 MHz apart, such as R1 and R2' : feed.watched ? (isHdz ? 'HDZero' : 'Analog') : `USB ${feed.usb} · ${feed.mac || feed.id}`}
      </div>
      <div class="actions">
        <button class="btn primary" onclick={ontune}>Tune channel</button>
        <button class="btn" onclick={() => feed.scan(3)}>Scan</button>
      </div>
    </div>
  {/if}

  <!-- Bottom-left technical stats (S key) -->
  {#if showStats && feed.raw}
    <div class="stats">
      <span>USB {feed.usb}</span>
      {#if feed.mac}<span>{feed.mac}</span>{/if}
      <span>paint {feed.paintedFps} fps</span>
      {#if feed.raw.hdz_decoder}<span>{feed.raw.hdz_decoder === 'fpvdroid' ? 'fpvDROID decoder' : 'Open58 decoder'}</span>{/if}
      {#if watchInfo?.latencyMs}<span>lat {watchInfo.latencyMs.toFixed(1)} ms</span>{/if}
      <span>drop {feed.raw.dropped ?? 0}</span>
      <span>rst {feed.raw.restarts ?? 0}</span>
      <span>dsp {Math.round((feed.raw.dsp_load ?? 0) * 100)}%</span>
    </div>
  {/if}
</div>

<style>
  .tile {
    position: relative;
    width: 100%;
    height: 100%;
    background: var(--void);
    border: 1px solid var(--row-line);
    overflow: hidden;
    display: grid;
    place-items: center;
    user-select: none;
  }
  .tile.locked { border-color: #1c2730; }
  .tile.error { border-color: color-mix(in srgb, var(--critical) 60%, transparent); }

  .video { display: block; background: var(--void); }
  .video.dim { opacity: 0.25; }
  .video.paused { opacity: 0; }
  .osd-wrap { position: absolute; inset: 0; pointer-events: none; }

  .hud-top {
    position: absolute;
    top: 0; left: 0; right: 0;
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 8px;
    padding: 8px 10px;
    background: linear-gradient(to bottom, rgb(0 0 0 / 78%), rgb(0 0 0 / 0%));
    z-index: 4;
    transition: opacity 200ms;
  }
  .hud-top.quiet { opacity: 0.65; }
  .tile:hover .hud-top.quiet { opacity: 1; }

  .hud-left, .hud-right { display: flex; align-items: center; gap: 6px; min-width: 0; }
  .slot-badge {
    font-family: var(--mono); font-size: 11px; font-weight: 600;
    padding: 2px 6px; border-radius: 5px;
    background: var(--raised); border: 1px solid var(--line); color: var(--accent);
  }
  .port-tag { font-family: var(--mono); font-size: 11px; color: var(--text3); }
  .ch-tag { font-family: var(--mono); font-size: 12px; font-weight: 600; color: var(--text); white-space: nowrap; }
  .sys-pill {
    font-family: var(--mono); font-size: 10px; font-weight: 600;
    padding: 1px 5px; border-radius: 4px;
    background: rgb(92 200 255 / 16%); color: var(--accent); border: 1px solid rgb(92 200 255 / 35%);
  }
  .sys-pill.hdz {
    background: rgb(185 166 255 / 18%); color: var(--hdzero); border-color: rgb(185 166 255 / 40%);
  }
  .ll-pill {
    font-family: var(--mono); font-size: 10px; font-weight: 600;
    padding: 1px 5px; border-radius: 4px;
    background: rgb(255 181 71 / 16%); color: var(--caution); border: 1px solid rgb(255 181 71 / 40%);
  }
  .bars { display: inline-flex; align-items: flex-end; gap: 2px; height: 14px; padding: 0 2px; }
  .bar { width: 3px; border-radius: 1px; background: var(--bar-off); display: block; }
  .bar.on { background: var(--accent); }
  .fps { font-family: var(--mono); font-size: 11px; color: var(--text2); }
  .obs-live {
    font-family: var(--mono); font-size: 10px; font-weight: 600;
    padding: 1px 6px; border-radius: 4px;
    background: rgb(62 214 134 / 16%); color: #5ce89e; border: 1px solid rgb(62 214 134 / 42%);
    white-space: nowrap;
  }

  .chip {
    font-size: 11px; font-weight: 500;
    padding: 4px 8px; border-radius: 6px;
    background: rgb(15 19 22 / 82%); border: 1px solid var(--button-line); color: var(--text);
    cursor: pointer;
  }
  .chip:hover { background: var(--raised); border-color: var(--text3); }
  .chip.accent { border-color: rgb(92 200 255 / 50%); color: var(--accent); }
  .chip.warn { border-color: rgb(255 181 71 / 55%); color: var(--caution); }
  .chip.icon { padding: 4px 7px; color: var(--text3); }
  .chip.icon:hover { color: var(--critical); border-color: var(--critical); }

  .center-card {
    position: absolute;
    display: flex; flex-direction: column; align-items: center; gap: 8px;
    padding: 16px 20px; border-radius: 12px;
    background: rgb(11 14 16 / 88%); border: 1px solid var(--line);
    text-align: center; max-width: 85%; z-index: 3;
  }
  .center-card.err { border-color: color-mix(in srgb, var(--critical) 65%, transparent); }
  .center-card.subtle { background: rgb(11 14 16 / 74%); }
  .title { font-size: 14px; font-weight: 600; color: var(--text); }
  .sub { font-size: 12px; color: var(--text2); }
  .mono { font-family: var(--mono); }
  .actions { display: flex; gap: 8px; margin-top: 4px; }

  .btn {
    padding: 6px 12px; border-radius: 8px; font-size: 12px; font-weight: 500;
    background: var(--raised); border: 1px solid var(--button-line); color: var(--text);
    cursor: pointer;
  }
  .btn:hover { border-color: var(--text2); }
  .btn.primary { background: var(--accent); color: var(--on-accent); border-color: var(--accent); font-weight: 600; }

  .spinner {
    width: 22px; height: 22px; border-radius: 50%;
    border: 2px solid var(--line); border-top-color: var(--accent);
    animation: spin 0.8s linear infinite;
  }
  @keyframes spin { to { transform: rotate(360deg); } }

  .stats {
    position: absolute; left: 8px; bottom: 8px; z-index: 4;
    display: flex; flex-wrap: wrap; gap: 8px;
    padding: 4px 8px; border-radius: 6px;
    background: rgb(4 6 8 / 78%); border: 1px solid var(--row-line);
    font-family: var(--mono); font-size: 11px; color: var(--text2);
    pointer-events: none;
  }
</style>
