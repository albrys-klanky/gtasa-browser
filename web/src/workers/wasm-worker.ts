/**
 * Dedicated Web Worker running GTA:SA Wasm runtime + synchronous streaming VFS
 * for huge archives (gta3.img, gta_int.img, player.img, cutscene.img).
 */
import createGtaWasm, { type GtaWasmModule } from '../wasm/gtasa_rt_web.js';
import { normalizeGamePath } from './path-normalizer';

interface StreamEntry {
  kind: 'file' | 'http';
  file?: File;
  url?: string;
  size: number;
}

const BLOCK_SIZE = 128 * 1024; // 128 KiB
const MAX_CACHE_BLOCKS = 2048; // 256 MiB LRU cache
let rangeErrLogs = 0;

let sliceSab: SharedArrayBuffer | null = null;
let sliceCtrl: Int32Array | null = null;
let slicePayload: Uint8Array | null = null;
let slicePort: MessagePort | null = null;
const errDecoder = new TextDecoder();

const lruCache = new Map<string, Uint8Array>();
const streamFiles = new Map<string, File>();
const openStreams = new Map<number, StreamEntry>();
const sizeCache = new Map<string, number>();
let nextStreamId = 1;
let devAssetsEnabled = false;
let readerSync: FileReaderSync | null = null;

function normRelPath(raw: string): string {
  return normalizeGamePath(raw).replace(/^\/+/, '').toLowerCase();
}

function lruGet(key: string): Uint8Array | undefined {
  const val = lruCache.get(key);
  if (!val) return undefined;
  lruCache.delete(key);
  lruCache.set(key, val);
  return val;
}

function lruSet(key: string, data: Uint8Array): void {
  if (lruCache.has(key)) lruCache.delete(key);
  lruCache.set(key, data);
  while (lruCache.size > MAX_CACHE_BLOCKS) {
    const oldest = lruCache.keys().next().value;
    if (oldest !== undefined) lruCache.delete(oldest);
    else break;
  }
}

function probeHttpSize(relPath: string): number {
  const cached = sizeCache.get(relPath);
  if (cached !== undefined) return cached;
  const url = `/dev-test/assets/${relPath}`;

  if (slicePort && sliceCtrl) {
    Atomics.store(sliceCtrl, 0, 0);
    slicePort.postMessage({ type: 'head', url });
    const waitRes = Atomics.wait(sliceCtrl, 0, 0, 10000);
    if (waitRes !== 'timed-out') {
      const status = Atomics.load(sliceCtrl, 1);
      if (status >= 200 && status < 300) {
        const lo = Atomics.load(sliceCtrl, 2) >>> 0;
        const hi = Atomics.load(sliceCtrl, 3) >>> 0;
        const cl = lo + hi * 4294967296;
        if (cl > 0) {
          sizeCache.set(relPath, cl);
          return cl;
        }
      }
      sizeCache.set(relPath, -1);
      return -1;
    }
    if (rangeErrLogs < 10) {
      rangeErrLogs++;
      postLog(`HEAD timeout for ${relPath}`);
    }
    sizeCache.set(relPath, -1);
    return -1;
  }

  try {
    const xhr = new XMLHttpRequest();
    xhr.open('HEAD', url, false);
    xhr.send();
    if (xhr.status >= 200 && xhr.status < 300) {
      const ct = (xhr.getResponseHeader('Content-Type') || '').toLowerCase();
      if (ct.includes('text/html')) {
        sizeCache.set(relPath, -1);
        return -1;
      }
      const cl = Number(xhr.getResponseHeader('Content-Length') || '0');
      if (Number.isFinite(cl) && cl > 0) {
        sizeCache.set(relPath, cl);
        return cl;
      }
    }
  } catch {
    // fall through
  }
  sizeCache.set(relPath, -1);
  return -1;
}

