// System: device, memory, storage, network, power; restart and factory reset. Sensors have their own page.

import { getJson } from '../api.js';
import { icon, kv, meter, setHtml } from '../dom.js';
import { DASH, bytes, clock, duration, int } from '../format.js';
import { sinceStatus, state } from '../store.js';
import { action, clockDiff, setClockFromBrowser } from './common.js';

const SYS_EVERY_MS = 10000;
let sys = null;
let timer = null;

const TIME_SOURCE = { ntp: 'NTP', manual: 'browser', '': DASH };

function diffText(d) {
  if (d == null) return DASH;
  const a = Math.abs(d);
  if (a < 2) return 'in step';
  return `${duration(a)} ${d > 0 ? 'ahead' : 'behind'}`;
}

const UPDATE_STATE = {
  none: 'normal boot',
  pending: 'on trial after an update',
  confirmed: 'update confirmed',
};

async function loadSys() {
  try {
    sys = await getJson('/api/sys');
  } catch {
    // keep the last copy
  }
  render(state);
}

function render(st) {
  const s = st.status;
  const dt = sinceStatus();

  if (s) {
    setHtml(
      'sy-dev',
      kv([
        ['Host name', `${s.dev.host}.local`],
        ['Device ID', s.dev.id],
        ['Location', s.dev.loc],
        ['Firmware', `${s.dev.fw} (${UPDATE_STATE[s.dev.update] || s.dev.update})`],
        ['Running for', duration(s.dev.uptime_s + dt)],
        ['Boot count', int(s.dev.boot)],
        sys ? ['Last restart', sys.reset] : null,
        sys ? ['Chip', `${sys.chip.model} rev ${Math.floor(sys.chip.rev / 100)}.${sys.chip.rev % 100}, ${sys.chip.cores} cores, ${sys.chip.mhz} MHz`] : null,
        sys ? ['SDK', sys.sdk] : null,
      ])
    );

    const n = s.net;
    setHtml(
      'sy-net',
      kv([
        ['Wi-Fi', n.up ? `connected to ${n.ssid}` : `down for ${duration(n.down_s + dt)}`],
        n.up ? ['Signal', `${n.rssi} dBm`] : null,
        n.up ? ['IP address', n.ip] : null,
        sys?.net.sta.gw ? ['Gateway', sys.net.sta.gw] : null,
        sys?.net.sta.ch ? ['Channel', sys.net.sta.ch] : null,
        sys ? ['MAC address', sys.net.mac] : null,
        ['Setup hotspot', n.ap ? `on, ${n.ap_ip}` : 'off'],
        ['Clock', s.time.valid ? clock(s.time.epoch + dt, true) : 'not set yet'],
        ['Set by', TIME_SOURCE[s.time.source] ?? DASH],
        s.time.last_sync ? ['Last set', clock(s.time.last_sync, true)] : null,
        ['Vs. this browser', diffText(clockDiff(s, dt))],
      ])
    );

    const t = s.time;
    setHtml(
      'sy-clock-note',
      `With internet the device keeps its clock by NTP on its own (every ${t.ntp_every_s % 3600 ? duration(t.ntp_every_s) : `${t.ntp_every_s / 3600} h`}). ` +
        `Each time this page opens it offers the browser’s time, taken only when the clock is not set or more than ${t.drift_max_s} s off. ` +
        'The button sets it regardless; NTP replaces it at its next sync.'
    );

    setHtml(
      'sy-pwr',
      kv([
        ['Battery', s.bat.v == null ? DASH : `${s.bat.v.toFixed(2)} V`],
        ['Charge (estimate)', s.bat.pct == null ? DASH : `${s.bat.pct} %`],
      ]) + '<p class="note" style="margin-top:8px">The charge estimate assumes a resting LiPo cell; it reads high while charging. Sensor state and actions are on the <a href="#sensors">Sensors</a> page.</p>'
    );
  }

  if (sys) {
    const h = sys.heap;
    setHtml(
      'sy-mem',
      meter('In use now', h.size - h.free, h.size, `${bytes(h.size - h.free)} of ${bytes(h.size)}`) +
        meter('Most used since boot', h.size - h.min, h.size, `${bytes(h.size - h.min)} of ${bytes(h.size)}`) +
        `<p class="note">Largest free block: ${bytes(h.max_block)}. If "most used" keeps rising over days, memory is leaking.</p>`
    );
    const f = sys.flash;
    setHtml(
      'sy-sto',
      meter(`Firmware slot ${f.running}`, f.app_used, f.app_slot, `${bytes(f.app_used)} of ${bytes(f.app_slot)}`, 0.9, 0.97) +
        meter('File system (cache)', sys.fs.used, sys.fs.total, `${bytes(sys.fs.used)} of ${bytes(sys.fs.total)}`) +
        `<p class="note">Flash chip: ${bytes(f.size)}.</p>`
    );
  }
}

export default {
  id: 'system',
  title: 'System',
  icon: 'cpu',
  mount(root) {
    root.innerHTML = `
<div class="grid">
  <section class="card"><h2>Device</h2><div id="sy-dev"></div></section>
  <section class="card"><h2>Memory</h2><div id="sy-mem"><p class="note">Loading…</p></div></section>
  <section class="card"><h2>Storage</h2><div id="sy-sto"><p class="note">Loading…</p></div></section>
  <section class="card"><h2>Network and time</h2><div id="sy-net"></div>
    <div class="actions"><button class="btn" id="sy-clock" type="button">${icon('clock')}Set clock from this browser</button></div>
    <p class="note" style="margin-top:8px" id="sy-clock-note"></p>
  </section>
  <section class="card"><h2>Power</h2><div id="sy-pwr"></div></section>
</div>
<div class="actions">
  <button class="btn danger" id="sy-reboot" type="button">${icon('power')}Restart device</button>
  <button class="btn danger" id="sy-factory" type="button">${icon('trash')}Factory reset</button>
</div>`;
    root.querySelector('#sy-clock').addEventListener('click', setClockFromBrowser);
    root.querySelector('#sy-reboot').addEventListener('click', () =>
      action(
        '/api/reboot',
        'Restarting: the page reconnects by itself',
        'Restart the device? A measurement in progress is lost; cached points are kept.',
        'Restart'
      )
    );
    root.querySelector('#sy-factory').addEventListener('click', () =>
      action(
        '/api/factory-reset',
        'Factory reset: the device restarts in a few seconds',
        'Factory reset deletes every saved setting (Wi-Fi, InfluxDB, measurement) and restarts on the firmware defaults. ' +
          'Cached points are kept and uploaded once the device reaches the database again. ' +
          'If the default Wi-Fi is not in range, reach the device through its setup hotspot.',
        'Factory reset'
      )
    );
    loadSys();
    timer = setInterval(loadSys, SYS_EVERY_MS);
  },
  unmount() {
    clearInterval(timer);
    timer = null;
  },
  update: render,
  tick: render,
};

