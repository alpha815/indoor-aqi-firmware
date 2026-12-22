// Overview: CO2, PM2.5 and IAQ cards, latest readings, measurement cycle with "Measure now", PM details.

import { IAQ_ACC, co2Band, iaqBand, inkOn, pm25Aqi } from '../aqi.js';
import { post } from '../api.js';
import { badge, esc, icon, setHtml, toast } from '../dom.js';
import { DASH, ago, clock, duration, int, num } from '../format.js';
import { refreshStatus } from '../live.js';
import { sinceStatus, state } from '../store.js';
import { clockDiff, setClockFromBrowser } from './common.js';

const CLOCK_WARN_S = 120; // device and browser clocks this far apart: offer to set it

const STEPS = [
  { id: 'pm-wake', label: 'Wake-up' },
  { id: 'pm-warmup', label: 'Warm-up' },
  { id: 'pm-sample', label: 'Sampling' },
  { id: 'wait-slot', label: 'Waiting', always: true },
];

const PM_NOT_MEASURED = {
  skip_sched: 'Not measured in this point: PM runs every few minutes',
  err: 'Not measured: the PM sensor sent no valid data',
};

let requestedAt = 0; // last "Measure now" click

// Latest point that carried each group of values. PM comes every pm_period_m minutes and BSEC
// values every 5 min in ULP mode, so the newest point alone would often show dashes.
const last = { pm: null, co2: null, env: null, iaq: null, seq: -1 };

function remember(p) {
  if (!p || p.seq === last.seq) return;
  last.seq = p.seq;
  if (p.pm) last.pm = p;
  if (p.co2 != null) last.co2 = p;
  if (p.t != null) last.env = p;
  if (p.iaq != null) last.iaq = p;
}

function when(p, dt) {
  return `${p.ts ? clock(p.ts) : 'Measured'}, ${ago(p.age_s + dt)}${p.manual ? ' (manual)' : ''}`;
}

function card(id, lab, band, valueHtml, rest) {
  const el = document.getElementById(id);
  el.classList.toggle('empty', !band);
  el.style.setProperty('--c', band ? band.color : 'var(--panel)');
  el.style.setProperty('--fg', band ? inkOn(band.color) : 'var(--ink)');
  setHtml(id, `<div class="lab">${esc(lab)}</div><div class="v">${valueHtml}</div>${rest}`);
}

function renderCo2(dt) {
  const p = last.co2;
  if (!p) return card('ov-co2', 'CO₂', null, DASH, '<div class="sub">Waiting for the first reading</div>');
  const b = co2Band(p.co2);
  card(
    'ov-co2',
    'CO₂',
    b,
    `${int(p.co2)}<small>ppm</small>`,
    `<div class="cat">${esc(b.name)}</div><div class="sub">${esc(b.advice)}</div><div class="fine">${esc(when(p, dt))}</div>`
  );
}

function renderPm(dt, s) {
  const p = last.pm;
  const lab = 'PM2.5 · US EPA AQI';
  if (!p) {
    const np = s.point;
    const why = np && np.pm_state === 'err' ? PM_NOT_MEASURED.err : 'Waiting for the first PM measurement';
    return card('ov-pm25', lab, null, DASH, `<div class="sub">${esc(why)}</div>`);
  }
  const a = pm25Aqi(p.pm.pm25);
  const err = s.point && s.point.pm_state === 'err' ? '<br>The latest PM measurement failed.' : '';
  card(
    'ov-pm25',
    lab,
    a,
    `${a.aqi}${a.beyond ? '+' : ''}<small>AQI</small>`,
    `<div class="cat">${esc(a.name)}</div><div class="sub">PM2.5 ${num(p.pm.pm25, 1)} µg/m³</div><div class="fine">${esc(
      when(p, dt)
    )}${err}<br>Indicative: the official AQI uses 24-hour averages.</div>`
  );
}

