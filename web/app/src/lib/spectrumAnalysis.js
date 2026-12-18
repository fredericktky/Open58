// Pure RF spectrum analysis helpers: auto peak detection, 3rd-order IMD warnings,
// cleanest-channel ranking, 5 GHz Wi-Fi overlay definitions, and baseline-diff alerts.
import { nearestChannel } from './channels.js';

// Standard 20 MHz 5 GHz Wi-Fi channels (UNII-2c + UNII-3) that overlap 5.8 GHz FPV bands
export const WIFI_5GHZ_CHANNELS = [
  { ch: 100, mhz: 5500, bw: 20, band: 'UNII-2c' },
  { ch: 104, mhz: 5520, bw: 20, band: 'UNII-2c' },
  { ch: 108, mhz: 5540, bw: 20, band: 'UNII-2c' },
  { ch: 112, mhz: 5560, bw: 20, band: 'UNII-2c' },
  { ch: 116, mhz: 5580, bw: 20, band: 'UNII-2c' },
  { ch: 120, mhz: 5600, bw: 20, band: 'UNII-2c' },
  { ch: 124, mhz: 5620, bw: 20, band: 'UNII-2c' },
  { ch: 128, mhz: 5640, bw: 20, band: 'UNII-2c' },
  { ch: 132, mhz: 5660, bw: 20, band: 'UNII-2c' },
  { ch: 136, mhz: 5680, bw: 20, band: 'UNII-2c' },
  { ch: 140, mhz: 5700, bw: 20, band: 'UNII-2c' },
  { ch: 144, mhz: 5720, bw: 20, band: 'UNII-2c' },
  { ch: 149, mhz: 5745, bw: 20, band: 'UNII-3' },
  { ch: 153, mhz: 5765, bw: 20, band: 'UNII-3' },
  { ch: 157, mhz: 5785, bw: 20, band: 'UNII-3' },
  { ch: 161, mhz: 5805, bw: 20, band: 'UNII-3' },
  { ch: 165, mhz: 5825, bw: 20, band: 'UNII-3' },
];

function smooth3(arr) {
  const n = arr.length;
  if (n < 3) return arr;
  const out = new Float32Array(n);
  out[0] = arr[0];
  out[n - 1] = arr[n - 1];
  for (let i = 1; i < n - 1; i++) {
    out[i] = (arr[i - 1] + arr[i] + arr[i + 1]) / 3;
  }
  return out;
}

/**
 * Automatically detect active RF transmitter peaks above the noise floor.
 * @returns {Array<{mhz: number, db: number, snrDb: number, widthMhz: number, channel: string}>}
 */
export function detectPeaks(bins, startMhz, endMhz, floorDb, channels = [], opts = {}) {
  const thresholdDb = opts.thresholdDb ?? 9;
  const minSepMhz = opts.minSepMhz ?? 12;
  const maxPeaks = opts.maxPeaks ?? 8;
  if (!bins || bins.length < 3 || endMhz <= startMhz) return [];

  const n = bins.length;
  const stepMhz = (endMhz - startMhz) / (n - 1);
  const s = smooth3(bins);
  const minVal = floorDb + thresholdDb;

  const raw = [];
  for (let i = 1; i < n - 1; i++) {
    if (s[i] >= minVal && s[i] >= s[i - 1] && s[i] >= s[i + 1]) {
      // Measure -6 dB bandwidth around peak
      const half = s[i] - 6;
      let l = i;
      while (l > 0 && s[l] > half) l--;
      let r = i;
      while (r < n - 1 && s[r] > half) r++;
      const mhz = startMhz + i * stepMhz;
      raw.push({
        mhz,
        db: bins[i],
        snrDb: s[i] - floorDb,
        widthMhz: Math.max(stepMhz, (r - l) * stepMhz),
      });
    }
  }

  // Greedy non-maximum suppression by strongest peak first
  raw.sort((a, b) => b.snrDb - a.snrDb);
  const kept = [];
  for (const p of raw) {
    if (kept.some((k) => Math.abs(k.mhz - p.mhz) < minSepMhz)) continue;
    const ch = nearestChannel(channels, p.mhz);
    kept.push({
      ...p,
      channel: ch && Math.abs(ch.mhz - p.mhz) <= 5 ? ch.name : '',
    });
    if (kept.length >= maxPeaks) break;
  }
  return kept;
}

/**
 * Compute 3rd-order Intermodulation Distortion (IMD) frequencies (2*f1 - f2, 2*f2 - f1)
 * from active detected peaks.
 * @returns {Array<{mhz: number, channel: string, sources: string}>}
 */
