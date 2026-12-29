<script>
  // The Windows app's settings: one choice most people never touch, the rest under Advanced.
  import Toggle from './widgets/Toggle.svelte';
  import { DECODERS, SETUPS, describe, hasMt, hasRtl, isDual } from './lib/setup.js';

  let {
    feeds, setup, cores, usbPref, fpsPref, onfps, decoder, ondecoder, dualBusy = false, dualWanted = false, ondual, showStats = $bindable(false), obsOnly = $bindable(false), busy = false,
    viewers = 0, onsetup, onusb, onreset, onrefresh, onobs, onclose,
  } = $props();

  const picture = [
    { key: 'comb', set: 'setComb', title: 'Colour filter', note: 'Analog NTSC: removes rainbow colours from fine detail.' },
    { key: 'smooth', set: 'setSmooth', title: 'Smooth lines', note: 'Analog: softens jagged edges.' },
    { key: 'hide', set: 'setHide', title: 'Hide broken blocks', note: 'HDZero, Open58\'s decoder: tries to cover the small boxes some channels show. The result varies, so it is off.' },
    { key: 'lowLatency', set: 'setLowLatency', title: 'Low latency', note: 'About 15 ms quicker. Fast motion can show a seam across the picture.' },
  ];
  const isOn = (k) => feeds.length > 0 && feeds.every((f) => f[k]);
  const own = $derived(feeds.filter((f) => f.ownAntennas));
  const usesPair = (f) => !(f.model ?? '').toLowerCase().includes('mt7921'); // (received with one antenna for now)
  const ANT = { one: 'one antenna', best: 'better antenna', combine: 'both antennas' };
</script>