function renderIaq(dt) {
  const p = last.iaq;
  if (!p) return card('ov-iaq', 'Air quality index (IAQ)', null, DASH, '<div class="sub">Waiting for the gas sensor</div>');
  const acc = p.iaq_acc ?? 0;
  const b = acc === 0 ? null : iaqBand(p.iaq);
  card(
    'ov-iaq',
    'Air quality index (IAQ)',
    b,
    `${num(p.iaq, 0)}`,
    `<div class="cat">${esc(b ? b.name : 'Sensor stabilising')}</div><div class="sub">bVOC ${num(p.bvoc, 2)} ppm · ${esc(
      IAQ_ACC[acc]
    )}</div><div class="fine">${esc(when(p, dt))}${
      acc < 2 ? '<br>The gas sensor calibrates itself over hours to days; values are rough until then.' : ''
    }</div>`
  );
}

function tile(label, value, unit, extra = '') {
  return `<div class="tile"><div class="k"><span>${esc(label)}</span>${extra}</div><div class="v">${esc(value)}${
    unit ? `<small>${esc(unit)}</small>` : ''
  }</div></div>`;
}

function renderTiles(s) {
  const e = last.env;
  setHtml(
    'ov-tiles',
    [
      tile('Temperature', num(e?.t, 1), '°C'),
      tile('Humidity', num(e?.rh, 1), '%', e?.rh_hi ? badge('warn', 'High') : ''),
      tile('Dew point', num(e?.dp, 1), '°C'),
      tile('Pressure', num(e?.p, 0), 'hPa'),
      tile('PM10', last.pm ? num(last.pm.pm.pm10, 1) : DASH, 'µg/m³'),
      tile('Battery', num(s.bat.v, 2), 'V', s.bat.pct != null ? `<span>${s.bat.pct} %</span>` : ''),
    ].join('')
  );
}

function stepText(c, phaseS) {
  switch (c.phase) {
    case 'pm-wake':
      return c.pm === 'power' ? 'PM sensor waiting for its supply' : 'PM sensor fan cleaning';
    case 'pm-warmup':
      return `PM sensor warming up, ${Math.max(0, Math.ceil(c.warmup_s - phaseS))} s left`;
    case 'pm-sample':
      return `sampling PM, ${c.frames ?? 0} of ${c.frames_target} readings`;
    case 'wait-slot':
      return c.pm === 'skip_sched' ? 'CO₂ and environment only (no PM in this point)' : 'waiting for the point time';
    default:
      return c.phase;
  }
}

function stepProgress(c, phaseS, pointS) {
  switch (c.phase) {
    case 'pm-warmup':
      return phaseS / c.warmup_s;
    case 'pm-sample':
      return (c.frames ?? 0) / c.frames_target;
    case 'wait-slot':
      return phaseS / (phaseS + Math.max(0, pointS ?? 0) || 1);
    default:
      return 0.5;
  }
}

function at(s, dt, inS) {
  const left = duration(Math.max(0, Math.ceil(inS)));
  return s.time.valid ? `at ${clock(s.time.epoch + dt + inS)}, in ${left}` : `in ${left}`;
}

