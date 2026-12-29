// Has a real browser draw the coded pictures of kp_hdz_coded_tests --write DIR (hdzBlocks.js) and compares every pixel
// with the native decoder's:  node web/app/test/hdzBlocks.mjs DIR BROWSER.exe [extra browser arguments]
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { mkdtempSync, readFileSync, readdirSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

const [dir, browser, ...extra] = process.argv.slice(2);
const lib = join(fileURLToPath(new URL('.', import.meta.url)), '..', 'src', 'lib');
const n = readdirSync(dir).filter((f) => f.endsWith('.kphz')).length;
const page = `<!doctype html><canvas id=c></canvas><script type=module>
import { createWebGLRenderer } from '/lib/canvasRenderer.js';
import { createHdzBlocks } from '/lib/hdzBlocks.js';
import { parseKpFrame } from '/lib/kpFrame.js';
const get = async (u) => (await fetch(u)).arrayBuffer();
const out = [];
const gl = document.createElement('canvas').getContext('webgl2', { alpha: false, antialias: false, preserveDrawingBuffer: true });
gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]), gl.STATIC_DRAW);
gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
const d = createHdzBlocks(gl), shown = createWebGLRenderer(document.getElementById('c'));
for (let i = 0; i < ${n}; i++) {
  const coded = await get('/data/' + i + '.kphz'), want = new Uint8Array(await get('/data/' + i + '.rgbx')), p = parseKpFrame(coded);
  gl.canvas.width = p.w, gl.canvas.height = p.h;
  d.draw(coded, p.w, p.h, 0, p.h, 24, p.units);
  const compare = (got) => { let off = 0, max = 0; for (let k = 0; k < want.length; k++) { const e = Math.abs(got[k] - want[k]); if (e) off++; if (e > max) max = e; } return { off: off / want.length, max }; };
  const up = new Uint8Array(p.w * p.h * 4), got = new Uint8Array(up.length); // (the canvas: its last line first)
  gl.readPixels(0, 0, p.w, p.h, gl.RGBA, gl.UNSIGNED_BYTE, up);
  for (let y = 0; y < p.h; y++) got.set(up.subarray((p.h - 1 - y) * p.w * 4, (p.h - y) * p.w * 4), y * p.w * 4);
  const whole = compare(got);
  for (let y = 0; y < p.h; y += 80) { // again in strips
    const y1 = Math.min(p.h, y + 80), at = 24 + (y / 8) * p.units * 48;
    d.draw(coded, p.w, p.h, y, y1, at, p.units);
  }
  const strips = compare(d.read());
  out.push({ size: p.w + 'x' + p.h, ...whole, strips: strips.max, canvas: shown.coded && shown.drawCoded(coded, p) });
}
await fetch('/done', { method: 'POST', body: JSON.stringify({ out, error: gl.getError() }) });
</script>`;
const profile = mkdtempSync(join(tmpdir(), 'hdzblocks-'));
let b;
const server = createServer((q, r) => {
  if (q.url === '/done') {
    let s = '';
    q.on('data', (x) => (s += x)).on('end', () => {
      r.end();
      const { out, error } = JSON.parse(s);
      console.table(out);
      const ok = out.length === n && n > 0 && !error && out.every((x) => x.max <= 1 && x.strips <= 1 && x.canvas);
      console.log(ok ? 'all pictures as the native decoder draws them (within 1 level)' : `FAILED (WebGL error ${error})`);
      b.kill();
      setTimeout(() => { try { rmSync(profile, { recursive: true, force: true }); } catch {} process.exit(ok ? 0 : 1); }, 500);
    });
    return;
  }
  try {
    const [, where, name] = q.url.match(/^\/(lib|data)\/([\w.]+)$/) ?? [];
    r.setHeader('content-type', !where ? 'text/html' : where === 'lib' ? 'text/javascript' : 'application/octet-stream');
    r.end(where ? readFileSync(join(where === 'lib' ? lib : dir, name)) : page);
  } catch { r.statusCode = 404; r.end(); }
}).listen(0, '127.0.0.1', () => {
  b = spawn(browser, ['--headless=new', `--user-data-dir=${profile}`, '--no-first-run', ...extra, `http://127.0.0.1:${server.address().port}/`], { stdio: 'ignore' });
});
setTimeout(() => { console.log('FAILED: no answer from the browser'); b?.kill(); process.exit(1); }, 40000);