<div class="backdrop" onclick={onclose} role="presentation">
  <div class="panel" role="dialog" aria-label="Settings" tabindex="-1" onclick={(e) => e.stopPropagation()} onkeydown={(e) => { if (e.key !== 'Escape') e.stopPropagation(); }}>
    <header>
      <h2>Settings</h2>
      <button class="btn" onclick={onclose}>Close</button>
    </header>

    <section>
      <h3>Picture and performance</h3>
      <p class="now">{describe(setup, feeds, cores)}</p>
      <div class="choices" role="radiogroup" aria-label="Picture and performance">
        {#each SETUPS as s}
          <button role="radio" aria-checked={setup === s.id} class="choice" class:on={setup === s.id} onclick={() => onsetup(s.id)}>
            <span class="dot"></span>
            <span><b>{s.title}</b><small>{s.note}</small></span>
          </button>
        {/each}
      </div>
      {#if own.length}
        <p class="hint">{own.map((f) => `Screen ${f.slot + 1}`).join(', ')} {own.length === 1 ? 'has its' : 'have their'} own antenna choice, set in Tune. Picking one here replaces it.</p>
      {/if}
    </section>

    <section>
      <div class="row head"><h3>Adapters</h3><button class="btn" disabled={busy} onclick={onrefresh}>{busy ? 'Looking…' : 'Look again'}</button></div>
      {#each feeds as f (f.slot)}
        <div class="adapter">
          <b>Screen {f.slot + 1}</b>
          <span>{f.model}</span>
          <small>{f.state !== 'running' ? 'Not connected' : f.usb === 3 ? 'USB 3' : 'USB 2: too slow, use a blue or SS port'}{usesPair(f) ? ` · ${ANT[f.diversity]}` : ''}{f.light ? ' · packed for HDZero' : ''}</small>
        </div>
      {:else}
        <p class="hint">None found. Each adapter needs the WinUSB driver, installed once with Zadig.</p>
      {/each}
      {#if hasRtl(feeds)}
        <div class="row opt">
          <span class="txt"><b>Packed mode</b><small>T4U and other RTL8812BU adapters, HDZero. Halves the USB data, so two can share a hub. A strong pilot on a nearby channel may disturb it more. Automatic turns it on when adapters share a hub.</small></span>
          <select aria-label="Packed mode" value={usbPref} onchange={(e) => onusb(e.currentTarget.value)}>
            <option value="auto">Automatic</option>
            <option value="light">On</option>
            <option value="full">Off</option>
          </select>
        </div>
      {/if}
      {#if hasMt(feeds) || dualBusy}
        <div class="row opt">
          <span class="txt"><b>Dual mode</b><small>{dualBusy ? 'Switching, a few seconds…' : 'MT7921AU: one adapter shows two pilots on neighbouring channels, such as R1 and R2. While one of them scans, the other pauses. Experimental.'}</small></span>
          <Toggle label="Dual mode" checked={dualBusy ? dualWanted : feeds.some(isDual)} disabled={dualBusy} onchange={ondual} />
        </div>
      {/if}
    </section>

    <section>
      <h3>Stream with OBS</h3>
      <div class="row">
        <span class="txt"><b>Send video to OBS</b><small>{viewers ? `${viewers} OBS source${viewers === 1 ? '' : 's'} connected.` : 'Gives you a link to paste into an OBS Browser Source.'}</small></span>
        <button class="btn" onclick={onobs}>Get the link</button>
      </div>
      <div class="row">
        <span class="txt"><b>Show the video only in OBS</b><small>Stops drawing it in this window, which saves work for the PC.</small></span>
        <Toggle label="Show the video only in OBS" bind:checked={obsOnly} />
      </div>
    </section>

    <section>
      <h3>How to use it</h3>
      <ol>
        <li>Press <b>Scan</b> to look for every pilot in the air.</li>
        <li>{feeds.length > 1 ? 'Press' : 'In the list, press'} <b>{feeds.length > 1 ? 'Show all' : 'Watch'}</b>{feeds.length > 1 ? ' to put a pilot on each screen, or choose the screen next to a pilot.' : ' next to a pilot.'}</li>
        <li>Know the channel already? Press <b>Tune</b> on the screen.</li>
      </ol>
      <p class="hint">Keys: 1 to 9 shows one screen, G all of them, F full screen, S stats.</p>
    </section>

    <details>
      <summary>Advanced</summary>
      <div class="row">
        <span class="txt"><b>HDZero decoder</b><small>The newer one shows far fewer broken boxes, and works the PC a little harder. Side by side gives Open58's to screens 1, 3 and so on: put screens 1 and 2 on the same pilot to compare.</small></span>
        <select aria-label="HDZero decoder" value={decoder} onchange={(e) => ondecoder(e.currentTarget.value)}>
          {#each DECODERS as d}<option value={d.id}>{d.title}</option>{/each}
        </select>
      </div>
      {#each picture.filter((p) => p.key !== 'hide' || decoder !== 'fpvdroid') as p}
        <div class="row">
          <span class="txt"><b>{p.title}</b><small>{p.note}</small></span>
          <Toggle label={p.title} checked={isOn(p.key)} disabled={!feeds.length} onchange={(v) => { for (const f of feeds) f[p.set](v); }} />
        </div>
      {/each}
      <div class="row">
        <span class="txt"><b>HDZero frame rate</b><small>30 fps takes much less from the PC. Automatic uses it from three screens on, except with an NVIDIA graphics card or for a screen shown alone.</small></span>
        <select aria-label="HDZero frame rate" value={fpsPref} onchange={(e) => onfps(e.currentTarget.value)}>
          <option value="auto">Automatic</option>
          <option value="full">Full (60 or 90)</option>
          <option value="30">30 fps</option>
        </select>
      </div>
      <div class="row">
        <span class="txt"><b>Show stats on the picture</b><small>Frame rate, dropped data and load. Key: S.</small></span>
        <Toggle label="Show stats on the picture" bind:checked={showStats} />
      </div>
      <button class="btn" onclick={onreset}>Back to recommended settings</button>
    </details>
  </div>
</div>

<style>
  .backdrop { position: fixed; inset: 0; background: rgb(0 0 0 / 60%); z-index: 40; display: flex; justify-content: flex-end; }
  .panel { width: 440px; max-width: 100%; height: 100%; overflow: auto; background: var(--surface); border-left: 1px solid var(--line);
    padding: 16px 20px 28px; display: flex; flex-direction: column; gap: 24px; }
  header, .row { display: flex; align-items: center; justify-content: space-between; gap: 16px; }
  h2 { margin: 0; font-size: 18px; font-weight: 600; }
  h3 { margin: 0; font-size: 14px; font-weight: 600; }
  p { margin: 0; }
  section { display: flex; flex-direction: column; gap: 10px; }
  .now { font-size: 13px; color: var(--accent); }
  .hint, small { font-size: 12px; line-height: 1.45; color: var(--text2); }
  b { font-size: 13px; font-weight: 600; }
  small { display: block; }
  .choices { display: flex; flex-direction: column; border: 1px solid var(--line); border-radius: 10px; overflow: hidden; }
  .choice { display: flex; gap: 12px; align-items: flex-start; text-align: left; padding: 11px 12px; background: none; border: 0; cursor: pointer; }
  .choice + .choice { border-top: 1px solid var(--row-line); }
  .choice:hover { background: var(--raised); }
  .choice.on { background: var(--selected); }
  .dot { flex: none; width: 16px; height: 16px; margin-top: 2px; border-radius: 50%; border: 2px solid var(--text3); }
  .on .dot { border: 5px solid var(--accent); }
  .adapter { display: grid; grid-template-columns: 68px 1fr; column-gap: 8px; font-size: 13px; padding: 8px 0; border-top: 1px solid var(--row-line); }
  .adapter small { grid-column: 2; }
  .row.opt { padding-top: 10px; border-top: 1px solid var(--row-line); }
  ol { margin: 0; padding-left: 20px; font-size: 13px; line-height: 1.7; color: var(--text2); }
  ol b { color: var(--text); }
  details { border-top: 1px solid var(--line); padding-top: 14px; }
  summary { cursor: pointer; font-size: 14px; font-weight: 600; }
  details .row { padding: 8px 0; border-bottom: 1px solid var(--row-line); }
  details > .btn { margin-top: 14px; }
  .btn { flex: none; }
  .btn, select { padding: 6px 12px; font: inherit; font-size: 12px; font-weight: 500; border-radius: 7px; cursor: pointer;
    background: var(--raised); border: 1px solid var(--button-line); color: var(--text); }
  .btn:hover:not(:disabled) { border-color: var(--text2); }
  .btn:disabled { opacity: 0.45; cursor: default; }
  button:focus-visible, summary:focus-visible, select:focus-visible { outline: 2px solid var(--accent); outline-offset: -2px; }
</style>
