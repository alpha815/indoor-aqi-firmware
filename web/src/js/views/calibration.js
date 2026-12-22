// CO2 calibration: guided forced recalibration (FRC) of the SCD41 in fresh air.
//
// Flow: instructions -> "Start" (the device starts a session and forgets older readings, so
// steadiness is judged on the fresh air only) -> progress: at least cal_min_run_s of measuring
// and steady readings (spread within stable_ppm over stable_window_s) -> "Calibrate" -> result
// -> "Done" once the node is back in place, which ends the session.
// While the session runs the device discards its points (not room air): never uploaded or cached.
// Polls GET /api/co2 every 2 s while the page is open.

import { getJson, post } from '../api.js';
import { badge, confirmDialog, esc, icon, setHtml, toast } from '../dom.js';
import { DASH, ago, clock, duration, num } from '../format.js';
import { co2Band } from '../aqi.js';
import { state } from '../store.js';
import { cfgValue } from './common.js';

const POLL_MS = 2000;
const REF_MIN = 400;
const REF_MAX = 2000;

let timer = null;
let data = null; // last GET /api/co2
let fetchedAt = 0;
let failed = false;
let refPpm = null; // reference value typed on this page
let requested = null; // { ppm, at }: calibration sent, waiting for the result
let result = null; // { ok, text }: shown until "Done"
let busy = false;

const since = () => (fetchedAt ? (Date.now() - fetchedAt) / 1000 : 0);
const mmss = (s) => {
  s = Math.max(0, Math.floor(s));
  return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;
};

async function load() {
  try {
    data = await getJson('/api/co2');
    fetchedAt = Date.now();
    failed = false;
    checkResult();
  } catch {
    failed = true;
  }
  render();
}

const okResult = (f) => ({
  ok: true,
  text: `Calibrated to ${f.ref} ppm. The sensor’s correction is ${f.corr >= 0 ? '+' : ''}${f.corr} ppm${
    f.ts ? ` (${clock(f.ts, true)})` : ''
  }. It is stored in the sensor and kept across restarts.`,
});

const dropped = (x) => `${x.session_dropped} point${x.session_dropped === 1 ? '' : 's'}`;

// The device reports the outcome in frc.result once the queued calibration has run.
function checkResult() {
  if (!requested) return;
  const f = data.scd.frc || {};
  if (f.result === 'queued' || (f.result === '' && Date.now() - requested.at < 10000)) return;
  if (f.result === 'ok') result = okResult(f);
  else if (f.result === 'failed')
    result = { ok: false, text: 'The sensor refused the calibration (it reports that it was not measuring). Try again in a few minutes.' };
  else if (f.result === 'not-ready')
    result = { ok: false, text: 'The sensor has not been measuring for 3 minutes yet. Wait a little and try again.' };
  else result = { ok: false, text: 'The calibration command failed on the sensor bus. Check the Sensors page and try again.' };
  requested = null;
}

// ---------------- pieces ----------------

function progress(x) {
  const minS = Math.max(x.cal_min_run_s, x.stable_window_s);
  const sess = x.session_s + since();
  const settled = Math.min(1, sess / minS);
  const steadyKnown = x.spread != null;
  const steady = x.stable && settled >= 1;
  const ready = steady && x.cal_ready;

  const steps = [
    {
      label: 'Settling in fresh air',
      w: settled,
      cls: settled >= 1 ? 'done' : 'cur',
      text: settled >= 1 ? `${mmss(sess)} done` : `${mmss(sess)} of ${mmss(minS)}`,
    },
    {
      label: 'Steady readings',
      w: x.stable ? 1 : steadyKnown ? Math.min(0.95, x.stable_ppm / Math.max(1, x.spread)) : 0.04,
      cls: steady ? 'done' : settled >= 1 ? 'cur' : '',
      text: !steadyKnown
        ? 'collecting readings'
        : x.stable
          ? `within ${x.spread} ppm`
          : `spread ${x.spread} ppm, needs ${x.stable_ppm} or less`,
    },
    { label: 'Ready to calibrate', w: ready ? 1 : 0, cls: ready ? 'done' : '', text: ready ? 'press Calibrate' : '' },
  ];
  const pct = ready ? 100 : Math.round(Math.min(99, settled * 70 + (x.stable ? 30 : steps[1].w * 25)));
  return { steps, pct, ready, settled, steady };
}

