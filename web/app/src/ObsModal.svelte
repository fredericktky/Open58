<script>
  import { buildObsUrl } from './lib/obsUrl.js';

  let {
    feeds = [],
    initialSlot = null, // null -> grid or first feed; >= 0 -> specific slot (0-based)
    onclose = () => {},
  } = $props();

  let source = $state(initialSlot != null && initialSlot >= 0 ? `slot:${initialSlot}` : feeds.length > 0 ? `slot:${feeds[0].slot}` : 'grid');
  let bindMode = $state('slot'); // 'slot' | 'adapter'
  let gridLayout = $state('auto'); // 'auto' | '2' | '4' | '6' | '9'
  let osd = $state(true);
  let fit = $state('contain');
  let bg = $state('transparent');
  let label = $state(false);
  let standby = $state('hold');
  let copied = $state(false);
  let copyTimer = null;

  const selectedFeed = $derived.by(() => {
    if (!source.startsWith('slot:')) return null;
    const slot = Number(source.slice(5));
    return feeds.find((f) => f.slot === slot) ?? null;
  });

  const obsUrl = $derived.by(() => {
    if (source === 'grid') {
      return buildObsUrl(location.origin, { target: 'grid', grid: gridLayout, osd, fit, bg, label, standby });
    }
    const slotNum = Number(source.slice(5));
    if (bindMode === 'adapter' && selectedFeed) {
      return buildObsUrl(location.origin, {
        target: 'adapter',
        bus: selectedFeed.bus,
        port: selectedFeed.port,
        osd,
        fit,
        bg,
        label,
        standby,
      });
    }
    return buildObsUrl(location.origin, {
      target: 'slot',
      slot: slotNum + 1,
      osd,
      fit,
      bg,
      label,
      standby,
    });
  });

  const activeViewers = $derived(
    source === 'grid'
      ? feeds.reduce((sum, f) => sum + (f.viewers ?? 0), 0)
      : (selectedFeed?.viewers ?? 0)
  );

  async function copyUrl() {
    try {
      await navigator.clipboard.writeText(obsUrl);
    } catch {
      const ta = document.createElement('textarea');
      ta.value = obsUrl;
      ta.style.position = 'fixed';
      ta.style.opacity = '0';
      document.body.appendChild(ta);
      ta.select();
      document.execCommand('copy');
      ta.remove();
    }
    copied = true;
    clearTimeout(copyTimer);
    copyTimer = setTimeout(() => (copied = false), 1800);
  }
</script>

