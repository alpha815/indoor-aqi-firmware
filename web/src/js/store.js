// Shared state: latest device status and settings, plus connection state.

export const state = {
  status: null, // /api/status (or the "status" event)
  statusAt: 0, // Date.now() when status arrived; used to count down between updates
  config: null, // /api/config
  conn: 'connecting', // connecting | live | polling | offline
};

const subs = new Set();

export function subscribe(fn) {
  subs.add(fn);
  return () => subs.delete(fn);
}

export function set(patch) {
  Object.assign(state, patch);
  for (const fn of subs) fn(state);
}

// Seconds elapsed since the status snapshot was taken.
export const sinceStatus = () => (state.statusAt ? (Date.now() - state.statusAt) / 1000 : 0);