function chart(hist, x) {
  if (!hist.length) return '<p class="note">No readings yet. The first one arrives within 30 s.</p>';
  const W = 600;
  const H = 180;
  const L = 44;
  const R = 8;
  const T = 10;
  const B = 24;
  const span = Math.max(300, hist[0][0] + since()); // seconds shown, at least 5 min
  const vals = hist.map((h) => h[1]);
  let lo = Math.min(...vals);
  let hi = Math.max(...vals);
  const pad = Math.max(10, (hi - lo) * 0.15);
  lo = Math.floor((lo - pad) / 10) * 10;
  hi = Math.ceil((hi + pad) / 10) * 10;
  const px = (age) => L + (W - L - R) * (1 - (age + since()) / span);
  const py = (v) => T + (H - T - B) * (1 - (v - lo) / (hi - lo));
  const pts = hist.map(([a, v]) => `${px(a).toFixed(1)},${py(v).toFixed(1)}`);
  const winX = px(x.stable_window_s - since());
  const last = hist[hist.length - 1];
  return `<svg class="chart" viewBox="0 0 ${W} ${H}" role="img" aria-label="CO₂ readings of the last ${Math.round(span / 60)} minutes, from ${lo} to ${hi} ppm">
<rect class="win" x="${winX.toFixed(1)}" y="${T}" width="${(W - R - winX).toFixed(1)}" height="${H - T - B}"/>
<line class="ax" x1="${L}" y1="${T}" x2="${L}" y2="${H - B}"/><line class="ax" x1="${L}" y1="${H - B}" x2="${W - R}" y2="${H - B}"/>
<text x="${L - 6}" y="${T + 10}" text-anchor="end">${hi}</text><text x="${L - 6}" y="${H - B}" text-anchor="end">${lo}</text>
<text x="${L}" y="${H - 6}">−${Math.round(span / 60)} min</text><text x="${W - R}" y="${H - 6}" text-anchor="end">now</text>
<text x="${((winX + W - R) / 2).toFixed(1)}" y="${T + 12}" text-anchor="middle" class="wl">steadiness window</text>
<polyline points="${pts.join(' ')}"/>
${hist.map(([a, v]) => `<circle cx="${px(a).toFixed(1)}" cy="${py(v).toFixed(1)}" r="${a === last[0] ? 4 : 2.5}"/>`).join('')}
</svg>`;
}

function live(x) {
  const b = co2Band(x.co2);
  const every = x.mode === 'low-power' ? 30 : 5;
  const age = x.age_s != null ? x.age_s + since() : null;
  return `<div class="cal-live">
<div class="cal-co2"><span class="k">CO₂ now</span><span class="v">${x.co2 != null ? x.co2 : DASH}<small>ppm</small></span>${
    b ? `<span class="sw" style="--c:${b.color}"></span>` : ''
  }</div>
<dl class="kv">
<dt>Temperature</dt><dd>${num(x.t, 1)} °C</dd>
<dt>Humidity</dt><dd>${num(x.rh, 1)} %</dd>
<dt>Pressure</dt><dd>${x.pressure != null ? `${num(x.pressure, 1)} hPa` : 'altitude setting'}</dd>
<dt>Latest reading</dt><dd>${age != null ? ago(age) : DASH}</dd>
<dt>Readings</dt><dd>every ${every} s (${x.mode === 'low-power' ? 'low-power' : 'periodic'} mode)</dd>
<dt>Sensor measuring for</dt><dd>${duration(x.run_s + since())}</dd>
</dl></div>`;
}

