// Network: Wi-Fi connection, setup hotspot (state and settings), scan and join a network.
//
// Joining is tried live: the device leaves its current network, tries the new one and keeps it
// (saved) if it works, otherwise goes back. The page may lose contact meanwhile when it reaches
// the device through the network being left, so every poll failure is expected and tolerated.
// Hotspot settings are ordinary settings (/api/config) that apply when saved: an open hotspot
// restarts with a new password.

import { getJson, post } from '../api.js';
import { badge, confirmDialog, esc, icon, kv, meter, setHtml, toast } from '../dom.js';
import { duration } from '../format.js';
import { refreshConfig } from '../live.js';
import { state } from '../store.js';

const POLL_MS = 3000;
const POLL_BUSY_MS = 1000;
const OTHER = '\u0000other'; // list entry for a network not in the scan (hidden or out of range)

const AUTH_LABEL = {
  open: 'Open',
  owe: 'Open (encrypted)',
  wep: 'WEP',
  wpa: 'WPA',
  wpa2: 'WPA2',
  'wpa2/wpa3': 'WPA2/WPA3',
  wpa3: 'WPA3',
  enterprise: 'Enterprise',
  other: 'Unknown',
};
const UNSUPPORTED = {
  wep: 'WEP is not supported (insecure)',
  wpa: 'WPA (version 1) is not supported (insecure)',
  enterprise: 'Enterprise (802.1X) login is not supported',
  other: 'This security type is not supported',
};
const JOIN_ERROR = {
  auth: 'Wrong password (the network refused the login).',
  not_found: 'Network not found. Check the name, and that it is a 2.4 GHz network in range.',
  security: 'The network’s security type doesn’t match or isn’t supported.',
  timeout: 'No connection within the time limit.',
  busy: 'The device was busy with another Wi-Fi task. Try again.',
};

let root = null;
let wifi = null; // last GET /api/wifi
let lastOkAt = 0;
let pollTimer = null;
let selected = null; // ssid whose form is open, or OTHER
let follow = false; // a join started from this page: its progress and result stay shown until dismissed
let joinFrom = ''; // network the device was on when the join started

const needsPass = (auth) => auth !== 'open' && auth !== 'owe';
const span = (s) => (s >= 60 && s % 60 === 0 ? `${s / 60} min` : duration(s)); // whole minutes read better
const viaHotspot = () => wifi?.ap.on && location.hostname === wifi.ap.ip;

function strength(rssi) {
  if (rssi >= -60) return 'Excellent';
  if (rssi >= -67) return 'Good';
  if (rssi >= -75) return 'Fair';
  return 'Weak';
}

// Four rising bars, the lit count by signal strength; the label says the same in words.
function bars(rssi) {
  const lit = rssi >= -60 ? 4 : rssi >= -67 ? 3 : rssi >= -75 ? 2 : 1;
  const r = [0, 1, 2, 3]
    .map((i) => `<rect x="${1 + i * 5}" y="${13 - (i + 1) * 3}" width="3" height="${(i + 1) * 3}" rx="1"${i < lit ? '' : ' class="off"'}/>`)
    .join('');
  return `<svg class="bars" viewBox="0 0 20 14" aria-hidden="true">${r}</svg>`;
}

// ---------------- data ----------------

async function poll() {
  clearTimeout(pollTimer);
  try {
    wifi = await getJson('/api/wifi');
    lastOkAt = Date.now();
  } catch {
    // expected while the device switches networks; render() explains
  }
  if (!root) return;
  render();
  const busy = wifi && (wifi.scan.state === 'running' || wifi.join.state === 'trying');
  pollTimer = setTimeout(poll, busy ? POLL_BUSY_MS : POLL_MS);
}

async function scan() {
  try {
    await post('/api/wifi/scan');
    if (wifi) wifi.scan.state = 'running';
    render();
  } catch (e) {
    toast(`Scan not started: ${e.message}`);
  }
  poll();
}

