// Simulated device API for UI work without hardware. Mirrors the firmware's routes and JSON.
//
// Scenarios (dev.mjs --mock=<name>): ok (default), offline (InfluxDB unreachable, cache grows),
// stuffy (closed bedroom: CO2 climbs past 1500 ppm, IAQ poor), setup (no Wi-Fi set: hotspot only,
// clock not set: points are held in memory until the clock is set from the browser).
// Wi-Fi: scans list a fixed set of networks; joining works with the password "password123"
// (or none for open networks).
// The measurement cycle runs on the real clock: a point every interval (CO2, BME680), PM every
// pm_period_m minutes with wake-up, warm-up and sampling before the slot. The SCD41 reads every
// 30 s (low power) or 5 s; during a calibration session the air turns "fresh" (about 425 ppm) and its points are discarded.
// Firmware upload and restart drop the connection for a few seconds, then the "new" firmware
// runs on trial for 30 s.

const KEYS = [
  ['wifi_ssid', 'str', 32, 'home-iot'],
  ['wifi_pass', 'str', 64, 'secret', true],
  ['ifx_url', 'str', 95, 'http://192.168.1.20:8086'],
  ['ifx_org', 'str', 47, 'home'],
  ['ifx_bucket', 'str', 47, 'env_sensors'],
  ['ifx_token', 'str', 127, 'token', true],
  ['ntp_server', 'str', 63, 'pool.ntp.org'],
  ['loc', 'str', 31, 'indoor'],
  ['ap_pass', 'str', 63, 'iaq-setup', true],
  ['ap_fallback_s', 'int', 0, 120, false, 30, 1800, false],
  // numbers: [key, type, 0, default, false, min, max, live] (include/AppDefault.h limits)
  ['interval_s', 'int', 0, 60, false, 60, 300],
  ['pm_period_m', 'int', 0, 2, false, 1, 5],
  ['warmup_s', 'int', 0, 30, false, 0, 120],
  ['frames', 'int', 0, 10, false, 1, 60],
  ['sample_max_s', 'int', 0, 15, false, 3, 120],
  ['rh_flag', 'float', 0, 80, false, 0, 100],
  ['sps_clean_d', 'int', 0, 7, false, 0, 30],
  ['bsec_mode', 'int', 0, 0, false, 0, 1, false],
  ['t_offset', 'float', 0, 6, false, -10, 10],
  ['co2_mode', 'int', 0, 1, false, 0, 1],
  ['co2_asc', 'int', 0, 0, false, 0, 1],
  ['co2_ref_ppm', 'int', 0, 420, false, 400, 2000],
  ['co2_alt_m', 'int', 0, 0, false, 0, 3000],
];
const DEFAULTS = Object.fromEntries(KEYS.map(([k, , , v]) => [k, v]));
const LIVE = KEYS.filter(([, type, , , , , , live]) => type !== 'str' && live !== false).map(([k]) => k); // applied when saved
const PM_MIN_SLEEP_S = 30;
const FRC_MIN_RUN_S = 180;
const STABLE_WINDOW_S = 120;
const STABLE_MIN_N = 4;
const STABLE_PPM = 20;
const CAL_SESSION_MAX_S = 3600;
const POWER_SETTLE_S = 10;
const BME_SELF_HEAT_C = 6.2; // how much warmer than the room the simulated BME680 reads
const AP_LIVE = ['ap_pass', 'ap_fallback_s']; // network settings that apply when saved (hotspot)
const netOnly = (c) => JSON.stringify(Object.fromEntries(Object.entries(c).filter(([k]) => !LIVE.includes(k) && !AP_LIVE.includes(k))));
const APP_SLOT = 1441792;
const NETS = [
  { ssid: 'home-iot', rssi: -52, ch: 11, auth: 'wpa2', ok: true },
  { ssid: 'Garden-Mesh', rssi: -61, ch: 6, auth: 'wpa2/wpa3', ok: true },
  { ssid: 'Workshop', rssi: -66, ch: 1, auth: 'wpa3', ok: true },
  { ssid: 'CoffeeShop Free', rssi: -71, ch: 1, auth: 'open', ok: true },
  { ssid: 'OfficeCorp', rssi: -74, ch: 11, auth: 'enterprise', ok: false },
  { ssid: 'Neighbour-2.4', rssi: -79, ch: 6, auth: 'wpa2', ok: true },
  { ssid: 'OldRouter', rssi: -86, ch: 3, auth: 'wep', ok: false },
];
const MOCK_PASS = 'password123';
const WIFI_RETRY_S = 30;
const WIFI_RETRY_AP_CLIENTS_S = 180;
const MAC6 = '4C7100';
// Setup hotspot name, as the firmware builds it: AQI-<loc>-<MAC6>, loc cut to fit 32 characters.
const apSsid = (loc) => {
  const tag = loc.replace(/[^A-Za-z0-9_-]+/g, '-').replace(/^-+/, '').slice(0, 32 - 4 - 1 - 6).replace(/-+$/, '');
  return tag ? `AQI-${tag}-${MAC6}` : `AQI-${MAC6}`;
};
const AP_CLOSE_DELAY_S = 60;
const JOIN_TIMEOUT_S = 25;
const RECORD_BYTES = 52; // air record with PM (50 B) + length prefix

