<script>
  // The race desk, beside the live feeds: who flies, the race itself, recording, the TV.
  import { fmtLap, raceClock, channelName, parseHeats, IDLE, STAGING, RACING, DONE } from '../lib/race.js';
  import { fmtBytes, minutesLeft } from '../lib/recApi.js';
  import { ANALOG, HDZERO } from '../lib/kinds.js';
  import { bandGrid, hdzeroUses } from '../lib/channels.js';
  import { createGoLive, LIVE_SERVERS } from '../lib/goLive.svelte.js';

  let { d, feeds, channels, onopentv, onreview, onrecordings, onclose } = $props();

  let tab = $state('race');
  let password = $state('');
  let heatsOpen = $state(false), heatsText = $state("");
  let liveServer = $state(0), liveUrl = $state(LIVE_SERVERS[0].url), liveKey = $state('');
  const live = createGoLive();

  const race = $derived(d.race);
  const rh = $derived(d.set.source === 'rh');
  const seats = $derived(rh ? race.seats.filter((s) => s.name) : race.seats);
  const flying = $derived(race.seats.filter((s) => s.name));
  const feedOf = (s) => feeds.find((f) => f.slot === s.slot) ?? null;
  const videoOk = (s) => { const f = feedOf(s); return f?.status?.mode === 'watch' && f.status.watch?.locked === true; };
  const row = (s) => race.board.find((b) => b.seat === s.seat) ?? null;
  const noVideo = $derived(flying.filter((s) => s.slot >= 0 && !videoOk(s)));
  const noFeed = $derived(flying.filter((s) => s.slot < 0));
  const heats = $derived(parseHeats(d.set.heatsText, channels));
  const tunable = $derived([...bandGrid(channels).flatMap(([, l]) => l), ...channels.filter((c) => c.name.startsWith('L'))]
    .filter((c) => d.set.kind === ANALOG || hdzeroUses(c.name)));
  const busy = $derived(race.status === STAGING || race.status === RACING);
  const says = { [IDLE]: 'Ready', [STAGING]: 'Get ready', [RACING]: 'Racing', [DONE]: 'Finished' };

  const set = (k, v) => { d.set[k] = v; d.save(); };
  const num = (e, a, b) => Math.min(b, Math.max(a, Math.round(Number(e.currentTarget.value) || 0)));
</script>

