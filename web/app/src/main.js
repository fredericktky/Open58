import { mount } from 'svelte';
import './theme.css';
import App from './App.svelte';
import HostView from './HostView.svelte';
import ObsView from './ObsView.svelte';
import TvView from './race/TvView.svelte';
import ResultsView from './race/ResultsView.svelte';

async function boot() {
  const q = new URLSearchParams(location.search);
  const isLocal = location.hostname === '127.0.0.1' || location.hostname === 'localhost';
  let useHost = false;
  if (isLocal && !q.has('webusb') && !q.has('fake')) {
    try {
      const r = await fetch('./api/info', { cache: 'no-store', signal: AbortSignal.timeout(800) });
      if (r.ok) {
        const info = await r.json();
        if (info?.host === 'open58-host' || info?.host === 'kepyur-host') useHost = true;
      }
    } catch {}
  }
  // (the results page comes from the host's own door for the network, where only that page works)
  const Root = q.has('results') ? ResultsView : useHost ? (q.has('tv') ? TvView : q.has('obs') ? ObsView : HostView) : App;
  mount(Root, { target: document.getElementById('app') });
}

boot();
