// Helpers for building and parsing OBS Browser Source URLs for kepyur-host.

export const OBS_DEFAULTS = {
  target: 'slot', // 'slot' | 'adapter' | 'grid'
  slot: 1,        // 1-based feed slot in UI URLs (1..9)
  bus: null,
  port: '',
  grid: 'auto',   // 'auto' | '2' | '4' | '6' | '9'
  osd: true,
  fit: 'contain', // 'contain' | 'cover' | 'fill'
  bg: 'transparent', // 'transparent' | 'black'
  label: false,
  standby: 'hold', // 'hold' | 'hide'
};

export function buildObsUrl(origin, opts = {}) {
  const o = { ...OBS_DEFAULTS, ...opts };
  const params = new URLSearchParams();
  params.set('obs', '1');

  if (o.target === 'grid') {
    params.set('grid', String(o.grid || 'auto'));
  } else if (o.target === 'adapter' && o.bus != null) {
    params.set('bus', String(o.bus));
    if (o.port) params.set('port', String(o.port));
  } else {
    params.set('slot', String(Math.max(1, Number(o.slot) || 1)));
  }

  if (!o.osd) params.set('osd', '0');
  if (o.fit && o.fit !== 'contain') params.set('fit', o.fit);
  if (o.bg && o.bg !== 'transparent') params.set('bg', o.bg);
  if (o.label) params.set('label', '1');
  if (o.standby && o.standby !== 'hold') params.set('standby', o.standby);

  const base = origin.replace(/\/+$/, '');
  return `${base}/?${params.toString()}`;
}

export function parseObsParams(search) {
  const q = search instanceof URLSearchParams ? search : new URLSearchParams(search);
  const gridRaw = q.get('grid');
  const isGrid = gridRaw !== null && gridRaw !== '0' && gridRaw !== 'false';
  const grid = ['2', '4', '6', '9'].includes(gridRaw) ? Number(gridRaw) : 'auto';

  const slotRaw = q.get('slot');
  const slot1 = slotRaw != null && slotRaw !== '' ? Number(slotRaw) : null;
  const slot = Number.isInteger(slot1) && slot1 >= 1 ? slot1 - 1 : -1; // 0-based for kepyur-host

  const busRaw = q.get('bus');
  const bus = busRaw != null && busRaw !== '' && Number.isFinite(Number(busRaw)) ? Number(busRaw) : -1;
  const port = q.get('port') ?? '';

  const osd = q.get('osd') !== '0' && q.get('osd') !== 'false';
  const fitRaw = q.get('fit');
  const fit = fitRaw === 'cover' || fitRaw === 'fill' ? fitRaw : 'contain';
  const bg = q.get('bg') === 'black' ? 'black' : 'transparent';
  const label = q.get('label') === '1' || q.get('label') === 'true';
  const standby = q.get('standby') === 'hide' ? 'hide' : 'hold';

  return { isGrid, grid, slot, bus, port, osd, fit, bg, label, standby };
}