function renderCycle(s, dt) {
  const c = s.cycle;
  const inCycle = c.in_cycle;
  const phaseS = c.phase_s + dt;
  const pointS = c.point_s != null ? c.point_s - dt : null;
  const nextS = c.next_s - dt;

  let title;
  let sub;
  if (!inCycle) {
    title = 'Idle';
    sub = `Next point ${at(s, dt, nextS)}${c.next_pm ? `, with PM${c.next_clean ? ' and fan cleaning' : ''}` : ''}`;
  } else {
    title = `${c.manual ? 'Manual measurement' : 'Measuring'}: ${stepText(c, phaseS)}`;
    sub = pointS == null ? '' : pointS > 0.5 ? `Point ${at(s, dt, pointS)}` : 'Point being taken';
  }
  setHtml('ov-phase', esc(title));
  setHtml('ov-next', esc(sub));

  const idx = STEPS.findIndex((x) => x.id === c.phase);
  const pmSkipped = inCycle && c.pm === 'skip_sched';
  setHtml(
    'ov-steps',
    STEPS.map((st, i) => {
      let cls = '';
      let w = 0;
      if (inCycle && !st.always && pmSkipped) cls = 'skip';
      else if (inCycle && i < idx) cls = 'done';
      else if (inCycle && i === idx) {
        cls = 'cur';
        w = Math.min(100, Math.max(4, stepProgress(c, phaseS, pointS) * 100));
      }
      return `<li class="${cls}"${i === idx && inCycle ? ' aria-current="step"' : ''}><i><b${cls === 'cur' ? ` style="width:${w.toFixed(0)}%"` : ''}></b></i>${esc(st.label)}</li>`;
    }).join('')
  );

  setHtml(
    'ov-policy',
    esc(
      `A point every ${c.interval_s % 60 ? `${c.interval_s} s` : `${c.interval_s / 60 === 1 ? '' : `${c.interval_s / 60} `}minute${c.interval_s === 60 ? '' : 's'}`} with CO₂, temperature, humidity and IAQ; PM every ${c.pm_period_m} min (the PM sensor sleeps in between).`
    )
  );

  const btn = document.getElementById('ov-measure');
  btn.disabled = (inCycle && c.manual) || Date.now() - requestedAt < 4000;
}

function table(head, rows) {
  return `<table><thead><tr>${head.map((h, i) => `<th${i ? ' class="r"' : ''} scope="col">${esc(h)}</th>`).join('')}</tr></thead><tbody>${rows
    .map(([k, ...v]) => `<tr><th scope="row">${esc(k)}</th>${v.map((x) => `<td class="r">${esc(x)}</td>`).join('')}</tr>`)
    .join('')}</tbody></table>`;
}

function renderTables(dt) {
  const p = last.pm;
  if (!p) {
    const msg = '<p class="note">No PM measurement yet.</p>';
    setHtml('ov-pm', msg);
    setHtml('ov-cnt', msg);
  } else {
    const pm = p.pm;
    setHtml(
      'ov-pm',
      table(
        ['Size', 'Mass'],
        [
          ['PM1.0', num(pm.pm1, 1)],
          ['PM2.5', num(pm.pm25, 1)],
          ['PM4.0', num(pm.pm4, 1)],
          ['PM10', num(pm.pm10, 1)],
        ]
      ) + `<p class="note" style="margin-top:8px">Average of ${esc(pm.n)} readings, ${esc(when(p, dt))}.</p>`
    );
    setHtml(
      'ov-cnt',
      table(
        ['Particles up to', 'Count'],
        [
          ['0.5 µm', num(pm.nc05, 1)],
          ['1.0 µm', num(pm.nc1, 1)],
          ['2.5 µm', num(pm.nc25, 1)],
          ['4.0 µm', num(pm.nc4, 1)],
          ['10 µm', num(pm.nc10, 1)],
        ]
      ) + `<p class="note" style="margin-top:8px">Typical particle size ${num(pm.tps, 2)} µm.</p>`
    );
  }

  const c = last.co2;
  const e = last.env;
  const q = last.iaq;
  setHtml(
    'ov-more',
    table(
      ['Value', 'Reading'],
      [
        ['CO₂ sensor temperature', c ? `${num(c.t_co2, 1)} °C` : DASH],
        ['CO₂ sensor humidity', c ? `${num(c.rh_co2, 1)} %` : DASH],
        ['CO₂ readings averaged', c ? int(c.co2_n) : DASH],
        ['Gas resistance', e ? `${num(e.gas, 1)} kΩ` : DASH],
        ['Static IAQ', q ? num(q.siaq, 0) : DASH],
        ['IAQ accuracy', q ? `${q.iaq_acc} of 3 (${IAQ_ACC[q.iaq_acc]})` : DASH],
      ]
    ) +
      '<p class="note" style="margin-top:8px">Temperature and humidity on the cards come from the BME680; the CO₂ sensor’s own values run warmer inside the enclosure.</p>'
  );
}