<aside class="desk" aria-label="Race">
  <div class="tabs" role="tablist">
    {#each [['race', 'Race'], ['tv', 'TV'], ['setup', 'Setup']] as [k, n]}
      <button role="tab" aria-selected={tab === k} class:on={tab === k} onclick={() => (tab = k)}>{n}</button>
    {/each}
    <span class="spacer"></span>
    <button class="x" onclick={onclose} aria-label="Close the race panel">Close</button>
  </div>

  {#if !d.leads}<div class="note"><span>The race is run from another Open58 tab. Close that one to run it from here.</span></div>{/if}
  {#if d.note}<div class="note" role="alert"><span>{d.note}</span><button onclick={() => (d.note = '')}>OK</button></div>{/if}
  {#if d.recError}<div class="note bad" role="alert"><span>{d.recError}</span><button onclick={() => (d.recError = '')}>OK</button></div>{/if}

  {#if tab === 'race'}
    <div class="body">
      <div class="clock" class:racing={race.status === RACING}>
        <div class="heat">
          <button class="arrow" onclick={d.prevHeat} disabled={busy || rh || d.set.heatIndex === 0} aria-label="Previous heat">‹</button>
          <span>{race.title}{race.round ? ` · round ${race.round}` : ''}</span>
          <button class="arrow" onclick={d.nextHeat} disabled={busy || !race.next} aria-label="Next heat">›</button>
        </div>
        <div class="time">{race.status === STAGING && race.startAt ? Math.ceil(Math.max(0, race.startAt - d.now) / 1000) : raceClock(race, d.now)}</div>
        <div class="state">{race.message || says[race.status]}</div>
      </div>

      <div class="acts">
        {#if busy}
          <button class="b stop" onclick={d.stop}>{race.status === STAGING ? 'Cancel start' : 'Stop race'}</button>
        {:else if race.status === IDLE}
          <button class="b go" onclick={d.start} disabled={rh && d.rh.state !== 'on'}>Start race</button>
        {:else if rh}
          <button class="b go" onclick={d.rhSave}>Save result</button>
          <button class="b" onclick={d.rhDiscard}>Discard</button>
        {:else}
          <button class="b go" onclick={d.nextHeat}>{race.next ? 'Next heat' : 'New race'}</button>
          {#if race.next}<button class="b" onclick={d.reset}>Fly again</button>{/if}
        {/if}
      </div>
      {#if race.status === IDLE && (noVideo.length || noFeed.length)}
        <p class="hint">{#if noVideo.length}No video yet: {noVideo.map((s) => s.name).join(', ')}.{/if} {#if noFeed.length}No adapter for {noFeed.map((s) => s.name).join(', ')}.{/if}</p>
      {/if}

      <ul class="seats">
        {#each seats as s (s.seat)}
          {@const b = row(s)}
          <li style:--seat={s.color}>
            <div class="who">
              {#if rh}
                <span class="name">{s.name}</span>
              {:else}
                <input class="name" value={s.name} placeholder="Pilot {s.seat + 1}" maxlength="24" disabled={busy} aria-label="Pilot {s.seat + 1}" onchange={(e) => d.setSeat(s.seat, { name: e.currentTarget.value.trim() })} />
              {/if}
              {#if s.name}
                {#if race.status === IDLE}
                  <label class="ready" class:on={d.ready[s.seat]}><input type="checkbox" checked={!!d.ready[s.seat]} onchange={(e) => (d.ready = { ...d.ready, [s.seat]: e.currentTarget.checked })} />Here</label>
                {:else if b}
                  <span class="res"><b>{b.pos ?? '-'}</b><span>{b.laps} {b.laps === 1 ? 'lap' : 'laps'}</span><span class="mono">{fmtLap(b.last)}</span></span>
                {/if}
              {/if}
            </div>
            {#if race.status === IDLE}
              <div class="tune">
                {#if rh}
                  <span class="mono">{channelName(channels, s.mhz) || 'no channel'}</span>
                {:else}
                  <select value={s.mhz ?? ''} aria-label="Channel" onchange={(e) => d.setSeat(s.seat, { mhz: Number(e.currentTarget.value) || null })}>
                    <option value="">Channel</option>
                    {#each tunable as c}<option value={c.mhz}>{c.name} · {c.mhz}</option>{/each}
                  </select>
                {/if}
                {#if s.name}
                  <select value={s.slot} aria-label="Adapter" onchange={(e) => d.chooseFeed(s.seat, Number(e.currentTarget.value))}>
                    <option value={-1}>No adapter</option>
                    {#each feeds as f}<option value={f.slot}>Feed {f.slot + 1}</option>{/each}
                  </select>
                  {#if s.slot >= 0}<span class="video" class:ok={videoOk(s)}>{videoOk(s) ? 'Video OK' : 'No video'}</span>{/if}
                {/if}
              </div>
            {:else if s.name && race.laps[s.seat]?.length}
              <div class="laps">
                {#each race.laps[s.seat] as l}
                  <button title="Watch this lap in the recording" disabled={!d.rec} onclick={() => onreview(s.seat, l)}>{l.n ? fmtLap(l.ms) : 'gate'}</button>
                {/each}
                {#if !rh}<button class="undo" onclick={() => d.undo(s.seat)}>Undo</button>{/if}
              </div>
            {/if}
            {#if !rh && race.status === RACING && s.name}<button class="b lap" onclick={() => d.lap(s.seat)}>Lap <kbd>{s.seat + 1}</kbd></button>{/if}
          </li>
        {:else}
          <li class="empty">{d.rh.state === 'on' ? 'Choose a heat in RotorHazard or below.' : 'Connect to RotorHazard under Setup.'}</li>
        {/each}
      </ul>

      {#if rh && d.rhHeats.length}
        <label class="field"><span>Heat</span>
          <select value={race.heatId ?? ''} disabled={race.status !== IDLE} onchange={(e) => d.selectHeat(Number(e.currentTarget.value))}>
            {#if race.heatId == null}<option value="">Practice</option>{/if}
            {#each d.rhHeats as h}<option value={h.id}>{h.title}</option>{/each}
          </select></label>
      {:else if !rh}
        {#if heatsOpen}
          <label class="heats"><span>One heat a line, for example<br /><code>Heat 1: Ann R1, Bob R3, Cat R6</code></span>
            <textarea bind:value={heatsText} rows="6" spellcheck="false"></textarea></label>
          <div class="acts"><button class="b" onclick={() => { d.setHeats(heatsText); heatsOpen = false; }}>Use this list</button>
            <button class="b" onclick={() => (heatsOpen = false)}>Cancel</button></div>
        {:else}
          <button class="b wide" onclick={() => { heatsText = d.set.heatsText; heatsOpen = true; }} disabled={busy}>{heats.length ? `Heat list (${d.set.heatIndex + 1} of ${heats.length})` : 'Make a heat list'}</button>
        {/if}
      {/if}
    </div>

    <footer>
      {#if d.rec}
        <span class="recording"><i></i>{fmtLap(d.now - d.rec.t0).split('.')[0]}{#if d.recFeeds.some((f) => f.dropped > f.frames * 0.02 && f.frames > 300)}<em>dropping frames</em>{/if}</span>
        <button class="b" onclick={() => d.replay(10)}>Replay 10 s on TV</button>
        <button class="b" onclick={d.stopRecord}>Stop recording</button>
      {:else}
        <button class="b" onclick={() => d.record(false)} disabled={!feeds.some((f) => f.watched)}>Record now</button>
        <button class="b" onclick={onrecordings}>Recordings</button>
        {#if d.free != null}<span class="free" class:low={d.free < 10e9} title="Free on the recordings' disk">{fmtBytes(d.free)} free, {minutesLeft(d.free, feeds.length, d.set.quality)} min</span>{/if}
      {/if}
    </footer>

  {:else if tab === 'tv'}
    <div class="body">
      <button class="b go wide" onclick={onopentv}>Open the TV window</button>
      <p class="hint">Drag it to the TV and press F there for full screen.</p>

      <h4>On the TV</h4>
      <div class="scenes">
        {#each [['auto', 'Automatic'], ['live', 'Live'], ['next', 'Next up'], ['results', 'Results'], ['standings', 'Standings'], ['break', 'Break']] as [k, n]}
          <button class="b" class:on={d.set.scene === k} class:now={d.set.scene === 'auto' && d.scene === k} onclick={() => d.setScene(k)}>{n}</button>
        {/each}
      </div>
      <h4>Replay</h4>
      <div class="acts wrap">
        <button class="b" disabled={!d.rec} onclick={() => d.replay(10)}>All, 10 s</button>
        {#each flying.filter((s) => s.slot >= 0) as s}<button class="b" disabled={!d.rec} onclick={() => d.replay(10, s.slot)}>{s.name}</button>{/each}
      </div>
      {#if !d.rec}<p class="hint">Replays come from the recording going on.</p>{/if}

      <label class="field"><span>Event name</span><input value={d.set.event} maxlength="60" onchange={(e) => set('event', e.currentTarget.value)} /></label>
      <label class="field"><span>Break text</span><input value={d.set.breakText} maxlength="120" onchange={(e) => set('breakText', e.currentTarget.value)} /></label>
      <label class="check"><input type="checkbox" checked={d.set.osd} onchange={(e) => set('osd', e.currentTarget.checked)} />Show the HDZero OSD on the TV</label>

      <h4>Results on phones</h4>
      <label class="check"><input type="checkbox" checked={d.lan.on} onchange={(e) => d.setLan(e.currentTarget.checked)} />Share results on this Wi-Fi</label>
      {#each d.lan.urls as u}<div class="url">{u}</div>{/each}
      {#if d.lan.on}<p class="hint">Phones on the same network can open this address. Windows may ask to allow it. They can only look.</p>{/if}

      <h4>Live stream</h4>
      {#if live.state === 'off'}
        <div class="acts">{#each LIVE_SERVERS as s, i}<button class="b" class:on={liveServer === i} onclick={() => { liveServer = i; liveUrl = s.url; }}>{s.name}</button>{/each}</div>
        {#if liveServer === 2}<label class="field"><span>Server</span><input bind:value={liveUrl} placeholder="rtmp://" /></label>{/if}
        <label class="field"><span>Stream key</span><input type="password" autocomplete="off" bind:value={liveKey} /></label>
        <button class="b wide" disabled={!liveUrl || !liveKey} onclick={() => live.start(`${liveUrl.replace(/\/$/, '')}/${liveKey.trim()}`)}>Go live with the TV window</button>
        <p class="hint">Open the TV window first, then choose it when asked. The key is not saved. Needs ffmpeg.</p>
      {:else}
        <div class="acts"><span class="recording"><i></i>{live.state === 'on' ? `Live ${fmtLap(d.now - live.since).split('.')[0]}` : 'Connecting…'}</span><button class="b" onclick={live.stop}>End stream</button></div>
      {/if}
      {#if live.text}<p class="hint bad">{live.text}</p>{/if}
    </div>

  {:else}
    <div class="body">
      <h4>Timing</h4>
      <div class="acts"><button class="b" class:on={!rh} disabled={busy} onclick={() => set('source', 'manual')}>By hand</button><button class="b" class:on={rh} disabled={busy} onclick={() => set('source', 'rh')}>RotorHazard</button></div>
      {#if rh}
        <div class="two">
          <label class="field"><span>Address</span><input value={d.set.rhHost} onchange={(e) => set('rhHost', e.currentTarget.value.trim().replace(/^https?:\/\//, '').replace(/[:/].*$/, ''))} disabled={d.rh.state !== 'off'} /></label>
          <label class="field small"><span>Port</span><input type="number" value={d.set.rhPort} onchange={(e) => set('rhPort', num(e, 1, 65535))} disabled={d.rh.state !== 'off'} /></label>
        </div>
        <div class="two">
          <label class="field"><span>User</span><input value={d.set.rhUser} onchange={(e) => set('rhUser', e.currentTarget.value)} disabled={d.rh.state !== 'off'} /></label>
          <label class="field"><span>Password</span><input type="password" autocomplete="off" bind:value={password} disabled={d.rh.state !== 'off'} /></label>
        </div>
        {#if d.rh.state === 'off'}
          <button class="b go wide" onclick={() => d.connectRh(password)}>Connect</button>
          <p class="hint">The login is RotorHazard's admin login, needed to start races from here. It is not saved. Showing results works without it.</p>
        {:else}
          <p class="link" class:ok={d.rh.state === 'on'}>{d.rh.state === 'on' ? `Connected to ${d.rh.host}` : `Connecting to ${d.rh.host}${d.rh.text ? `: ${d.rh.text}` : '…'}`}</p>
          <button class="b wide" onclick={d.disconnectRh}>Disconnect</button>
        {/if}
      {:else}
        <div class="two">
          <label class="field"><span>Race time, seconds</span><input type="number" min="0" max="3600" value={d.set.limitS} onchange={(e) => set('limitS', num(e, 0, 3600))} /></label>
          <label class="field"><span>Countdown, seconds</span><input type="number" min="0" max="60" value={d.set.countdownS} onchange={(e) => set('countdownS', num(e, 0, 60))} /></label>
        </div>
        <label class="check"><input type="checkbox" checked={d.set.fromLine} onchange={(e) => set('fromLine', e.currentTarget.checked)} />The race starts at the gate: the first pass is lap 1</label>
      {/if}

      <h4>Video</h4>
      <div class="acts"><button class="b" class:on={d.set.kind === ANALOG} disabled={busy} onclick={() => set('kind', ANALOG)}>Analog</button><button class="b" class:on={d.set.kind === HDZERO} disabled={busy} onclick={() => set('kind', HDZERO)}>HDZero</button></div>
      <label class="check"><input type="checkbox" checked={d.set.autoTune} onchange={(e) => set('autoTune', e.currentTarget.checked)} />Tune the adapters to each heat</label>
      <button class="b wide" onclick={() => d.tuneAll(true)} disabled={busy}>Tune now</button>

      <h4>Recording</h4>
      <label class="check"><input type="checkbox" checked={d.set.autoRecord} onchange={(e) => set('autoRecord', e.currentTarget.checked)} />Record every race</label>
      <div class="acts">{#each [[0.1, 'Small'], [0.15, 'Normal'], [0.25, 'Best']] as [q, n]}<button class="b" class:on={d.set.quality === q} onclick={() => set('quality', q)}>{n}</button>{/each}</div>
      <p class="hint">A 3 minute race with 4 pilots: about {fmtBytes(((d.set.quality * 960 * 720 * 60) / 8) * 180 * 4)}.</p>
    </div>
  {/if}
</aside>

<style>
  .desk { width: 368px; flex: 0 0 368px; display: flex; flex-direction: column; min-height: 0; background: var(--surface); border-left: 1px solid var(--row-line); }
  .tabs { display: flex; align-items: center; gap: 4px; padding: 6px 10px 0; border-bottom: 1px solid var(--row-line); }
  .tabs button { padding: 9px 12px; border: 0; background: none; color: var(--text2); font-size: 14px; font-weight: 500; cursor: pointer; border-bottom: 2px solid transparent; margin-bottom: -1px; }
  .tabs button.on { color: var(--text); border-bottom-color: var(--accent); }
  .tabs .x { font-size: 12px; font-weight: 400; }
  .spacer { flex: 1; }
  .body { flex: 1; min-height: 0; overflow: auto; padding: 14px; display: flex; flex-direction: column; gap: 10px; }
  .body > * { flex-shrink: 0; }
  .note { display: flex; gap: 10px; align-items: center; justify-content: space-between; padding: 9px 14px; background: #2c2210; color: #ffd48a; font-size: 13px; }
  .note.bad { background: #2a1512; color: #ffb3a8; }
  .note button { border: 0; background: none; font-weight: 600; font-size: 13px; cursor: pointer; color: inherit; }

  .clock { text-align: center; }
  .heat { display: flex; align-items: center; justify-content: space-between; font-size: 14px; font-weight: 600; }
  .heat span { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .arrow { width: 34px; height: 30px; border: 0; background: none; font-size: 22px; line-height: 1; color: var(--text2); cursor: pointer; }
  .arrow:disabled { opacity: 0.25; cursor: default; }
  .time { font: 500 62px/1.05 var(--mono); letter-spacing: -0.03em; color: var(--text2); }
  .clock.racing .time { color: var(--text); }
  .state { font-size: 13px; color: var(--text2); min-height: 18px; }

  .acts { display: flex; gap: 8px; }
  .acts.wrap { flex-wrap: wrap; }
  .acts .b { flex: 1; }
  .b { padding: 9px 12px; border-radius: 7px; border: 1px solid var(--button-line); background: var(--raised); color: var(--text); font-size: 13px; font-weight: 500; cursor: pointer; }
  .b:hover:not(:disabled) { border-color: var(--text2); }
  .b:disabled { opacity: 0.42; cursor: default; }
  .b.on { border-color: var(--accent); background: var(--selected); color: var(--accent); }
  .b.now { border-color: var(--text2); }
  .b.go { background: var(--text); border-color: var(--text); color: var(--on-light); font-weight: 600; }
  .b.stop { background: var(--critical); border-color: var(--critical); color: #1d0703; font-weight: 600; }
  .b.wide { width: 100%; }
  button:focus-visible, input:focus-visible, select:focus-visible, textarea:focus-visible { outline: 2px solid var(--accent); outline-offset: 1px; }
  .hint { margin: 0; font-size: 12px; line-height: 1.45; color: var(--text2); }
  .hint.bad { color: #ffb3a8; }

  .seats { list-style: none; margin: 4px 0; padding: 0; display: flex; flex-direction: column; gap: 8px; }
  .seats li { border-left: 4px solid var(--seat, var(--line)); padding: 2px 0 2px 10px; display: flex; flex-direction: column; gap: 6px; }
  .seats .empty { color: var(--text2); font-size: 13px; }
  .who { display: flex; align-items: center; gap: 8px; min-height: 30px; }
  .name { flex: 1; min-width: 0; font: 600 15px var(--sans); color: var(--text); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  input.name { background: none; border: 0; border-bottom: 1px solid transparent; padding: 4px 0; }
  input.name:hover:not(:disabled), input.name:focus { border-bottom-color: var(--button-line); }
  .ready { display: inline-flex; align-items: center; gap: 5px; font-size: 12px; color: var(--text2); cursor: pointer; }
  .ready.on { color: #5ce89e; }
  .res { display: flex; align-items: baseline; gap: 10px; font-size: 13px; color: var(--text2); }
  .res b { font-size: 18px; color: var(--text); }
  .mono { font-family: var(--mono); font-size: 13px; }
  .tune { display: flex; align-items: center; gap: 6px; }
  select, .field input, textarea { background: var(--card-ground); color: var(--text); border: 1px solid var(--button-line); border-radius: 6px; padding: 6px 7px; font: 400 13px var(--sans); min-width: 0; }
  .tune select { flex: 0 1 112px; }
  .video { margin-left: auto; font-size: 12px; color: var(--caution); white-space: nowrap; }
  .video.ok { color: #5ce89e; }
  .laps { display: flex; flex-wrap: wrap; gap: 4px; }
  .laps button { padding: 3px 7px; border: 0; border-radius: 4px; background: var(--raised); font: 400 12px var(--mono); color: var(--text2); cursor: pointer; }
  .laps button:hover:not(:disabled) { color: var(--text); background: var(--selected); }
  .laps button:disabled { cursor: default; }
  .laps .undo { background: none; font-family: var(--sans); text-decoration: underline; }
  .lap kbd { font: 500 12px var(--mono); padding: 1px 6px; margin-left: 6px; border: 1px solid var(--button-line); border-radius: 4px; }

  h4 { margin: 14px 0 0; font-size: 13px; font-weight: 600; color: var(--text); }
  .field { display: flex; flex-direction: column; gap: 4px; font-size: 12px; color: var(--text2); flex: 1; min-width: 0; }
  .field.small { flex: 0 0 84px; }
  .field input { width: 100%; }
  .two { display: flex; gap: 8px; }
  .check { display: flex; align-items: center; gap: 8px; font-size: 13px; color: var(--text); cursor: pointer; }
  .heats { display: flex; flex-direction: column; gap: 6px; font-size: 12px; line-height: 1.5; color: var(--text2); }
  .heats code { font-family: var(--mono); color: var(--text); }
  textarea { resize: vertical; font-family: var(--mono); }
  .scenes { display: grid; grid-template-columns: repeat(3, 1fr); gap: 6px; }
  .url { font: 500 15px var(--mono); padding: 8px 10px; background: var(--card-ground); border-radius: 6px; user-select: all; }
  .link { margin: 0; font-size: 13px; color: var(--caution); }
  .link.ok { color: #5ce89e; }

  footer { display: flex; align-items: center; gap: 8px; padding: 10px 14px; border-top: 1px solid var(--row-line); }
  .recording { display: inline-flex; align-items: center; gap: 7px; font: 500 14px var(--mono); margin-right: auto; }
  .recording i { width: 9px; height: 9px; border-radius: 50%; background: var(--critical); }
  .recording em { font: 400 11px var(--sans); color: var(--caution); }
  .free { margin-left: auto; font-size: 11px; color: var(--text2); text-align: right; }
  .free.low { color: var(--caution); }
</style>