async function setHotspot(on) {
  try {
    await post('/api/wifi/ap', { on: on ? '1' : '0' });
    toast(on ? 'Hotspot turned on' : 'Hotspot back to automatic');
  } catch (e) {
    toast(`Failed: ${e.message}`);
  }
  poll();
}

async function join(ssid, pass) {
  const cur = wifi?.sta;
  if (cur?.up && !viaHotspot()) {
    const ok = await confirmDialog(
      `The device leaves “${cur.ssid}” while it tries “${ssid}”, so this page loses contact for a moment. ` +
        `If it connects, it uses “${ssid}” from now on: find it there at http://${wifi.host}.local/. ` +
        `If not, it returns to “${cur.ssid}” within about ${wifi.join.timeout_s + 5} s.`,
      'Connect'
    );
    if (!ok) return;
  }
  try {
    await post('/api/wifi/join', { ssid, pass });
    follow = true;
    joinFrom = cur?.ssid || '';
    selected = null;
    if (wifi) wifi.join = { ...wifi.join, state: 'trying', ssid, error: '', elapsed_s: 0 };
    render();
  } catch (e) {
    toast(`Not started: ${e.message}`);
  }
  poll();
}

// ---------------- render ----------------

function renderConnection() {
  const s = wifi.sta;
  let head;
  if (s.up) head = `<p class="big">${esc(s.ssid)}</p>${badge('ok', 'Connected')}`;
  else if (!s.ssid) head = `<p class="big">No network set</p>${badge('warn', 'Not set up')}`;
  else head = `<p class="big">${esc(s.ssid)}</p>${badge('err', 'Not connected')}`;
  const rows = s.up
    ? [
        ['IP address', s.ip],
        ['Signal', `${strength(s.rssi)} (${s.rssi} dBm)`],
        ['Channel', s.ch],
        ['Address', `http://${wifi.host}.local/`],
      ]
    : [s.ssid ? ['Down for', duration(s.down_s)] : null];
  const note = s.up
    ? ''
    : s.ssid
      ? `<p class="note">The device keeps trying. Pick another network below if “${esc(s.ssid)}” is gone or its password changed.</p>`
      : '<p class="note">Pick the network the device should use below.</p>';
  setHtml('nw-sta', `<div class="row">${head}</div>${kv(rows)}${note}`);
}

function renderHotspot() {
  const a = wifi.ap;
  const state = a.on ? badge('ok', a.forced ? 'On (turned on here)' : 'On') : badge('info', 'Off');
  const rows = a.on
    ? [
        ['Address', `http://${a.ip}/`],
        ['Devices connected', a.clients],
        a.close_in_s > 0 ? ['Closes in', duration(a.close_in_s)] : null,
      ]
    : [];
  let how = a.forced
    ? 'Stays on until you turn it off here or the device restarts.'
    : `Opens by itself when no network is set or Wi-Fi has been down for ${span(a.fallback_s)}; closes ${span(
        a.close_delay_s
      )} after the device connects.`;
  const s = wifi.sta;
  if (a.on && !s.up && s.ssid)
    how += ` Meanwhile it tries “${s.ssid}” again every ${span(a.retry_s)}${a.clients ? ' (less often while a device is connected to the hotspot)' : ''}.`;
  const btn = a.forced
    ? `<button class="btn" type="button" data-ap="0">${icon('wifi')}Turn off hotspot</button>`
    : `<button class="btn" type="button" data-ap="1">${icon('wifi')}${a.on ? 'Keep hotspot on' : 'Turn on hotspot'}</button>`;
  setHtml(
    'nw-ap',
    `<div class="row"><p class="big">${esc(a.ssid)}</p>${state}</div>${kv(rows)}<p class="note">${esc(how)} Join it with the hotspot password, then open http://${esc(
      a.ip || '192.168.4.1'
    )}/.</p><div class="actions">${btn}</div>`
  );
}

