// Shell: side menu, routing (#view), status pills, connection state.

import { post } from './api.js';
import { $, esc, icon, setHtml, toast } from './dom.js';
import { duration, num } from './format.js';
import { startLive } from './live.js';
import { sinceStatus, state, subscribe } from './store.js';
import calibration from './views/calibration.js';
import firmware from './views/firmware.js';
import logs from './views/logs.js';
import network from './views/network.js';
import overview from './views/overview.js';
import sensors from './views/sensors.js';
import settings from './views/settings.js';
import system from './views/system.js';
import uplink from './views/uplink.js';

const VIEWS = [overview, sensors, calibration, network, uplink, system, logs, settings, firmware];
const CONN_TEXT = {
  connecting: 'Connecting…',
  live: 'Live',
  polling: 'Live updates paused, polling',
  offline: 'Device unreachable',
};

let current = null;
const nav = $('#nav');
const viewEl = $('#view');

nav.innerHTML = VIEWS.map(
  (v) => `<a href="#${v.id}" data-id="${v.id}" title="${esc(v.title)}">${icon(v.icon)}<span>${esc(v.title)}</span></a>`
).join('');

function route() {
  const id = location.hash.slice(1);
  const v = VIEWS.find((x) => x.id === id) || VIEWS[0];
  if (v === current) return;
  current?.unmount?.();
  current = v;
  for (const a of nav.children) {
    if (a.dataset.id === v.id) a.setAttribute('aria-current', 'page');
    else a.removeAttribute('aria-current');
  }
  $('#title').textContent = v.title;
  viewEl.innerHTML = '';
  v.mount(viewEl);
  v.update?.(state);
  renderShell(state);
}

function pill(kind, ic, text, label) {
  return `<span class="pill ${kind}" title="${esc(label)}">${icon(ic)}<span class="vh">${esc(label)}: </span>${esc(text)}</span>`;
}

function renderPills(s) {
  if (!s) return '';
  const out = [];
  const n = s.net;
  if (n.up) {
    const kind = n.rssi >= -67 ? 'ok' : n.rssi >= -80 ? 'warn' : 'err';
    out.push(pill(kind, 'wifi', `${n.rssi} dBm`, `Wi-Fi ${n.ssid}`));
  } else {
    out.push(pill('err', 'wifi', n.ap ? 'Setup hotspot' : 'Down', 'Wi-Fi'));
  }
  const b = s.bat;
  if (b.v == null) out.push(pill('', 'battery', 'n/a', 'Battery'));
  else {
    const kind = b.pct >= 40 ? 'ok' : b.pct >= 15 ? 'warn' : 'err';
    out.push(pill(kind, 'battery', `${num(b.v, 2)} V · ${b.pct} %`, 'Battery'));
  }
  out.push(pill('', 'clock', `Up ${duration(s.dev.uptime_s + sinceStatus())}`, 'Runtime since boot'));
  return out.join('');
}

function renderShell(st) {
  const s = st.status;
  if (s) {
    $('#brand-host').textContent = s.dev.host;
    $('#brand-sub').textContent = `${s.dev.loc} · fw ${s.dev.fw}`;
    document.title = `${current?.title ?? 'AQI'} · ${s.dev.host}`;
  }
  setHtml('pills', renderPills(s));
  const c = $('#conn');
  c.className = `conn ${st.conn}`;
  c.title = CONN_TEXT[st.conn];
  $('.conn-t', c).textContent = CONN_TEXT[st.conn];
}

// Clock policy: on page load and after each device restart, offer this browser's time. The device
// takes it only when its clock is not set or has drifted too far; otherwise it keeps its NTP time.
let clockOfferedBoot = null;
async function offerClock(boot) {
  clockOfferedBoot = boot;
  try {
    const r = await post('/api/time', { ms: String(Date.now()), auto: '1' });
    if (r.applied)
      toast(r.offset_ms ? `Device clock was off by ${(Math.abs(r.offset_ms) / 1000).toFixed(0)} s: set from this browser` : 'Device clock set from this browser');
  } catch {
    clockOfferedBoot = null; // try again with the next status
  }
}

subscribe((st) => {
  renderShell(st);
  current?.update?.(st);
  const boot = st.status?.dev.boot;
  if (boot != null && boot !== clockOfferedBoot) offerClock(boot);
});

// Countdowns and "ago" texts move between status updates.
setInterval(() => {
  renderShell(state);
  current?.tick?.(state);
}, 1000);

addEventListener('hashchange', route);
route();
startLive();
