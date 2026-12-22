// Settings: form generated from /api/config. Only changed fields are sent. The device checks them
// (ranges and rules between fields); measurement and sensor settings apply when saved, InfluxDB,
// time and the gas sensor mode after a restart. Wi-Fi and the setup hotspot are set on the Network page, so their keys are
// left out.

import { post } from '../api.js';
import { esc, icon, setHtml, toast } from '../dom.js';
import { refreshConfig } from '../live.js';
import { state } from '../store.js';
import { action } from './common.js';

// key: [label, unit, hint]
const HIDDEN = new Set(['wifi_ssid', 'wifi_pass', 'ap_pass', 'ap_fallback_s']);
const GROUPS = [
  [
    'InfluxDB and time',
    {
      ifx_url: ['Server URL', '', 'For example http://192.168.1.20:8086. An IP address is more reliable than a .local name.'],
      ifx_org: ['Organisation', '', 'Name or ID'],
      ifx_bucket: ['Bucket'],
      ifx_token: ['API token', '', 'Needs write access to the bucket'],
      loc: ['Location tag', '', 'Stored as the loc tag on every point, for example bedroom. Also names the setup hotspot: AQI-<tag>-<MAC>'],
      ntp_server: ['NTP server', '', 'Used together with a public fallback server'],
    },
  ],
  [
    'Measurement',
    {
      interval_s: ['Point interval', 's', 'One point per interval with CO₂, temperature, humidity and IAQ, aligned to the clock'],
      rh_flag: ['Mark points as humid from', '%'],
    },
  ],
  [
    'PM sensor (SPS30)',
    {
      pm_period_m: ['Measure PM every', 'min', 'A whole number of point intervals. The sensor sleeps in between'],
      warmup_s: ['Warm-up', 's', 'Sensirion: 8 s in dusty air, up to 30 s in clean air'],
      frames: ['Readings averaged', '', 'One reading per second'],
      sample_max_s: ['Longest sampling time', 's'],
      sps_clean_d: ['Fan cleaning every', 'days', '0 = never. Blows dust out of the sensor for about 10 s'],
    },
  ],
  [
    'CO₂ sensor (SCD41)',
    {
      co2_mode: ['Measurement mode', '', 'Changing it restarts the measurement. Calibrate in the mode you use'],
      co2_asc: ['Calibration', ''],
      co2_ref_ppm: ['Calibration reference', 'ppm', 'Proposed on the CO₂ calibration page: fresh outdoor air is about 420–430 ppm'],
      co2_alt_m: ['Altitude', 'm', 'Used only without the BME680; normally its pressure reading corrects the CO₂ value'],
    },
  ],
  [
    'Temperature and gas sensor (BME680)',
    {
      bsec_mode: ['Gas sensor mode', '', 'Takes effect after a restart; the IAQ calibration starts over in the new mode'],
      t_offset: ['Temperature offset', '°C', 'How much the sensor reads too warm (gas heater, electronics); humidity is corrected with it. The Sensors page compares it with the SCD41'],
    },
  ],
];

// Settings chosen from a list: key -> [[value, label], ...]
const SELECT = {
  co2_mode: [
    [1, 'Low power: a reading every 30 s'],
    [0, 'Periodic: a reading every 5 s (about 5× the current)'],
  ],
  co2_asc: [
    [0, 'Manual (ASC off), recommended'],
    [1, 'Automatic (ASC on)'],
  ],
  bsec_mode: [
    [0, 'Low power (LP): an update every 3 s'],
    [1, 'Ultra-low power (ULP): an update every 5 min'],
  ],
};

// "co2_asc" -> "“Calibration”" in messages from the device
const LABELS = Object.fromEntries(GROUPS.flatMap(([, keys]) => Object.entries(keys).map(([k, [label]]) => [k, label])));
const KEY_RE = new RegExp(`\\b(${Object.keys(LABELS).join('|')})\\b`, 'g');
const readable = (msg) => {
  const t = msg.replace(KEY_RE, (k) => `“${LABELS[k]}”`);
  return t[0].toUpperCase() + t.slice(1);
};
const fmt = (n) => String(Number(n));

function dur(s) {
  s = Math.round(s);
  if (s < 90) return `${s} s`;
  if (s < 3600) return s % 60 ? `${Math.floor(s / 60)} min ${s % 60} s` : `${s / 60} min`;
  const m = Math.round((s % 3600) / 60);
  return m ? `${Math.floor(s / 3600)} h ${m} min` : `${s / 3600} h`;
}

