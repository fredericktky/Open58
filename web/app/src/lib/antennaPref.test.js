import { describe, expect, it } from 'vitest';
import { loadAntennas, saveAntennas, saveAntennasForAll, loadSetup } from './antennaPref.js';

function store() {
  const m = new Map();
  return {
    get length() { return m.size; },
    key: (i) => [...m.keys()][i] ?? null,
    getItem: (k) => m.get(k) ?? null,
    setItem: (k, v) => m.set(k, String(v)),
    removeItem: (k) => m.delete(k),
  };
}

describe('antenna choice', () => {
  it('follows the choice for all until chosen, and for an unknown value', () => {
    const s = store();
    expect(loadAntennas(1, '6', s)).toBe('');
    expect(loadSetup(s)).toBe('auto');
    s.setItem('kepyur-host:antennas', 'three');
    expect(loadSetup(s)).toBe('auto');
  });
  it("keeps an adapter's own choice before the one for all", () => {
    const s = store();
    saveAntennasForAll('one', s);
    saveAntennas(1, '6', 'combine', s);
    expect(loadAntennas(1, '6', s)).toBe('combine');
    expect(loadAntennas(2, '6', s)).toBe('');
    expect(loadSetup(s)).toBe('one');
  });
  it('for all feeds replaces every own choice and nothing else', () => {
    const s = store();
    s.setItem('kepyur-host:lowlat', '1');
    saveAntennas(1, '6', 'combine', s);
    saveAntennas(1, '5.3', 'best', s);
    saveAntennasForAll('one', s);
    expect(loadAntennas(1, '6', s)).toBe('');
    expect(loadAntennas(1, '5.3', s)).toBe('');
    expect(loadSetup(s)).toBe('one');
    expect(s.getItem('kepyur-host:lowlat')).toBe('1');
  });
  it('works without storage', () => {
    const broken = { getItem() { throw new Error('denied'); }, setItem() { throw new Error('denied'); } };
    expect(loadAntennas(1, '6', broken)).toBe('');
    expect(loadSetup(broken)).toBe('auto');
    expect(() => { saveAntennas(1, '6', 'one', broken); saveAntennasForAll('one', broken); }).not.toThrow();
  });
});