// ---------------- hotspot settings ----------------

const apKey = (key) => state.config?.keys?.find((k) => k.key === key);

// From /api/config; rebuilt only when the saved values change, not under the user's typing.
function renderApCfg() {
  const box = document.getElementById('nw-apcfg');
  if (!box) return;
  const pass = apKey('ap_pass');
  const fb = apKey('ap_fallback_s');
  const sig = JSON.stringify([pass?.set, fb?.value, wifi?.ap.ssid]);
  if (box.dataset.sig !== sig) {
    box.dataset.sig = sig;
    box.innerHTML =
      !pass || !fb
        ? ''
        : `<form id="nw-apform" novalidate>
  <h3>Hotspot settings</h3>
  <p class="note">Name: AQI-&lt;location tag&gt;-&lt;last 6 digits of the MAC address&gt;${
    wifi ? `, now “${esc(wifi.ap.ssid)}”` : ''
  }. It tells the nodes apart when several are in setup mode; set the location tag on the <a href="#settings">Settings</a> page.</p>
  <div class="field"><label for="nw-appass">Password</label><div class="inp"><input type="password" id="nw-appass" maxlength="63" autocomplete="new-password" aria-describedby="nw-appass-h nw-appass-m" placeholder="${
    pass.set ? 'Saved (hidden). Type to replace' : 'Not set'
  }"><button class="btn sm" type="button" id="nw-apshow" aria-pressed="false">Show</button></div><div class="hint" id="nw-appass-h">8 to 63 characters. Factory setting: iaq-setup</div><div class="msg err" id="nw-appass-m"></div></div>
  <div class="field"><label for="nw-apfb">Open after Wi-Fi is down for</label><div class="inp"><input type="number" id="nw-apfb" value="${esc(fb.value)}" min="${fb.min}" max="${
    fb.max
  }" step="1" inputmode="numeric" aria-describedby="nw-apfb-h nw-apfb-m"><span>s</span></div><div class="hint" id="nw-apfb-h">${fb.min} to ${fb.max} s</div><div class="msg err" id="nw-apfb-m"></div></div>
  <div class="actions"><button class="btn primary" type="submit">${icon('save')}Save</button><span class="note">Applies at once</span></div>
</form>`;
  }
}

async function saveAp(e) {
  e.preventDefault();
  const f = e.target;
  const passEl = f.querySelector('#nw-appass');
  const fbEl = f.querySelector('#nw-apfb');
  const fbKey = apKey('ap_fallback_s');
  const msg = (el, text) => {
    document.getElementById(`${el.id}-m`).textContent = text;
    if (text) el.setAttribute('aria-invalid', 'true');
    else el.removeAttribute('aria-invalid');
  };
  msg(passEl, '');
  msg(fbEl, '');
  const body = {};
  if (passEl.value) {
    if (passEl.value.length < 8 || passEl.value.length > 63) {
      msg(passEl, 'Use 8 to 63 characters');
      passEl.focus();
      return;
    }
    body.ap_pass = passEl.value;
  }
  const fb = fbEl.value.trim();
  if (!/^\d+$/.test(fb) || Number(fb) < fbKey.min || Number(fb) > fbKey.max) {
    msg(fbEl, `Must be ${fbKey.min} to ${fbKey.max} s`);
    fbEl.focus();
    return;
  }
  if (Number(fb) !== Number(fbKey.value)) body.ap_fallback_s = fb;
  if (!Object.keys(body).length) {
    toast('Nothing to save');
    return;
  }
  const restart = body.ap_pass && wifi?.ap.on;
  if (
    restart &&
    !(await confirmDialog(
      `The hotspot “${wifi.ap.ssid}” restarts with the new password: devices on it are disconnected and have to join again with the new password${
        viaHotspot() ? ', this one included' : ''
      }.`,
      'Change password'
    ))
  )
    return;
  try {
    await post('/api/config', body);
    await refreshConfig();
    document.getElementById('nw-apcfg').dataset.sig = '';
    renderApCfg();
    toast(restart ? 'Saved. The hotspot restarts with the new password' : 'Saved');
  } catch (err) {
    const errors = err.body?.errors || {};
    if (errors.ap_pass) msg(passEl, 'Use 8 to 63 characters');
    if (errors.ap_fallback_s) msg(fbEl, `Must be ${fbKey.min} to ${fbKey.max} s`);
    toast(`Not saved: ${Object.keys(errors).length ? 'fix the marked field' : err.message}`);
  }
}

