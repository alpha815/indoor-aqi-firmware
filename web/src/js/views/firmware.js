// Firmware: running image and update upload (the UI is built into the firmware, so one file
// updates both).

import { getJson, upload } from '../api.js';
import { badge, esc, icon, kv, meter, setHtml } from '../dom.js';
import { bytes } from '../format.js';
import { state } from '../store.js';

const ESP_IMAGE_MAGIC = 0xe9;
const BACK_TIMEOUT_MS = 90000;
const POLL_MS = 2000;

let sys = null;
let file = null;
let busy = false;
let pollTimer = null;

const SLOT_STATE = {
  valid: ['ok', 'Confirmed'],
  'pending-verify': ['warn', 'On trial'],
  new: ['warn', 'New'],
  undefined: ['info', 'Installed over USB'],
  factory: ['info', 'Factory'],
};

function guard(e) {
  e.preventDefault();
}

function setProgress(f, text, kind = '') {
  setHtml('fw-progress', f == null ? '' : meter('Upload', f, 1, `${Math.round(f * 100)} %`, 2, 2));
  const st = document.getElementById('fw-status');
  st.className = `note ${kind}`;
  st.innerHTML = text;
}

function renderRunning() {
  const s = state.status;
  if (!sys) return;
  const f = sys.flash;
  const [kind, label] = SLOT_STATE[f.state] || ['info', f.state];
  setHtml(
    'fw-run',
    `<div class="row" style="margin-bottom:10px"><span class="big">${esc(sys.fw)}</span>${badge(kind, label)}</div>` +
      kv([
        ['Running from', f.running],
        ['Next update goes to', f.next],
        ['Restart reason', sys.reset],
        s ? ['Host', `${s.dev.host}.local`] : null,
      ]) +
      meter('Firmware size', f.app_used, f.app_slot, `${bytes(f.app_used)} of ${bytes(f.app_slot)}`, 0.9, 0.97)
  );
}

async function loadSys() {
  try {
    sys = await getJson('/api/sys');
    renderRunning();
  } catch {
    // shown as offline by the shell
  }
}

async function pick(f) {
  file = null;
  document.getElementById('fw-go').disabled = true;
  if (!f) {
    setProgress(null, 'No file selected');
    return;
  }
  const head = new Uint8Array(await f.slice(0, 1).arrayBuffer());
  if (head[0] !== ESP_IMAGE_MAGIC) {
    setProgress(null, `${esc(f.name)} is not an ESP32 firmware image. Use <code>firmware.bin</code> from the build.`, 'err');
    return;
  }
  if (sys && f.size > sys.flash.app_slot) {
    setProgress(null, `${esc(f.name)} is ${bytes(f.size)}, larger than the ${bytes(sys.flash.app_slot)} firmware slot.`, 'err');
    return;
  }
  file = f;
  document.getElementById('fw-go').disabled = false;
  setProgress(null, `${esc(f.name)}, ${bytes(f.size)}`);
}

// After the upload the device restarts: wait for it, then follow the trial until confirmed.
function waitForRestart(oldUptime) {
  const started = Date.now();
  let back = false;
  clearInterval(pollTimer);
  pollTimer = setInterval(async () => {
    try {
      const s = await getJson('/api/sys');
      if (!back && s.uptime_s < oldUptime + (Date.now() - started) / 1000 - 5) back = true;
      if (!back) return;
      sys = s;
      renderRunning();
      if (s.flash.state === 'valid') {
        clearInterval(pollTimer);
        setProgress(null, `Done: ${esc(s.fw)} is running from ${esc(s.flash.running)} and was kept.`, 'ok');
      } else {
        setProgress(null, `Restarted into ${esc(s.flash.running)}. On trial: kept after 30 s with Wi-Fi.`);
      }
    } catch {
      if (Date.now() - started > BACK_TIMEOUT_MS) {
        clearInterval(pollTimer);
        setProgress(null, 'The device has not come back yet. Check its power and Wi-Fi.', 'err');
      }
    }
  }, POLL_MS);
}

async function go() {
  if (!file || busy) return;
  busy = true;
  addEventListener('beforeunload', guard);
  document.getElementById('fw-go').disabled = true;
  document.getElementById('fw-file').disabled = true;
  const oldUptime = sys?.uptime_s ?? 0;
  try {
    setProgress(0, 'Uploading…');
    const r = await upload('/api/ota', file, (f) => setProgress(f, 'Uploading…'));
    setProgress(1, `Installed ${bytes(r?.bytes ?? file.size)}. Restarting…`);
    waitForRestart(oldUptime);
  } catch (e) {
    setProgress(null, `Update failed: ${esc(e.message)}. The running firmware is unchanged.`, 'err');
    document.getElementById('fw-go').disabled = false;
  } finally {
    busy = false;
    removeEventListener('beforeunload', guard);
    document.getElementById('fw-file').disabled = false;
  }
}

export default {
  id: 'firmware',
  title: 'Firmware',
  icon: 'chip-down',
  mount(root) {
    root.innerHTML = `
<div class="grid">
  <section class="card"><h2>Running firmware</h2><div id="fw-run"><p class="note">Loading…</p></div></section>
  <section class="card">
    <h2>Install an update</h2>
    <div class="drop" id="fw-drop">
      <label for="fw-file" class="note" style="display:block;margin-bottom:8px">Choose or drop <b>firmware.bin</b> (from <code>.pio/build/lolin_d32/</code>)</label>
      <input type="file" id="fw-file" accept=".bin,application/octet-stream">
    </div>
    <div id="fw-progress"></div>
    <p class="note" id="fw-status" aria-live="polite" style="margin-top:8px">No file selected</p>
    <div class="actions"><button class="btn primary" id="fw-go" type="button" disabled>${icon('chip-down')}Install and restart</button></div>
    <p class="note" style="margin-top:10px">The new firmware runs on trial. It is kept once Wi-Fi has been up for 30 s; otherwise, or if it restarts before that, the device goes back to the current one.</p>
  </section>
</div>`;
    const input = root.querySelector('#fw-file');
    const drop = root.querySelector('#fw-drop');
    input.addEventListener('change', () => pick(input.files[0]));
    drop.addEventListener('dragover', (e) => {
      e.preventDefault();
      drop.classList.add('over');
    });
    drop.addEventListener('dragleave', () => drop.classList.remove('over'));
    drop.addEventListener('drop', (e) => {
      e.preventDefault();
      drop.classList.remove('over');
      if (busy) return;
      const f = e.dataTransfer.files[0];
      if (f) pick(f);
    });
    root.querySelector('#fw-go').addEventListener('click', go);
    file = null;
    loadSys();
  },
  unmount() {
    clearInterval(pollTimer); // stop following a restart when leaving the view
  },
};
