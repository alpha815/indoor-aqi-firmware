// Device HTTP API. Same origin: the page is served by the device (or the dev server proxy).

export class ApiError extends Error {
  constructor(message, status, body) {
    super(message);
    this.status = status;
    this.body = body;
  }
}

async function parse(r) {
  let body = null;
  try {
    body = await r.json();
  } catch {
    // not JSON
  }
  if (!r.ok) throw new ApiError(body?.error || `HTTP ${r.status}`, r.status, body);
  return body;
}

export async function getJson(path) {
  return parse(await fetch(path, { cache: 'no-store' }));
}

// data: plain object, sent form-encoded (what the device parses).
export async function post(path, data) {
  const init = { method: 'POST' };
  if (data) init.body = new URLSearchParams(data);
  return parse(await fetch(path, init));
}

// Firmware upload with progress (fetch has no upload progress).
export function upload(path, file, onProgress) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    const fd = new FormData();
    fd.append('firmware', file, file.name);
    xhr.open('POST', path);
    xhr.upload.onprogress = (e) => e.lengthComputable && onProgress(e.loaded / e.total);
    xhr.onload = () => {
      let body = null;
      try {
        body = JSON.parse(xhr.responseText);
      } catch {
        // not JSON
      }
      if (xhr.status >= 200 && xhr.status < 300) resolve(body);
      else reject(new ApiError(body?.error || `HTTP ${xhr.status}`, xhr.status, body));
    };
    xhr.onerror = () => reject(new ApiError('connection lost during upload', 0, null));
    xhr.send(fd);
  });
}