function lastCal(x) {
  const f = x.frc || {};
  return f.ts
    ? `Last calibration: ${clock(f.ts, true)}, ${f.corr >= 0 ? '+' : ''}${f.corr} ppm to ${f.ref} ppm.`
    : 'This sensor has not been calibrated on this device yet (factory calibration only).';
}

function refField(x) {
  const v = refPpm ?? x.ref_ppm ?? cfgValue(state.config, 'co2_ref_ppm') ?? 420;
  return `<div class="field"><label for="cal-ref">Reference CO₂ of the fresh air</label><div class="inp"><input type="number" id="cal-ref" min="${REF_MIN}" max="${REF_MAX}" step="1" value="${esc(
    v
  )}" inputmode="numeric" aria-describedby="cal-ref-h"><span>ppm</span></div><div class="hint" id="cal-ref-h">Outdoor air away from traffic and people is about 420–430 ppm. Use the value of a reference instrument if you calibrate next to one.</div></div>`;
}

function readRef() {
  const el = document.getElementById('cal-ref');
  const v = Number(el?.value);
  if (!el || !Number.isInteger(v) || v < REF_MIN || v > REF_MAX) {
    toast(`Reference must be a whole number from ${REF_MIN} to ${REF_MAX} ppm`);
    el?.focus();
    return null;
  }
  return v;
}

// ---------------- render ----------------

let shownMode = null; // page skeleton currently in place

// Regions: cal-asc (ASC warning), cal-a / cal-b (live, refreshed every tick) and cal-ctl (reference
// field and buttons: not rebuilt while the field has focus, so typing is not interrupted).
function skeleton(mode) {
  if (mode === shownMode) return;
  shownMode = mode;
  setHtml('cal', '<div id="cal-asc"></div><div id="cal-a"></div><div id="cal-ctl"></div><div id="cal-b"></div>');
}

function setCtl(html) {
  if (document.activeElement?.id !== 'cal-ref') setHtml('cal-ctl', html);
}

