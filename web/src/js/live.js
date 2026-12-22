// Live data: Server-Sent Events from /api/events, with polling while the stream is down.

import { getJson } from './api.js';
import { set, state } from './store.js';

const STALE_MS = 6000; // status events come every 2 s
const logSubs = new Set();
let es = null;
let lastMsg = 0;

export function onLog(fn) {
  logSubs.add(fn);
  return () => logSubs.delete(fn);
}

function setStatus(s) {
  set({ status: s, statusAt: Date.now() });
}

function open() {
  es?.close();
  es = new EventSource('/api/events');
  es.addEventListener('open', () => {
    lastMsg = Date.now();
  });
  es.addEventListener('status', (e) => {
    lastMsg = Date.now();
    if (state.conn !== 'live') set({ conn: 'live' });
    setStatus(JSON.parse(e.data));
  });
  es.addEventListener('point', (e) => {
    lastMsg = Date.now();
    if (state.status) setStatus({ ...state.status, point: JSON.parse(e.data) });
  });
  es.addEventListener('log', (e) => {
    lastMsg = Date.now();
    for (const fn of logSubs) fn(Number(e.lastEventId), e.data);
  });
}

export async function refreshStatus() {
  try {
    setStatus(await getJson('/api/status'));
    if (state.conn !== 'live') set({ conn: 'polling' });
  } catch {
    set({ conn: 'offline' });
  }
}

export async function refreshConfig() {
  try {
    set({ config: await getJson('/api/config') });
  } catch {
    // keep the previous copy; views show what they have
  }
}

export function startLive() {
  refreshStatus();
  refreshConfig();
  open();
  setInterval(() => {
    if (Date.now() - lastMsg < STALE_MS) return;
    if (state.conn === 'live') set({ conn: 'polling' });
    refreshStatus();
    if (es.readyState === EventSource.CLOSED) open(); // the browser gave up reconnecting
  }, 2000);
}
