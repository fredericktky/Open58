import { describe, it, expect } from 'vitest';
import { createLatestFrame } from './latestFrame.js';

const whole = { kind: 'coded', y0: 0, isFrameEnd: true };
function setup(hidden = false) {
  const drawn = [], due = [];
  const f = createLatestFrame((b) => drawn.push(b), () => drawn.push('shown'), { raf: (g) => due.push(g), hidden: () => hidden });
  return { f, drawn, refresh: () => due.splice(0).forEach((g) => g()) };
}

describe('createLatestFrame', () => {
  it('draws the newest picture once a refresh', () => {
    const { f, drawn, refresh } = setup();
    f.put('a', whole); f.put('b', whole);
    expect(drawn).toEqual([]);
    refresh();
    expect(drawn).toEqual(['b']);
    refresh();
    expect(drawn).toEqual(['b']);
    f.put('c', whole); refresh();
    expect(drawn).toEqual(['b', 'c']);
  });
  it('takes strips at once and in order, after a whole picture that waits, and shows them at the refresh', () => {
    const { f, drawn, refresh } = setup();
    f.put('a', whole);
    f.put('s0', { kind: 'coded', y0: 0, isFrameEnd: false }); f.put('s1', { kind: 'coded', y0: 80, isFrameEnd: true });
    expect(drawn).toEqual(['a', 's0', 's1']);
    refresh();
    expect(drawn).toEqual(['a', 's0', 's1', 'shown']);
    refresh();
    expect(drawn).toEqual(['a', 's0', 's1', 'shown']);
  });
  it('draws at once while the page is hidden', () => {
    const { f, drawn } = setup(true);
    f.put('a', whole);
    expect(drawn).toEqual(['a']);
  });
});
