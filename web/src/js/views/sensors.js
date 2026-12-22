// Sensors: state of the sensor power rail, SPS30, SCD41 and BME680 (BSEC), with their actions.

import { post } from '../api.js';
import { badge, esc, icon, kv, setHtml, toast } from '../dom.js';
import { DASH, ago, clock, duration, int, num } from '../format.js';
import { IAQ_ACC } from '../aqi.js';
import { sinceStatus, state } from '../store.js';
import { refreshConfig } from '../live.js';
import { action } from './common.js';

// SPS30 device status register bits
const SPS_FAN_SPEED = 1 << 21;
const SPS_LASER = 1 << 5;
const SPS_FAN = 1 << 4;

function head(title, b) {
  return `<div class="hd"><h2>${title}</h2>${b}</div>`;
}

function spsStatus(st) {
  if (st == null) return 'not available (firmware below 2.2)';
  const bits = [];
  if (st & SPS_FAN_SPEED) bits.push('fan speed out of range');
  if (st & SPS_LASER) bits.push('laser error');
  if (st & SPS_FAN) bits.push('fan error');
  return `0x${st.toString(16).padStart(8, '0')}${bits.length ? `: ${bits.join(', ')}` : ', all good'}`;
}

function renderPower(s, dt) {
  const p = s.sens.power;
  setHtml(
    'se-pwr',
    head(
      'Sensor power',
      p.settling ? badge('info', 'Settling') : p.on ? badge('ok', 'On') : badge('err', 'Off')
    ) +
      kv([
        ['Power cycles since boot', int(p.cycles)],
        p.cycles ? ['Last power cycle', `${p.reason}, ${ago(p.age_s + dt)}`] : null,
        ['Battery', s.bat.v == null ? DASH : `${num(s.bat.v, 2)} V (${s.bat.pct} %)`],
      ])
  );
}

function renderSps(s, dt) {
  const x = s.sens.sps;
  let b;
  if (!x.present) b = s.sens.power.settling ? badge('info', 'Starting') : badge('err', 'Not found');
  else if (x.cleaning) b = badge('info', 'Fan cleaning');
  else if (x.on) b = badge('info', `Measuring ${duration(x.on_s + dt)}`);
  else b = badge('ok', 'Sleeping');
  const st = x.status;
  const bad = st != null && st & (SPS_FAN | SPS_LASER);
  setHtml(
    'se-sps',
    head('SPS30 particle sensor', b) +
      (bad ? `<div class="banner err">${icon('err')}<p>The sensor reports a ${st & SPS_FAN ? 'fan' : 'laser'} error. PM readings are discarded until it clears.</p></div>` : '') +
      kv([
        x.present ? ['Serial number', x.serial] : null,
        x.present ? ['Firmware', x.fw] : null,
        x.present ? ['Status register', spsStatus(st)] : null,
        x.present ? ['Readings since boot', int(x.readings)] : null,
        x.present ? ['Last fan cleaning', x.last_clean ? clock(x.last_clean, true) : 'not recorded yet'] : null,
        x.clean_pending ? ['Fan cleaning', 'requested: runs at the next PM measurement'] : null,
        ['I²C errors', int(x.errors)],
      ])
  );
  document.getElementById('se-clean').disabled = !x.present || x.cleaning || x.clean_pending;
}

function renderScd(s, dt) {
  const x = s.sens.scd;
  let b;
  if (!x.present) b = badge('err', 'Not found');
  else if (!x.running) b = badge('warn', 'Stopped');
  else b = badge('ok', x.mode === 'low-power' ? 'Low-power, every 30 s' : 'Periodic, every 5 s');
  const f = x.frc || {};
  setHtml(
    'se-scd',
    head('SCD41 CO₂ sensor', b) +
      kv([
        x.present ? ['Serial number', x.serial] : null,
        x.present && x.co2 != null ? ['Latest reading', `${x.co2} ppm, ${num(x.t, 1)} °C, ${num(x.rh, 1)} % (${ago(x.age_s + dt)})`] : null,
        x.present && x.co2 == null ? ['Latest reading', 'none yet'] : null,
        x.present ? ['Measuring for', duration(x.run_s + dt)] : null,
        x.present ? ['Pressure compensation', x.pressure != null ? `${num(x.pressure, 1)} hPa (from the BME680)` : 'altitude setting'] : null,
        x.present ? ['Calibration', x.asc ? 'automatic (ASC on)' : 'manual (ASC off)'] : null,
        x.present ? ['Last manual calibration', f.ts ? `${clock(f.ts, true)}, ${f.corr >= 0 ? '+' : ''}${f.corr} ppm to ${f.ref} ppm` : 'never'] : null,
        ['Restarts (found idle)', int(x.restarts)],
        ['I²C errors', int(x.errors)],
      ])
  );
}

