// A clip of the open recording as one video file: the pilots' pictures side by side with their names, the OSD and the
// race clock drawn in. Made by playing it once, so a clip takes as long as it lasts.
import { raceClock, RACING } from './race.js';

export const clipType = () => ['video/mp4;codecs=avc1.640028', 'video/mp4', 'video/webm;codecs=vp9', 'video/webm'].find((t) => MediaRecorder.isTypeSupported(t));

/** tiles: the .tile elements on the page, in order. Resolves to { blob, ext }. */
export function makeClip({ player, tiles, race, t0, from, to, signal }) {
  const W = 1280, H = 720;
  const c = document.createElement('canvas');
  c.width = W; c.height = H;
  const g = c.getContext('2d', { alpha: false });
  const cols = tiles.length > 1 ? 2 : 1, rows = tiles.length > 2 ? 2 : 1;
  const cw = W / cols, ch = H / rows;
  const type = clipType();
  const rec = new MediaRecorder(c.captureStream(30), { mimeType: type, videoBitsPerSecond: 8e6 });
  const chunks = [];
  rec.ondataavailable = (e) => e.data.size && chunks.push(e.data);

  function draw() {
    g.fillStyle = '#000';
    g.fillRect(0, 0, W, H);
    tiles.forEach((tile, i) => {
      const v = tile.querySelector('video'), osd = tile.querySelector('canvas'), name = tile.querySelector('.name');
      const x = (i % cols) * cw, y = Math.floor(i / cols) * ch;
      const box = tile.getBoundingClientRect(), vb = v.getBoundingClientRect();
      const a = vb.width / vb.height, pw = Math.min(cw, ch * a), ph = pw / a;
      g.drawImage(v, x + (cw - pw) / 2, y + (ch - ph) / 2, pw, ph);
      if (osd?.width) {
        const s = ph / vb.height; // the OSD canvas is as big as the tile, centred on the picture
        g.save();
        g.beginPath(); g.rect(x, y, cw, ch); g.clip();
        g.drawImage(osd, x + cw / 2 - (box.width * s) / 2, y + ch / 2 - (box.height * s) / 2, box.width * s, box.height * s);
        g.restore();
      }
      if (name) {
        g.font = '600 20px "Plex Sans", sans-serif';
        const tw = g.measureText(name.textContent).width;
        g.fillStyle = 'rgba(6,9,12,.82)'; g.fillRect(x + 12, y + ch - 44, tw + 28, 32);
        g.fillStyle = name.style.getPropertyValue('--seat') || '#5cc8ff'; g.fillRect(x + 12, y + ch - 44, 5, 32);
        g.fillStyle = '#eef3f6'; g.fillText(name.textContent, x + 27, y + ch - 21);
      }
    });
    if (race?.startAt) {
      const now = t0 + player.t * 1000;
      const text = now < race.startAt ? raceClock({ ...race, startAt: null }, now) : raceClock({ ...race, status: race.endAt && now > race.endAt ? race.status : RACING }, now);
      g.font = '600 26px "Plex Mono", monospace';
      const tw = g.measureText(text).width;
      g.fillStyle = 'rgba(6,9,12,.86)'; g.fillRect(W / 2 - tw / 2 - 14, 10, tw + 28, 40);
      g.fillStyle = '#eef3f6'; g.fillText(text, W / 2 - tw / 2, 39);
    }
  }

  return new Promise((resolve, reject) => {
    let done = false;
    const timer = setInterval(draw, 1000 / 30);
    const finish = (err) => {
      if (done) return;
      done = true;
      clearInterval(timer);
      player.pause();
      rec.onstop = () => (err ? reject(err) : resolve({ blob: new Blob(chunks, { type }), ext: type.includes('mp4') ? 'mp4' : 'webm' }));
      rec.stop();
    };
    signal?.addEventListener('abort', () => finish(new Error('stopped')));
    rec.onerror = (e) => finish(e.error ?? new Error('the clip could not be made'));
    player.pause();
    player.seek(from);
    // the first picture in place, then go
    const ready = async () => {
      const v = tiles.map((t) => t.querySelector('video'));
      for (let i = 0; i < 60 && v.some((x) => x.seeking || x.readyState < 2); i++) await new Promise((r) => setTimeout(r, 50));
      draw();
      rec.start(1000);
      player.playRange(from, to, 1, () => finish());
    };
    ready().catch(finish);
  });
}

export function download(blob, name) {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 60000);
}
