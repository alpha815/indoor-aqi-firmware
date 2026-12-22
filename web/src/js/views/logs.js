// Logs: the device's recent log lines (RAM ring) followed live over SSE.

import { getJson } from '../api.js';
import { icon, toast } from '../dom.js';
import { onLog } from '../live.js';

const MAX_LINES = 1000; // kept in the page
const LEVELS = [
  ['D', 'Debug'],
  ['I', 'Info'],
  ['W', 'Warnings'],
  ['E', 'Errors'],
];
const LINE_RE = /^\[\s*[\d.]+\]\s([DIWE])\s/;

let box = null;
let unsub = null;
let lastSeq = 0;
let boot = null;
let loading = false;
let queued = []; // live lines that arrived during a history load
let paused = false;
let held = []; // lines that arrived while paused
let minLevel = localStorage.getItem('logMin') || 'I';

function atBottom() {
  return box.scrollHeight - box.scrollTop - box.clientHeight < 24;
}

function appendNodes(nodes) {
  if (!nodes.length) return;
  const stick = atBottom();
  box.append(...nodes);
  while (box.childElementCount > MAX_LINES) box.firstElementChild.remove();
  if (stick) box.scrollTop = box.scrollHeight;
}

function lineNode(text, cls) {
  const d = document.createElement('div');
  d.className = cls;
  d.textContent = text;
  return d;
}

function add(seq, text) {
  if (seq <= lastSeq) return;
  lastSeq = seq;
  const node = lineNode(text, LINE_RE.exec(text)?.[1] || 'I');
  if (paused) held.push(node);
  else appendNodes([node]);
}

function separator(text) {
  appendNodes([lineNode(`── ${text} ──`, 'sep')]);
}

async function loadFrom(from) {
  loading = true;
  let next = from;
  try {
    for (let i = 0; i < 50; i++) {
      const r = await getJson(`/api/logs?from=${next}`);
      if (lastSeq && r.first > lastSeq + 1) separator(`${r.first - lastSeq - 1} lines were overwritten on the device`);
      for (const [seq, text] of r.lines) add(seq, text);
      next = r.next;
      if (!r.more) break;
    }
  } catch {
    // device unreachable: live lines resume when it is back
  }
  loading = false;
  const q = queued;
  queued = [];
  for (const [seq, text] of q) live(seq, text);
}

function live(seq, text) {
  if (loading) {
    queued.push([seq, text]);
    return;
  }
  if (lastSeq && seq > lastSeq + 1) {
    queued.push([seq, text]); // missed lines (reconnect): fetch them first
    loadFrom(lastSeq + 1);
    return;
  }
  add(seq, text);
}

function setLevel(l) {
  minLevel = l;
  localStorage.setItem('logMin', l);
  box.dataset.min = l;
  for (const b of document.querySelectorAll('#lg-level button')) b.setAttribute('aria-pressed', b.dataset.l === l);
}

function visibleText() {
  return [...box.children]
    .filter((d) => d.offsetParent !== null)
    .map((d) => d.textContent)
    .join('\n');
}

async function copy() {
  const text = visibleText();
  try {
    await navigator.clipboard.writeText(text);
  } catch {
    // no clipboard API on plain-http pages: fall back to a hidden textarea
    const ta = document.createElement('textarea');
    ta.value = text;
    ta.style.position = 'fixed';
    ta.style.opacity = '0';
    document.body.append(ta);
    ta.select();
    const ok = document.execCommand('copy');
    ta.remove();
    if (!ok) {
      toast('Copy is not allowed here; use Save');
      return;
    }
  }
  toast('Copied');
}

function save() {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([visibleText() + '\n'], { type: 'text/plain' }));
  a.download = `aqi-log-${new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-')}.txt`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
}

function togglePause(btn) {
  paused = !paused;
  btn.setAttribute('aria-pressed', paused);
  btn.lastChild.textContent = paused ? 'Resume' : 'Pause';
  if (!paused) {
    appendNodes(held);
    held = [];
  }
}

export default {
  id: 'logs',
  title: 'Logs',
  icon: 'logs',
  mount(root) {
    root.innerHTML = `
<div class="row" style="margin-bottom:12px">
  <div class="seg" id="lg-level" role="group" aria-label="Show from level">${LEVELS.map(
    ([l, t]) => `<button type="button" data-l="${l}" aria-pressed="false">${t}</button>`
  ).join('')}</div>
  <div class="actions" style="margin:0">
    <button class="btn" id="lg-pause" type="button" aria-pressed="false">${icon('pause')}<span>Pause</span></button>
    <button class="btn" id="lg-copy" type="button">${icon('copy')}Copy</button>
    <button class="btn" id="lg-save" type="button">${icon('save')}Save</button>
  </div>
</div>
<div class="logs" id="lg" role="log" aria-label="Device log" tabindex="0"></div>
<p class="note" style="margin-top:8px">The device keeps its last 100 lines in memory; this page keeps up to ${MAX_LINES} while it is open. The serial port shows the same lines plus core messages.</p>`;
    box = root.querySelector('#lg');
    root.querySelector('#lg-level').addEventListener('click', (e) => {
      const b = e.target.closest('button');
      if (b) setLevel(b.dataset.l);
    });
    root.querySelector('#lg-pause').addEventListener('click', (e) => togglePause(e.currentTarget));
    root.querySelector('#lg-copy').addEventListener('click', copy);
    root.querySelector('#lg-save').addEventListener('click', save);
    setLevel(minLevel);

    lastSeq = 0;
    boot = null;
    paused = false;
    held = [];
    queued = [];
    unsub = onLog(live);
    loadFrom(1);
  },
  unmount() {
    unsub?.();
    unsub = null;
    box = null;
  },
  update(st) {
    const b = st.status?.dev.boot;
    if (b == null || !box) return;
    if (boot != null && b !== boot) {
      separator('device restarted');
      lastSeq = 0;
      loadFrom(1);
    }
    boot = b;
  },
};
