<script>
  // One pilot's recording: the video, its OSD over it, the pilot's name.
  import { onMount } from 'svelte';
  import OsdView from '../stage/OsdView.svelte';
  import { recUrl, recUrlNow, loadOsd, osdAt } from '../lib/recApi.js';

  let { id, feed, player, growing = false, color = 'var(--accent)', name = '', showOsd = true, big = false, ondblclick = () => {} } = $props();
  let video, w = $state(0), h = $state(0);
  let osd = $state.raw([]);
  const aspect = $derived(feed.wide ? 16 / 9 : 4 / 3);
  const pw = $derived(Math.min(w, h * aspect)), ph = $derived(pw / aspect);
  const shown = $derived(showOsd ? osdAt(osd, player.t * 1000) : null);

  // Mostly one file. After an encoder got stuck there are more, each on the same time line and good from its time on.
  const parts = $derived([{ file: feed.file, from_ms: 0 }, ...(feed.parts ?? [])]);
  const part = $derived(parts.findLastIndex((p) => p.from_ms <= player.t * 1000 + 1));
  $effect(() => {
    const p = parts[Math.max(0, part)], next = parts[Math.max(0, part) + 1];
    video.dataset.next = next ? next.from_ms / 1000 : '';
    let gone = false;
    if (growing) recUrlNow(id, p.file).then((u) => { if (!gone && video) video.src = u; }).catch(() => {});
    else video.src = recUrl(id, p.file);
    return () => (gone = true);
  });

  onMount(() => {
    const off = player.add(feed.slot, video, feed.dur_ms / 1000);
    loadOsd(id, feed.osd).then((l) => (osd = l));
    return off;
  });
</script>

<div class="tile" bind:clientWidth={w} bind:clientHeight={h} {ondblclick} role="presentation" data-slot={feed.slot}>
  <!-- svelte-ignore a11y_media_has_caption -->
  <video bind:this={video} style:width="{pw}px" style:height="{ph}px" playsinline></video>
  {#if shown}<OsdView osd={shown} width={w} height={h} pictureHeight={ph} />{/if}
  <div class="name" class:big style:--seat={color}>{name || feed.name || `Feed ${feed.slot + 1}`}</div>
  {#if feed.error}<div class="err">{feed.error}</div>{/if}
</div>

<style>
  .tile { position: relative; overflow: hidden; display: grid; place-items: center; background: #000; min-width: 0; min-height: 0; }
  video { display: block; object-fit: fill; }
  .name { position: absolute; left: 10px; bottom: 10px; padding: 4px 10px; background: rgb(6 9 12 / 82%); border-left: 4px solid var(--seat);
    border-radius: 3px; font: 600 14px var(--sans); }
  .name.big { font-size: 2.4vh; padding: 0.6vh 1.4vh; left: 2vh; bottom: 2vh; border-left-width: 0.7vh; }
  .err { position: absolute; padding: 8px 12px; background: var(--card-ground); color: var(--critical); font-size: 13px; }
</style>