function netRow(n) {
  const cur = wifi.sta.ssid === n.ssid;
  const lock = needsPass(n.auth) ? icon('lock') : '';
  const right = [
    cur && wifi.sta.up ? badge('ok', 'Connected') : cur ? badge('warn', 'Saved') : '',
    `<span class="sec">${lock}${esc(AUTH_LABEL[n.auth] || n.auth)}</span>`,
    `<span class="sig">${bars(n.rssi)}<span>${strength(n.rssi)}<small> ${n.rssi} dBm · ch ${n.ch}</small></span></span>`,
  ].join('');
  const open = selected === n.ssid;
  return `<li class="${open ? 'open' : ''}${n.ok ? '' : ' na'}">
  <button type="button" class="net" data-ssid="${esc(n.ssid)}" aria-expanded="${open}"${n.ok ? '' : ' aria-disabled="true"'}>
    <span class="name">${esc(n.ssid)}</span>${right}
  </button>
  ${n.ok ? (open ? joinForm(n) : '') : `<p class="note na-why">${esc(UNSUPPORTED[n.auth] || UNSUPPORTED.other)}</p>`}
</li>`;
}

function joinForm(n) {
  const other = n === null;
  const pw = other || needsPass(n.auth);
  return `<form class="join" novalidate>
  ${other ? '<div class="field"><label for="nw-ssid">Network name (SSID)</label><div class="inp"><input type="text" id="nw-ssid" maxlength="32" autocomplete="off" spellcheck="false" required></div></div>' : ''}
  ${
    pw
      ? `<div class="field"><label for="nw-pass">Password</label><div class="inp"><input type="password" id="nw-pass" maxlength="64" autocomplete="off"><button class="btn sm" type="button" id="nw-show" aria-pressed="false">Show</button></div>${
          other ? '<div class="hint">Leave empty for an open network.</div>' : ''
        }<div class="msg err" id="nw-msg"></div></div>`
      : '<p class="note">Open network: no password needed.</p>'
  }
  <div class="actions"><button class="btn primary" type="submit">${icon('wifi')}Connect</button><button class="btn" type="button" data-cancel>Cancel</button></div>
</form>`;
}

function renderList() {
  const sc = wifi.scan;
  const running = sc.state === 'running';
  const trying = wifi.join.state === 'trying';
  const btn = document.getElementById('nw-scan');
  btn.disabled = running || trying;
  btn.lastChild.textContent = running ? 'Scanning…' : sc.state === 'idle' ? 'Scan' : 'Scan again';

  let meta = '';
  if (running) meta = 'Scanning… (about 3 s)';
  else if (sc.state === 'failed') meta = 'Scan failed. Try again.';
  else if (sc.state === 'done') meta = `${sc.nets.length} network${sc.nets.length === 1 ? '' : 's'} found ${duration(sc.age_s)} ago`;
  else meta = 'Scan to list the networks in range.';
  setHtml('nw-meta', esc(meta));

  // Don't rebuild under the user's typing: only when the list or the open entry changes.
  const sig = JSON.stringify([sc.state === 'done' ? sc.nets : sc.state, selected, wifi.sta.ssid, wifi.sta.up, trying]);
  const list = document.getElementById('nw-list');
  if (list.dataset.sig === sig) return;
  list.dataset.sig = sig;

  const rows = sc.state === 'done' || sc.nets.length ? sc.nets.map(netRow) : [];
  rows.push(`<li class="${selected === OTHER ? 'open' : ''}">
  <button type="button" class="net other" data-ssid="${esc(OTHER)}" aria-expanded="${selected === OTHER}"><span class="name">Other network…</span><span class="sec">Hidden, or not in the list</span></button>
  ${selected === OTHER ? joinForm(null) : ''}
</li>`);
  list.innerHTML = rows.join('');
  list.querySelector('form.join input')?.focus();
}

