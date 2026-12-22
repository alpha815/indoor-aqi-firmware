// Small DOM helpers. Every value inserted as HTML goes through esc().

export const $ = (sel, root = document) => root.querySelector(sel);

const ESC = { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' };
export const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ESC[c]);

export const icon = (name) => `<svg class="ic" aria-hidden="true"><use href="#i-${name}"/></svg>`;

const BADGE_ICON = { ok: 'ok', warn: 'warn', err: 'err', info: 'info' };

// Status marker: icon + text, color only reinforces it.
export const badge = (kind, text) => `<span class="badge ${kind}">${icon(BADGE_ICON[kind] || 'info')}${esc(text)}</span>`;

// rows: [label, value] pairs; null rows are skipped.
export const kv = (rows) =>
  `<dl class="kv">${rows
    .filter(Boolean)
    .map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(v)}</dd>`)
    .join('')}</dl>`;

// Usage meter. warnAt / errAt are fractions of total.
export function meter(label, used, total, text, warnAt = 0.8, errAt = 0.95) {
  const f = total > 0 ? Math.min(1, Math.max(0, used / total)) : 0;
  const cls = f >= errAt ? 'err' : f >= warnAt ? 'warn' : '';
  return `<div class="meter ${cls}" role="meter" aria-label="${esc(label)}" aria-valuemin="0" aria-valuemax="100" aria-valuenow="${Math.round(f * 100)}">
<div class="mt"><span>${esc(label)}</span><span>${esc(text)}</span></div><i><b style="width:${(f * 100).toFixed(1)}%"></b></i></div>`;
}

export function setHtml(id, html) {
  const el = document.getElementById(id);
  if (el && el.innerHTML !== html) el.innerHTML = html;
}

let toastTimer;
export function toast(msg) {
  const t = $('#toast');
  t.textContent = msg;
  t.classList.add('on');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => t.classList.remove('on'), 3000);
}

// Modal confirm. Resolves true when the user picks the OK button.
export function confirmDialog(message, okLabel = 'OK', danger = false) {
  const dlg = $('#dlg');
  $('#dlg-msg').textContent = message;
  const ok = $('#dlg-ok');
  ok.textContent = okLabel;
  ok.className = danger ? 'btn primary danger-bg' : 'btn primary';
  dlg.returnValue = '';
  dlg.showModal();
  return new Promise((resolve) => {
    dlg.addEventListener('close', () => resolve(dlg.returnValue === 'ok'), { once: true });
  });
}
