import { describe, it, expect } from 'vitest';
import {
  detectPeaks,
  computeImdProducts,
  analyzeBandChannels,
  detectBaselineAlerts,
  WIFI_5GHZ_CHANNELS,
} from './spectrumAnalysis.js';

const RACEBAND = [
  { name: 'R1', mhz: 5658 },
  { name: 'R2', mhz: 5695 },
  { name: 'R3', mhz: 5732 },
  { name: 'R4', mhz: 5769 },
  { name: 'R5', mhz: 5806 },
  { name: 'R6', mhz: 5843 },
  { name: 'R7', mhz: 5880 },
  { name: 'R8', mhz: 5917 },
];

function makeSweep(startMhz, endMhz, n, floorDb, humps = []) {
  const bins = new Float32Array(n).fill(floorDb);
  const span = endMhz - startMhz;
  for (let i = 0; i < n; i++) {
    const f = startMhz + (i / (n - 1)) * span;
    for (const h of humps) {
      const d = (f - h.mhz) / (h.sigma ?? 3.5);
      bins[i] = Math.max(bins[i], floorDb + h.snr * Math.exp(-0.5 * d * d));
    }
  }
  return bins;
}

describe('spectrumAnalysis', () => {
  it('detects active peaks and maps them to nearest FPV channel', () => {
    const bins = makeSweep(5640, 5960, 641, -80, [
      { mhz: 5658, snr: 28 }, // R1
      { mhz: 5732, snr: 22 }, // R3
    ]);
    const peaks = detectPeaks(bins, 5640, 5960, -80, RACEBAND);
    expect(peaks.length).toBe(2);
    expect(peaks[0].channel).toBe('R1');
    expect(peaks[0].snrDb).toBeGreaterThan(25);
    expect(peaks[1].channel).toBe('R3');
  });

  it('computes 3rd-order IMD product of R1 + R3 landing on R5', () => {
    const peaks = [
      { mhz: 5658, snrDb: 26, channel: 'R1' },
      { mhz: 5732, snrDb: 24, channel: 'R3' },
    ];
    const imd = computeImdProducts(peaks, 5640, 5960, RACEBAND);
    // 2*5732 - 5658 = 5806 (R5); 2*5658 - 5732 = 5584 (out of range)
    expect(imd.length).toBe(1);
    expect(imd[0].mhz).toBe(5806);
    expect(imd[0].channel).toBe('R5');
    expect(imd[0].sources).toBe('R1+R3');
  });

  it('ranks cleanest channel and penalizes busy + IMD channels', () => {
    const bins = makeSweep(5640, 5960, 641, -80, [
      { mhz: 5658, snr: 28 }, // R1 busy
      { mhz: 5732, snr: 24 }, // R3 busy
      { mhz: 5695, snr: 6 },  // R2 mild noise
    ]);
    const peaks = detectPeaks(bins, 5640, 5960, -80, RACEBAND);
    const imd = computeImdProducts(peaks, 5640, 5960, RACEBAND);
    const { bars, best } = analyzeBandChannels(bins, bins, 5640, 5960, -80, RACEBAND, imd);

    expect(bars.length).toBe(8);
    expect(bars.find((b) => b.name === 'R1').status).toBe('busy');
    expect(bars.find((b) => b.name === 'R5').status).toBe('imd');
    expect(['R4', 'R6', 'R7', 'R8']).toContain(best.name);
    expect(best.status).toBe('clean');
  });

  it('detects new transmitters spiking above a saved baseline', () => {
    const base = makeSweep(5640, 5960, 641, -80, [{ mhz: 5658, snr: 25 }]);
    const now = makeSweep(5640, 5960, 641, -80, [
      { mhz: 5658, snr: 25 }, // existing pilot: no alert
      { mhz: 5843, snr: 22 }, // newly powered-on R6!
    ]);
    const alerts = detectBaselineAlerts(now, base, 5640, 5960, RACEBAND, 10);
    expect(alerts.length).toBe(1);
    expect(alerts[0].channel).toBe('R6');
    expect(alerts[0].deltaDb).toBeGreaterThan(20);
  });

  it('includes 5 GHz Wi-Fi UNII-3 channels overlapping Raceband', () => {
    expect(WIFI_5GHZ_CHANNELS.some((w) => w.ch === 149 && w.mhz === 5745)).toBe(true);
    expect(WIFI_5GHZ_CHANNELS.some((w) => w.ch === 165 && w.mhz === 5825)).toBe(true);
  });
});
