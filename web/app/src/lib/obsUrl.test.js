import { describe, it, expect } from 'vitest';
import { buildObsUrl, parseObsParams } from './obsUrl.js';

describe('obsUrl', () => {
  it('builds and parses a default single-slot OBS URL', () => {
    const url = buildObsUrl('http://127.0.0.1:8080', { target: 'slot', slot: 2 });
    expect(url).toBe('http://127.0.0.1:8080/?obs=1&slot=2');

    const p = parseObsParams(new URL(url).search);
    expect(p).toEqual({
      isGrid: false,
      grid: 'auto',
      slot: 1, // 0-based for kepyur-host
      bus: -1,
      port: '',
      osd: true,
      fit: 'contain',
      bg: 'transparent',
      label: false,
      standby: 'hold',
    });
  });

  it('builds and parses an adapter-pinned URL with custom options', () => {
    const url = buildObsUrl('http://127.0.0.1:8080/', {
      target: 'adapter',
      bus: 1,
      port: '5.4',
      osd: false,
      fit: 'cover',
      bg: 'black',
      label: true,
      standby: 'hide',
    });
    expect(url).toBe('http://127.0.0.1:8080/?obs=1&bus=1&port=5.4&osd=0&fit=cover&bg=black&label=1&standby=hide');

    const p = parseObsParams(new URL(url).search);
    expect(p).toEqual({
      isGrid: false,
      grid: 'auto',
      slot: -1,
      bus: 1,
      port: '5.4',
      osd: false,
      fit: 'cover',
      bg: 'black',
      label: true,
      standby: 'hide',
    });
  });

  it('takes the six and nine feed grids, and nothing between', () => {
    expect(['6', '9', '5'].map((n) => parseObsParams(`?obs=1&grid=${n}`).grid)).toEqual([6, 9, 'auto']);
  });

  it('builds and parses a grid OBS URL', () => {
    const url = buildObsUrl('http://127.0.0.1:8080', { target: 'grid', grid: '4', label: true });
    expect(url).toBe('http://127.0.0.1:8080/?obs=1&grid=4&label=1');

    const p = parseObsParams(new URL(url).search);
    expect(p.isGrid).toBe(true);
    expect(p.grid).toBe(4);
    expect(p.label).toBe(true);
  });
});
