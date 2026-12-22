// Helpers shared by views.

import { post } from '../api.js';
import { confirmDialog, toast } from '../dom.js';
import { refreshStatus } from '../live.js';

// Value of a setting from /api/config (numbers as numbers), or null.
export function cfgValue(cfg, key) {
  const k = cfg?.keys?.find((x) => x.key === key);
  return k && 'value' in k ? k.value : null;
}

// Sets the device clock from this browser's clock, whatever it was (the button).
export async function setClockFromBrowser() {
  try {
    const r = await post('/api/time', { ms: String(Date.now()) });
    const off = Math.abs(r.offset_ms) / 1000;
    toast(r.offset_ms ? `Clock set (it was ${off < 1 ? 'off by less than 1 s' : `off by ${off.toFixed(1)} s`})` : 'Clock set');
    refreshStatus();
    return true;
  } catch (e) {
    toast(`Clock not set: ${e.message}`);
    return false;
  }
}

// Device clock minus this browser's clock, in seconds (null if the device clock is not set).
export function clockDiff(s, sinceStatusS) {
  return s?.time.valid ? s.time.epoch + sinceStatusS - Date.now() / 1000 : null;
}

// POST an action; optional confirmation first. Returns true on success.
export async function action(path, okMessage, confirmText = null, confirmLabel = 'OK') {
  if (confirmText && !(await confirmDialog(confirmText, confirmLabel, true))) return false;
  try {
    await post(path);
    toast(okMessage);
    return true;
  } catch (e) {
    toast(`Failed: ${e.message}`);
    return false;
  }
}
