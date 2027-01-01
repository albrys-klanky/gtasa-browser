/// <reference lib="webworker" />
import {
  AssetErr,
  AssetOp,
  CONTROL_HEADER_BYTES,
  State,
  Slot,
  decodeOffset,
} from './asset-protocol';
import { FileBlockCache } from './lru-cache';
import { normalizeGamePath } from './path-normalizer';

interface OpenHandle {
  path: string;
  size: number;
  file?: File;
  url?: string;
  cache: FileBlockCache;
}

const textDecoder = new TextDecoder();
const readerSync = new FileReaderSync();

let ctrl: Int32Array | null = null;
let payload: Uint8Array | null = null;
let filesByPath = new Map<string, File>();
let httpBaseUrl: string | null = null;
let nextHandle = 1;
const openHandles = new Map<number, OpenHandle>();

function fetchRangeSync(url: string, start: number, len: number): Uint8Array {
  const end = start + len - 1;
  const xhr = new XMLHttpRequest();
  xhr.open('GET', url, false);
  xhr.responseType = 'arraybuffer';
  xhr.setRequestHeader('Range', `bytes=${start}-${end}`);
  xhr.send();
  if (xhr.status === 206 || xhr.status === 200) {
    return new Uint8Array(xhr.response as ArrayBuffer);
  }
  throw new Error(`HTTP range fetch failed: ${xhr.status}`);
}

function readBlockFromHandle(h: OpenHandle, blockOffset: number, blockLen: number): Uint8Array {
  if (h.file) {
    const slice = h.file.slice(blockOffset, blockOffset + blockLen);
    return new Uint8Array(readerSync.readAsArrayBuffer(slice));
  }
  if (h.url) {
    return fetchRangeSync(h.url, blockOffset, blockLen);
  }
  return new Uint8Array(0);
}

function handleRequest(): void {
  if (!ctrl || !payload) return;
  const op = Atomics.load(ctrl, Slot.Op) as AssetOp;
  const handle = Atomics.load(ctrl, Slot.Handle);
  const length = Atomics.load(ctrl, Slot.Length);
  const offset = decodeOffset(ctrl);

  let result = 0;
  let resultHi = 0;

  try {
    if (op === AssetOp.Open) {
      const path = normalizeGamePath(textDecoder.decode(payload.subarray(0, length)));
      const file = filesByPath.get(path);
      if (file) {
        const id = nextHandle++;
        openHandles.set(id, {
          path,
          size: file.size,
          file,
          cache: new FileBlockCache(file.size),
        });
        result = id;
      } else if (httpBaseUrl) {
        const url = `${httpBaseUrl.replace(/\/+$/, '')}/${path}`;
        const xhr = new XMLHttpRequest();
        xhr.open('HEAD', url, false);
        xhr.send();
        if (xhr.status >= 200 && xhr.status < 300) {
          const size = Number(xhr.getResponseHeader('Content-Length') || '0');
          const id = nextHandle++;
          openHandles.set(id, {
            path,
            size,
            url,
            cache: new FileBlockCache(size),
          });
          result = id;
        } else {
          result = AssetErr.NotFound;
        }
      } else {
        result = AssetErr.NotFound;
      }
    } else if (op === AssetOp.Stat) {
      const path = normalizeGamePath(textDecoder.decode(payload.subarray(0, length)));
      const file = filesByPath.get(path);
      if (file) {
        result = file.size >>> 0;
        resultHi = Math.floor(file.size / 0x1_0000_0000) >>> 0;
      } else {
        result = AssetErr.NotFound;
      }
    } else if (op === AssetOp.Read) {
      const h = openHandles.get(handle);
      if (!h) {
        result = AssetErr.BadHandle;
      } else if (length > payload.byteLength) {
        result = AssetErr.TooLarge;
      } else {
        const data = h.cache.readSync(offset, length, (bo, bl) =>
          readBlockFromHandle(h, bo, bl),
        );
        payload.set(data, 0);
        result = data.byteLength;
      }
    } else if (op === AssetOp.Close) {
      const h = openHandles.get(handle);
      if (h) {
        h.cache.clear();
        openHandles.delete(handle);
      }
      result = 0;
    } else if (op === AssetOp.ListCount) {
      result = filesByPath.size;
    }
  } catch {
    result = AssetErr.IoError;
  }

  Atomics.store(ctrl, Slot.Result, result | 0);
  Atomics.store(ctrl, Slot.ResultHi, resultHi | 0);
  Atomics.store(ctrl, Slot.State, State.Response);
  Atomics.notify(ctrl, Slot.State, 1);
}

function runLoop(): void {
  if (!ctrl) return;
  while (true) {
    const state = Atomics.load(ctrl, Slot.State);
    if (state === State.Shutdown) break;
    if (state === State.Request) {
      handleRequest();
      continue;
    }
    Atomics.wait(ctrl, Slot.State, state);
  }
}

self.onmessage = (ev: MessageEvent) => {
  const msg = ev.data;
  if (msg.type === 'init') {
    const sab = msg.sab as SharedArrayBuffer;
    ctrl = new Int32Array(sab, 0, CONTROL_HEADER_BYTES / 4);
    payload = new Uint8Array(sab, CONTROL_HEADER_BYTES);
    httpBaseUrl = msg.httpBaseUrl ?? null;
    if (Array.isArray(msg.files)) {
      filesByPath = new Map();
      for (const entry of msg.files as Array<{ path: string; file: File }>) {
        filesByPath.set(normalizeGamePath(entry.path), entry.file);
      }
    }
    self.postMessage({ type: 'ready', fileCount: filesByPath.size });
    runLoop();
  } else if (msg.type === 'bench') {
    // Direct main-thread-triggered benchmark without blocking UI with Atomics.wait
    const target = msg.path as string | undefined;
    let file: File | undefined;
    if (target) {
      file = filesByPath.get(normalizeGamePath(target));
    } else {
      for (const f of filesByPath.values()) {
        if (!file || f.size > file.size) file = f;
      }
    }
    if (!file) {
      self.postMessage({ type: 'bench_result', error: 'No files mounted' });
      return;
    }
    const maxBytes = Math.min(file.size, 64 * 1024 * 1024);
    const cache = new FileBlockCache(file.size);
    const chunk = 64 * 1024;
    const t0 = performance.now();
    let totalRead = 0;
    for (let off = 0; off < maxBytes; off += chunk) {
      const len = Math.min(chunk, maxBytes - off);
      const buf = cache.readSync(off, len, (bo, bl) => {
        const s = file!.slice(bo, bo + bl);
        return new Uint8Array(readerSync.readAsArrayBuffer(s));
      });
      totalRead += buf.byteLength;
    }
    const dt = Math.max(0.001, (performance.now() - t0) / 1000);
    self.postMessage({
      type: 'bench_result',
      fileName: file.name,
      bytesRead: totalRead,
      seconds: dt,
      mbPerSec: totalRead / (1024 * 1024) / dt,
      cacheHits: cache.stats.hits,
      cacheMisses: cache.stats.misses,
    });
  }
};