<div class="modal-backdrop" onclick={onclose} role="presentation">
  <div
    class="modal"
    tabindex="-1"
    onclick={(e) => e.stopPropagation()}
    onkeydown={(e) => e.stopPropagation()}
    role="dialog"
    aria-label="OBS Browser Source"
  >
    <div class="modal-head">
      <div>
        <h3>OBS Browser Source</h3>
        <div class="modal-sub">
          Clean video feed for OBS Studio while you keep tuning in this window
          {#if activeViewers > 0}
            · <span class="live-txt">{activeViewers} viewer{activeViewers === 1 ? '' : 's'} live</span>
          {/if}
        </div>
      </div>
      <button class="tbtn" onclick={onclose}>Close</button>
    </div>

    <div class="section">
      <div class="label">Source</div>
      <div class="seg">
        {#each feeds as f}
          <button class:active={source === `slot:${f.slot}`} onclick={() => (source = `slot:${f.slot}`)}>
            Feed #{f.slot + 1}
          </button>
        {/each}
        <button class:active={source === 'grid'} onclick={() => (source = 'grid')}>All Feeds (Grid)</button>
      </div>
    </div>

    {#if source === 'grid'}
      <div class="row">
        <span class="label">Grid layout</span>
        <div class="seg">
          <button class:active={gridLayout === 'auto'} onclick={() => (gridLayout = 'auto')}>Auto</button>
          <button class:active={gridLayout === '2'} onclick={() => (gridLayout = '2')}>2</button>
          <button class:active={gridLayout === '4'} onclick={() => (gridLayout = '4')}>4</button>
          <button class:active={gridLayout === '6'} onclick={() => (gridLayout = '6')}>6</button>
          <button class:active={gridLayout === '9'} onclick={() => (gridLayout = '9')}>9</button>
        </div>
      </div>
    {:else if selectedFeed}
      <div class="row">
        <span class="label">Match by</span>
        <div class="seg">
          <button class:active={bindMode === 'slot'} onclick={() => (bindMode = 'slot')}>
            Feed slot (#{selectedFeed.slot + 1})
          </button>
          <button class:active={bindMode === 'adapter'} onclick={() => (bindMode = 'adapter')}>
            USB port ({selectedFeed.bus}:{selectedFeed.port || '-'})
          </button>
        </div>
      </div>
    {/if}

    <div class="opts-grid">
      <div class="row">
        <span class="label">Aspect fit</span>
        <div class="seg">
          <button class:active={fit === 'contain'} onclick={() => (fit = 'contain')}>Contain</button>
          <button class:active={fit === 'cover'} onclick={() => (fit = 'cover')}>Cover</button>
          <button class:active={fit === 'fill'} onclick={() => (fit = 'fill')}>Fill</button>
        </div>
      </div>

      <div class="row">
        <span class="label">Background</span>
        <div class="seg">
          <button class:active={bg === 'transparent'} onclick={() => (bg = 'transparent')}>Transparent</button>
          <button class:active={bg === 'black'} onclick={() => (bg = 'black')}>Black</button>
        </div>
      </div>

      <div class="row">
        <span class="label">No signal</span>
        <div class="seg">
          <button class:active={standby === 'hold'} onclick={() => (standby = 'hold')}>Hold last frame</button>
          <button class:active={standby === 'hide'} onclick={() => (standby = 'hide')}>Hide</button>
        </div>
      </div>

      <div class="checks">
        <label class="check">
          <input type="checkbox" bind:checked={osd} />
          <span>Show HDZero OSD</span>
        </label>
        <label class="check">
          <input type="checkbox" bind:checked={label} />
          <span>Show channel label</span>
        </label>
      </div>
    </div>

    <div class="url-box">
      <input type="text" readonly value={obsUrl} onclick={(e) => e.currentTarget.select()} aria-label="OBS Browser Source URL" />
      <button class="primary-btn" onclick={copyUrl}>{copied ? 'Copied!' : 'Copy URL'}</button>
      <a class="tbtn link-btn" href={obsUrl} target="_blank" rel="noopener">Preview</a>
    </div>

    <div class="hint">
      In OBS Studio: <strong>Sources → + → Browser</strong> → paste the URL above, set Width <code>1280</code> × Height <code>720</code>
      (or <code>1920×1080</code>). Keep this Open58 window open — OBS will follow channel changes and reconnect automatically.
    </div>
  </div>
</div>

<style>
  .modal-backdrop {
    position: fixed; inset: 0; background: rgb(0 0 0 / 70%); z-index: 45;
    display: grid; place-items: center; padding: 16px;
  }
  .modal {
    width: 600px; max-width: 100%; max-height: 90vh; overflow: auto;
    background: var(--surface); border: 1px solid var(--line); border-radius: 14px;
    padding: 16px; display: flex; flex-direction: column; gap: 14px;
  }
  .modal-head { display: flex; align-items: flex-start; justify-content: space-between; gap: 12px; }
  .modal-head h3 { margin: 0; font-size: 16px; }
  .modal-sub { font-size: 12px; color: var(--text3); margin-top: 2px; }
  .live-txt { color: #5ce89e; font-family: var(--mono); font-weight: 600; }

  .section { display: flex; flex-direction: column; gap: 6px; }
  .row { display: flex; align-items: center; justify-content: space-between; gap: 10px; flex-wrap: wrap; }
  .label { font-size: 12px; color: var(--text2); font-weight: 500; }

  .opts-grid {
    display: flex; flex-direction: column; gap: 10px;
    padding: 10px 12px; border-radius: 10px;
    background: var(--card-ground); border: 1px solid var(--row-line);
  }
  .checks { display: flex; gap: 16px; flex-wrap: wrap; padding-top: 2px; }
  .check { display: inline-flex; align-items: center; gap: 6px; font-size: 12px; color: var(--text2); cursor: pointer; }

  .seg { display: inline-flex; border: 1px solid var(--button-line); border-radius: 7px; overflow: hidden; flex-wrap: wrap; }
  .seg button {
    padding: 4px 10px; font-size: 12px; background: var(--raised); border: none; color: var(--text2); cursor: pointer;
  }
  .seg button + button { border-left: 1px solid var(--row-line); }
  .seg button.active { background: var(--selected); color: var(--accent); font-weight: 600; }

  .url-box { display: flex; gap: 6px; align-items: stretch; }
  .url-box input {
    flex: 1; min-width: 0; padding: 7px 10px; border-radius: 8px;
    background: var(--card-ground); border: 1px solid var(--button-line); color: var(--text);
    font-family: var(--mono); font-size: 12px;
  }
  .primary-btn {
    padding: 7px 14px; border-radius: 8px; border: none;
    background: var(--accent); color: var(--on-accent); font-size: 12px; font-weight: 600;
    cursor: pointer; white-space: nowrap;
  }
  .tbtn {
    padding: 5px 10px; font-size: 12px; font-weight: 500;
    border-radius: 7px; background: var(--raised); border: 1px solid var(--button-line); color: var(--text);
    cursor: pointer; text-decoration: none; display: inline-flex; align-items: center;
  }
  .tbtn:hover { border-color: var(--text2); }
  .link-btn { padding: 7px 12px; border-radius: 8px; }

  .hint {
    font-size: 12px; line-height: 1.45; color: var(--text3);
    padding-top: 8px; border-top: 1px solid var(--row-line);
  }
  .hint strong { color: var(--text2); }
  .hint code {
    font-family: var(--mono); font-size: 11px; padding: 1px 4px; border-radius: 4px;
    background: var(--raised); color: var(--text2);
  }
</style>