function renderBme(s, dt) {
  const x = s.sens.bme;
  let b;
  if (!x.present) b = badge('err', 'Not found');
  else if (x.age_s == null) b = badge('info', 'Starting');
  else b = badge(x.iaq_acc >= 2 ? 'ok' : 'info', `IAQ ${IAQ_ACC[x.iaq_acc]}`);
  setHtml(
    'se-bme',
    head('BME680 gas / environment sensor', b) +
      kv([
        x.present ? ['I²C address', x.addr] : null,
        x.present ? ['BSEC', `${x.bsec}, ${x.mode === 'ULP' ? 'ultra-low power (every 5 min)' : 'low power (every 3 s)'}`] : null,
        x.present && x.age_s != null ? ['Latest output', ago(x.age_s + dt)] : null,
        x.present && x.t != null ? ['Temperature / humidity', `${num(x.t, 1)} °C, ${num(x.rh, 0)} % (offset applied)`] : null,
        x.present ? ['Calibration accuracy', x.iaq_acc != null ? `${x.iaq_acc} of 3` : DASH] : null,
        x.present ? ['Stabilisation / run-in', `${x.stab ? 'done' : 'running'} / ${x.run_in ? 'done' : 'running'}`] : null,
        x.present ? ['Calibration state', `${x.restored ? 'restored at boot' : 'new since boot'}${x.saved_age_s != null ? `, saved ${ago(x.saved_age_s + dt)}` : ''}`] : null,
        x.present ? ['BSEC timing warnings', int(x.warnings)] : null,
        ['I²C errors', int(x.errors)],
      ])
  );
}

// Temperature offset: subtracted from the BME680 temperature (BSEC corrects the humidity with
// it). Saved as the t_offset setting, applied at once. The SCD41 reading gives a suggestion.
function suggestOffset(s) {
  const b = s.sens.bme;
  const c = s.sens.scd;
  if (!b.present || b.t == null || b.t_offset == null || !c.present || c.t == null || c.age_s == null || c.age_s > 120) return null;
  const v = Math.round((b.t_offset + b.t - c.t) * 10) / 10;
  return Math.max(-10, Math.min(10, v));
}

function renderOffset(s) {
  const box = document.getElementById('se-toff');
  if (!box) return;
  const b = s.sens.bme;
  if (!b.present || b.t_offset == null) {
    box.innerHTML = '';
    box.dataset.sig = '';
    return;
  }
  const sug = suggestOffset(s);
  const sig = JSON.stringify([b.t_offset, sug]);
  if (box.dataset.sig === sig || box.contains(document.activeElement)) return; // not under the user's typing
  box.dataset.sig = sig;
  const c = s.sens.scd;
  const cmp =
    sug == null
      ? 'No recent SCD41 reading to compare with.'
      : `Now the BME680 reads ${num(b.t, 1)} °C and the SCD41 ${num(c.t, 1)} °C: an offset of ${num(sug, 1)} °C makes them agree.`;
  box.innerHTML = `<form id="se-toff-f" novalidate>
  <div class="field"><label for="se-toff-v">Temperature offset</label><div class="inp"><input type="number" id="se-toff-v" value="${esc(
    num(b.t_offset, 1)
  )}" min="-10" max="10" step="0.1" inputmode="decimal" aria-describedby="se-toff-h se-toff-m"><span>°C</span></div>
  <div class="hint" id="se-toff-h">How much the BME680 reads too warm (heat from the gas heater, the board and the enclosure); subtracted from its temperature, and the humidity is corrected with it. −10 to 10 °C.</div><div class="msg err" id="se-toff-m"></div></div>
  <p class="note">${esc(cmp)} The SCD41 warms itself as well, so it is a guide; a thermometer next to the node is the better reference.</p>
  <div class="actions"><button class="btn primary" type="submit">${icon('save')}Save offset</button>${
    sug != null && sug !== b.t_offset ? `<button class="btn" type="button" data-sug="${sug}">Use ${esc(num(sug, 1))} °C</button>` : ''
  }</div>
</form>`;
}