export function createMock(scenario = 'ok') {
  let active = { ...DEFAULTS, ...(scenario === 'setup' ? { wifi_ssid: '', wifi_pass: '' } : {}) }; // what the "running" firmware uses
  let edited = { ...active }; // saved, applied after restart
  let bootAt = Date.now();
  let boot = 7;
  let downUntil = 0; // restarting: connections are dropped
  let fw = '0.1.0';
  let running = 'app0';
  let slotState = 'undefined';
  let update = 'none';
  let trialEnd = 0;

  const logs = [];
  let logSeq = 0;
  const sse = new Set();

  const sim = {
    phase: 'idle',
    phaseAt: Date.now(),
    cyc: null,
    seq: 0,
    next: 0,
    measureReq: false,
    point: null,
    pmErr: 0,
  };
  // sensors
  const sps = { onAt: 0, cleaning: false, cleanUntil: 0, cleanReq: false, lastClean: 0, readings: 0, frames: 0, errors: 0 };
  const scd = {
    runSince: Date.now(),
    mode: DEFAULTS.co2_mode,
    asc: DEFAULTS.co2_asc,
    nextAt: Date.now() + 5000,
    co2: null,
    t: null,
    rh: null,
    lastAt: 0,
    hist: [], // [ms, ppm]
    avg: [], // readings since the last point
    session: 0, // ms of session start, 0 = none
    dropped: 0, // points discarded during the current / last session
    frcReq: 0,
    frcAt: 0,
    frc: { result: '', ts: 0, corr: 0, ref: 0 },
    restarts: 0,
  };
  const bme = { nextAt: Date.now() + 3000, lastAt: 0, env: null, fresh: false, saved: 0, warnings: 0 };
  const power = { cycles: 0, reason: '', at: 0, settleUntil: Date.now() + POWER_SETTLE_S * 1000 };
  const up = {
    live: 0,
    from_cache: 0,
    to_cache: 0,
    dropped: 0,
    errors: 0,
    last: '',
    status: 0,
    msg: '',
    okAt: 0,
    ms: 0,
    retryAt: 0,
    held: 0,
    records: 0,
    capacity: 1048576,
    dropped_full: 0,
    dropped_corrupt: 0,
  };
  const clk = { valid: scenario !== 'setup', offsetMs: 0, source: scenario === 'setup' ? '' : 'ntp', syncs: scenario === 'setup' ? 0 : 1, last: 0 };
  const wifi = {
    up: !!active.wifi_ssid,
    upAt: Date.now(),
    downAt: Date.now(),
    apOn: !active.wifi_ssid,
    apForced: false,
    scan: { state: 'idle', startAt: 0, doneAt: 0, nets: [] },
    join: { state: 'idle', ssid: '', error: '', reason: 0, startAt: 0, endAt: 0, outcome: null },
  };
  const env = { pm25: 6, t: 21.5, rh: 48, room: scenario === 'stuffy' ? 1500 : 780, co2: scenario === 'stuffy' ? 1450 : 760, iaq: scenario === 'stuffy' ? 160 : 45 };

  const uptime = () => (Date.now() - bootAt) / 1000;
  const epoch = () => (clk.valid ? Math.floor((Date.now() + clk.offsetMs) / 1000) : 0);
  const pmSlot = (slotMs) => {
    const per = (active.pm_period_m * 60) / active.interval_s;
    return per <= 1 || Math.round(slotMs / (active.interval_s * 1000)) % per === 0;
  };
  const cleanDue = () => active.sps_clean_d > 0 && (sps.cleanReq || !sps.lastClean || Date.now() / 1000 - sps.lastClean >= active.sps_clean_d * 86400);
  const lead = (slotMs) =>
    pmSlot(slotMs) ? (active.warmup_s + active.sample_max_s) * 1000 + 1000 + (active.sps_clean_d > 0 && cleanDue() ? 12000 : 0) : 0;
  const nextSlot = (from) => {
    const iv = active.interval_s * 1000;
    let n = Math.ceil(from / iv) * iv;
    if (n - lead(n) < from) n += iv;
    return n;
  };
  sim.next = nextSlot(Date.now() + 2000);

  function log(lvl, tag, msg) {
    const line = `[${uptime().toFixed(3).padStart(9)}] ${lvl} ${tag.padEnd(6)} ${msg}`;
    logs.push([++logSeq, line]);
    if (logs.length > 100) logs.shift();
    broadcast('log', line, logSeq);
  }

  function broadcast(event, data, id) {
    for (const res of sse) res.write(`${id ? `id: ${id}\n` : ''}event: ${event}\ndata: ${data}\n\n`);
  }

  function setPhase(p) {
    sim.phase = p;
    sim.phaseAt = Date.now();
  }

  // ---------------- sensors ----------------

  const rnd = (a) => (Math.random() - 0.5) * 2 * a;

  function scdStable(now) {
    const w = scd.hist.filter(([ms]) => now - ms <= STABLE_WINDOW_S * 1000).map(([, v]) => v);
    if (w.length < STABLE_MIN_N) return { stable: false, spread: null };
    const spread = Math.max(...w) - Math.min(...w);
    return { stable: spread <= STABLE_PPM, spread };
  }

  function sensorsStep(now) {
    // room air: CO2 rises slowly with someone asleep; fresh air during a calibration session
    const target = scd.session ? 425 : env.room;
    env.co2 += (target - env.co2) * (scd.session ? 0.03 : 0.002) + rnd(scd.session ? 0.4 : 1.5);
    if (!scd.session && Math.random() < 0.0005) env.room = scenario === 'stuffy' ? 1300 + Math.random() * 600 : 650 + Math.random() * 350;

    if (now >= scd.nextAt) {
      scd.nextAt = now + (scd.mode ? 30000 : 5000);
      scd.co2 = Math.round(env.co2 + rnd(scd.mode ? 8 : 12));
      scd.t = +(env.t + 0.3 + rnd(0.1)).toFixed(2); // env.t: the room
      scd.rh = +(env.rh - 6 + rnd(0.5)).toFixed(1);
      scd.lastAt = now;
      scd.hist.push([now, scd.co2]);
      if (scd.hist.length > 32) scd.hist.shift();
      scd.avg.push([scd.co2, scd.t, scd.rh]);
      log('D', 'scd41', `${scd.co2} ppm, ${scd.t.toFixed(2)} C, ${scd.rh.toFixed(1)} %`);
    }
    if (scd.frcReq && now >= scd.frcAt) {
      const ppm = scd.frcReq;
      scd.frcReq = 0;
      const corr = Math.round(ppm - (scd.co2 ?? ppm)) + Math.round(rnd(3));
      env.co2 += corr; // the sensor reads the reference from now on
      scd.frc = { result: 'ok', ts: epoch(), corr, ref: ppm }; // the session goes on until it is ended
      scd.hist = [];
      scd.runSince = now;
      log('I', 'scd41', `calibrated to ${ppm} ppm, correction ${corr >= 0 ? '+' : ''}${corr} ppm`);
    }
    if (scd.session && now - scd.session >= CAL_SESSION_MAX_S * 1000) {
      scd.session = 0;
      log('I', 'scd41', `calibration session timed out, ${scd.dropped} point(s) discarded`);
    }

    const bsecEvery = edited.bsec_mode === active.bsec_mode && active.bsec_mode ? 300000 : 3000;
    if (now >= bme.nextAt) {
      bme.nextAt = now + bsecEvery;
      env.t += rnd(0.03);
      env.rh = Math.min(70, Math.max(35, env.rh + rnd(0.2)));
      env.iaq = Math.min(400, Math.max(10, env.iaq + rnd(3) + (env.co2 - 900) / 4000));
      const up = uptime();
      const acc = up < 60 ? 0 : up < 180 ? 1 : up < 300 ? 2 : 3;
      bme.env = {
        t: +(env.t + BME_SELF_HEAT_C - active.t_offset).toFixed(2), // BSEC: raw minus the offset
        rh: +env.rh.toFixed(1),
        p: +(1008.4 + rnd(0.3)).toFixed(1),
        gas: +(120 - env.iaq / 4 + rnd(2)).toFixed(1),
        iaq: acc ? +env.iaq.toFixed(1) : 50,
        siaq: acc ? +(env.iaq * 1.05).toFixed(1) : 50,
        bvoc: acc ? +(0.5 + env.iaq / 120).toFixed(2) : 0.5,
        iaq_acc: acc,
      };
      bme.lastAt = now;
      bme.fresh = true;
      if (acc === 3 && !bme.saved) {
        bme.saved = now;
        log('I', 'bme680', 'BSEC state saved (accuracy 3)');
      }
    }

    if (sps.cleaning && now >= sps.cleanUntil) {
      sps.cleaning = false;
      if (sim.cyc && sim.phase === 'pm-wake') {
        log('D', 'sps30', 'fan cleaning done');
        setPhase('pm-warmup');
      }
    }
  }

  function powerCycle(reason) {
    log('W', 'sens', `power cycle of the sensor rail: ${reason}`);
    power.cycles++;
    power.reason = reason;
    power.at = Date.now();
    power.settleUntil = Date.now() + 1000 + POWER_SETTLE_S * 1000;
    sps.onAt = 0;
    sps.cleaning = false;
    scd.runSince = Date.now() + 1000;
    scd.nextAt = Date.now() + 6000;
    scd.hist = [];
    if (sim.cyc && sim.cyc.pm === 'running') {
      sim.cyc.pm = 'err';
      setPhase('wait-slot');
    }
  }

  // ---------------- measurement cycle ----------------

  function begin(manual) {
    const now = Date.now();
    const slot = manual ? now : sim.next;
    const pm = manual || pmSlot(slot);
    const clean = pm && !manual && active.sps_clean_d > 0 && cleanDue();
    sim.cyc = { seq: ++sim.seq, manual, slot, pm: pm ? 'pending' : 'skip_sched', frames: 0, clean };
    if (!manual) sim.next = nextSlot(sim.next + 1);
    if (pm) log('I', 'cycle', `#${sim.seq} start (${manual ? 'manual' : 'scheduled'}, point in ${((slot - now) / 1000).toFixed(1)} s, PM${clean ? ' + fan cleaning' : ''})`);
    if (!pm) return setPhase('wait-slot');
    pmStart();
  }

  function pmStart() {
    const c = sim.cyc;
    const now = Date.now();
    if (now < power.settleUntil) {
      c.pm = 'power';
      return setPhase('pm-wake');
    }
    if (!sps.onAt) {
      sps.onAt = now;
      log('D', 'sps30', 'measuring');
    }
    c.pm = 'running';
    if (c.clean || sps.cleanReq) {
      c.pm = 'cleaning';
      sps.cleaning = true;
      sps.cleanReq = false;
      sps.cleanUntil = now + 12000;
      sps.lastClean = epoch();
      log('I', 'sps30', 'fan cleaning (12 s)');
      return setPhase('pm-wake');
    }
    setPhase('pm-warmup');
  }

  function drift() {
    env.pm25 = Math.max(0.5, env.pm25 + rnd(1.2));
  }

  function finish() {
    const c = sim.cyc;
    drift();
    const now = Date.now();
    const pm25 = env.pm25;
    const pm =
      c.pm === 'ok'
        ? {
            pm1: +(pm25 * 0.82).toFixed(1),
            pm25: +pm25.toFixed(1),
            pm4: +(pm25 * 1.08).toFixed(1),
            pm10: +(pm25 * 1.12).toFixed(1),
            nc05: +(pm25 * 5.6).toFixed(1),
            nc1: +(pm25 * 6.5).toFixed(1),
            nc25: +(pm25 * 6.6).toFixed(1),
            nc4: +(pm25 * 6.6).toFixed(1),
            nc10: +(pm25 * 6.6).toFixed(1),
            tps: +(0.5 + rnd(0.05)).toFixed(2),
            n: c.frames,
          }
        : null;
    if (c.pm === 'err') sim.pmErr++;
    const co2 = scd.avg.length && now - scd.lastAt <= 40000 ? scd.avg : null;
    const mean = (i) => co2.reduce((a, r) => a + r[i], 0) / co2.length;
    const e = bme.fresh ? bme.env : null;
    bme.fresh = false;
    let dp = null;
    if (e) {
      const g = Math.log(e.rh / 100) + (17.62 * e.t) / (243.12 + e.t);
      dp = +((243.12 * g) / (17.62 - g)).toFixed(1);
    }
    sim.point = {
      seq: c.seq,
      tsMs: c.slot,
      manual: c.manual,
      pm_state: c.pm === 'ok' ? 'ok' : c.pm === 'skip_sched' ? 'skip_sched' : 'err',
      pm,
      co2: co2 ? Math.round(mean(0)) : null,
      t_co2: co2 ? +mean(1).toFixed(2) : null,
      rh_co2: co2 ? +mean(2).toFixed(1) : null,
      ...(co2 ? { co2_n: co2.length } : {}),
      t: e ? e.t : null,
      rh: e ? e.rh : null,
      dp,
      p: e ? e.p : null,
      gas: e ? e.gas : null,
      iaq: e && e.iaq_acc != null ? e.iaq : null,
      siaq: e ? e.siaq : null,
      bvoc: e ? e.bvoc : null,
      iaq_acc: e ? e.iaq_acc : null,
      rh_hi: !!e && e.rh >= active.rh_flag,
      vbat: 4.112,
    };
    scd.avg = [];
    setPhase('idle');
    sim.cyc = null;
    log('I', 'cycle', `#${c.seq} done: co2 ${sim.point.co2 ?? '-'} ppm, pm2.5 ${pm ? pm.pm25 : '-'} ug/m3, t ${e ? e.t : '-'} C`);
    broadcast('point', JSON.stringify(pointJson()));
    if (scd.session) {
      scd.dropped++;
      log('I', 'app', `point #${c.seq} discarded: CO2 calibration session`);
    } else if (!clk.valid) {
      up.held++;
      log('I', 'uplink', `clock not set yet, holding point (${up.held} held)`);
    } else write(1);
  }

  function releasePm(now) {
    const nextPmIn = (() => {
      let n = sim.next;
      for (let i = 0; i < 10 && !pmSlot(n); i++) n += active.interval_s * 1000;
      return n - lead(n) - now;
    })();
    if (nextPmIn < PM_MIN_SLEEP_S * 1000) return; // stays on
    if (sps.onAt) log('D', 'sps30', `asleep (measured ${((now - sps.onAt) / 1000).toFixed(1)} s)`);
    sps.onAt = 0;
  }

  function step() {
    const now = Date.now();
    const inPhase = now - sim.phaseAt;
    const c = sim.cyc;
    sensorsStep(now);
    switch (sim.phase) {
      case 'idle':
        if (sim.newCfg) {
          Object.assign(active, sim.newCfg);
          sim.newCfg = null;
          if (scd.mode !== active.co2_mode || scd.asc !== active.co2_asc) {
            scd.mode = active.co2_mode;
            scd.asc = active.co2_asc;
            scd.runSince = now;
            scd.hist = [];
            scd.nextAt = now + (scd.mode ? 30000 : 5000);
            log('I', 'scd41', `${scd.mode ? 'low-power periodic (30 s)' : 'periodic (5 s)'} measurement, ${scd.asc ? 'automatic (ASC)' : 'manual (ASC off)'} calibration`);
          }
          sim.next = nextSlot(now);
          log('I', 'cycle', 'settings changed');
          log('I', 'cycle', `point every ${active.interval_s}s, PM every ${active.pm_period_m} min (warm-up ${active.warmup_s}s, ${active.frames} readings, max ${active.sample_max_s}s)`);
        }
        if (now >= sim.next - lead(sim.next)) begin(false);
        else if (sim.measureReq) {
          sim.measureReq = false;
          begin(true);
        }
        break;
      case 'pm-wake':
        if (c.pm === 'power') {
          if (!c.manual && now >= c.slot) {
            c.pm = 'err';
            log('W', 'sps30', 'supply not ready by the slot: point without PM');
            setPhase('wait-slot');
          } else if (now >= power.settleUntil) pmStart();
        }
        break;
      case 'pm-warmup':
        if (inPhase >= active.warmup_s * 1000 && now >= c.slot - (active.sample_max_s * 1000 + 1000)) {
          c.pm = 'running';
          setPhase('pm-sample');
        }
        break;
      case 'pm-sample': {
        const f = Math.min(active.frames, Math.floor(inPhase / 1000) - 1);
        if (f > c.frames) {
          c.frames = f;
          sps.readings++;
          log('D', 'sps30', `reading ${f}: pm2.5 ${env.pm25.toFixed(1)} ug/m3`);
        }
        if (c.frames >= active.frames || inPhase >= active.sample_max_s * 1000) {
          c.pm = 'ok';
          releasePm(now);
          setPhase('wait-slot');
        }
        break;
      }
      case 'wait-slot':
        if (now >= c.slot) finish();
        break;
    }

    if (up.records && wifi.up && up.last !== 'retry' && scenario !== 'offline' && now >= up.retryAt) drain();
    wifiStep(now);
    if (update === 'pending' && now >= trialEnd) {
      update = 'confirmed';
      slotState = 'valid';
      log('I', 'update', `firmware ${fw} confirmed`);
    }
  }

  // ---------------- uplink ----------------

  function write(n) {
    const now = Date.now();
    if (!wifi.up) {
      // station down: straight to the cache, no write attempt
      up.to_cache += n;
      up.records += n;
      return;
    }
    if (scenario === 'offline') {
      up.errors++;
      up.to_cache += n;
      up.records += n;
      up.last = 'retry';
      up.status = -1;
      up.msg = 'connect 192.168.1.20:8086 failed';
      up.ms = 4000;
      up.retryAt = now + 20000;
      log('W', 'influx', `write failed: retry, status -1 ${up.msg} (${up.records} cached)`);
      return;
    }
    up.live += n;
    up.last = 'ok';
    up.status = 204;
    up.msg = '';
    up.okAt = now;
    up.ms = 30 + Math.round(Math.random() * 40);
    log('D', 'influx', `write ok in ${up.ms} ms (live ${up.live})`);
  }

  function drain() {
    const n = Math.min(100, up.records);
    up.records -= n;
    up.from_cache += n;
    up.okAt = Date.now();
    up.retryAt = Date.now() + 1500;
    log('D', 'influx', `sent ${n} cached record(s), ${up.records} left`);
  }

  // ---------------- Wi-Fi ----------------

  function wifiStep(now) {
    const sc = wifi.scan;
    if (sc.state === 'running' && now - sc.startAt >= 3000) {
      sc.state = 'done';
      sc.doneAt = now;
      sc.nets = NETS.map((n) => ({ ...n, rssi: n.rssi - Math.round(Math.random() * 4) }));
      log('I', 'net', `scan: ${sc.nets.length} network(s)`);
    }
    const j = wifi.join;
    if (j.state === 'trying' && now - j.startAt >= j.outcome.after) {
      j.endAt = now;
      if (j.outcome.ok) {
        j.state = 'ok';
        active.wifi_ssid = edited.wifi_ssid = j.ssid;
        wifi.up = true;
        wifi.upAt = now;
        log('I', 'net', `joined "${j.ssid}", saved`);
      } else {
        j.state = 'failed';
        j.error = j.outcome.error;
        j.reason = j.outcome.reason;
        wifi.up = !!active.wifi_ssid;
        if (wifi.up) wifi.upAt = now;
        log('W', 'net', `could not join "${j.ssid}": ${j.error} (reason ${j.reason}), back to "${active.wifi_ssid}"`);
      }
    }
    const busy = sc.state === 'running' || j.state === 'trying';
    if (!active.wifi_ssid && !wifi.apOn) wifi.apOn = true;
    if (wifi.up && wifi.apOn && !wifi.apForced && !busy && now - wifi.upAt >= AP_CLOSE_DELAY_S * 1000) {
      wifi.apOn = false;
      log('I', 'net', 'setup hotspot closed');
    }
    if (!wifi.up && active.wifi_ssid && !wifi.apOn && now - wifi.downAt >= active.ap_fallback_s * 1000) wifi.apOn = true;
  }

  function wifiJson() {
    const now = Date.now();
    const j = wifi.join;
    const closeIn = wifi.apOn && !wifi.apForced && wifi.up ? Math.max(1, AP_CLOSE_DELAY_S - Math.floor((now - wifi.upAt) / 1000)) : 0;
    const clients = wifi.apOn && scenario === 'setup' ? 1 : 0;
    return {
      host: 'iaq-4c7100',
      sta: {
        ssid: active.wifi_ssid,
        up: wifi.up,
        ip: wifi.up ? '192.168.1.61' : '',
        rssi: wifi.up ? -55 : 0,
        ch: wifi.up ? 11 : 0,
        down_s: wifi.up ? 0 : Math.floor((now - wifi.downAt) / 1000),
      },
      ap: {
        on: wifi.apOn,
        forced: wifi.apForced,
        ssid: apSsid(active.loc),
        ip: wifi.apOn ? '192.168.4.1' : '',
        clients,
        close_in_s: closeIn,
        fallback_s: active.ap_fallback_s,
        retry_s: clients ? WIFI_RETRY_AP_CLIENTS_S : WIFI_RETRY_S,
        close_delay_s: AP_CLOSE_DELAY_S,
      },
      join: {
        state: j.state,
        ssid: j.ssid,
        error: j.state === 'failed' ? j.error : '',
        reason: j.state === 'idle' ? 0 : j.reason,
        elapsed_s: j.state === 'idle' ? 0 : Math.floor(((j.endAt || now) - j.startAt) / 1000),
        timeout_s: JOIN_TIMEOUT_S,
      },
      scan: { state: wifi.scan.state, age_s: wifi.scan.doneAt ? Math.floor((now - wifi.scan.doneAt) / 1000) : 0, nets: wifi.scan.state === 'idle' ? [] : wifi.scan.nets },
    };
  }

  function wifiJoin(params) {
    const ssid = params.get('ssid') ?? '';
    const pass = params.get('pass') ?? '';
    if (!ssid || ssid.length > 32 || (pass.length > 0 && pass.length < 8) || pass.length > 64)
      return [400, { ok: false, error: 'network name must be 1 to 32 characters, password empty or 8 to 64' }];
    if (wifi.scan.state === 'running' || wifi.join.state === 'trying')
      return [409, { ok: false, error: 'a scan or connection attempt is already running' }];
    const net = NETS.find((n) => n.ssid === ssid);
    let outcome;
    if (!net) outcome = { ok: false, after: 6000, error: 'not_found', reason: 201 };
    else if (!net.ok) outcome = { ok: false, after: 5000, error: 'security', reason: 211 };
    else if (net.auth !== 'open' && pass !== MOCK_PASS) outcome = { ok: false, after: 5000, error: 'auth', reason: 15 };
    else outcome = { ok: true, after: 4000 };
    wifi.join = { state: 'trying', ssid, error: '', reason: 0, startAt: Date.now(), endAt: 0, outcome };
    wifi.up = false;
    wifi.downAt = Date.now();
    log('I', 'web', `join "${ssid}" requested`);
    return [200, { ok: true }];
  }

  // ---------------- JSON ----------------

  function pointJson() {
    const p = sim.point;
    if (!p) return null;
    const { tsMs, ...rest } = p;
    return { ...rest, ts: Math.floor(tsMs / 1000), age_s: Math.floor((Date.now() - tsMs) / 1000) };
  }

  function status() {
    const now = Date.now();
    const c = sim.cyc;
    const inCycle = !!c;
    const nextPm = pmSlot(sim.next);
    const cycle = {
      phase: sim.phase,
      phase_s: +((now - sim.phaseAt) / 1000).toFixed(1),
      next_s: +((sim.next - now) / 1000).toFixed(1),
      next_pm: nextPm,
      next_clean: nextPm && active.sps_clean_d > 0 && cleanDue(),
      active: sim.phase !== 'idle',
      in_cycle: inCycle,
    };
    if (inCycle)
      Object.assign(cycle, {
        manual: c.manual,
        point_s: +((c.slot - now) / 1000).toFixed(1),
        pm: c.pm === 'pending' ? 'running' : c.pm,
        frames: c.frames,
      });
    Object.assign(cycle, {
      interval_s: active.interval_s,
      pm_period_m: active.pm_period_m,
      warmup_s: active.warmup_s,
      sample_max_s: active.sample_max_s,
      frames_target: active.frames,
      cycles: sim.seq,
      pm_err: sim.pmErr,
    });
    return {
      dev: {
        id: 'e465b84c7100',
        loc: active.loc,
        host: 'iaq-4c7100',
        fw,
        boot,
        uptime_s: Math.floor(uptime()),
        heap: 121000 + Math.round(Math.random() * 3000),
        heap_min: 118200,
        update,
        cfg_pending: netOnly(active) !== netOnly(edited),
      },
      net: {
        up: wifi.up,
        ssid: active.wifi_ssid,
        ip: wifi.up ? '192.168.1.61' : '',
        rssi: wifi.up ? -55 - Math.round(Math.random() * 4) : 0,
        connects: 1,
        down_s: wifi.up ? 0 : Math.floor((now - wifi.downAt) / 1000),
        ap: wifi.apOn,
        ap_forced: wifi.apForced,
        ap_ip: wifi.apOn ? '192.168.4.1' : '',
      },
      time: { valid: clk.valid, epoch: epoch(), syncs: clk.syncs, source: clk.source, last_sync: clk.last, drift_max_s: 30, ntp_every_s: 3600 },
      bat: { v: 4.12, pct: 92 },
      cycle,
      sens: sensJson(),
      point: pointJson(),
      uplink: {
        live: up.live,
        from_cache: up.from_cache,
        to_cache: up.to_cache,
        dropped: up.dropped,
        errors: up.errors,
        last: up.last,
        status: up.status,
        msg: up.msg,
        ok_age_s: up.okAt ? Math.floor((now - up.okAt) / 1000) : null,
        ms: up.ms,
        retry_s: up.last === 'retry' ? Math.max(0, Math.ceil((up.retryAt - now) / 1000)) : 0,
        held: up.held,
      },
      cache: {
        ok: true,
        records: up.records,
        bytes: up.records * RECORD_BYTES,
        capacity: up.capacity,
        dropped_full: up.dropped_full,
        dropped_corrupt: up.dropped_corrupt,
      },
    };
  }

  function scdJson() {
    const now = Date.now();
    const st = scdStable(now);
    const run = Math.max(0, Math.floor((now - scd.runSince) / 1000));
    return {
      present: true,
      serial: '5046EF073BC1',
      running: true,
      mode: scd.mode ? 'low-power' : 'periodic',
      asc: !!scd.asc,
      run_s: run,
      ...(scd.co2 != null
        ? { co2: scd.co2, t: scd.t, rh: scd.rh, age_s: Math.floor((now - scd.lastAt) / 1000) }
        : { co2: null }),
      stable: st.stable,
      spread: st.spread,
      pressure: 1008.4,
      cal_ready: run >= FRC_MIN_RUN_S,
      cal_min_run_s: FRC_MIN_RUN_S,
      stable_window_s: STABLE_WINDOW_S,
      stable_min_n: STABLE_MIN_N,
      stable_ppm: STABLE_PPM,
      session_s: scd.session ? Math.floor((now - scd.session) / 1000) : null,
      session_dropped: scd.dropped,
      frc: scd.frc.ts ? { result: scd.frc.result, ts: scd.frc.ts, corr: scd.frc.corr, ref: scd.frc.ref } : { result: scd.frc.result, ts: null },
      restarts: scd.restarts,
      errors: 0,
    };
  }

  function sensJson() {
    const now = Date.now();
    const settling = now < power.settleUntil;
    return {
      power: { on: true, settling, cycles: power.cycles, reason: power.reason, age_s: power.at ? Math.floor((now - power.at) / 1000) : null },
      sps: settling
        ? { present: false, errors: sps.errors }
        : {
            present: true,
            serial: '7688BD4998787E9A',
            fw: '2.3',
            on: !!sps.onAt,
            cleaning: sps.cleaning,
            on_s: sps.onAt ? +((now - sps.onAt) / 1000).toFixed(1) : 0,
            readings: sps.readings,
            clean_pending: sps.cleanReq,
            status: 0,
            last_clean: sps.lastClean || null,
            errors: sps.errors,
          },
      scd: scdJson(),
      bme: {
        present: true,
        addr: '0x76',
        bsec: '2.6.1.0',
        mode: active.bsec_mode ? 'ULP' : 'LP',
        t_offset: active.t_offset,
        ...(bme.env ? { age_s: Math.floor((now - bme.lastAt) / 1000), iaq_acc: bme.env.iaq_acc, t: bme.env.t, rh: bme.env.rh } : { age_s: null }),
        stab: uptime() > 60 ? 1 : 0,
        run_in: uptime() > 300 ? 1 : 0,
        restored: boot > 1,
        saved_age_s: bme.saved ? Math.floor((now - bme.saved) / 1000) : null,
        warnings: bme.warnings,
        status: 0,
        errors: 0,
      },
    };
  }

  function sys() {
    return {
      fw,
      sdk: 'v5.5.6-436-ga45de8ccca1',
      uptime_s: Math.floor(uptime()),
      reset: update === 'none' ? 'power-on' : 'software',
      chip: { model: 'ESP32-D0WD-V3', rev: 301, cores: 2, mhz: 240 },
      heap: { size: 292840, free: 121500, min: 118200, max_block: 81908 },
      flash: { size: 4194304, app_used: 1205872, app_slot: APP_SLOT, running, next: running === 'app0' ? 'app1' : 'app0', state: slotState },
      fs: { total: 1179648, used: 16384 + Math.ceil((up.records * RECORD_BYTES) / 4096) * 4096 },
      net: {
        host: 'iaq-4c7100',
        mac: 'E4:65:B8:4C:71:00',
        sta: wifi.up ? { up: true, ssid: active.wifi_ssid, ip: '192.168.1.61', gw: '192.168.1.1', rssi: -55, ch: 11 } : { up: false },
        ap: wifi.apOn ? { on: true, ip: '192.168.4.1', clients: scenario === 'setup' ? 1 : 0 } : { on: false },
      },
      event_clients: sse.size,
    };
  }

  function config() {
    return {
      pending: netOnly(active) !== netOnly(edited),
      pm_min_sleep_s: PM_MIN_SLEEP_S,
      keys: KEYS.map(([key, type, max, , secret, min, hi, live]) => {
        if (type === 'str')
          return secret ? { key, type, max, secret: true, set: edited[key] !== '', live: AP_LIVE.includes(key) } : { key, type, max, value: edited[key], live: false };
        return { key, type, value: edited[key], min, max: hi, live: live !== false || AP_LIVE.includes(key) };
      }),
    };
  }

  // Rules between settings, as config_check() in the firmware: [key, message] or null.
  function checkRules(c) {
    const lead = c.warmup_s + c.sample_max_s + 1 + (c.sps_clean_d > 0 ? 12 : 0);
    if (lead >= c.interval_s) {
      if (c.interval_s !== active.interval_s) return ['interval_s', `must be longer than the PM lead time (${lead} s)`];
      return [c.warmup_s !== active.warmup_s ? 'warmup_s' : 'sample_max_s', `PM lead time (${lead} s) must be shorter than interval_s (${c.interval_s} s)`];
    }
    if ((c.pm_period_m * 60) % c.interval_s)
      return [c.pm_period_m !== edited.pm_period_m ? 'pm_period_m' : 'interval_s', `pm_period_m (${c.pm_period_m} min) must be a multiple of interval_s (${c.interval_s} s)`];
    if (c.ap_pass.length < 8 || c.ap_pass.length > 63) return ['ap_pass', 'must have 8 to 63 characters'];
    return null;
  }

  // Saved measurement settings: taken over by the cycle when it is idle.
  function saveApp() {
    const app = Object.fromEntries(LIVE.map((k) => [k, edited[k]]));
    if (LIVE.some((k) => app[k] !== active[k])) sim.newCfg = app;
    // Hotspot settings: at once; an open hotspot restarts with a new password.
    if (edited.ap_pass !== active.ap_pass && wifi.apOn) log('I', 'net', 'hotspot settings applied, hotspot restarts with the new password');
    for (const k of AP_LIVE) active[k] = edited[k];
  }

  // Same rules and messages as the firmware.
  function applyConfig(params) {
    const next = { ...edited };
    const errors = {};
    let failed = false;
    let applied = 0;
    for (const [k, v] of params) {
      const spec = KEYS.find((x) => x[0] === k);
      if (!spec) {
        errors[k] = 'unknown key';
        failed = true;
        continue;
      }
      const [, type, max, , , lo, hi] = spec;
      if (type === 'str') {
        if (v.length > max) {
          errors[k] = 'invalid value';
          failed = true;
          continue;
        }
        next[k] = v;
      } else if (type === 'int') {
        if (!/^\d+$/.test(v)) {
          errors[k] = 'invalid value';
          failed = true;
          continue;
        }
        if (Number(v) < lo || Number(v) > hi) {
          errors[k] = `must be ${lo} to ${hi}`;
          failed = true;
          continue;
        }
        next[k] = Number(v);
      } else {
        const f = Number(v);
        if (v.trim() === '' || !Number.isFinite(f)) {
          errors[k] = 'invalid value';
          failed = true;
          continue;
        }
        if (f < lo || f > hi) {
          errors[k] = `must be ${lo} to ${hi}`;
          failed = true;
          continue;
        }
        next[k] = f;
      }
      applied++;
    }
    if (!failed && applied) {
      const bad = checkRules(next);
      if (bad) {
        errors[bad[0]] = bad[1];
        failed = true;
      }
    }
    if (!failed && applied) {
      edited = next;
      saveApp();
      const pend = netOnly(active) !== netOnly(edited);
      log('I', 'web', `${applied} setting(s) saved${pend ? '; network settings apply after reboot' : ', applied'}`);
    } else if (failed) log('W', 'web', 'settings rejected, nothing changed');
    const body = { errors, ok: !failed && applied > 0, applied: failed ? 0 : applied, saved: !failed && applied > 0 };
    body.pending = body.restart = netOnly(active) !== netOnly(edited);
    if (!applied && !failed) body.error = 'no settings in request (form-encoded key=value expected)';
    return [failed || !applied ? 400 : 200, body];
  }

  // ---------------- restart ----------------

  function restart(afterUpdate) {
    setTimeout(() => {
      for (const res of sse) res.destroy();
      sse.clear();
      downUntil = Date.now() + 5000;
      setTimeout(() => {
        bootAt = Date.now();
        boot++;
        active = { ...edited };
        Object.assign(wifi, { up: !!active.wifi_ssid, upAt: Date.now(), downAt: Date.now(), apOn: !active.wifi_ssid, apForced: false });
        wifi.scan = { state: 'idle', startAt: 0, doneAt: 0, nets: [] };
        wifi.join = { state: 'idle', ssid: '', error: '', reason: 0, startAt: 0, endAt: 0, outcome: null };
        logs.length = 0;
        logSeq = 0;
        sim.phase = 'idle';
        sim.cyc = null;
        sim.next = nextSlot(Date.now() + 2000);
        power.settleUntil = Date.now() + 1200 + POWER_SETTLE_S * 1000;
        Object.assign(scd, { runSince: Date.now(), mode: active.co2_mode, asc: active.co2_asc, hist: [], avg: [], session: 0, co2: null, nextAt: Date.now() + 6000 });
        Object.assign(sps, { onAt: 0, cleaning: false });
        Object.assign(bme, { env: null, fresh: false, saved: 0 });
        if (afterUpdate) {
          running = running === 'app0' ? 'app1' : 'app0';
          slotState = 'pending-verify';
          update = 'pending';
          trialEnd = Date.now() + 33000;
          fw = fw.replace(/\d+$/, (n) => String(Number(n) + 1));
        } else if (update !== 'none') update = 'none';
        log('I', 'cfg', `loaded from NVS (boot ${boot})`);
        log('I', 'web', 'listening on port 80, http://aqi-4c7100.local/');
        if (afterUpdate) log('W', 'update', `new firmware ${fw} on trial: kept after 30 s of Wi-Fi, else rolled back`);
      }, 5000);
    }, 1000);
  }

  // ---------------- HTTP ----------------

  setInterval(step, 100);
  setInterval(() => broadcast('status', JSON.stringify(status())), 2000);
  log('I', 'web', 'listening on port 80, http://aqi-4c7100.local/');

  const json = (res, code, body) => {
    res.writeHead(code, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' });
    res.end(JSON.stringify(body));
  };
  const ok = (res) => json(res, 200, { ok: true });

  async function readBody(req) {
    const chunks = [];
    for await (const c of req) chunks.push(c);
    return Buffer.concat(chunks);
  }

  return async function handle(req, res) {
    if (Date.now() < downUntil) {
      req.socket.destroy(); // like a device that is restarting
      return;
    }
    const url = new URL(req.url, 'http://x');
    const route = `${req.method} ${url.pathname}`;
    switch (route) {
      case 'GET /api/status':
        return json(res, 200, status());
      case 'GET /api/sys':
        return json(res, 200, sys());
      case 'GET /api/config':
        return json(res, 200, config());
      case 'POST /api/config': {
        const [code, body] = applyConfig(new URLSearchParams((await readBody(req)).toString()));
        return json(res, code, body);
      }
      case 'POST /api/config/defaults':
        edited = { ...DEFAULTS };
        saveApp();
        log('I', 'web', `settings reset to defaults${netOnly(active) !== netOnly(edited) ? '; network settings apply after reboot' : ', applied'}`);
        return ok(res);
      case 'GET /api/logs': {
        const from = Number(url.searchParams.get('from') || 0);
        const first = logs.length ? logs[0][0] : logSeq + 1;
        const lines = logs.filter(([s]) => s >= from).slice(0, 50);
        const next = lines.length ? lines[lines.length - 1][0] + 1 : Math.max(from, first);
        return json(res, 200, { first, lines, next, more: next <= logSeq });
      }
      case 'GET /api/events':
        res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive' });
        res.write('retry: 2000\n\n');
        sse.add(res);
        req.on('close', () => sse.delete(res));
        return;
      case 'POST /api/measure':
        log('I', 'web', 'manual measurement requested');
        sim.measureReq = true;
        return ok(res);
      case 'GET /api/co2':
        return json(res, 200, {
          scd: scdJson(),
          ref_ppm: active.co2_ref_ppm,
          hist: scd.hist.map(([ms, v]) => [Math.floor((Date.now() - ms) / 1000), v]),
        });
      case 'POST /api/co2/session': {
        const start = new URLSearchParams((await readBody(req)).toString()).get('start');
        if (start !== '0' && start !== '1') return json(res, 400, { ok: false, error: 'start must be 0 or 1' });
        if (start === '1') {
          if (!scd.session) scd.dropped = 0;
          scd.session = Date.now();
          scd.hist = [];
          scd.frc.result = '';
          log('I', 'scd41', 'calibration session started: points are discarded until it ends');
        } else if (scd.session) {
          scd.session = 0;
          log('I', 'scd41', `calibration session ended, ${scd.dropped} point(s) discarded`);
        }
        return ok(res);
      }
      case 'POST /api/co2/calibrate': {
        const q = new URLSearchParams((await readBody(req)).toString());
        const ppm = q.has('ppm') ? Number(q.get('ppm')) : active.co2_ref_ppm;
        if (!Number.isInteger(ppm) || ppm < 400 || ppm > 2000) return json(res, 400, { ok: false, error: 'ppm must be 400 to 2000' });
        if (Date.now() - scd.runSince < FRC_MIN_RUN_S * 1000) return json(res, 409, { ok: false, error: 'the CO2 sensor must measure for 3 minutes first' });
        log('I', 'web', `CO2 calibration to ${ppm} ppm requested`);
        scd.frcReq = ppm;
        scd.frcAt = Date.now() + 1500;
        scd.frc.result = 'queued';
        return ok(res);
      }
      case 'POST /api/sps/clean':
        log('I', 'web', 'SPS30 fan cleaning requested');
        if (sps.onAt && !sps.cleaning && sim.phase !== 'pm-sample') {
          sps.cleaning = true;
          sps.cleanUntil = Date.now() + 12000;
          sps.lastClean = epoch();
          log('I', 'sps30', 'fan cleaning (12 s)');
        } else sps.cleanReq = true;
        return ok(res);
      case 'POST /api/bsec/reset':
        log('W', 'web', 'BSEC state reset requested');
        log('W', 'bme680', 'stored BSEC state deleted: IAQ calibration starts over at the next restart');
        bme.saved = 0;
        return ok(res);
      case 'POST /api/sensors/power-cycle':
        log('W', 'web', 'sensor power cycle requested');
        powerCycle('requested');
        return ok(res);
      case 'POST /api/cache/flush':
        log('I', 'web', 'cache flush requested');
        if (scenario !== 'offline' && up.records) up.retryAt = 0;
        return ok(res);
      case 'POST /api/cache/clear':
        log('W', 'web', 'cache clear requested');
        up.records = 0;
        return ok(res);
      case 'GET /api/wifi':
        return json(res, 200, wifiJson());
      case 'POST /api/wifi/scan':
        if (wifi.scan.state === 'running' || wifi.join.state === 'trying')
          return json(res, 409, { ok: false, error: 'a scan or connection attempt is already running' });
        wifi.scan = { ...wifi.scan, state: 'running', startAt: Date.now() };
        return ok(res);
      case 'POST /api/wifi/join': {
        const [code, body] = wifiJoin(new URLSearchParams((await readBody(req)).toString()));
        return json(res, code, body);
      }
      case 'POST /api/wifi/ap': {
        const on = new URLSearchParams((await readBody(req)).toString()).get('on');
        if (on !== '0' && on !== '1') return json(res, 400, { ok: false, error: 'on must be 0 or 1' });
        if (on === '0' && wifi.apForced && wifi.up) wifi.apOn = false; // turned off while connected: closes now
        wifi.apForced = on === '1';
        if (wifi.apForced) wifi.apOn = true;
        log('I', 'net', `setup hotspot ${wifi.apForced ? 'turned on (stays on until turned off or restart)' : 'back to automatic'}`);
        return ok(res);
      }
      case 'POST /api/time': {
        const q = new URLSearchParams((await readBody(req)).toString());
        const ms = Number(q.get('ms'));
        if (!Number.isInteger(ms) || ms < 1704067200000 || ms > 4102444800000)
          return json(res, 400, { ok: false, error: 'time out of range' });
        const before = clk.valid ? Date.now() + clk.offsetMs : 0;
        const off = before ? before - ms : 0;
        if (q.get('auto') === '1' && before && Math.abs(off) <= 30000) return json(res, 200, { ok: true, applied: false, offset_ms: off });
        Object.assign(clk, { valid: true, offsetMs: ms - Date.now(), source: 'manual', syncs: clk.syncs + 1, last: Math.floor(ms / 1000) });
        log('I', 'time', before ? `clock set from a browser, it was off by ${(off / 1000).toFixed(1)} s` : 'clock set from a browser (was not set)');
        if (up.held) {
          log('I', 'uplink', `clock set, sending ${up.held} held point(s)`);
          write(up.held);
          up.held = 0;
        }
        return json(res, 200, { ok: true, applied: true, offset_ms: off });
      }
      case 'POST /api/factory-reset':
        log('W', 'web', 'factory reset requested');
        log('W', 'app', 'factory reset: deleting stored settings (cached points are kept)');
        edited = { ...DEFAULTS };
        ok(res);
        restart(false);
        return;
      case 'POST /api/reboot':
        ok(res);
        restart(false);
        return;
      case 'POST /api/ota': {
        const body = await readBody(req);
        const i = body.indexOf(Buffer.from([0xe9])); // multipart preamble ends right before the image
        if (i < 0) return json(res, 400, { ok: false, error: 'begin: Wrong Magic Byte' });
        await new Promise((r) => setTimeout(r, 800));
        json(res, 200, { ok: true, bytes: body.length - i, reboot: true });
        restart(true);
        return;
      }
      default:
        return json(res, 404, { ok: false, error: 'not found' });
    }
  };
}