const val = (key) => {
  const el = document.getElementById(`cf-${key}`);
  if (!el || el.value.trim() === '') return NaN;
  return Number(el.value);
};

// What the PM settings mean for the SPS30, from the values in the form. Same rule as the firmware:
// it sleeps after each measurement unless the next one would wake it within pm_min_sleep_s.
function pmCalc() {
  const box = document.getElementById('cf-pm-calc');
  if (!box) return;
  const v = {};
  for (const key of ['interval_s', 'pm_period_m', 'warmup_s', 'frames', 'sample_max_s']) {
    const k = original(key);
    v[key] = val(key);
    if (!Number.isFinite(v[key]) || (k && (v[key] < k.min || v[key] > k.max))) {
      box.innerHTML = '';
      return;
    }
  }
  const { interval_s: iv, pm_period_m: pmM, warmup_s: warm, frames, sample_max_s: smax } = v;
  const period = pmM * 60;
  if (period % iv) {
    box.innerHTML = `<div class="banner warn">${icon('warn')}<p>PM every ${dur(period)} is not a whole number of ${dur(iv)} intervals. Choose a PM period that is.</p></div>`;
    return;
  }
  if (warm + smax + 1 >= iv) {
    box.innerHTML = ''; // the interval field shows that error when saving
    return;
  }
  const on = warm + Math.min(smax, frames + 1);
  const off = period - on;
  const minSleep = shownCfg.pm_min_sleep_s ?? 30;
  if (off < minSleep) {
    box.innerHTML = `<div class="banner">${icon('info')}<p><strong>The PM sensor will run all the time.</strong> Its break between measurements would be about ${dur(
      off
    )}, and breaks under ${minSleep} s aren't worth putting it to sleep for. That is within spec (the fan is rated for 10 years of continuous use); measure PM less often to let it rest.</p></div>`;
    return;
  }
  box.innerHTML = `<p class="note">PM every ${dur(period)}: the sensor runs about ${dur(on)} per measurement (${Math.round(
    (on / period) * 100
  )} % of the time) and sleeps about ${dur(off)}.</p>`;
}

// ASC: what it does and why it is risky in a bedroom, while it is selected.
function ascNote() {
  const box = document.getElementById('cf-asc-note');
  if (!box) return;
  const on = val('co2_asc') === 1;
  box.innerHTML = on
    ? `<div class="banner warn">${icon('warn')}<p><strong>Automatic self-calibration assumes fresh air once a week.</strong> The sensor takes the lowest reading of roughly the past week as outdoor air (about 420 ppm) and corrects itself to it. A bedroom that is not thoroughly aired out to outdoor level at least once a week never reaches that, so ASC corrects the readings too low, more each week: the room looks fresher than it is. Choose it only if the room is aired out fully every few days. It undoes a manual calibration over time.</p></div>`
    : `<p class="note">Calibrate once at installation and then every 6–12 months on the <a href="#calibration">CO₂ calibration</a> page (the node needs a few minutes in fresh air). The correction is stored in the sensor.</p>`;
}

let form = null;
let shownCfg = null; // the config object the form was built from

function field(k, [label, unit, hint] = [k.key]) {
  const id = `cf-${k.key}`;
  if (k.min !== undefined && k.type !== 'str' && !SELECT[k.key]) hint = `${hint ? `${hint}. ` : ''}Allowed: ${fmt(k.min)} to ${fmt(k.max)}${unit ? ` ${unit}` : ''}`;
  const desc = `${hint ? `${id}-h ` : ''}${id}-m`;
  let input;
  if (SELECT[k.key]) {
    const cur = Number(k.value);
    const opts = SELECT[k.key];
    input = `<select id="${id}" name="${k.key}" aria-describedby="${desc}">${opts
      .map(([v, l]) => `<option value="${v}"${v === cur ? ' selected' : ''}>${esc(l)}</option>`)
      .join('')}${opts.some(([v]) => v === cur) ? '' : `<option value="${esc(k.value)}" selected>${esc(k.value)}</option>`}</select>`;
    hint = GROUPS.flatMap(([, g]) => Object.entries(g)).find(([key]) => key === k.key)?.[1][2] ?? '';
  } else if (k.type === 'str' && k.secret) {
    input = `<input type="password" id="${id}" name="${k.key}" maxlength="${k.max}" autocomplete="new-password" aria-describedby="${desc}" placeholder="${
      k.set ? 'Saved (hidden). Type to replace' : 'Not set'
    }">`;
  } else if (k.type === 'str') {
    input = `<input type="text" id="${id}" name="${k.key}" maxlength="${k.max}" value="${esc(k.value)}" spellcheck="false" autocomplete="off" aria-describedby="${desc}">`;
  } else {
    const float = k.type === 'float';
    input = `<input type="number" id="${id}" name="${k.key}" value="${esc(k.value)}" step="${float ? 'any' : 1}"${k.min !== undefined ? ` min="${k.min}" max="${k.max}"` : ''} inputmode="${
      float ? 'decimal' : 'numeric'
    }" aria-describedby="${desc}">`;
  }
  // Always four parts (label, input, hint, message): they line up across a row of fields.
  return `<div class="field"><label for="${id}">${esc(label)}</label><div class="inp">${input}${unit ? `<span>${esc(unit)}</span>` : ''}</div><div class="hint"${
    hint ? ` id="${id}-h"` : ''
  }>${hint ? esc(hint) : ''}</div><div class="msg" id="${id}-m"></div></div>`;
}

