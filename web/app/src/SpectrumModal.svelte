<script>
  import { onMount, onDestroy } from 'svelte';
  import { nearestChannel } from './lib/channels.js';
  import { ANALOG, HDZERO } from './lib/kinds.js';
  import {
    WIFI_5GHZ_CHANNELS,
    detectPeaks,
    computeImdProducts,
    analyzeBandChannels,
    detectBaselineAlerts,
  } from './lib/spectrumAnalysis.js';

  let {
    feeds = [],
    initialSlot = null,
    channels = [],
    onclose = () => {},
  } = $props();

  const runningFeeds = $derived(feeds.filter((f) => f.state === 'running'));
  let selectedSlot = $state(null);
  let viewMode = $state('spectrum'); // 'spectrum' | 'bars'
  let rangeMode = $state('main'); // 'main' | 'full' | 'live40'
  let liveCenterMhz = $state(5800);
  let overlayBand = $state('R'); // 'R' | 'F' | 'E' | 'B' | 'A' | 'L' | 'Off'
  let wifiOn = $state(false);
  let imdOn = $state(true);
  let cleanestOn = $state(false);
  let peakOn = $state(true);
  let tuneKind = $state(ANALOG);

  // Saved baseline snapshot for Pit-Mode "New Signal" alerts
  let baselineBins = $state(null);
  let specError = $state('');

  // Interactive cursor / marker state
  let hoverMhz = $state(null);
  let hoverDb = $state(null);
  let hoverPeak = $state(null);
  let markerMhz = $state(null);

  // Saved watch state per feed slot so closing restores what was playing
  const savedWatch = new Map();
  let tunedOut = false;

  // Canvas refs & rendering state
  let specCanvas = $state(null);
  let wfCanvas = $state(null);
  let specW = $state(800);
  let specH = $state(280);
  let wfH = $state(150);

  let peakBins = $state([]);
  let lastSeq = -1;
  let smoothMinDb = null;
  let smoothMaxDb = null;
  let wfBuf = null;
  let activeFeedSlot = null;

  const activeFeed = $derived(
    runningFeeds.find((f) => f.slot === selectedSlot) ?? runningFeeds[0] ?? null
  );
  const spec = $derived(activeFeed?.spectrum ?? null);

  const effectiveBand = $derived(overlayBand === 'Off' ? 'R' : overlayBand);
  const bandChannels = $derived(
    channels.filter((c) => c.name.startsWith(effectiveBand)).sort((a, b) => a.mhz - b.mhz)
  );
  const overlayChannels = $derived(overlayBand === 'Off' ? [] : bandChannels);

  // Derived RF intelligence from live bins
  const detectedPeaks = $derived.by(() => {
    const s = spec;
    if (!s?.bins?.length) return [];
    return detectPeaks(s.bins, s.start_mhz, s.end_mhz, s.floor_db ?? -80, channels);
  });

  const imdProducts = $derived.by(() => {
    const s = spec;
    if (!imdOn || !s?.bins?.length) return [];
    return computeImdProducts(detectedPeaks, s.start_mhz, s.end_mhz, channels);
  });

  const bandAnalysis = $derived.by(() => {
    const s = spec;
    if (!s?.bins?.length) return { bars: [], best: null };
    return analyzeBandChannels(
      s.bins,
      peakBins,
      s.start_mhz,
      s.end_mhz,
      s.floor_db ?? -80,
      bandChannels,
      imdProducts
    );
  });

  const baselineAlerts = $derived.by(() => {
    const s = spec;
    if (!baselineBins || !s?.bins?.length) return [];
    return detectBaselineAlerts(s.bins, baselineBins, s.start_mhz, s.end_mhz, channels, 10);
  });

  const activeMhz = $derived(hoverMhz ?? markerMhz);
  const activeChannel = $derived(
    activeMhz != null ? nearestChannel(channels, activeMhz) : null
  );

  // 256-entry RGB LUT for the RF waterfall: void -> deep blue -> cyan -> amber -> red
  const WF_LUT = new Uint8Array(256 * 3);
  (() => {
    const stops = [
      [0, 6, 10, 16],
      [48, 12, 32, 68],
      [110, 20, 118, 178],
      [170, 92, 200, 255],
      [220, 255, 181, 71],
      [255, 255, 92, 72],
    ];
    for (let i = 0; i < 256; i++) {
      let s = 0;
      while (s < stops.length - 2 && i > stops[s + 1][0]) s++;
      const [x0, r0, g0, b0] = stops[s];
      const [x1, r1, g1, b1] = stops[s + 1];
      const t = x1 > x0 ? (i - x0) / (x1 - x0) : 0;
      WF_LUT[i * 3] = Math.round(r0 + (r1 - r0) * t);
      WF_LUT[i * 3 + 1] = Math.round(g0 + (g1 - g0) * t);
      WF_LUT[i * 3 + 2] = Math.round(b0 + (b1 - b0) * t);
    }
  })();

  function getRangeMhz() {
    if (rangeMode === 'full') return [5340, 5960];
    if (rangeMode === 'live40') {
      const c = Math.max(5120, Math.min(6080, liveCenterMhz));
      return [c - 20, c + 20];
    }
    return [5640, 5960];
  }

  function resetTraces() {
    peakBins = [];
    baselineBins = null;
    smoothMinDb = null;
    smoothMaxDb = null;
    if (wfBuf) wfBuf.fill(0);
    if (wfCanvas) {
      const ctx = wfCanvas.getContext('2d');
      ctx?.clearRect(0, 0, wfCanvas.width, wfCanvas.height);
    }
  }

  function clearPeak() {
    peakBins = spec?.bins ? spec.bins.slice() : [];
    drawSpectrum();
  }

  function toggleBaseline() {
    if (baselineBins) {
      baselineBins = null;
    } else if (spec?.bins?.length) {
      baselineBins = spec.bins.slice();
    }
    drawSpectrum();
  }

  function restoreFeed(slot) {
    if (slot == null) return;
    const f = feeds.find((x) => x.slot === slot);
    if (!f || f.state !== 'running') return;
    const prev = savedWatch.get(slot);
    if (prev && prev.hz > 5e9) f.watch(prev.hz, prev.kind);
    else f.idle();
  }

  function startOnFeed(f) {
    if (!f || f.state !== 'running') return;
    if (!savedWatch.has(f.slot)) {
      savedWatch.set(f.slot, f.watched ? { ...f.watched } : null);
      if (f.watched?.hz > 5e9) {
        liveCenterMhz = Math.round(f.watched.hz / 1e6);
        tuneKind = f.watched.kind;
      }
    }
    const [s, e] = getRangeMhz();
    lastSeq = -1;
    specError = '';
    resetTraces();
    f.startSpectrum(s, e)
      .then((res) => {
        if (res && !res.ok) {
          specError = res.text === 'unknown command'
            ? 'Your running open58-host executable is outdated — restart with the newly built host.'
            : (res.text || 'Failed to start spectrum analyzer');
        }
      })
      .catch((err) => {
        specError = err?.message || 'Failed to start spectrum analyzer';
      });
  }

  function selectFeed(slot) {
    if (slot === selectedSlot) return;
    if (activeFeedSlot != null && activeFeedSlot !== slot) {
      restoreFeed(activeFeedSlot);
    }
    selectedSlot = slot;
    activeFeedSlot = slot;
    const f = runningFeeds.find((x) => x.slot === slot);
    if (f) startOnFeed(f);
  }

  function setRange(mode) {
    rangeMode = mode;
    if (mode === 'live40' && markerMhz != null) {
      liveCenterMhz = Math.round(markerMhz);
    }
    if (activeFeed) startOnFeed(activeFeed);
  }

  function zoomLive40At(mhz) {
    liveCenterMhz = Math.round(mhz);
    rangeMode = 'live40';
    viewMode = 'spectrum';
    if (activeFeed) startOnFeed(activeFeed);
  }

  function tuneToMhz(mhz, kind = tuneKind) {
    const f = activeFeed;
    if (!f || f.state !== 'running') return;
    const near = nearestChannel(channels, mhz);
    const targetMhz = near && Math.abs(near.mhz - mhz) <= 3 ? near.mhz : Math.round(mhz);
    tunedOut = true;
    f.watch(targetMhz * 1e6, kind);
    onclose();
  }

  function handleClose() {
    if (!tunedOut && activeFeedSlot != null) {
      restoreFeed(activeFeedSlot);
    }
    onclose();
  }

  function pushWaterfallRow(bins, floorDb) {
    if (!wfCanvas || !bins?.length) return;
    const cw = Math.max(1, Math.floor(specW));
    const ch = Math.max(1, Math.floor(wfH));
    if (wfCanvas.width !== cw || wfCanvas.height !== ch) {
      wfCanvas.width = cw;
      wfCanvas.height = ch;
      wfBuf = new Uint8ClampedArray(cw * ch * 4);
      for (let i = 3; i < wfBuf.length; i += 4) wfBuf[i] = 255;
    }
    const rowBytes = cw * 4;
    wfBuf.copyWithin(rowBytes, 0, wfBuf.length - rowBytes);

    const minDb = floorDb - 2;
    const spanDb = 48;
    const n = bins.length;
    for (let x = 0; x < cw; x++) {
      const idx = Math.min(n - 1, Math.floor((x / cw) * n));
      const norm = Math.max(0, Math.min(1, (bins[idx] - minDb) / spanDb));
      const ci = Math.min(255, Math.floor(norm * 255)) * 3;
      const p = x * 4;
      wfBuf[p] = WF_LUT[ci];
      wfBuf[p + 1] = WF_LUT[ci + 1];
      wfBuf[p + 2] = WF_LUT[ci + 2];
      wfBuf[p + 3] = 255;
    }
    const ctx = wfCanvas.getContext('2d');
    if (ctx) {
      ctx.putImageData(new ImageData(wfBuf, cw, ch), 0, 0);
    }
  }

  function drawSpectrum() {
    if (!specCanvas || viewMode !== 'spectrum') return;
    const dpr = window.devicePixelRatio || 1;
    const w = Math.max(1, Math.floor(specW));
    const h = Math.max(1, Math.floor(specH));
    if (specCanvas.width !== Math.floor(w * dpr) || specCanvas.height !== Math.floor(h * dpr)) {
      specCanvas.width = Math.floor(w * dpr);
      specCanvas.height = Math.floor(h * dpr);
    }
    const ctx = specCanvas.getContext('2d');
    if (!ctx) return;
    ctx.save();
    ctx.scale(dpr, dpr);

    ctx.fillStyle = '#080b0e';
    ctx.fillRect(0, 0, w, h);

    const padL = 44;
    const padR = 12;
    const padT = 24;
    const padB = 24;
    const pw = Math.max(10, w - padL - padR);
    const ph = Math.max(10, h - padT - padB);

    const s = spec;
    const startMhz = s?.start_mhz ?? getRangeMhz()[0];
    const endMhz = s?.end_mhz ?? getRangeMhz()[1];
    const spanMhz = Math.max(1, endMhz - startMhz);

    const floorDb = s?.floor_db ?? -80;
    const peakDb = s?.peak_db ?? -30;
    const targetMin = Math.floor((floorDb - 6) / 10) * 10;
    const targetMax = Math.ceil(Math.max(floorDb + 54, peakDb + 12) / 10) * 10;
    if (smoothMinDb == null) {
      smoothMinDb = targetMin;
      smoothMaxDb = targetMax;
    } else {
      smoothMinDb += (targetMin - smoothMinDb) * 0.15;
      smoothMaxDb += (targetMax - smoothMaxDb) * 0.15;
    }
    const minDb = smoothMinDb;
    const maxDb = Math.max(minDb + 20, smoothMaxDb);

    const xOfMhz = (mhz) => padL + ((mhz - startMhz) / spanMhz) * pw;
    const yOfDb = (db) => padT + (1 - Math.max(0, Math.min(1, (db - minDb) / (maxDb - minDb)))) * ph;

    // 5 GHz Wi-Fi band shaded blocks
    if (wifiOn) {
      ctx.save();
      ctx.beginPath();
      ctx.rect(padL, padT, pw, ph);
      ctx.clip();
      ctx.font = '500 9px "Plex Mono", ui-monospace, monospace';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'bottom';
      for (const wf of WIFI_5GHZ_CHANNELS) {
        const x0 = xOfMhz(wf.mhz - wf.bw / 2);
        const x1 = xOfMhz(wf.mhz + wf.bw / 2);
        if (x1 < padL || x0 > padL + pw) continue;
        ctx.fillStyle = wf.band === 'UNII-3' ? 'rgba(185, 166, 255, 0.10)' : 'rgba(155, 135, 245, 0.07)';
        ctx.fillRect(x0, padT, x1 - x0, ph);
        ctx.strokeStyle = 'rgba(185, 166, 255, 0.18)';
        ctx.lineWidth = 1;
        ctx.strokeRect(x0 + 0.5, padT + 0.5, x1 - x0 - 1, ph - 1);
        ctx.fillStyle = 'rgba(185, 166, 255, 0.65)';
        ctx.fillText(`W${wf.ch}`, (x0 + x1) / 2, padT + ph - 4);
      }
      ctx.restore();
    }

    // Horizontal dB grid
    ctx.font = '500 10px "Plex Mono", ui-monospace, monospace';
    ctx.textAlign = 'right';
    ctx.textBaseline = 'middle';
    const firstDb = Math.ceil(minDb / 10) * 10;
    for (let db = firstDb; db <= maxDb; db += 10) {
      const y = Math.round(yOfDb(db)) + 0.5;
      ctx.strokeStyle = 'rgba(255,255,255,0.06)';
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(padL, y);
      ctx.lineTo(w - padR, y);
      ctx.stroke();
      ctx.fillStyle = '#6c7a86';
      ctx.fillText(`${db}`, padL - 6, y);
    }

    // Vertical frequency grid
    const freqStep = spanMhz <= 60 ? 5 : spanMhz <= 360 ? 50 : 100;
    const firstFreq = Math.ceil(startMhz / freqStep) * freqStep;
    ctx.textAlign = 'center';
    ctx.textBaseline = 'top';
    for (let f = firstFreq; f <= endMhz; f += freqStep) {
      const x = Math.round(xOfMhz(f)) + 0.5;
      ctx.strokeStyle = 'rgba(255,255,255,0.06)';
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(x, padT);
      ctx.lineTo(x, h - padB);
      ctx.stroke();
      ctx.fillStyle = '#6c7a86';
      ctx.fillText(`${f}`, x, h - padB + 6);
    }

    // FPV channel markers overlay (highlight cleanest channel in green when enabled)
    const bestName = cleanestOn && bandAnalysis.best?.status === 'clean' ? bandAnalysis.best.name : null;
    for (const ch of overlayChannels) {
      if (ch.mhz < startMhz || ch.mhz > endMhz) continue;
      const x = Math.round(xOfMhz(ch.mhz)) + 0.5;
      const isBest = ch.name === bestName;
      if (isBest) {
        const bx0 = xOfMhz(ch.mhz - 8);
        const bx1 = xOfMhz(ch.mhz + 8);
        ctx.fillStyle = 'rgba(72, 224, 146, 0.08)';
        ctx.fillRect(bx0, padT, bx1 - bx0, ph);
      }
      ctx.strokeStyle = isBest ? 'rgba(72, 224, 146, 0.45)' : 'rgba(92, 200, 255, 0.22)';
      ctx.setLineDash([3, 3]);
      ctx.beginPath();
      ctx.moveTo(x, padT);
      ctx.lineTo(x, h - padB);
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.fillStyle = isBest ? '#5ce89e' : '#5cc8ff';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'bottom';
      ctx.fillText(ch.name, x, padT - 5);
    }

    // Plot area clip
    ctx.save();
    ctx.beginPath();
    ctx.rect(padL, padT, pw, ph);
    ctx.clip();

    // IMD danger zones
    if (imdOn && imdProducts.length) {
      for (const imd of imdProducts) {
        const x0 = xOfMhz(imd.mhz - 5);
        const x1 = xOfMhz(imd.mhz + 5);
        const xc = xOfMhz(imd.mhz);
        ctx.fillStyle = 'rgba(255, 107, 87, 0.14)';
        ctx.fillRect(x0, padT, Math.max(4, x1 - x0), ph);
        ctx.strokeStyle = 'rgba(255, 107, 87, 0.55)';
        ctx.setLineDash([2, 3]);
        ctx.beginPath();
        ctx.moveTo(xc, padT);
        ctx.lineTo(xc, padT + ph);
        ctx.stroke();
        ctx.setLineDash([]);
        ctx.fillStyle = '#ff6b57';
        ctx.font = '600 9px "Plex Mono", ui-monospace, monospace';
        ctx.textAlign = 'center';
        ctx.textBaseline = 'top';
        ctx.fillText(`IMD ${imd.channel || ''}`.trim(), xc, padT + 4);
      }
    }

    const bins = s?.bins;
    if (bins && bins.length > 1) {
      const n = bins.length;

      // Saved baseline ghost trace
      if (baselineBins && baselineBins.length === n) {
        ctx.beginPath();
        for (let i = 0; i < n; i++) {
          const x = padL + (i / (n - 1)) * pw;
          const y = yOfDb(baselineBins[i]);
          if (i === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        }
        ctx.strokeStyle = 'rgba(179, 190, 200, 0.45)';
        ctx.setLineDash([4, 4]);
        ctx.lineWidth = 1.2;
        ctx.stroke();
        ctx.setLineDash([]);
      }

      // Peak hold trace
      if (peakOn && peakBins.length === n) {
        ctx.beginPath();
        for (let i = 0; i < n; i++) {
          const x = padL + (i / (n - 1)) * pw;
          const y = yOfDb(peakBins[i]);
          if (i === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        }
        ctx.strokeStyle = 'rgba(255, 181, 71, 0.72)';
        ctx.lineWidth = 1.25;
        ctx.stroke();
      }

      // Live trace fill
      const grad = ctx.createLinearGradient(0, padT, 0, padT + ph);
      grad.addColorStop(0, 'rgba(92, 200, 255, 0.34)');
      grad.addColorStop(1, 'rgba(92, 200, 255, 0.02)');
      ctx.beginPath();
      ctx.moveTo(padL, padT + ph);
      for (let i = 0; i < n; i++) {
        const x = padL + (i / (n - 1)) * pw;
        const y = yOfDb(bins[i]);
        ctx.lineTo(x, y);
      }
      ctx.lineTo(padL + pw, padT + ph);
      ctx.closePath();
      ctx.fillStyle = grad;
      ctx.fill();

      // Live trace stroke
      ctx.beginPath();
      for (let i = 0; i < n; i++) {
        const x = padL + (i / (n - 1)) * pw;
        const y = yOfDb(bins[i]);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.strokeStyle = '#5cc8ff';
      ctx.lineWidth = 1.75;
      ctx.stroke();

      // Auto-detected peak badges
      ctx.font = '600 10px "Plex Mono", ui-monospace, monospace';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'middle';
      for (const p of detectedPeaks) {
        const px = xOfMhz(p.mhz);
        const py = yOfDb(p.db);
        const wide = p.widthMhz > 22;
        const txt = `${p.channel || Math.round(p.mhz)} +${Math.round(p.snrDb)}dB`;
        const tw = ctx.measureText(txt).width + 10;
        const bx = Math.max(padL + 2, Math.min(padL + pw - tw - 2, px - tw / 2));
        const by = Math.max(padT + 4, py - 24);
        ctx.fillStyle = wide ? 'rgba(255, 181, 71, 0.22)' : 'rgba(15, 19, 22, 0.88)';
        ctx.strokeStyle = wide ? '#ffb547' : 'rgba(92, 200, 255, 0.65)';
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.roundRect(bx, by, tw, 16, 4);
        ctx.fill();
        ctx.stroke();
        ctx.fillStyle = wide ? '#ffb547' : '#eef3f6';
        ctx.fillText(txt, bx + tw / 2, by + 8.5);
        ctx.fillStyle = wide ? '#ffb547' : '#5cc8ff';
        ctx.beginPath();
        ctx.arc(px, py, 3, 0, Math.PI * 2);
        ctx.fill();
      }
    }

    // Selected marker line
    if (markerMhz != null && markerMhz >= startMhz && markerMhz <= endMhz) {
      const mx = Math.round(xOfMhz(markerMhz)) + 0.5;
      ctx.strokeStyle = 'rgba(255, 181, 71, 0.85)';
      ctx.lineWidth = 1.2;
      ctx.beginPath();
      ctx.moveTo(mx, padT);
      ctx.lineTo(mx, padT + ph);
      ctx.stroke();
    }

    // Hover crosshair
    if (hoverMhz != null && hoverMhz >= startMhz && hoverMhz <= endMhz) {
      const hx = Math.round(xOfMhz(hoverMhz)) + 0.5;
      ctx.strokeStyle = 'rgba(238, 243, 246, 0.45)';
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(hx, padT);
      ctx.lineTo(hx, padT + ph);
      ctx.stroke();
      if (hoverDb != null) {
        const hy = yOfDb(hoverDb);
        ctx.fillStyle = '#eef3f6';
        ctx.beginPath();
        ctx.arc(hx, hy, 3.5, 0, Math.PI * 2);
        ctx.fill();
      }
    }

    ctx.restore();
    ctx.restore();
  }

  function pointerToMhz(e) {
    if (!specCanvas) return null;
    const rect = specCanvas.getBoundingClientRect();
    const padL = 44;
    const padR = 12;
    const pw = Math.max(10, rect.width - padL - padR);
    const x = e.clientX - rect.left - padL;
    if (x < 0 || x > pw) return null;
    const s = spec;
    const startMhz = s?.start_mhz ?? getRangeMhz()[0];
    const endMhz = s?.end_mhz ?? getRangeMhz()[1];
    return startMhz + (x / pw) * (endMhz - startMhz);
  }

  function updateHover(e) {
    const mhz = pointerToMhz(e);
    hoverMhz = mhz;
    const s = spec;
    if (mhz != null && s?.bins?.length) {
      const t = (mhz - s.start_mhz) / Math.max(1, s.end_mhz - s.start_mhz);
      const idx = Math.max(0, Math.min(s.bins.length - 1, Math.round(t * (s.bins.length - 1))));
      hoverDb = s.bins[idx];
      hoverPeak = peakBins[idx] ?? null;
    } else {
      hoverDb = null;
      hoverPeak = null;
    }
    drawSpectrum();
  }

  function onCanvasClick(e) {
    const mhz = pointerToMhz(e);
    if (mhz != null) {
      markerMhz = mhz;
      drawSpectrum();
    }
  }

  function onCanvasDblClick(e) {
    const mhz = pointerToMhz(e);
    if (mhz != null) tuneToMhz(mhz);
  }

  $effect(() => {
    const s = spec;
    if (!s || !s.bins?.length) {
      drawSpectrum();
      return;
    }
    if (s.seq !== lastSeq) {
      lastSeq = s.seq;
      if (peakBins.length !== s.bins.length) {
        peakBins = s.bins.slice();
      } else {
        const next = peakBins.slice();
        for (let i = 0; i < s.bins.length; i++) {
          if (s.bins[i] > next[i]) next[i] = s.bins[i];
        }
        peakBins = next;
      }
      if (viewMode === 'spectrum') pushWaterfallRow(s.bins, s.floor_db ?? -80);
    }
    drawSpectrum();
  });

  $effect(() => {
    void specW;
    void specH;
    void overlayBand;
    void peakOn;
    void wifiOn;
    void imdOn;
    void cleanestOn;
    void viewMode;
    void baselineBins;
    drawSpectrum();
  });

  onMount(() => {
    const startFeed =
      (initialSlot != null ? runningFeeds.find((f) => f.slot === initialSlot) : null) ??
      runningFeeds[0] ??
      null;
    if (startFeed) {
      selectedSlot = startFeed.slot;
      activeFeedSlot = startFeed.slot;
      startOnFeed(startFeed);
    }
  });

  onDestroy(() => {
    if (!tunedOut && activeFeedSlot != null) {
      restoreFeed(activeFeedSlot);
    }
  });
</script>

<div class="modal-backdrop" onclick={handleClose} role="presentation">
  <div
    class="spec-modal"
    tabindex="-1"
    onclick={(e) => e.stopPropagation()}
    onkeydown={(e) => e.stopPropagation()}
    role="dialog"
    aria-label="RF Spectrum Analyzer"
  >
    <div class="spec-head">
      <div class="title-wrap">
        <h3>5.8 GHz Spectrum Analyzer</h3>
        {#if activeFeed}
          <span class="sub">
            Screen {activeFeed.slot + 1} · bus {activeFeed.bus}:{activeFeed.port || '-'} · USB {activeFeed.usb}
          </span>
        {/if}
      </div>

      <div class="head-controls">
        {#if runningFeeds.length > 1}
          <div class="seg" role="group" aria-label="Adapter">
            {#each runningFeeds as f}
              <button class:active={activeFeed?.slot === f.slot} onclick={() => selectFeed(f.slot)}>
                #{f.slot + 1}
              </button>
            {/each}
          </div>
        {/if}

        <div class="seg" role="group" aria-label="View mode">
          <button class:active={viewMode === 'spectrum'} onclick={() => (viewMode = 'spectrum')}>Spectrum</button>
          <button class:active={viewMode === 'bars'} onclick={() => (viewMode = 'bars')}>Bars</button>
        </div>

        <div class="seg" role="group" aria-label="Frequency range">
          <button class:active={rangeMode === 'main'} onclick={() => setRange('main')}>5.8G Main</button>
          <button class:active={rangeMode === 'full'} onclick={() => setRange('full')}>Full + Low</button>
          <button class:active={rangeMode === 'live40'} onclick={() => setRange('live40')}>Live 40M</button>
        </div>

        <button class="tbtn" onclick={handleClose}>Close</button>
      </div>
    </div>

    <div class="toolbar-row">
      <div class="band-group">
        <span class="lbl">Band</span>
        <div class="seg" role="group" aria-label="Band overlay">
          {#each ['R', 'F', 'E', 'B', 'A', 'L', 'Off'] as b}
            <button class:active={overlayBand === b} onclick={() => (overlayBand = b)}>{b}</button>
          {/each}
        </div>
        <button class="tbtn" class:active={wifiOn} onclick={() => (wifiOn = !wifiOn)} title="Show 5 GHz Wi-Fi channels 100-165">
          Wi-Fi
        </button>
        <button class="tbtn" class:active={imdOn} onclick={() => (imdOn = !imdOn)} title="Highlight 3rd-order IMD frequencies from active peaks">
          IMD
        </button>
        <button class="tbtn" class:active={cleanestOn} onclick={() => (cleanestOn = !cleanestOn)} title="Highlight cleanest channel in current band">
          Clean
        </button>
        <button class="tbtn" class:active={peakOn} onclick={() => (peakOn = !peakOn)}>Peak</button>
        <button class="tbtn" onclick={clearPeak}>Clear</button>
        <button
          class="tbtn"
          class:active={baselineBins != null}
          onclick={toggleBaseline}
          title="Save current spectrum as baseline to alert when a new transmitter powers on"
        >
          {baselineBins ? 'Baseline: ON' : 'Baseline'}
        </button>
      </div>

      {#if cleanestOn && bandAnalysis.best}
        <div class="insight-group">
          <button
            class="clean-pill"
            onclick={() => (markerMhz = bandAnalysis.best.mhz)}
            ondblclick={() => tuneToMhz(bandAnalysis.best.mhz)}
            title="Cleanest channel in Band {effectiveBand} (click to mark, double-click to tune)"
          >
            Cleanest: <strong>{bandAnalysis.best.name}</strong> ({bandAnalysis.best.mhz})
          </button>
        </div>
      {/if}
    </div>

    {#if specError}
      <div class="alert-bar">
        <span class="alert-dot"></span>
        <strong>SPECTRUM ERROR:</strong>
        <span>{specError}</span>
      </div>
    {:else if baselineAlerts.length > 0}
      <div class="alert-bar">
        <span class="alert-dot"></span>
        <strong>NEW SIGNAL:</strong>
        {#each baselineAlerts as a}
          <button class="alert-chip" onclick={() => (markerMhz = a.mhz)}>
            {a.channel ? `${a.channel} (${Math.round(a.mhz)})` : `${Math.round(a.mhz)} MHz`} +{Math.round(a.deltaDb)} dB
          </button>
        {/each}
      </div>
    {/if}

    {#if viewMode === 'spectrum'}
      <div class="canvas-stack">
        <div class="spec-wrap" bind:clientWidth={specW} bind:clientHeight={specH}>
          <canvas
            bind:this={specCanvas}
            class="spec-canvas"
            onpointermove={updateHover}
            onpointerleave={() => { hoverMhz = null; hoverDb = null; hoverPeak = null; drawSpectrum(); }}
            onclick={onCanvasClick}
            ondblclick={onCanvasDblClick}
          ></canvas>
        </div>
        <div class="wf-wrap" bind:clientHeight={wfH}>
          <canvas bind:this={wfCanvas} class="wf-canvas"></canvas>
        </div>
      </div>
    {:else}
      <div class="bars-board">
        {#if bandAnalysis.bars.length === 0}
          <div class="bars-empty">No Band {effectiveBand} channels inside current frequency range.</div>
        {:else}
          {#each bandAnalysis.bars as bar}
            {@const pct = Math.max(4, Math.min(100, (bar.snrDb / 45) * 100))}
            {@const pkPct = Math.max(4, Math.min(100, ((bar.peakHoldDb - (spec?.floor_db ?? -80)) / 45) * 100))}
            {@const isBest = cleanestOn && bandAnalysis.best?.name === bar.name && bar.status === 'clean'}
            {@const isSel = markerMhz != null && Math.abs(markerMhz - bar.mhz) <= 3}
            <button
              class="bar-col"
              class:selected={isSel}
              class:best={isBest}
              onclick={() => (markerMhz = bar.mhz)}
              ondblclick={() => tuneToMhz(bar.mhz)}
            >
              <div class="bar-top-tag">
                {#if isBest}
                  <span class="tag-clean">BEST</span>
                {:else if bar.status === 'imd'}
                  <span class="tag-imd" title="IMD from {bar.imd?.sources}">IMD</span>
                {:else if bar.status === 'busy'}
                  <span class="tag-busy">BUSY</span>
                {:else}
                  <span class="tag-db">+{Math.max(0, Math.round(bar.snrDb))}</span>
                {/if}
              </div>
              <div class="bar-track">
                {#if peakOn}
                  <div class="bar-peak-tick" style:bottom="{pkPct}%"></div>
                {/if}
                <div class="bar-fill {bar.status}" style:height="{pct}%"></div>
              </div>
              <div class="bar-name">{bar.name}</div>
              <div class="bar-mhz">{bar.mhz}</div>
            </button>
          {/each}
        {/if}
      </div>
    {/if}

    <div class="spec-foot">
      <div class="readout-pill">
        {#if activeMhz != null}
          <span class="freq">{activeMhz.toFixed(1)} MHz</span>
          {#if activeChannel}
            <span class="ch-badge">{activeChannel.name}</span>
          {/if}
          {#if hoverDb != null}
            <span class="db">{hoverDb.toFixed(1)} dB</span>
          {/if}
          {#if peakOn && hoverPeak != null}
            <span class="pk">pk {hoverPeak.toFixed(1)}</span>
          {/if}
        {:else if spec}
          <span class="muted">
            {spec.start_mhz.toFixed(0)}–{spec.end_mhz.toFixed(0)} MHz · floor {spec.floor_db.toFixed(1)} dB · {detectedPeaks.length} peak{detectedPeaks.length === 1 ? '' : 's'}{imdProducts.length ? ` · ${imdProducts.length} IMD` : ''}
          </span>
        {:else}
          <span class="muted">Sweeping 5.8 GHz…</span>
        {/if}
      </div>

      <div class="tune-actions">
        {#if markerMhz != null}
          {@const mCh = nearestChannel(channels, markerMhz)}
          <button class="tbtn" onclick={() => zoomLive40At(markerMhz)}>
            Zoom 40M @ {Math.round(markerMhz)}
          </button>
          <div class="seg" role="group" aria-label="Tune system">
            <button class:active={tuneKind === ANALOG} onclick={() => (tuneKind = ANALOG)}>Analog</button>
            <button class:active={tuneKind === HDZERO} onclick={() => (tuneKind = HDZERO)}>HDZero</button>
          </div>
          <button class="tbtn primary" onclick={() => tuneToMhz(markerMhz, tuneKind)}>
            Tune {mCh && Math.abs(mCh.mhz - markerMhz) <= 3 ? `${mCh.name} (${mCh.mhz})` : `${Math.round(markerMhz)} MHz`}
          </button>
        {:else}
          <span class="hint">Click to place marker · Double-click to tune</span>
        {/if}
      </div>
    </div>
  </div>
</div>

<style>
  .modal-backdrop {
    position: fixed;
    inset: 0;
    background: rgb(0 0 0 / 72%);
    display: grid;
    place-items: center;
    z-index: 35;
    padding: 16px;
  }
  .spec-modal {
    width: min(1100px, 96vw);
    height: min(700px, 93vh);
    background: var(--surface);
    border: 1px solid var(--line);
    border-radius: 14px;
    padding: 14px 16px;
    display: flex;
    flex-direction: column;
    gap: 10px;
    box-shadow: 0 24px 60px rgb(0 0 0 / 65%);
  }
  .spec-head {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
    flex-wrap: wrap;
  }
  .title-wrap { display: flex; align-items: baseline; gap: 10px; }
  .spec-head h3 { margin: 0; font-size: 16px; font-weight: 600; }
  .sub { font-family: var(--mono); font-size: 11px; color: var(--text3); }
  .head-controls { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }

  .toolbar-row {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 10px;
    flex-wrap: wrap;
  }
  .band-group { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
  .insight-group { display: flex; align-items: center; gap: 8px; }
  .lbl { font-size: 12px; color: var(--text3); }

  .clean-pill {
    padding: 4px 10px;
    border-radius: 7px;
    background: rgb(62 214 134 / 14%);
    border: 1px solid rgb(62 214 134 / 45%);
    color: #5ce89e;
    font-family: var(--mono);
    font-size: 12px;
    cursor: pointer;
  }
  .clean-pill:hover { background: rgb(62 214 134 / 22%); }

  .alert-bar {
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 6px 10px;
    border-radius: 8px;
    background: rgb(255 107 87 / 14%);
    border: 1px solid rgb(255 107 87 / 50%);
    color: #ff9c8f;
    font-family: var(--mono);
    font-size: 12px;
    flex-wrap: wrap;
  }
  .alert-dot {
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--critical);
    box-shadow: 0 0 8px var(--critical);
  }
  .alert-chip {
    padding: 2px 8px;
    border-radius: 5px;
    background: rgb(255 107 87 / 22%);
    border: 1px solid rgb(255 107 87 / 50%);
    color: var(--text);
    font-family: var(--mono);
    font-size: 11px;
    cursor: pointer;
  }

  .canvas-stack {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    gap: 4px;
    border: 1px solid var(--row-line);
    border-radius: 10px;
    overflow: hidden;
    background: #080b0e;
  }
  .spec-wrap { flex: 1.7; min-height: 160px; position: relative; }
  .wf-wrap { flex: 1; min-height: 88px; position: relative; border-top: 1px solid var(--row-line); }
  .spec-canvas { width: 100%; height: 100%; display: block; cursor: crosshair; }
  .wf-canvas {
    width: 100%;
    height: 100%;
    display: block;
    padding-left: 44px;
    padding-right: 12px;
    box-sizing: border-box;
    background: #060a10;
  }

  .bars-board {
    flex: 1;
    min-height: 0;
    display: grid;
    grid-template-columns: repeat(8, 1fr);
    gap: 10px;
    padding: 16px;
    border: 1px solid var(--row-line);
    border-radius: 10px;
    background: #080b0e;
  }
  .bars-empty {
    grid-column: 1 / -1;
    display: grid;
    place-items: center;
    color: var(--text3);
    font-size: 13px;
  }
  .bar-col {
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: 6px;
    padding: 10px 6px;
    border-radius: 10px;
    background: var(--raised);
    border: 1px solid var(--row-line);
    cursor: pointer;
    min-height: 0;
  }
  .bar-col:hover { border-color: var(--button-line); }
  .bar-col.selected { border-color: var(--caution); background: #1a2127; }
  .bar-col.best { border-color: rgb(92 232 158 / 55%); }
  .bar-top-tag { height: 18px; display: flex; align-items: center; font-family: var(--mono); font-size: 10px; font-weight: 600; }
  .tag-clean { padding: 1px 6px; border-radius: 4px; background: rgb(62 214 134 / 18%); color: #5ce89e; }
  .tag-imd { padding: 1px 6px; border-radius: 4px; background: rgb(255 107 87 / 22%); color: #ff6b57; }
  .tag-busy { padding: 1px 6px; border-radius: 4px; background: rgb(255 181 71 / 20%); color: #ffb547; }
  .tag-db { color: var(--text3); }
  .bar-track {
    flex: 1;
    width: 100%;
    max-width: 44px;
    background: #0c1116;
    border: 1px solid var(--row-line);
    border-radius: 6px;
    position: relative;
    overflow: hidden;
    display: flex;
    align-items: flex-end;
  }
  .bar-fill { width: 100%; transition: height 120ms ease-out; border-radius: 0 0 4px 4px; }
  .bar-fill.clean { background: linear-gradient(to top, #278f5c, #5ce89e); }
  .bar-fill.fair { background: linear-gradient(to top, #1b6b99, #5cc8ff); }
  .bar-fill.busy { background: linear-gradient(to top, #b85d1a, #ffb547); }
  .bar-fill.imd { background: linear-gradient(to top, #a13328, #ff6b57); }
  .bar-peak-tick {
    position: absolute;
    left: 0;
    right: 0;
    height: 2px;
    background: var(--caution);
    z-index: 2;
  }
  .bar-name { font-family: var(--mono); font-size: 14px; font-weight: 600; color: var(--text); }
  .bar-mhz { font-family: var(--mono); font-size: 11px; color: var(--text3); }

  .spec-foot {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 10px;
    min-height: 30px;
    flex-wrap: wrap;
  }
  .readout-pill {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    padding: 4px 10px;
    border-radius: 7px;
    background: var(--raised);
    border: 1px solid var(--row-line);
    font-family: var(--mono);
    font-size: 12px;
  }
  .freq { color: var(--text); font-weight: 600; }
  .ch-badge {
    padding: 1px 6px;
    border-radius: 4px;
    background: rgb(92 200 255 / 18%);
    color: var(--accent);
    font-weight: 600;
  }
  .db { color: var(--accent); }
  .pk { color: var(--caution); }
  .muted { color: var(--text3); }
  .hint { font-size: 12px; color: var(--text3); }
  .tune-actions { display: flex; align-items: center; gap: 8px; }

  .seg {
    display: inline-flex;
    background: var(--raised);
    border: 1px solid var(--line);
    border-radius: 7px;
    overflow: hidden;
  }
  .seg button {
    padding: 4px 9px;
    background: transparent;
    border: none;
    color: var(--text2);
    font-size: 12px;
    font-weight: 500;
    cursor: pointer;
  }
  .seg button.active {
    background: var(--accent);
    color: var(--on-accent);
    font-weight: 600;
  }
  .tbtn {
    padding: 5px 9px;
    border-radius: 7px;
    background: var(--raised);
    border: 1px solid var(--button-line);
    color: var(--text);
    font-size: 12px;
    font-weight: 500;
    cursor: pointer;
  }
  .tbtn:hover:not(:disabled) { border-color: var(--accent); }
  .tbtn.active {
    background: var(--selected);
    border-color: var(--accent);
    color: var(--accent);
  }
  .tbtn.primary {
    background: var(--accent);
    border-color: var(--accent);
    color: var(--on-accent);
    font-weight: 600;
  }
</style>