async function saveOffset(e) {
  e.preventDefault();
  const inp = document.getElementById('se-toff-v');
  const m = document.getElementById('se-toff-m');
  const v = Number(inp.value);
  if (inp.value.trim() === '' || !Number.isFinite(v) || v < -10 || v > 10) {
    m.textContent = 'Enter a value from −10 to 10 °C';
    inp.setAttribute('aria-invalid', 'true');
    inp.focus();
    return;
  }
  m.textContent = '';
  inp.removeAttribute('aria-invalid');
  try {
    await post('/api/config', { t_offset: String(Math.round(v * 100) / 100) });
    inp.blur();
    document.getElementById('se-toff').dataset.sig = '';
    toast('Temperature offset saved: applied from the next reading');
    refreshConfig();
  } catch (err) {
    toast(`Not saved: ${err.body?.errors?.t_offset || err.message}`);
  }
}

function render(st) {
  const s = st.status;
  if (!s) return;
  const dt = sinceStatus();
  renderPower(s, dt);
  renderSps(s, dt);
  renderScd(s, dt);
  renderBme(s, dt);
  renderOffset(s);
}

export default {
  id: 'sensors',
  title: 'Sensors',
  icon: 'sensor',
  mount(root) {
    root.innerHTML = `
<div class="grid">
  <section class="card"><div id="se-scd"></div>
    <div class="actions"><a class="btn primary" href="#calibration">${icon('target')}Calibrate CO₂ sensor</a></div>
  </section>
  <section class="card"><div id="se-sps"></div>
    <div class="actions"><button class="btn" id="se-clean" type="button">${icon('fan')}Clean fan now</button></div>
    <p class="note" style="margin-top:8px">Blows the fan at full speed for about 10 s to clear dust. Runs by itself every few days (Settings).</p>
  </section>
  <section class="card"><div id="se-bme"></div>
    <div id="se-toff" class="toff"></div>
    <div class="actions"><button class="btn danger" id="se-bsec" type="button">${icon('trash')}Reset IAQ calibration</button></div>
    <p class="note" style="margin-top:8px">Deletes the saved gas sensor calibration. IAQ starts over at the next restart and takes days to settle again.</p>
  </section>
  <section class="card"><div id="se-pwr"></div>
    <div class="actions"><button class="btn danger" id="se-cycle" type="button">${icon('power')}Power-cycle sensors</button></div>
  </section>
</div>`;
    const toff = root.querySelector('#se-toff');
    toff.addEventListener('submit', saveOffset);
    toff.addEventListener('click', (e) => {
      const b = e.target.closest('[data-sug]');
      if (!b) return;
      const inp = document.getElementById('se-toff-v');
      inp.value = b.dataset.sug;
      inp.focus();
    });
    root.querySelector('#se-clean').addEventListener('click', () => action('/api/sps/clean', 'Fan cleaning requested'));
    root.querySelector('#se-bsec').addEventListener('click', () =>
      action(
        '/api/bsec/reset',
        'IAQ calibration deleted: starts over at the next restart',
        'Delete the saved IAQ calibration of the gas sensor? It starts over at the next restart and needs several days to reach full accuracy again.',
        'Delete'
      )
    );
    root.querySelector('#se-cycle').addEventListener('click', () =>
      action(
        '/api/sensors/power-cycle',
        'Sensors power-cycled',
        'Switch the sensors off and on again? A PM measurement in progress is lost; CO₂ readings pause for about 30 s.',
        'Power-cycle'
      )
    );
  },
  update: render,
  tick: render,
};
