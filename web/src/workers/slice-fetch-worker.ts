/**
 * Top-level async fetch() worker synchronized with wasm-worker.ts via SharedArrayBuffer + Atomics.wait
 * and a dedicated MessagePort (avoiding nested Worker deadlocks and synchronous XHR 403s).
 *
 * SAB layout:
 *   bytes 0..63   : Int32Array(16) control header
 *     [0] = done flag (0 = busy, 1 = done)
 *     [1] = HTTP status (or -1 on network error, -2 on unexpected text/html)
 *     [2] = payload length (or sizeLo for HEAD)
 *     [3] = sizeHi for HEAD
 *   bytes 64..end : Uint8Array response payload
 */
let ctrl: Int32Array | null = null;
let payload: Uint8Array | null = null;

function finish(status: number, lenOrSizeLo: number, sizeHi = 0): void {
  if (!ctrl) return;
  Atomics.store(ctrl, 1, status);
  Atomics.store(ctrl, 2, lenOrSizeLo | 0);
  Atomics.store(ctrl, 3, sizeHi | 0);
  Atomics.store(ctrl, 0, 1);
  Atomics.notify(ctrl, 0);
}

async function handleRequest(ev: MessageEvent): Promise<void> {
  const m = ev.data as { type: string; url?: string };
  if (!ctrl || !payload || !m.url) return;

  if (m.type === 'head') {
    try {
      const resp = await fetch(m.url, { method: 'HEAD' });
      const ct = (resp.headers.get('content-type') || '').toLowerCase();
      if (ct.includes('text/html')) {
        finish(-2, 0, 0);
        return;
      }
      const cl = Number(resp.headers.get('content-length') || '0');
      if (Number.isFinite(cl) && cl > 0) {
        const lo = cl >>> 0;
        const hi = Math.floor(cl / 4294967296) >>> 0;
        finish(resp.status, lo, hi);
      } else {
        finish(resp.status, 0, 0);
      }
    } catch {
      finish(-1, 0, 0);
    }
    return;
  }

  if (m.type === 'get') {
    try {
      const resp = await fetch(m.url);
      const ct = (resp.headers.get('content-type') || '').toLowerCase();
      const ab = await resp.arrayBuffer();
      const src = new Uint8Array(ab);
      const copied = Math.min(src.byteLength, payload.byteLength);
      if (copied > 0) {
        payload.set(src.subarray(0, copied), 0);
      }
      if (ct.includes('text/html') && resp.ok) {
        finish(-2, copied, 0);
        return;
      }
      finish(resp.status, copied, 0);
    } catch {
      finish(-1, 0, 0);
    }
  }
}

self.onmessage = (ev: MessageEvent) => {
  const m = ev.data as { type: string; sab?: SharedArrayBuffer; port?: MessagePort };
  if (m.type === 'init' && m.sab) {
    ctrl = new Int32Array(m.sab, 0, 16);
    payload = new Uint8Array(m.sab, 64);
    if (m.port) {
      m.port.onmessage = (reqEv) => {
        void handleRequest(reqEv);
      };
      m.port.start();
    }
    return;
  }
  void handleRequest(ev);
};