function readHttpBlock(url: string, relPath: string, blockIdx: number, totalSize: number): Uint8Array | null {
  const key = `${relPath}:${blockIdx}`;
  const hit = lruGet(key);
  if (hit) return hit;

  const start = blockIdx * BLOCK_SIZE;
  if (start >= totalSize) return null;
  const end = Math.min(totalSize - 1, start + BLOCK_SIZE - 1);
  const expectedLen = end - start + 1;
  const sliceUrl = `${url}?s=${start}&e=${end}`;
  let lastErr = '';

  if (slicePort && sliceCtrl && slicePayload) {
    for (let attempt = 0; attempt < 2; attempt++) {
      Atomics.store(sliceCtrl, 0, 0);
      slicePort.postMessage({ type: 'get', url: sliceUrl });
      const waitRes = Atomics.wait(sliceCtrl, 0, 0, 10000);
      if (waitRes === 'timed-out') {
        lastErr = 'SAB fetch timeout';
        continue;
      }
      const status = Atomics.load(sliceCtrl, 1);
      const len = Atomics.load(sliceCtrl, 2);
      if ((status === 200 || status === 206) && len > 0) {
        const take = Math.min(len, expectedLen);
        const copy = new Uint8Array(take);
        copy.set(slicePayload.subarray(0, take));
        lruSet(key, copy);
        return copy;
      }
      let snippet = '';
      if (len > 0) {
        snippet = errDecoder.decode(slicePayload.slice(0, Math.min(len, 120))).replace(/\s+/g, ' ').trim();
      }
      lastErr = status === -2
        ? `unexpected text/html (${snippet})`
        : status === -1
          ? 'network error'
          : `HTTP ${status}${snippet ? ` (${snippet})` : ''}`;
    }
    if (rangeErrLogs < 10) {
      rangeErrLogs++;
      postLog(`Slice read failed for ${relPath} [${start}-${end}]: ${lastErr}`);
    }
    return null;
  }

  for (let attempt = 0; attempt < 2; attempt++) {
    try {
      const xhr = new XMLHttpRequest();
      xhr.open('GET', sliceUrl, false);
      xhr.responseType = 'arraybuffer';
      xhr.send();
      if (xhr.status === 200 || xhr.status === 206) {
        const ct = (xhr.getResponseHeader('Content-Type') || '').toLowerCase();
        if (ct.includes('text/html')) {
          lastErr = `unexpected text/html`;
          continue;
        }
        const buf = new Uint8Array(xhr.response as ArrayBuffer);
        const slice = buf.byteLength === expectedLen ? buf : buf.subarray(0, expectedLen);
        const copy = new Uint8Array(slice.byteLength);
        copy.set(slice);
        lruSet(key, copy);
        return copy;
      }
      lastErr = `HTTP ${xhr.status}`;
    } catch (err) {
      lastErr = String(err);
    }
  }
  if (rangeErrLogs < 10) {
    rangeErrLogs++;
    postLog(`Slice read failed for ${relPath} [${start}-${end}]: ${lastErr}`);
  }
  return null;
}

// Expose synchronous VFS hooks for Emscripten EM_JS imports
const g = globalThis as unknown as Record<string, unknown>;

g.__gtasaStreamOpen = (rawPath: string): number => {
  const rel = normRelPath(rawPath);
  if (!rel) return -1;
  let mounted = streamFiles.get(rel);
  if (!mounted && rel.startsWith('audio/streams/')) {
    mounted = streamFiles.get('audio/streams/aa');
  }
  if (mounted) {
    const id = nextStreamId++;
    openStreams.set(id, { kind: 'file', file: mounted, size: mounted.size });
    return id;
  }
  if (devAssetsEnabled) {
    const sz = probeHttpSize(rel);
    if (sz > 0) {
      const id = nextStreamId++;
      openStreams.set(id, { kind: 'http', url: `/dev-test/assets/${rel}`, size: sz });
      return id;
    }
  }
  return -1;
};

g.__gtasaStreamSize = (id: number): number => {
  const entry = openStreams.get(id);
  return entry ? entry.size : -1;
};

g.__gtasaStreamPread = (id: number, offLo: number, offHi: number, dstPtr: number, len: number): number => {
  if (!wasmMod || len <= 0) return 0;
  const entry = openStreams.get(id);
  if (!entry) return 0;
  const offset = (offLo >>> 0) + (offHi >>> 0) * 4294967296;
  if (offset >= entry.size) return 0;
  const toRead = Math.min(len, entry.size - offset);

  if (entry.kind === 'file' && entry.file) {
    if (!readerSync && typeof FileReaderSync !== 'undefined') {
      readerSync = new FileReaderSync();
    }
    if (!readerSync) return 0;
    const ab = readerSync.readAsArrayBuffer(entry.file.slice(offset, offset + toRead));
    const bytes = new Uint8Array(ab);
    wasmMod.HEAPU8.set(bytes, dstPtr);
    return bytes.byteLength;
  }

  if (entry.kind === 'http' && entry.url) {
    const rel = entry.url.slice('/dev-test/assets/'.length);
    let written = 0;
    while (written < toRead) {
      const cur = offset + written;
      const bIdx = Math.floor(cur / BLOCK_SIZE);
      const bOff = cur - bIdx * BLOCK_SIZE;
      const block = readHttpBlock(entry.url, rel, bIdx, entry.size);
      if (!block || bOff >= block.byteLength) break;
      const take = Math.min(toRead - written, block.byteLength - bOff);
      wasmMod.HEAPU8.set(block.subarray(bOff, bOff + take), dstPtr + written);
      written += take;
    }
    return written;
  }
  return 0;
};