async function measure() {
  requestedAt = Date.now();
  document.getElementById('ov-measure').disabled = true;
  const running = state.status?.cycle?.in_cycle;
  try {
    await post('/api/measure');
    toast(running ? 'Queued: starts when the current measurement ends' : 'Measurement started');
    refreshStatus();
  } catch (e) {
    requestedAt = 0;
    toast(`Could not start the measurement: ${e.message}`);
  }
}

function renderClock(s, dt) {
  const btn = `<button class="btn" type="button" data-clock>${icon('clock')}Set clock from this browser</button>`;
  let html = '';
  if (!s.time.valid) {
    const held = s.uplink.held;
    html = `<div class="banner warn">${icon('warn')}<p><b>The device clock is not set</b> (no internet time). New points wait in memory${
      held ? ` (${int(held)} now)` : ''
    } until it is, and are lost if the device restarts first.</p>${btn}</div>`;
  } else {
    const d = clockDiff(s, dt);
    if (Math.abs(d) >= CLOCK_WARN_S)
      html = `<div class="banner">${icon('info')}<p>The device clock is ${duration(Math.abs(d))} ${
        d > 0 ? 'ahead of' : 'behind'
      } this browser’s. Point times come from the device clock.</p>${btn}</div>`;
  }
  setHtml('ov-clock', html);
}

// CO2 calibration session: the node is away from its place, so its points are not recorded.
function renderCal(s) {
  const c = s.sens?.scd;
  setHtml(
    'ov-cal',
    c?.session_s != null
      ? `<div class="banner warn">${icon('target')}<p><b>CO₂ calibration session running:</b> points are discarded, not uploaded or cached (${int(
          c.session_dropped
        )} so far). End it on the calibration page once the node is back in place.</p><a class="btn" href="#calibration">Open calibration</a></div>`
      : ''
  );
}

function render(st) {
  const s = st.status;
  if (!s) return;
  const dt = sinceStatus();
  remember(s.point);
  renderCal(s);
  renderClock(s, dt);
  renderCo2(dt);
  renderPm(dt, s);
  renderIaq(dt);
  renderTiles(s);
  renderCycle(s, dt);
  renderTables(dt);
}

export default {
  id: 'overview',
  title: 'Overview',
  icon: 'gauge',
  mount(root) {
    root.innerHTML = `
<div id="ov-cal"></div>
<div id="ov-clock"></div>
<div class="hero3">
  <section class="aqi" id="ov-co2" aria-label="CO2"></section>
  <section class="aqi" id="ov-pm25" aria-label="Particulate matter"></section>
  <section class="aqi" id="ov-iaq" aria-label="Air quality index"></section>
</div>
<div class="tiles tiles3" id="ov-tiles"></div>
<section class="card" style="margin-top:14px">
  <h2>Measurement</h2>
  <div class="row">
    <div><p class="big" id="ov-phase">${DASH}</p><p class="note" id="ov-next"></p></div>
    <button class="btn primary" id="ov-measure" type="button">${icon('play')}Measure now</button>
  </div>
  <ol class="steps steps4" id="ov-steps" aria-label="Measurement steps"></ol>
  <p class="note" id="ov-policy"></p>
</section>
<div class="grid" style="margin-top:14px">
  <section class="card"><h2>Particulate matter · µg/m³</h2><div id="ov-pm"></div></section>
  <section class="card"><h2>Particle counts · per cm³</h2><div id="ov-cnt"></div></section>
  <section class="card"><h2>More readings</h2><div id="ov-more"></div></section>
</div>`;
    root.querySelector('#ov-measure').addEventListener('click', measure);
    root.querySelector('#ov-clock').addEventListener('click', (e) => e.target.closest('[data-clock]') && setClockFromBrowser());
  },
  update: render,
  tick: render,
};