function renderJoin() {
  const j = wifi?.join;
  const el = document.getElementById('nw-join');
  if (!j || (!follow && j.state !== 'trying')) {
    setHtml('nw-join', '');
    return;
  }
  const lost = Date.now() - lastOkAt > 4000;
  let html;
  if (j.state === 'trying') {
    html = `<div class="banner">${icon('wifi')}<p><b>Connecting to “${esc(j.ssid)}”…</b></p><div style="flex-basis:100%">${meter(
      'Time',
      j.elapsed_s,
      j.timeout_s,
      `${j.elapsed_s} s of at most ${j.timeout_s} s`,
      2,
      2
    )}</div></div>`;
  } else if (j.state === 'ok') {
    const s = wifi.sta;
    const where = viaHotspot()
      ? ` The hotspot closes in ${duration(wifi.ap.close_in_s || wifi.ap.close_delay_s)}: join “${esc(j.ssid)}” on this device and open <a href="http://${esc(
          s.ip
        )}/">http://${esc(s.ip)}/</a> or http://${esc(wifi.host)}.local/.`
      : '';
    html = `<div class="banner ok">${icon('ok')}<p><b>Connected to “${esc(j.ssid)}”</b>${s.up ? ` at ${esc(s.ip)}` : ''}. Saved: the device uses this network from now on.${where}</p>${DISMISS}</div>`;
  } else if (j.state === 'failed') {
    const back = joinFrom || wifi.sta.ssid;
    html = `<div class="banner err">${icon('err')}<p><b>Could not connect to “${esc(j.ssid)}”.</b> ${esc(JOIN_ERROR[j.error] || 'Connection failed.')}${
      back ? ` The device went back to “${esc(back)}”.` : ''
    }${j.reason ? ` <small>(reason ${j.reason})</small>` : ''}</p>${DISMISS}</div>`;
  } else {
    html = '';
  }
  if (lost && follow && j.state === 'trying')
    html += `<p class="note">Lost contact with the device: expected if this page reaches it through the network it is leaving. If it connects to “${esc(
      j.ssid
    )}”, open http://${esc(wifi.host)}.local/ on that network; if not, this page picks up again once it is back.</p>`;
  if (el.innerHTML !== html) el.innerHTML = html;
}

const DISMISS = '<button class="btn sm" type="button" data-dismiss>Dismiss</button>';

function render() {
  if (!root) return;
  if (!wifi) {
    setHtml('nw-sta', `<p class="note">${lastOkAt ? 'Device unreachable.' : 'Loading…'}</p>`);
    return;
  }
  renderConnection();
  renderHotspot();
  renderApCfg();
  renderList();
  renderJoin();
}

// ---------------- events ----------------

function onListClick(e) {
  const showBtn = e.target.closest('#nw-show');
  if (showBtn) {
    const inp = document.getElementById('nw-pass');
    const show = inp.type === 'password';
    inp.type = show ? 'text' : 'password';
    showBtn.textContent = show ? 'Hide' : 'Show';
    showBtn.setAttribute('aria-pressed', String(show));
    return;
  }
  if (e.target.closest('[data-cancel]')) {
    selected = null;
    render();
    return;
  }
  const row = e.target.closest('button.net');
  if (!row || row.getAttribute('aria-disabled') === 'true') return;
  const ssid = row.dataset.ssid;
  if (wifi?.join.state === 'trying') return;
  const net = wifi?.scan.nets.find((n) => n.ssid === ssid);
  // Open network: connect straight away (after the confirmation, when one is needed).
  if (net && !needsPass(net.auth)) {
    selected = null;
    join(ssid, '');
    return;
  }
  selected = selected === ssid ? null : ssid;
  render();
}

