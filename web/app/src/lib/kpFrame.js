// Parser for kepyur-host binary video packets:
//   KPFR (16-byte header): whole frame [magic(4), w(u16), h(u16), ts(i64)] + w*h*4 RGBA
//   KPST (20-byte header): strip       [magic(4), w(u16), h(u16), y0(u16), y1(u16), ts(i64)] + w*(y1-y0)*4 RGBA
//   KPHZ (24-byte header): HDZero still coded, whole or a strip [as KPST, then luma cells(u8), colour cells(u8),
//     units a row(u16)] + 48 bytes a unit of 16 x 8 pixels (hdzBlocks.js draws them)

export function parseKpFrame(buf) {
  if (!buf || buf.byteLength < 16) return null;
  const dv = new DataView(buf);
  const b0 = dv.getUint8(0), b1 = dv.getUint8(1), b2 = dv.getUint8(2), b3 = dv.getUint8(3);

  // 'K','P','F','R'
  if (b0 === 0x4b && b1 === 0x50 && b2 === 0x46 && b3 === 0x52) {
    const w = dv.getUint16(4, true);
    const h = dv.getUint16(6, true);
    if (w === 0 || h === 0 || buf.byteLength < 16 + w * h * 4) return null;
    const ts = Number(dv.getBigInt64(8, true));
    return { kind: 'frame', w, h, y0: 0, y1: h, offset: 16, ts, isFrameEnd: true };
  }

  // 'K','P','S','T'
  if (b0 === 0x4b && b1 === 0x50 && b2 === 0x53 && b3 === 0x54) {
    if (buf.byteLength < 20) return null;
    const w = dv.getUint16(4, true);
    const h = dv.getUint16(6, true);
    const y0 = dv.getUint16(8, true);
    const y1 = dv.getUint16(10, true);
    if (w === 0 || h === 0 || y1 <= y0 || y1 > h) return null;
    const stripBytes = w * (y1 - y0) * 4;
    if (buf.byteLength < 20 + stripBytes) return null;
    const ts = Number(dv.getBigInt64(12, true));
    return { kind: 'strip', w, h, y0, y1, offset: 20, ts, isFrameEnd: y1 >= h };
  }

  // 'K','P','H','Z'
  if (b0 === 0x4b && b1 === 0x50 && b2 === 0x48 && b3 === 0x5a) {
    if (buf.byteLength < 24) return null;
    const w = dv.getUint16(4, true), h = dv.getUint16(6, true), y0 = dv.getUint16(8, true), y1 = dv.getUint16(10, true);
    const units = dv.getUint16(22, true);
    if (w === 0 || h === 0 || y1 <= y0 || y1 > h || y0 % 8 || units * 16 < w) return null;
    if (buf.byteLength < 24 + Math.ceil((y1 - y0) / 8) * units * 48) return null;
    const ts = Number(dv.getBigInt64(12, true));
    return { kind: 'coded', w, h, y0, y1, offset: 24, ts, isFrameEnd: y1 >= h, units };
  }

  return null;
}