function renderForm(cfg) {
  shownCfg = cfg;
  if (!cfg) {
    form.innerHTML = '<p class="note">Loading settings…</p>';
    return;
  }
  const byKey = new Map(cfg.keys.map((k) => [k.key, k]));
  const used = new Set(HIDDEN);
  const when = (keys) => {
    const later = keys.filter((k) => !k.live);
    if (!later.length) return 'Applied when saved';
    if (later.length === keys.length) return 'Applied after a restart';
    return `Applied when saved, except ${later.map((k) => LABELS[k.key] ?? k.key).join(', ')} (after a restart)`;
  };
  const group = (title, keys, fields, i) =>
    `<section class="card cfg-group" role="group" aria-labelledby="cf-g${i}"><h2 id="cf-g${i}">${esc(title)}</h2><p class="note">${when(
      keys
    )}</p><div class="cfg-body">${fields.join('')}</div>${
      keys.some((k) => k.key === 'pm_period_m') ? '<div class="cfg-calc" id="cf-pm-calc" aria-live="polite"></div>' : ''
    }${keys.some((k) => k.key === 'co2_asc') ? '<div class="cfg-calc" id="cf-asc-note" aria-live="polite"></div>' : ''}</section>`;
  const sets = GROUPS.map(([title, specs], i) => {
    const keys = Object.keys(specs).filter((key) => byKey.has(key));
    keys.forEach((key) => used.add(key));
    const fields = keys.map((key) => field(byKey.get(key), specs[key]));
    return keys.length ? group(title, keys.map((key) => byKey.get(key)), fields, i) : '';
  });
  const other = cfg.keys.filter((k) => !used.has(k.key));
  if (other.length) sets.push(group('Other', other, other.map((k) => field(k)), GROUPS.length));
  form.innerHTML = sets.join('');
  markDirty();
}

function original(key) {
  return shownCfg.keys.find((k) => k.key === key);
}

// Changed fields as { key: value }, or null with the offending field marked.
function changes() {
  const out = {};
  let bad = null;
  for (const el of form.querySelectorAll('input, select')) {
    const k = original(el.name);
    if (!k) continue;
    if (k.secret) {
      if (el.value !== '') out[k.key] = el.value;
    } else if (k.type === 'str') {
      if (el.value !== k.value) out[k.key] = el.value;
    } else if (el.value.trim() === '' || Number.isNaN(Number(el.value))) {
      setMsg(k.key, 'err', 'Enter a number');
      bad ??= el;
    } else if (k.min !== undefined && (Number(el.value) < k.min || Number(el.value) > k.max)) {
      setMsg(k.key, 'err', `Must be ${fmt(k.min)} to ${fmt(k.max)}`);
      bad ??= el;
    } else if (k.type === 'int' && !Number.isInteger(Number(el.value))) {
      setMsg(k.key, 'err', 'Enter a whole number');
      bad ??= el;
    } else if (Number(el.value) !== Number(k.value)) {
      out[k.key] = el.value.trim();
    }
  }
  if (bad) {
    bad.focus();
    return null;
  }
  return out;
}

function setMsg(key, kind, text) {
  const m = document.getElementById(`cf-${key}-m`);
  const inp = document.getElementById(`cf-${key}`);
  if (!m) return;
  m.className = `msg ${kind}`;
  m.textContent = text;
  if (kind === 'err') inp.setAttribute('aria-invalid', 'true');
  else inp.removeAttribute('aria-invalid');
}