function onSubmit(e) {
  e.preventDefault();
  const f = e.target;
  const ssid = selected === OTHER ? f.querySelector('#nw-ssid').value.trim() : selected;
  const passEl = f.querySelector('#nw-pass');
  const pass = passEl ? passEl.value : '';
  const msg = (t) => {
    const m = f.querySelector('#nw-msg');
    if (m) m.textContent = t;
    passEl?.setAttribute('aria-invalid', 'true');
  };
  if (!ssid) {
    f.querySelector('#nw-ssid').focus();
    return;
  }
  const net = wifi?.scan.nets.find((n) => n.ssid === ssid);
  if (net && needsPass(net.auth) && pass.length === 0) return msg('Enter the password');
  if (pass.length > 0 && pass.length < 8) return msg('Wi-Fi passwords have at least 8 characters');
  join(ssid, pass);
}

export default {
  id: 'network',
  title: 'Network',
  icon: 'wifi',
  mount(el) {
    root = el;
    el.innerHTML = `
<div id="nw-join" role="status" aria-live="polite"></div>
<div class="grid">
  <section class="card"><h2>Wi-Fi connection</h2><div id="nw-sta"><p class="note">Loading…</p></div></section>
  <section class="card"><h2>Setup hotspot</h2><div id="nw-ap"></div><div id="nw-apcfg" class="apcfg"></div></section>
</div>
<section class="card" style="margin-top:14px">
  <h2>Networks in range</h2>
  <div class="row" style="margin-bottom:10px"><p class="note" id="nw-meta" style="margin:0"></p>
    <button class="btn" id="nw-scan" type="button">${icon('refresh')}<span>Scan</span></button></div>
  <ul class="nets" id="nw-list"></ul>
  <p class="note" style="margin-top:10px">The device has 2.4 GHz Wi-Fi only; 5 GHz networks don’t show up. Networks with the same name are listed once, by the strongest signal.</p>
</section>`;
    el.querySelector('#nw-scan').addEventListener('click', scan);
    const apcfg = el.querySelector('#nw-apcfg');
    apcfg.addEventListener('submit', saveAp);
    apcfg.addEventListener('click', (e) => {
      const b = e.target.closest('#nw-apshow');
      if (!b) return;
      const inp = document.getElementById('nw-appass');
      const show = inp.type === 'password';
      inp.type = show ? 'text' : 'password';
      b.textContent = show ? 'Hide' : 'Show';
      b.setAttribute('aria-pressed', String(show));
    });
    el.querySelector('#nw-ap').addEventListener('click', (e) => {
      const b = e.target.closest('[data-ap]');
      if (b) setHotspot(b.dataset.ap === '1');
    });
    const list = el.querySelector('#nw-list');
    list.addEventListener('click', onListClick);
    list.addEventListener('submit', onSubmit);
    list.addEventListener('input', (e) => e.target.removeAttribute('aria-invalid'));
    el.querySelector('#nw-join').addEventListener('click', (e) => {
      if (!e.target.closest('[data-dismiss]')) return;
      follow = false;
      renderJoin();
    });
    selected = null;
    follow = false;
    refreshConfig().then(() => root && wifi && renderApCfg());
    poll().then(() => {
      // First visit: list the networks straight away.
      if (root && wifi && wifi.scan.state === 'idle') scan();
    });
  },
  unmount() {
    clearTimeout(pollTimer);
    pollTimer = null;
    root = null;
  },
  tick() {
    if (follow) renderJoin(); // "lost contact" note appears without a successful poll
  },
};
