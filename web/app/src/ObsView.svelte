<script>
  import { onMount, onDestroy } from 'svelte';
  import ObsTile from './ObsTile.svelte';
  import { createObsViewer } from './lib/obsViewer.svelte.js';
  import { parseObsParams } from './lib/obsUrl.js';

  const opts = parseObsParams(location.search);

  let channels = $state([]);
  let items = $state([]); // [{ key, viewer }]
  let pollTimer = null;

  const gridCount = $derived.by(() => {
    if (!opts.isGrid) return 1;
    if (opts.grid !== 'auto') return opts.grid;
    if (items.length <= 1) return 1;
    return [2, 4, 6, 9].find((n) => n >= items.length) ?? 9;
  });

  const visibleItems = $derived(opts.isGrid ? items.slice(0, gridCount) : items);

  async function syncGridSessions() {
    try {
      const r = await fetch('./api/sessions', { cache: 'no-store' });
      if (!r.ok) return;
      const list = await r.json();
      list.sort((a, b) => (a.slot ?? 99) - (b.slot ?? 99));

      const nextKeys = new Set(list.map((s) => `${s.slot}:${s.bus}:${s.port ?? ''}`));
      const existing = new Map(items.map((it) => [it.key, it]));
      const next = [];

      for (const s of list) {
        const key = `${s.slot}:${s.bus}:${s.port ?? ''}`;
        if (existing.has(key)) {
          next.push(existing.get(key));
        } else {
          const viewer = createObsViewer({
            slot: s.slot >= 0 ? s.slot : -1,
            bus: s.bus,
            port: s.port ?? '',
          });
          viewer.connect();
          next.push({ key, viewer });
        }
      }

      for (const [k, it] of existing) {
        if (!nextKeys.has(k)) it.viewer.destroy();
      }
      items = next;
    } catch {}
  }

  onMount(async () => {
    const bgColor = opts.bg === 'black' ? '#000000' : 'transparent';
    document.documentElement.style.background = bgColor;
    document.body.style.background = bgColor;

    if (opts.label) {
      try {
        const r = await fetch('./api/channels', { cache: 'no-store' });
        if (r.ok) channels = await r.json();
      } catch {}
    }

    if (opts.isGrid) {
      await syncGridSessions();
      pollTimer = setInterval(syncGridSessions, 2000);
    } else {
      const viewer = createObsViewer({ slot: opts.slot, bus: opts.bus, port: opts.port });
      viewer.connect();
      items = [{ key: 'single', viewer }];
    }
  });

  onDestroy(() => {
    if (pollTimer) {
      clearInterval(pollTimer);
      pollTimer = null;
    }
    for (const it of items) it.viewer.destroy();
  });
</script>

<main
  class="obs-root"
  class:black={opts.bg === 'black'}
  class:g1={gridCount === 1}
  class:g2={gridCount === 2}
  class:g4={gridCount === 4}
  class:g6={gridCount === 6}
  class:g9={gridCount === 9}
>
  {#each visibleItems as it (it.key)}
    <ObsTile
      viewer={it.viewer}
      {channels}
      showOsd={opts.osd}
      fit={opts.fit}
      showLabel={opts.label}
      standby={opts.standby}
    />
  {/each}
</main>

<style>
  .obs-root {
    width: 100vw;
    height: 100vh;
    display: grid;
    gap: 0;
    background: transparent;
    overflow: hidden;
  }
  .obs-root.black {
    background: #000000;
  }
  .obs-root.g1 { grid-template-columns: 1fr; grid-template-rows: 1fr; }
  .obs-root.g2 { grid-template-columns: 1fr 1fr; grid-template-rows: 1fr; gap: 2px; }
  .obs-root.g4 { grid-template-columns: 1fr 1fr; grid-template-rows: 1fr 1fr; gap: 2px; }
  .obs-root.g6 { grid-template-columns: repeat(3, 1fr); grid-template-rows: 1fr 1fr; gap: 2px; }
  .obs-root.g9 { grid-template-columns: repeat(3, 1fr); grid-template-rows: repeat(3, 1fr); gap: 2px; }
</style>