g.__gtasaStreamClose = (id: number): void => {
  openStreams.delete(id);
};

let wasmMod: GtaWasmModule | null = null;
let wasmRt = 0;
let running = false;
const yieldChannel = new MessageChannel();
yieldChannel.port1.onmessage = () => {
  if (running) pumpLoop();
};
let tStart = 0;
let lastStatsMs = 0;
let lastPresent = 0;

function postLog(message: string): void {
  self.postMessage({ type: 'log', message });
}

function registerVfs(mod: GtaWasmModule, rt: number, relPath: string, data: Uint8Array): void {
  const pLen = relPath.length * 4 + 1;
  const pPtr = mod._malloc(pLen);
  mod.stringToUTF8(relPath, pPtr, pLen);
  const dPtr = data.byteLength > 0 ? mod._malloc(data.byteLength) : 0;
  if (dPtr) mod.HEAPU8.set(data, dPtr);
  mod._gtasa_vfs_register_file(rt, pPtr, dPtr, data.byteLength);
  if (dPtr) mod._free(dPtr);
  mod._free(pPtr);
}

function stopLoop(): void {
  running = false;
}

function pumpLoop(): void {
  if (!running || !wasmMod || !wasmRt) return;
  const mod = wasmMod;
  const rt = wasmRt;

  const frameStart = performance.now();
  let alive = 1;
  while (alive) {
    alive = mod._gtasa_step_batch(rt, 200000);
    const curPresent = mod._gtasa_get_present_count(rt) >>> 0;
    if (curPresent !== lastPresent) {
      lastPresent = curPresent;
      break;
    }
    if (performance.now() - frameStart >= 24) break;
  }

  const cp = mod._gtasa_get_cmd_buf_ptr(rt) >>> 0;
  const cl = mod._gtasa_get_cmd_buf_len(rt) >>> 0;
  if (cp && cl) {
    const copy = new Uint8Array(cl);
    copy.set(mod.HEAPU8.subarray(cp, cp + cl));
    mod._gtasa_clear_cmd_buf(rt);
    (self as unknown as DedicatedWorkerGlobalScope).postMessage(
      { type: 'frame', buffer: copy.buffer },
      [copy.buffer],
    );
  }

  const now = performance.now();
  if (!alive || now - lastStatsMs >= 200) {
    lastStatsMs = now;
    const curInsn32 = mod._gtasa_get_insn_count(rt) >>> 0;
    totalInsns += (curInsn32 - prevInsn32) >>> 0;
    prevInsn32 = curInsn32;
    const insns = totalInsns;
    const apis = mod._gtasa_get_api_count(rt) >>> 0;
    const d3d = mod._gtasa_get_d3d9_calls(rt) >>> 0;
    const gs = mod._gtasa_get_game_state(rt) >>> 0;
    const pres = mod._gtasa_get_present_count(rt) >>> 0;
    const eip = (mod._gtasa_get_eip(rt) >>> 0).toString(16);
    const dtSec = Math.max(0.001, (now - tStart) / 1000);
    const mips = insns / 1e6 / dtSec;
    let cjPos: [number, number, number] | null = null;
    if (gs === 9 && cjPosPtr) {
      if (mod._gtasa_get_player_pos(rt, cjPosPtr)) {
        const f = new Float32Array(mod.HEAPU8.buffer, mod.HEAPU8.byteOffset + cjPosPtr, 3);
        cjPos = [f[0], f[1], f[2]];
      }
    }
    self.postMessage({
      type: 'stats',
      gs,
      pres,
      insns,
      mips,
      apis,
      d3d,
      eip,
      cjPos,
      alive: Boolean(alive),
      status: alive ? 'running' : mod.UTF8ToString(mod._gtasa_get_status_str(rt)),
    });
    if (!alive) {
      stopLoop();
      return;
    }
  }

  yieldChannel.port2.postMessage(null);
}

let cjPosPtr = 0;
let totalInsns = 0;
let prevInsn32 = 0;

