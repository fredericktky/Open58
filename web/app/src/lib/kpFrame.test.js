import { describe, it, expect } from 'vitest';
import { parseKpFrame } from './kpFrame.js';

describe('parseKpFrame', () => {
  it('parses a valid KPFR whole-frame packet', () => {
    const w = 4, h = 2;
    const buf = new ArrayBuffer(16 + w * h * 4);
    const dv = new DataView(buf);
    dv.setUint8(0, 0x4b); dv.setUint8(1, 0x50); dv.setUint8(2, 0x46); dv.setUint8(3, 0x52);
    dv.setUint16(4, w, true);
    dv.setUint16(6, h, true);
    dv.setBigInt64(8, 1700000000123n, true);

    expect(parseKpFrame(buf)).toEqual({
      kind: 'frame',
      w: 4,
      h: 2,
      y0: 0,
      y1: 2,
      offset: 16,
      ts: 1700000000123,
      isFrameEnd: true,
    });
  });

  it('parses a valid KPST mid-frame strip and end-of-frame strip', () => {
    const makeStrip = (w, h, y0, y1, ts) => {
      const buf = new ArrayBuffer(20 + w * (y1 - y0) * 4);
      const dv = new DataView(buf);
      dv.setUint8(0, 0x4b); dv.setUint8(1, 0x50); dv.setUint8(2, 0x53); dv.setUint8(3, 0x54);
      dv.setUint16(4, w, true);
      dv.setUint16(6, h, true);
      dv.setUint16(8, y0, true);
      dv.setUint16(10, y1, true);
      dv.setBigInt64(12, BigInt(ts), true);
      return buf;
    };

    expect(parseKpFrame(makeStrip(8, 16, 0, 4, 42))).toEqual({
      kind: 'strip',
      w: 8,
      h: 16,
      y0: 0,
      y1: 4,
      offset: 20,
      ts: 42,
      isFrameEnd: false,
    });

    expect(parseKpFrame(makeStrip(8, 16, 12, 16, 45)).isFrameEnd).toBe(true);
  });

  it('parses a coded HDZero strip, and rejects a short one', () => {
    const make = (bytes) => {
      const dv = new DataView(new ArrayBuffer(24 + bytes));
      [0x4b, 0x50, 0x48, 0x5a].forEach((b, i) => dv.setUint8(i, b));
      dv.setUint16(4, 32, true); dv.setUint16(6, 24, true); dv.setUint16(8, 8, true); dv.setUint16(10, 24, true);
      dv.setBigInt64(12, 7n, true);
      dv.setUint8(20, 22); dv.setUint8(21, 9); dv.setUint16(22, 2, true);
      return dv.buffer;
    };
    expect(parseKpFrame(make(2 * 2 * 48))).toEqual({ kind: 'coded', w: 32, h: 24, y0: 8, y1: 24, offset: 24, ts: 7, isFrameEnd: true, units: 2 });
    expect(parseKpFrame(make(2 * 2 * 48 - 1))).toBeNull();
  });

  it('rejects truncated or out-of-bounds strip packets', () => {
    const buf = new ArrayBuffer(20 + 16); // only 4 pixels
    const dv = new DataView(buf);
    dv.setUint8(0, 0x4b); dv.setUint8(1, 0x50); dv.setUint8(2, 0x53); dv.setUint8(3, 0x54);
    dv.setUint16(4, 4, true);
    dv.setUint16(6, 4, true);
    dv.setUint16(8, 2, true);
    dv.setUint16(10, 5, true); // y1 > h
    expect(parseKpFrame(buf)).toBeNull();

    dv.setUint16(10, 4, true); // needs 4*2*4 = 32 bytes, only 16 available
    expect(parseKpFrame(buf)).toBeNull();
  });
});
