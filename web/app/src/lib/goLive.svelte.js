// Live streaming: the TV window's picture, encoded by the browser (H.264), goes to the host, which sends it on by RTMP.
const TYPES = ['video/x-matroska;codecs=avc1', 'video/webm;codecs=h264', 'video/mp4;codecs=avc1.640028', 'video/mp4;codecs=avc1'];

export function createGoLive() {
  let ws = null, media = null, rec = null;
  const s = $state({ state: 'off', text: '', since: 0, start, stop }); // off | starting | on

  function end(text = '') {
    if (s.state === 'off') return;
    s.state = 'off';
    s.text = text;
    if (rec && rec.state !== 'inactive') rec.stop();
    media?.getTracks().forEach((t) => t.stop());
    const w = ws;
    rec = media = ws = null;
    if (w?.readyState === WebSocket.OPEN) { w.send('stop'); setTimeout(() => w.close(), 500); }
  }

  async function start(url, mbps = 6) {
    if (s.state !== 'off') return;
    s.state = 'starting';
    s.text = '';
    try {
      const type = TYPES.find((t) => MediaRecorder.isTypeSupported(t));
      if (!type) throw new Error('This browser cannot encode H.264. Use Chrome or Edge.');
      media = await navigator.mediaDevices.getDisplayMedia({ video: { frameRate: 30, width: { max: 1920 }, height: { max: 1080 } }, audio: false });
      media.getVideoTracks()[0].onended = () => end('The TV window is no longer shared.');
      ws = new WebSocket(`ws://${location.host}/ws/stream`);
      ws.binaryType = 'arraybuffer';
      await new Promise((ok, no) => {
        ws.onopen = () => ws.send(`start ${url}`);
        ws.onmessage = (e) => { const m = JSON.parse(e.data); if (m.state === 'on') ok(); else no(new Error(m.text)); };
        ws.onclose = () => no(new Error('The host closed the connection.'));
      });
      ws.onmessage = (e) => { const m = JSON.parse(e.data); if (m.state === 'error') end(m.text); };
      ws.onclose = () => end('The stream ended.');
      rec = new MediaRecorder(media, { mimeType: type, videoBitsPerSecond: mbps * 1e6, videoKeyFrameIntervalDuration: 2000 });
      let chain = Promise.resolve(); // in order: arrayBuffer() may finish out of it
      rec.ondataavailable = (e) => {
        const to = ws;
        chain = chain.then(async () => {
          if (!e.data.size || to?.readyState !== WebSocket.OPEN) return;
          if (to.bufferedAmount > 12e6) { end('The upload is too slow for this bitrate.'); return; } // seconds behind already
          to.send(await e.data.arrayBuffer());
        });
      };
      rec.start(500);
      s.state = 'on';
      s.since = Date.now();
    } catch (e) {
      end(e.name === 'NotAllowedError' ? 'No window was chosen.' : e.message);
    }
  }
  function stop() { end(); }
  return s;
}

export const LIVE_SERVERS = [
  { name: 'YouTube', url: 'rtmp://a.rtmp.youtube.com/live2' },
  { name: 'Twitch', url: 'rtmp://live.twitch.tv/app' },
  { name: 'Other', url: '' },
];
