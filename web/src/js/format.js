// Text formatting for values coming from the device.

export const DASH = '—';

export function num(v, decimals = 0) {
  return v == null || Number.isNaN(v) ? DASH : Number(v).toFixed(decimals);
}

export function int(v) {
  return v == null ? DASH : Math.round(v).toLocaleString();
}

export function duration(s) {
  if (s == null || s < 0) return DASH;
  s = Math.floor(s);
  const d = Math.floor(s / 86400);
  const h = Math.floor((s % 86400) / 3600);
  const m = Math.floor((s % 3600) / 60);
  const x = s % 60;
  if (d) return `${d} d ${h} h`;
  if (h) return `${h} h ${m} m`;
  if (m) return `${m} m ${x} s`;
  return `${x} s`;
}

export const ago = (s) => (s == null || s < 0 ? DASH : s < 2 ? 'just now' : `${duration(s)} ago`);

export function bytes(b) {
  if (b == null) return DASH;
  if (b < 1024) return `${b} B`;
  if (b < 1024 * 1024) return `${(b / 1024).toFixed(b < 10240 ? 1 : 0)} KB`;
  return `${(b / 1048576).toFixed(2)} MB`;
}

// Device epoch seconds -> local time.
export function clock(epoch, withDate = false) {
  if (!epoch) return DASH;
  const d = new Date(epoch * 1000);
  return withDate
    ? d.toLocaleString([], { dateStyle: 'medium', timeStyle: 'medium' })
    : d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
}