function render() {
  const root = document.getElementById('cal');
  if (!root) return;
  if (!data) {
    shownMode = null;
    setHtml('cal', failed ? '<p class="note err">Could not read the CO₂ sensor state. Retrying…</p>' : '<p class="note">Loading…</p>');
    return;
  }
  const x = data.scd;
  if (!x.present) {
    shownMode = null;
    setHtml('cal', `<div class="banner err">${icon('err')}<p>The CO₂ sensor was not detected, so it can’t be calibrated. See the <a href="#sensors">Sensors</a> page.</p></div>`);
    return;
  }
  // Calibrated in this session (frc.result is cleared when a session starts), e.g. page reloaded.
  if (!result && !requested && x.session_s != null && x.frc?.result === 'ok') result = okResult(x.frc);
  const mode = result ? 'result' : x.session_s == null ? 'intro' : 'session';
  skeleton(mode);
  setHtml(
    'cal-asc',
    x.asc
      ? `<div class="banner warn">${icon('warn')}<p><b>Automatic self-calibration (ASC) is on.</b> A manual calibration still works, but ASC keeps adjusting the sensor afterwards, assuming it sees outdoor-level air (about 420 ppm) at least once a week. In a bedroom that rarely happens, so readings tend to drift low. Turn ASC off in <a href="#settings">Settings</a> to keep a manual calibration as it is.</p></div>`
      : ''
  );

  if (mode === 'result') {
    setHtml(
      'cal-a',
      `<section class="card"><h2>Result</h2><div class="banner ${result.ok ? 'ok' : 'err'}">${icon(result.ok ? 'ok' : 'err')}<p>${esc(result.text)}</p></div>${
        result.ok && x.session_s != null
          ? `<p class="note" style="margin-top:10px"><b>Put the node back in its place, then press Done.</b> Until then its points are discarded (${dropped(
              x
            )} so far), and the session ends by itself an hour after it started.</p>`
          : ''
      }<div class="actions">${
        result.ok
          ? `<button class="btn primary" type="button" data-act="done">${icon('ok')}${x.session_s != null ? 'Done, the node is back in place' : 'Done'}</button>`
          : `${x.session_s != null ? '<button class="btn primary" type="button" data-act="back">Back to the measurement</button>' : ''}<button class="btn" type="button" data-act="${
              x.session_s != null ? 'cancel' : 'done'
            }">${x.session_s != null ? 'End session' : 'Done'}</button>`
      }</div></section>`
    );
    return;
  }

  if (mode === 'intro') {
    setHtml(
      'cal-a',
      `<section class="card"><h2>How it works</h2>
<ol class="cal-how">
<li><b>Start</b> below, before you move the node, and keep this page open. From then on the device discards its points (they would record the calibration spot, not the room): nothing is uploaded or cached until the session ends.</li>
<li><b>Take the node to fresh air</b>: outdoors, or at a wide-open window with a steady breeze. Keep it away from people (breath), cars, chimneys and plants, and out of direct sun. It can run on its battery; it must still reach your Wi-Fi.</li>
<li><b>Wait</b> at least 3 minutes, until the readings stay steady (within ${x.stable_ppm} ppm for ${x.stable_window_s % 60 ? duration(x.stable_window_s) : `${x.stable_window_s / 60} minutes`}). 5–10 minutes is better.</li>
<li><b>Calibrate</b>: the sensor is corrected so that the current air reads the reference value.</li>
<li><b>Put the node back</b> in its place and press <b>Done</b>: points are recorded again.</li>
</ol>
<p class="note">Repeat at installation and then every 6–12 months, or when readings look wrong (for example, a well-aired room reads clearly below 400 ppm).</p>
</section>`
    );
    setCtl(
      `<section class="card" style="margin-top:14px"><h2>Start</h2>${refField(data)}
<div class="actions"><button class="btn primary" type="button" data-act="start">${icon('play')}Start calibration</button></div>
<p class="note" style="margin-top:10px">${esc(lastCal(x))}</p></section>`
    );
    setHtml('cal-b', '');
    return;
  }

  const pg = progress(x);
  const pending = !!requested;
  const status = pending
    ? 'Calibrating…'
    : pg.ready
      ? 'Readings are steady: ready to calibrate'
      : !x.cal_ready
        ? `The sensor needs ${mmss(Math.max(0, x.cal_min_run_s - x.run_s - since()))} more of measuring`
        : pg.settled < 1
          ? `Settling: ${mmss(Math.max(x.cal_min_run_s, x.stable_window_s) - x.session_s - since())} left`
          : 'Waiting for steady readings';
  setHtml(
    'cal-a',
    `<section class="card">
<div class="row"><div><p class="big${pg.ready && !pending ? ' ok-t' : ''}">${esc(status)}</p><p class="note">Session running for ${duration(
      x.session_s + since()
    )}. Points are discarded meanwhile (${dropped(x)} so far). It ends with Done or End session, or by itself after an hour.</p></div>
<div class="cal-pct" aria-hidden="true">${pg.pct}%</div></div>
<div class="meter cal-meter${pg.ready ? ' ok' : ''}" role="progressbar" aria-label="Calibration readiness" aria-valuemin="0" aria-valuemax="100" aria-valuenow="${pg.pct}"><i><b style="width:${pg.pct}%"></b></i></div>
<ol class="steps steps3">${pg.steps
      .map(
        (st) =>
          `<li class="${st.cls}"${st.cls === 'cur' ? ' aria-current="step"' : ''}><i><b style="width:${(st.cls === 'done' ? 100 : Math.max(st.cls === 'cur' ? 4 : 0, st.w * 100)).toFixed(0)}%"></b></i>${esc(
            st.label
          )}<br><span class="note">${esc(st.text)}</span></li>`
      )
      .join('')}</ol>
</section>
<div class="grid" style="margin-top:14px">
<section class="card"><h2>Live readings</h2>${live(x)}</section>
<section class="card cal-chart"><h2>CO₂ over time</h2>${chart(data.hist, x)}
<p class="note" style="margin-top:6px">${
      x.spread != null ? `Spread in the window: ${x.spread} ppm ${x.stable ? badge('ok', 'steady') : badge('warn', 'not steady')}` : 'Collecting readings for the steadiness check…'
    }</p></section>
</div>`
  );
  setCtl(
    `<section class="card" style="margin-top:14px"><h2>Calibrate</h2>${refField(data)}
<div class="actions"><button class="btn primary" type="button" data-act="cal"${pending || !x.cal_ready ? ' disabled' : ''}>${icon('target')}Calibrate now</button>
<button class="btn" type="button" data-act="cancel"${pending ? ' disabled' : ''}>End session</button></div>
<p class="note" style="margin-top:10px">${esc(lastCal(x))}</p></section>`
  );
  setHtml('cal-b', '');
}

// ---------------- actions ----------------

async function start() {
  const ppm = readRef();
  if (ppm == null || busy) return;
  refPpm = ppm;
  busy = true;
  try {
    await post('/api/co2/session', { start: '1' });
    toast('Calibration session started');
  } catch (e) {
    toast(`Could not start: ${e.message}`);
  }
  busy = false;
  load();
}

// Ends the session: points are recorded again from now on.
async function end() {
  try {
    await post('/api/co2/session', { start: '0' });
    result = null;
    if (data) data.scd.session_s = null; // until the next poll: don't show the result again
    toast('Session ended: points are recorded again');
  } catch (e) {
    toast(`Could not end the session: ${e.message}`);
  }
  load();
}

async function cancel() {
  const ok = await confirmDialog(
    'End the calibration session without calibrating? Points are recorded again from now on, so bring the node back to its place first.',
    'End session'
  );
  if (ok) end();
}

async function calibrate() {
  const ppm = readRef();
  if (ppm == null || busy) return;
  refPpm = ppm;
  const x = data.scd;
  const pg = progress(x);
  if (!pg.steady) {
    const why = pg.settled < 1 ? 'it has not been in the fresh air for 3 minutes yet' : 'the readings are not steady yet';
    const ok = await confirmDialog(
      `Calibrate anyway? The device recommends waiting: ${why}. A calibration in air that is still changing sets the sensor wrong by that much.`,
      'Calibrate anyway',
      true
    );
    if (!ok) return;
  } else if (!(await confirmDialog(`Calibrate the CO₂ sensor so that the current air reads ${ppm} ppm?`, 'Calibrate'))) return;
  busy = true;
  try {
    await post('/api/co2/calibrate', { ppm: String(ppm) });
    requested = { ppm, at: Date.now() };
  } catch (e) {
    toast(`Not calibrated: ${e.message}`);
  }
  busy = false;
  load();
}

function onClick(e) {
  const b = e.target.closest('[data-act]');
  if (!b) return;
  switch (b.dataset.act) {
    case 'start':
      return start();
    case 'cancel':
      return cancel();
    case 'cal':
      return calibrate();
    case 'done':
      if (data?.scd.session_s != null) return end();
      result = null;
      return render();
    case 'back':
      result = null;
      return render();
  }
}

export default {
  id: 'calibration',
  title: 'CO₂ calibration',
  icon: 'target',
  mount(root) {
    shownMode = null;
    root.innerHTML = '<div id="cal"></div>';
    const el = root.querySelector('#cal'); // fresh element per mount: listeners don't pile up on the shared root
    el.addEventListener('click', onClick);
    el.addEventListener('input', (e) => {
      if (e.target.id === 'cal-ref') refPpm = e.target.value === '' ? null : Number(e.target.value);
    });
    load();
    timer = setInterval(load, POLL_MS);
  },
  unmount() {
    clearInterval(timer);
    timer = null;
    shownMode = null;
  },
  tick: render,
};
