<script>
  import { onMount } from 'svelte';
  import OsdView from './stage/OsdView.svelte';
  import { HDZERO } from './lib/kinds.js';
  import { nearestChannel } from './lib/channels.js';

  let {
    viewer,
    channels = [],
    showOsd = true,
    fit = 'contain',
    showLabel = false,
    standby = 'hold',
  } = $props();

  let canvas;
  let w = $state(0), h = $state(0);

  const dims = $derived.by(() => {
    if (w <= 0 || h <= 0) return { pw: 0, ph: 0 };
    if (fit === 'fill') return { pw: w, ph: h };
    const aspect = viewer.aspect > 0 ? viewer.aspect : 4 / 3;
    if (fit === 'cover') {
      const pw = Math.max(w, h * aspect);
      return { pw, ph: pw / aspect };
    }
    const pw = Math.min(w, h * aspect);
    return { pw, ph: pw / aspect };
  });

  const visible = $derived.by(() => {
    if (!viewer.hasFrame) return false;
    if (standby === 'hide') return viewer.state === 'attached' && viewer.locked;
    return true;
  });

  const isHdz = $derived(viewer.watched?.kind === HDZERO);

  const labelText = $derived.by(() => {
    const hz = viewer.watched?.hz ?? 0;
    if (!hz) return '';
    const mhz = Math.round(hz / 1e6);
    const ch = nearestChannel(channels, mhz);
    return ch ? `${ch.name} · ${mhz}` : `${mhz} MHz`;
  });

  onMount(() => {
    viewer.attachCanvas(canvas);
    return () => viewer.attachCanvas(null);
  });
</script>

<div class="obs-tile" bind:clientWidth={w} bind:clientHeight={h}>
  <canvas
    bind:this={canvas}
    width="720"
    height="484"
    class="video"
    class:hidden={!visible}
    style:width="{dims.pw}px"
    style:height="{dims.ph}px"
  ></canvas>

  {#if visible && showOsd && viewer.osdVisible && viewer.osd}
    <div class="osd-wrap">
      <OsdView osd={viewer.osd} width={w} height={h} pictureHeight={dims.ph} />
    </div>
  {/if}

  {#if visible && showLabel && labelText}
    <div class="obs-label">
      {#if viewer.slot >= 0}<span class="slot">#{viewer.slot + 1}</span>{/if}
      <span class="ch">{labelText}</span>
      <span class="sys" class:hdz={isHdz}>{isHdz ? 'HDZ' : 'ANA'}</span>
    </div>
  {/if}
</div>

<style>
  .obs-tile {
    position: relative;
    width: 100%;
    height: 100%;
    display: grid;
    place-items: center;
    overflow: hidden;
    background: transparent;
  }
  .video {
    display: block;
    background: transparent;
  }
  .video.hidden {
    opacity: 0;
  }
  .osd-wrap {
    position: absolute;
    inset: 0;
    pointer-events: none;
  }
  .obs-label {
    position: absolute;
    left: 12px;
    bottom: 12px;
    display: inline-flex;
    align-items: center;
    gap: 6px;
    padding: 4px 9px;
    border-radius: 6px;
    background: rgb(6 10 14 / 72%);
    border: 1px solid rgb(255 255 255 / 14%);
    font-family: var(--mono);
    font-size: 12px;
    font-weight: 600;
    color: var(--text);
    pointer-events: none;
    text-shadow: 0 1px 2px rgb(0 0 0 / 80%);
  }
  .obs-label .slot { color: var(--accent); }
  .obs-label .sys {
    font-size: 10px;
    padding: 1px 5px;
    border-radius: 4px;
    background: rgb(255 255 255 / 14%);
    color: var(--text2);
  }
  .obs-label .sys.hdz {
    background: rgb(185 166 255 / 22%);
    color: var(--hdzero);
  }
</style>
