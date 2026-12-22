// Data upload: InfluxDB writer state and the offline cache.

import { badge, esc, icon, kv, meter, setHtml } from '../dom.js';
import { DASH, ago, bytes, duration, int } from '../format.js';
import { refreshStatus } from '../live.js';
import { sinceStatus } from '../store.js';
import { action, cfgValue } from './common.js';

function dbState(s) {
  const u = s.uplink;
  if (!s.net.up) return ['Wi-Fi is down', badge('err', 'Offline'), 'Points go to the cache until Wi-Fi is back.'];
  switch (u.last) {
    case 'ok':
      return ['Connected', badge('ok', `HTTP ${u.status}`), ''];
    case 'retry':
      return [
        'Not reachable',
        badge('warn', u.status > 0 ? `HTTP ${u.status}` : 'No connection'),
        `${u.msg || 'Write failed'}. Points go to the cache; next try in ${duration(Math.max(0, u.retry_s - sinceStatus()))}.`,
      ];
    case 'config-error':
      return [
        'Rejected by the server',
        badge('err', `HTTP ${u.status}`),
        `${u.msg || ''} Check the token, organisation and bucket in Settings. Points are kept in the cache.`,
      ];
    case 'bad-data':
      return ['Last batch rejected', badge('warn', `HTTP ${u.status}`), `${u.msg || ''} The rejected points were dropped.`];
    default:
      return ['No write yet', badge('info', 'Waiting'), 'The first point is sent when it is ready.'];
  }
}

function cacheState(c, u) {
  if (!c.ok) return badge('err', 'Not available');
  if (!c.records) return badge('ok', 'Empty');
  return u.last === 'ok' ? badge('info', 'Sending') : badge('warn', 'Holding');
}

function render(st) {
  const s = st.status;
  if (!s) return;
  const u = s.uplink;
  const c = s.cache;
  const dt = sinceStatus();
  const cfg = st.config;

  const [title, b, note] = dbState(s);
  setHtml('up-db-head', `<span class="big">${esc(title)}</span>${b}`);
  setHtml('up-db-note', esc(note));
  setHtml(
    'up-db',
    kv([
      ['Server', cfgValue(cfg, 'ifx_url') || DASH],
      ['Organisation', cfgValue(cfg, 'ifx_org') || DASH],
      ['Bucket', cfgValue(cfg, 'ifx_bucket') || DASH],
      ['Location tag', s.dev.loc],
      ['Last successful write', u.ok_age_s == null ? 'never' : ago(u.ok_age_s + dt)],
      ['Last write took', u.ms ? `${u.ms} ms` : DASH],
    ])
  );
  setHtml(
    'up-counts',
    kv([
      ['Sent right away', int(u.live)],
      ['Sent from the cache', int(u.from_cache)],
      ['Put in the cache', int(u.to_cache)],
      ['Failed write attempts', int(u.errors)],
      ['Dropped', int(u.dropped)],
      u.held ? ['Waiting for the clock', int(u.held)] : null,
    ])
  );

  setHtml('up-cache-head', `<span class="big">${int(c.records)} ${c.records === 1 ? 'point' : 'points'} waiting</span>${cacheState(c, u)}`);
  setHtml(
    'up-cache',
    meter('Cache use', c.bytes, c.capacity, `${bytes(c.bytes)} of ${bytes(c.capacity)}`) +
      kv([
        ['Dropped, cache full', int(c.dropped_full)],
        ['Dropped, damaged on flash', int(c.dropped_corrupt)],
      ])
  );
  document.getElementById('up-flush').disabled = !c.ok || !c.records;
  document.getElementById('up-clear').disabled = !c.ok || !c.records;
}

export default {
  id: 'uplink',
  title: 'Data upload',
  icon: 'cloud',
  mount(root) {
    root.innerHTML = `
<div class="grid">
  <section class="card">
    <h2>InfluxDB</h2>
    <div class="row" id="up-db-head"></div>
    <p class="note" id="up-db-note" style="margin:6px 0 12px"></p>
    <div id="up-db"></div>
  </section>
  <section class="card">
    <h2>Offline cache</h2>
    <div class="row" id="up-cache-head"></div>
    <div id="up-cache"></div>
    <p class="note" style="margin-top:10px">Points are stored on flash while the database can't be reached and sent once it is back. When the cache is full the oldest points are dropped.</p>
    <div class="actions">
      <button class="btn" id="up-flush" type="button">${icon('send')}Send now</button>
      <button class="btn danger" id="up-clear" type="button">${icon('trash')}Delete cached points</button>
    </div>
  </section>
  <section class="card">
    <h2>Since boot</h2>
    <div id="up-counts"></div>
  </section>
</div>`;
    root.querySelector('#up-flush').addEventListener('click', async () => {
      if (await action('/api/cache/flush', 'Sending cached points')) setTimeout(refreshStatus, 1500);
    });
    root.querySelector('#up-clear').addEventListener('click', async () => {
      if (
        await action(
          '/api/cache/clear',
          'Cached points deleted',
          'Delete all cached points? They have not reached the database and cannot be recovered.',
          'Delete'
        )
      )
        setTimeout(refreshStatus, 1000);
    });
  },
  update: render,
  tick: render,
};
