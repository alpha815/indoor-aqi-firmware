// Development server for the UI.
//
//   node tools/dev.mjs --device 192.168.1.61   UI from src/, /api proxied to the device
//   node tools/dev.mjs --mock[=offline|stuffy|setup]  UI from src/, simulated device
//   add --dist                                  serve the built page (dist/index.html.gz) instead
//   add --port 5173                             listen port (default 5173)

import { createReadStream } from 'node:fs';
import { stat } from 'node:fs/promises';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createMock } from './mock.mjs';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

const args = process.argv.slice(2);
const opt = (name) => {
  const i = args.findIndex((a) => a === `--${name}` || a.startsWith(`--${name}=`));
  if (i < 0) return undefined;
  const a = args[i];
  if (a.includes('=')) return a.slice(a.indexOf('=') + 1);
  return args[i + 1] && !args[i + 1].startsWith('--') ? args[i + 1] : true;
};

const port = Number(opt('port') || 5173);
const dist = !!opt('dist');
const mockOpt = opt('mock');
const device = opt('device') || process.env.AQI_DEVICE;
if (!mockOpt && !device) {
  console.error('usage: node tools/dev.mjs --device <ip-or-host> | --mock[=ok|offline|stuffy|setup] [--dist] [--port N]');
  process.exit(1);
}
const mock = mockOpt ? createMock(mockOpt === true ? 'ok' : mockOpt) : null;
const [devHost, devPort] = (device || '').split(':');

const TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.svg': 'image/svg+xml',
};

function proxy(req, res) {
  const p = http.request(
    { host: devHost, port: Number(devPort || 80), path: req.url, method: req.method, headers: { ...req.headers, host: devHost } },
    (pr) => {
      res.writeHead(pr.statusCode, pr.headers);
      pr.pipe(res);
    }
  );
  p.on('error', (e) => {
    if (!res.headersSent) res.writeHead(502, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ ok: false, error: `device unreachable: ${e.message}` }));
  });
  res.on('close', () => {
    if (!res.writableFinished) p.destroy(); // browser left (e.g. an event stream)
  });
  req.pipe(p);
}

async function serveFile(req, res) {
  const url = new URL(req.url, 'http://x');
  if (dist) {
    if (url.pathname !== '/' && url.pathname !== '/index.html') {
      res.writeHead(404).end('not found');
      return;
    }
    const file = path.join(root, 'dist', 'index.html.gz');
    try {
      await stat(file);
    } catch {
      res.writeHead(500).end('dist/index.html.gz missing: run npm run build');
      return;
    }
    res.writeHead(200, { 'Content-Type': TYPES['.html'], 'Content-Encoding': 'gzip', 'Cache-Control': 'no-cache' });
    createReadStream(file).pipe(res);
    return;
  }
  const rel = url.pathname === '/' ? 'index.html' : decodeURIComponent(url.pathname).replace(/^\/+/, '');
  const file = path.resolve(root, 'src', rel);
  if (!file.startsWith(path.join(root, 'src') + path.sep)) {
    res.writeHead(403).end();
    return;
  }
  try {
    if (!(await stat(file)).isFile()) throw new Error();
  } catch {
    res.writeHead(404).end('not found');
    return;
  }
  res.writeHead(200, { 'Content-Type': TYPES[path.extname(file)] || 'application/octet-stream', 'Cache-Control': 'no-cache' });
  createReadStream(file).pipe(res);
}

http
  .createServer((req, res) => {
    if (req.url.startsWith('/api/')) return mock ? mock(req, res) : proxy(req, res);
    serveFile(req, res);
  })
  .listen(port, () => {
    const what = mock ? `mock device (${mockOpt === true ? 'ok' : mockOpt})` : `device ${device}`;
    console.log(`UI ${dist ? 'build (dist)' : 'sources (src)'} with ${what}: http://localhost:${port}/`);
  });