export function computeImdProducts(peaks, startMhz, endMhz, channels = []) {
  const strong = (peaks ?? []).filter((p) => p.snrDb >= 10).slice(0, 6);
  if (strong.length < 2) return [];

  const labelOf = (p) => p.channel || `${Math.round(p.mhz)}`;
  const products = [];

  for (let i = 0; i < strong.length; i++) {
    for (let j = i + 1; j < strong.length; j++) {
      const a = strong[i];
      const b = strong[j];
      const pair = `${labelOf(a)}+${labelOf(b)}`;
      for (const f of [2 * a.mhz - b.mhz, 2 * b.mhz - a.mhz]) {
        if (f < startMhz || f > endMhz) continue;
        // Skip if it lands right on one of the two generating peaks
        if (Math.abs(f - a.mhz) < 6 || Math.abs(f - b.mhz) < 6) continue;
        const existing = products.find((x) => Math.abs(x.mhz - f) <= 4);
        if (existing) {
          if (!existing.sources.includes(pair)) existing.sources += `, ${pair}`;
        } else {
          const ch = nearestChannel(channels, f);
          products.push({
            mhz: f,
            channel: ch && Math.abs(ch.mhz - f) <= 6 ? ch.name : '',
            sources: pair,
          });
        }
      }
    }
  }
  return products.sort((a, b) => a.mhz - b.mhz);
}

/**
 * Analyze every channel in a band (e.g. R1..R8) for bar-graph view and cleanest-channel recommendation.
 */
export function analyzeBandChannels(bins, peakBins, startMhz, endMhz, floorDb, bandChannels = [], imdList = []) {
  if (!bins || bins.length < 2 || !bandChannels.length || endMhz <= startMhz) {
    return { bars: [], best: null };
  }
  const n = bins.length;
  const span = endMhz - startMhz;
  const hasPeak = peakBins && peakBins.length === n;
  const halfBw = 8; // +-8 MHz FPV channel passband

  const bars = [];
  for (const ch of bandChannels) {
    if (ch.mhz < startMhz || ch.mhz > endMhz) continue;
    const i0 = Math.max(0, Math.floor(((ch.mhz - halfBw - startMhz) / span) * (n - 1)));
    const i1 = Math.min(n - 1, Math.ceil(((ch.mhz + halfBw - startMhz) / span) * (n - 1)));
    let sum = 0;
    let cnt = 0;
    let maxDb = -Infinity;
    let peakHoldDb = -Infinity;
    for (let i = i0; i <= i1; i++) {
      const v = bins[i];
      sum += v;
      cnt++;
      if (v > maxDb) maxDb = v;
      if (hasPeak && peakBins[i] > peakHoldDb) peakHoldDb = peakBins[i];
    }
    if (cnt === 0) continue;
    const avgDb = sum / cnt;
    const snrDb = maxDb - floorDb;
    const avgAbove = avgDb - floorDb;
    const imd = (imdList ?? []).find((x) => Math.abs(x.mhz - ch.mhz) <= 9) ?? null;
    const score = avgAbove * 0.65 + snrDb * 0.35 + (imd ? 18 : 0);
    const status = snrDb >= 10 ? 'busy' : imd ? 'imd' : snrDb < 5 && avgAbove < 3 ? 'clean' : 'fair';

    bars.push({
      name: ch.name,
      mhz: ch.mhz,
      avgDb,
      maxDb,
      peakHoldDb: hasPeak ? peakHoldDb : maxDb,
      snrDb,
      avgAbove,
      imd,
      score,
      status,
    });
  }

  let best = null;
  for (const b of bars) {
    if (!best || b.score < best.score) best = b;
  }
  return { bars, best };
}

/**
 * Compare current spectrum against a saved baseline to catch newly powered-on transmitters (Pit-Mode watch).
 * @returns {Array<{mhz: number, deltaDb: number, db: number, channel: string}>}
 */
export function detectBaselineAlerts(bins, baselineBins, startMhz, endMhz, channels = [], thresholdDb = 10) {
  if (!bins || !baselineBins || bins.length !== baselineBins.length || bins.length < 3 || endMhz <= startMhz) {
    return [];
  }
  const n = bins.length;
  const stepMhz = (endMhz - startMhz) / (n - 1);
  const diff = new Float32Array(n);
  for (let i = 0; i < n; i++) diff[i] = bins[i] - baselineBins[i];
  const s = smooth3(diff);

  const raw = [];
  for (let i = 1; i < n - 1; i++) {
    if (s[i] >= thresholdDb && s[i] >= s[i - 1] && s[i] >= s[i + 1]) {
      raw.push({ mhz: startMhz + i * stepMhz, deltaDb: s[i], db: bins[i] });
    }
  }
  raw.sort((a, b) => b.deltaDb - a.deltaDb);
  const kept = [];
  for (const r of raw) {
    if (kept.some((k) => Math.abs(k.mhz - r.mhz) < 12)) continue;
    const ch = nearestChannel(channels, r.mhz);
    kept.push({
      ...r,
      channel: ch && Math.abs(ch.mhz - r.mhz) <= 5 ? ch.name : '',
    });
    if (kept.length >= 3) break;
  }
  return kept;
}