function pulseKey(vk: number, dik: number, ms: number): void {
  if (!wasmMod || !wasmRt) return;
  wasmMod._gtasa_set_key(wasmRt, vk, dik, 1);
  self.setTimeout(() => {
    wasmMod?._gtasa_set_key(wasmRt, vk, dik, 0);
  }, ms);
}

self.onmessage = async (ev: MessageEvent) => {
  const m = ev.data as {
    type: string;
    mountedFiles?: Array<{ path: string; file: File }>;
    sliceSab?: SharedArrayBuffer;
    slicePort?: MessagePort;
    vk?: number;
    dik?: number;
    down?: number;
    dx?: number;
    dy?: number;
    buttons?: number;
  };

  try {
    if (m.type === 'boot') {
      stopLoop();
      if (m.sliceSab && m.slicePort) {
        sliceSab = m.sliceSab;
        sliceCtrl = new Int32Array(sliceSab, 0, 16);
        slicePayload = new Uint8Array(sliceSab, 64);
        slicePort = m.slicePort;
        slicePort.start();
      } else {
        slicePort = null;
        sliceCtrl = null;
        slicePayload = null;
        sliceSab = null;
      }
      if (!wasmMod) {
        self.postMessage({ type: 'status', text: 'Loading Wasm...' });
        wasmMod = await createGtaWasm({
          locateFile: (path: string) => new URL(`${import.meta.env.BASE_URL}wasm/${path}`, self.location.origin).href,
        });
      }
      if (!wasmRt) {
        wasmRt = wasmMod._gtasa_create();
        if (!wasmRt) throw new Error('gtasa_create() returned null');
      }
      if (!cjPosPtr) {
        cjPosPtr = wasmMod._malloc(12);
      }
      const mod = wasmMod;
      const rt = wasmRt;

      streamFiles.clear();
      openStreams.clear();
      lruCache.clear();
      sizeCache.clear();
      rangeErrLogs = 0;

      let exeBytes: Uint8Array;
      let vfsCount = 0;

      if (m.mountedFiles && m.mountedFiles.length > 0) {
        devAssetsEnabled = false;
        const exeEntry = m.mountedFiles.find((f) => normRelPath(f.path).endsWith('gta_sa.exe'));
        if (!exeEntry) throw new Error('No gta_sa.exe found in mounted folder');
        exeBytes = new Uint8Array(await exeEntry.file.arrayBuffer());
        let hasStreamAa = false;
        for (const mf of m.mountedFiles) {
          const norm = normRelPath(mf.path);
          if (norm.endsWith('.exe')) continue;
          if (norm === 'audio/streams/aa') hasStreamAa = true;
          if (mf.file.size <= 8 * 1024 * 1024) {
            registerVfs(mod, rt, norm, new Uint8Array(await mf.file.arrayBuffer()));
            vfsCount++;
          } else {
            streamFiles.set(norm, mf.file);
          }
        }
        if (!hasStreamAa) {
          registerVfs(mod, rt, 'audio/streams/aa', new Uint8Array(65536));
          vfsCount++;
          postLog('Registered synthetic 64 KiB fallback for missing audio/streams/aa');
        }
        postLog(`Mounted ${vfsCount} VFS files + ${streamFiles.size} streamed files`);
      } else {
        devAssetsEnabled = true;
        postLog('Loading /dev-test/gta_sa.exe + asset bundle into Worker VFS...');
        const exeResp = await fetch('/dev-test/gta_sa.exe');
        if (!exeResp.ok) {
          throw new Error(
            "No game folder mounted. Click 'Open Game Folder' (or 'Select Folder (Fallback)') and select your GTA: San Andreas folder containing gta_sa.exe, then click 'Boot GTA_SA.EXE (Wasm)'.",
          );
        }
        exeBytes = new Uint8Array(await exeResp.arrayBuffer());
        const bResp = await fetch('/dev-test/assets-bundle.bin');
        if (bResp.ok) {
          const bundleBuf = await bResp.arrayBuffer();
          const dv = new DataView(bundleBuf);
          const u8 = new Uint8Array(bundleBuf);
          const decoder = new TextDecoder();
          const count = dv.getUint32(0, true);
          let off = 4;
          for (let i = 0; i < count && off + 8 <= u8.byteLength; i++) {
            const pLen = dv.getUint32(off, true);
            off += 4;
            const rel = decoder.decode(u8.subarray(off, off + pLen));
            off += pLen;
            const dLen = dv.getUint32(off, true);
            off += 4;
            const data = u8.subarray(off, off + dLen);
            off += dLen;
            registerVfs(mod, rt, rel, data);
            vfsCount++;
          }
          postLog(`Loaded ${vfsCount} real assets from single bundle into VFS (large .img streamed on demand)...`);
        }
        const preResp = await fetch('/dev-test/stream-preload.bin');
        if (preResp.ok) {
          const preBuf = await preResp.arrayBuffer();
          const dv = new DataView(preBuf);
          const u8 = new Uint8Array(preBuf);
          const decoder = new TextDecoder();
          const fCount = dv.getUint32(0, true);
          let off = 4;
          let blockTotal = 0;
          for (let f = 0; f < fCount && off + 4 <= u8.byteLength; f++) {
            const rLen = dv.getUint32(off, true);
            off += 4;
            const rel = decoder.decode(u8.subarray(off, off + rLen));
            off += rLen;
            const fSize = dv.getFloat64(off, true);
            off += 8;
            const bCount = dv.getUint32(off, true);
            off += 4;
            if (fSize > 0) sizeCache.set(rel, fSize);
            for (let b = 0; b < bCount && off + 8 <= u8.byteLength; b++) {
              const bIdx = dv.getUint32(off, true);
              off += 4;
              const dLen = dv.getUint32(off, true);
              off += 4;
              const copy = new Uint8Array(dLen);
              copy.set(u8.subarray(off, off + dLen));
              off += dLen;
              lruSet(`${rel}:${bIdx}`, copy);
              blockTotal++;
            }
          }
          postLog(`Preloaded ${blockTotal} streamed blocks across ${fCount} archives into LRU cache`);
        }
      }

      const ptr = mod._malloc(exeBytes.byteLength);
      mod.HEAPU8.set(exeBytes, ptr);
      const imports = mod._gtasa_load_pe(rt, ptr, exeBytes.byteLength);
      mod._free(ptr);
      if (imports < 0) throw new Error(`gtasa_load_pe failed: ${imports}`);

      postLog(`Worker loaded GTA_SA.EXE (${imports} IAT imports, ${vfsCount} VFS files). Running...`);
      tStart = performance.now();
      lastStatsMs = 0;
      totalInsns = 0;
      prevInsn32 = mod._gtasa_get_insn_count(rt) >>> 0;
      lastPresent = mod._gtasa_get_present_count(rt) >>> 0;
      running = true;
      self.postMessage({ type: 'started' });
      pumpLoop();
    } else if (m.type === 'stop') {
      stopLoop();
      self.postMessage({ type: 'stopped' });
    } else if (m.type === 'key' && wasmMod && wasmRt) {
      wasmMod._gtasa_set_key(wasmRt, m.vk ?? 0, m.dik ?? 0, m.down ?? 0);
    } else if (m.type === 'mouse' && wasmMod && wasmRt) {
      wasmMod._gtasa_set_mouse(wasmRt, m.dx ?? 0, m.dy ?? 0, m.buttons ?? 0);
    } else if (m.type === 'skipSplash' && wasmMod && wasmRt) {
      wasmMod._gtasa_set_key(wasmRt, 0x0d, 0x1c, 1);
      wasmMod._gtasa_set_key(wasmRt, 0x20, 0x39, 1);
      wasmMod._gtasa_set_mouse(wasmRt, 0, 0, 1);
      postLog('Sent Enter/Space/Click pulse to skip splash');
      self.setTimeout(() => {
        wasmMod?._gtasa_set_key(wasmRt, 0x0d, 0x1c, 0);
        wasmMod?._gtasa_set_key(wasmRt, 0x20, 0x39, 0);
        wasmMod?._gtasa_set_mouse(wasmRt, 0, 0, 0);
      }, 250);
    } else if (m.type === 'skipCutscene' && wasmMod && wasmRt) {
      postLog('Sending Space+Enter pulse to skip cutscene...');
      pulseKey(0x20, 0x39, 250);
      pulseKey(0x0d, 0x1c, 250);
    } else if (m.type === 'startNewGame' && wasmMod && wasmRt) {
      postLog('Starting New Game (Enter -> Start Game -> New Game)...');
      pulseKey(0x0d, 0x1c, 180);
      self.setTimeout(() => {
        pulseKey(0x0d, 0x1c, 180);
      }, 900);
    } else if (m.type === 'walkForward' && wasmMod && wasmRt) {
      postLog('Holding W + UP (forward) for 2.5s to move CJ...');
      pulseKey(0x57, 0x11, 2500);
      pulseKey(0x26, 0xC8, 2500);
    }
  } catch (err) {
    stopLoop();
    self.postMessage({ type: 'error', error: String(err) });
  }
};
