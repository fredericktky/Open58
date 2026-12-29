import { describe as group, expect, it } from 'vitest';
import { antennasFor, autoAntennas, describe, dualTooFar, fillScreens, isDual, lightUsb, loadDecoder, loadDual, loadFpsPref, newerDecoder, loadUsbPref, maxFps, usbChoice } from './setup.js';

const t4u = (slot, bus, port) => ({ slot, bus, port, model: 'TP-Link Archer T4U v3' });
const mt = (slot, bus, port) => ({ slot, bus, port, model: 'MediaTek MT7921AU' });

group('the HDZero decoder', () => {
  it('is the newer one until another is chosen', () => {
    expect(loadDecoder({ getItem: () => null })).toBe('fpvdroid');
    expect(loadDecoder({ getItem: () => 'nonsense' })).toBe('fpvdroid');
    expect(loadDecoder({ getItem: () => 'open58' })).toBe('open58');
    expect(loadDecoder({ getItem: () => 'both' })).toBe('both');
  });
  it('side by side gives every second screen the newer one', () => {
    expect([0, 1, 2, 3].map((s) => newerDecoder('both', s))).toEqual([false, true, false, true]);
    expect([0, 1].map((s) => newerDecoder('fpvdroid', s))).toEqual([true, true]);
    expect([0, 1].map((s) => newerDecoder('open58', s))).toEqual([false, false]);
  });
});

group('automatic setup', () => {
  it('eases off as adapters are added', () => {
    expect([1, 2, 3, 4].map((n) => autoAntennas(n, 16))).toEqual(['combine', 'best', 'one', 'one']);
  });
  it('is a step lighter on a small PC', () => {
    expect([1, 2, 3].map((n) => autoAntennas(n, 4))).toEqual(['best', 'one', 'one']);
  });
  it('leaves a manual choice alone', () => {
    expect(antennasFor('combine', 4, 4)).toBe('combine');
    expect(antennasFor('auto', 2, 16)).toBe('best');
  });
  it('uses light USB behind a hub or on a shared controller, and only for the RTL8812BU', () => {
    const a = t4u(0, 1, '5.3'), b = t4u(1, 1, '6'), c = t4u(2, 2, '6'), m = mt(3, 1, '5.4');
    expect(lightUsb(a, [a])).toBe(true);
    expect(lightUsb(b, [a, b])).toBe(true);
    expect(lightUsb(c, [a, b, c])).toBe(false);
    expect(lightUsb(m, [a, m])).toBe(false);
  });
  it('can be forced either way', () => {
    const c = t4u(0, 2, '6'), a = t4u(1, 1, '5.3');
    expect(usbChoice('light', c, [c])).toBe(true);
    expect(usbChoice('full', a, [a])).toBe(false);
    expect(usbChoice('light', mt(0, 1, '1.2'), [])).toBe(false);
  });
  it('says what is in use', () => {
    expect(describe('auto', [], 8)).toMatch(/Plug in/);
    expect(describe('auto', [t4u(0, 1, '6')], 16)).toBe('1 adapter: using both antennas together.');
    expect(describe('auto', [t4u(0, 1, '5.3'), t4u(1, 1, '5.4')], 16)).toBe('2 adapters: using the better antenna on each screen.');
  });
  it('shows 30 pictures a second from three feeds on, and all of them on a feed shown alone', () => {
    expect([1, 2, 3, 9].map((n) => maxFps('auto', n, false))).toEqual([0, 0, 30, 30]);
    expect(maxFps('auto', 4, true)).toBe(0);
    expect(maxFps('auto', 6, false, true)).toBe(0); // with an NVIDIA card all of them
    expect(maxFps('30', 6, false, true)).toBe(30);
    expect(maxFps('full', 9, false)).toBe(0);
    expect(maxFps('30', 1, true)).toBe(30);
  });
  it('knows the halves of an MT7921AU, and no T4U for one', () => {
    expect(isDual({ model: 'MT7921AU, first channel', port: '6a' })).toBe(true);
    expect(isDual(mt(0, 2, '6'))).toBe(false);
    expect(isDual(t4u(0, 1, '5.3'))).toBe(false);
  });
  it('says when two dual channels do not fit in one adapter', () => {
    const h = (slot, port, mhz) => ({ slot, bus: 2, port, model: 'MT7921AU', watched: mhz ? { hz: mhz * 1e6 } : null });
    const far = (a, b) => dualTooFar(h(0, '6a', a), [h(0, '6a', a), h(1, '6b', b)]);
    expect([far(5658, 5695), far(5658, 5658), far(5658, 5732), far(5658, 0)]).toEqual([false, false, true, false]);
  });
  it('puts a pilot on each screen, the strongest first, and leaves who is on already', () => {
    const p = (mhz, bars, kind = 1) => ({ mhz, bars, kind });
    const on = (f, mhz) => ({ ...f, watched: { hz: mhz * 1e6, kind: 1 } });
    const go = (feeds, pilots) => fillScreens(feeds, pilots).map((x) => [x.slot, x.pilot.mhz]);
    const a = t4u(0, 1, '5.3'), b = t4u(1, 1, '5.4');
    expect(go([a, b], [p(5658, 1), p(5769, 4), p(5880, 3)])).toEqual([[0, 5769], [1, 5880]]);
    expect(go([a, on(b, 5769)], [p(5658, 1), p(5769, 4)])).toEqual([[0, 5658]]);
    expect(go([a, b], [p(5658, 2)])).toEqual([[0, 5658]]);
    expect(go([a], [])).toEqual([]);
  });
  it('gives the halves of an MT7921AU only channels that fit together', () => {
    const h = (slot, port) => ({ slot, bus: 2, port, model: 'MT7921AU' });
    const p = (mhz, bars) => ({ mhz, bars, kind: 1 });
    expect(fillScreens([h(0, '6a'), h(1, '6b')], [p(5658, 4), p(5880, 3), p(5695, 2)]).map((x) => x.pilot.mhz)).toEqual([5658, 5695]);
  });
  it('works without storage', () => {
    expect(loadDual({ getItem() { throw new Error('denied'); } })).toBe(null);
    expect(loadFpsPref({ getItem() { throw new Error('denied'); } })).toBe('auto');
    expect(loadUsbPref({ getItem() { throw new Error('denied'); } })).toBe('auto');
  });
});