function clearMsgs() {
  for (const m of form.querySelectorAll('.msg')) m.textContent = '';
  for (const i of form.querySelectorAll('[aria-invalid]')) i.removeAttribute('aria-invalid');
}

function markDirty() {
  if (!shownCfg) return;
  let n = 0;
  for (const el of form.querySelectorAll('input, select')) {
    const k = original(el.name);
    if (!k) continue;
    const changed = k.secret ? el.value !== '' : k.type === 'str' ? el.value !== k.value : Number(el.value) !== Number(k.value);
    el.classList.toggle('changed', changed);
    if (changed) n++;
  }
  setHtml('cf-dirty', n ? `${n} unsaved ${n === 1 ? 'change' : 'changes'}` : '');
  pmCalc();
  ascNote();
  document.getElementById('cf-save').disabled = n === 0;
  document.getElementById('cf-revert').disabled = n === 0;
}

function renderBanner(cfg) {
  setHtml(
    'cf-banner',
    cfg?.pending
      ? `<div class="banner">${icon('info')}<p>Saved settings that take effect after a restart are waiting (InfluxDB, time, location or gas sensor mode).</p><button class="btn" type="button" id="cf-restart">${icon(
          'power'
        )}Restart now</button></div>`
      : ''
  );
}

async function save(e) {
  e.preventDefault();
  clearMsgs();
  const ch = changes();
  if (!ch) return;
  if (!Object.keys(ch).length) {
    toast('Nothing to save');
    return;
  }
  const btn = document.getElementById('cf-save');
  btn.disabled = true;
  try {
    const r = await post('/api/config', ch);
    const later = Object.keys(ch).some((key) => !original(key)?.live);
    await refreshConfig();
    renderForm(state.config);
    toast(later && r.restart ? 'Saved. Some changes apply after a restart' : 'Saved and applied');
  } catch (err) {
    const errors = err.body?.errors;
    if (errors && Object.keys(errors).length) {
      for (const [key, msg] of Object.entries(errors)) setMsg(key, 'err', readable(msg));
      toast('Nothing saved: fix the marked fields');
    } else {
      toast(`Not saved: ${err.message}`);
    }
    markDirty();
  }
}

async function resetDefaults() {
  const ok = await action(
    '/api/config/defaults',
    'Defaults restored',
    'Reset every setting, including Wi-Fi and InfluxDB, to the firmware defaults? Measurement settings change at once, the rest after a restart; cached points are kept.',
    'Reset'
  );
  if (ok) {
    await refreshConfig();
    renderForm(state.config);
  }
}

export default {
  id: 'settings',
  title: 'Settings',
  icon: 'sliders',
  mount(root) {
    root.innerHTML = `
<div id="cf-banner"></div>
<p class="note" style="margin:0 0 12px">Wi-Fi and the setup hotspot are set on the <a href="#network">Network</a> page. The API token can't be read back; leave it empty to keep the saved one.</p>
<form class="cfg" id="cf" novalidate></form>
<div class="cfg-bar">
  <div class="actions">
    <button class="btn primary" id="cf-save" type="submit" form="cf">${icon('save')}Save</button>
    <button class="btn" id="cf-revert" type="button">${icon('undo')}Undo changes</button>
    <span class="note" id="cf-dirty"></span>
  </div>
  <button class="btn danger" id="cf-defaults" type="button">Reset to defaults</button>
</div>`;
    form = root.querySelector('#cf');
    form.addEventListener('submit', save);
    form.addEventListener('input', markDirty);
    root.querySelector('#cf-revert').addEventListener('click', () => {
      clearMsgs();
      renderForm(shownCfg);
    });
    root.querySelector('#cf-defaults').addEventListener('click', resetDefaults);
    root.querySelector('#cf-banner').addEventListener('click', (e) => {
      if (e.target.closest('#cf-restart'))
        action('/api/reboot', 'Restarting: the page reconnects by itself', 'Restart the device now to apply the saved settings?', 'Restart');
    });
    renderForm(state.config);
    if (!state.config) refreshConfig();
  },
  unmount() {
    form = null;
    shownCfg = null;
  },
  update(st) {
    // Build the form once the settings arrive; never rebuild under the user's edits.
    if (st.config && !shownCfg) renderForm(st.config);
    renderBanner(st.config);
  },
};
