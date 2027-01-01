import { defineConfig, Plugin } from 'vite';
import react from '@vitejs/plugin-react';
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';

const isolationHeaders = {
  'Cross-Origin-Opener-Policy': 'same-origin',
  'Cross-Origin-Embedder-Policy': 'require-corp',
  'Cross-Origin-Resource-Policy': 'cross-origin',
};

function acceptsGzip(headers: Record<string, string | string[] | undefined>): boolean {
  const raw = headers['accept-encoding'];
  const val = Array.isArray(raw) ? raw.join(',') : raw || '';
  return val.includes('gzip');
}

function sendFileWithRange(req: { method?: string; url?: string; headers: Record<string, string | string[] | undefined> }, res: {
  statusCode: number;
  setHeader: (name: string, value: string | number) => void;
  end: (chunk?: string | Buffer) => void;
}, filePath: string) {
  const stat = fs.statSync(filePath);
  const total = stat.size;
  res.setHeader('Content-Type', 'application/octet-stream');
  res.setHeader('Cross-Origin-Resource-Policy', 'cross-origin');
  res.setHeader('Accept-Ranges', 'bytes');

  if (req.method === 'HEAD') {
    res.statusCode = 200;
    res.setHeader('Content-Length', total);
    res.end();
    return;
  }

  if (req.url && req.url.includes('?')) {
    const sp = new URL(req.url, 'http://localhost').searchParams;
    const sRaw = sp.get('s');
    const eRaw = sp.get('e');
    if (sRaw !== null && eRaw !== null && /^\d+$/.test(sRaw) && /^\d+$/.test(eRaw)) {
      const start = Number(sRaw);
      let end = Number(eRaw);
      if (Number.isFinite(start) && Number.isFinite(end) && start >= 0 && start < total && end >= start) {
        end = Math.min(end, total - 1);
        const len = end - start + 1;
        const buf = Buffer.allocUnsafe(len);
        const fd = fs.openSync(filePath, 'r');
        let got = 0;
        try {
          got = fs.readSync(fd, buf, 0, len, start);
        } finally {
          fs.closeSync(fd);
        }
        const slice = got === len ? buf : buf.subarray(0, got);
        res.statusCode = 200;
        res.setHeader('Cache-Control', 'public, max-age=3600');
        if (acceptsGzip(req.headers) && slice.length >= 4096) {
          const gz = zlib.gzipSync(slice, { level: 1 });
          res.setHeader('Content-Encoding', 'gzip');
          res.setHeader('Content-Length', gz.length);
          res.end(gz);
        } else {
          res.setHeader('Content-Length', slice.length);
          res.end(slice);
        }
        return;
      }
    }
  }

  const rawRange = req.headers.range;
  const range = Array.isArray(rawRange) ? rawRange[0] : rawRange;
  if (range && range.startsWith('bytes=')) {
    const match = /^bytes=(\d*)-(\d*)$/.exec(range.trim());
    if (match) {
      let start = match[1] ? Number(match[1]) : 0;
      let end = match[2] ? Number(match[2]) : total - 1;
      if (!match[1] && match[2]) {
        start = Math.max(0, total - Number(match[2]));
        end = total - 1;
      }
      if (start >= 0 && start < total && end >= start) {
        end = Math.min(end, total - 1);
        res.statusCode = 206;
        res.setHeader('Content-Range', `bytes ${start}-${end}/${total}`);
        res.setHeader('Content-Length', end - start + 1);
        fs.createReadStream(filePath, { start, end }).pipe(res as unknown as NodeJS.WritableStream);
        return;
      }
      res.statusCode = 416;
      res.setHeader('Content-Range', `bytes */${total}`);
      res.end();
      return;
    }
  }

  res.statusCode = 200;
  res.setHeader('Content-Length', total);
  fs.createReadStream(filePath).pipe(res as unknown as NodeJS.WritableStream);
}

function devTestAssetsPlugin(): Plugin {
  const exePath = '/home/antigravity/gtasa-dvd/GTA_SA.EXE';
  const realAssetsRoot = '/home/antigravity/gtasa-assets';
  const fallbackAssetsRoot = '/home/antigravity/gtasa-test-assets';
  const getAssetsRoot = () => (
    fs.existsSync(path.join(realAssetsRoot, 'models', 'gta3.img'))
      ? realAssetsRoot
      : fallbackAssetsRoot
  );
  const skipExts = new Set(['.exe', '.dll', '.pak', '.bik', '.mpg', '.wmv', '.avi']);
  const maxPreloadBytes = 8 * 1024 * 1024;
  let cachedBundleRaw: Buffer | null = null;
  let cachedBundleGz: Buffer | null = null;
  let cachedBundleRoot = '';

  const listAssetFiles = (assetsRoot: string): string[] => {
    const files: string[] = [];
    const walk = (dir: string, rel: string) => {
      for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
        const r = rel ? `${rel}/${ent.name}` : ent.name;
        const full = path.join(dir, ent.name);
        let st: fs.Stats;
        try {
          st = fs.statSync(full);
        } catch {
          continue;
        }
        if (st.isDirectory()) {
          // Skip huge streaming SFX banks during initial MEMFS preload (keep audio/streams/aa)
          if (r.toLowerCase() === 'audio/sfx') continue;
          walk(full, r);
        } else if (st.isFile()) {
          const ext = path.extname(ent.name).toLowerCase();
          if (!skipExts.has(ext) && st.size <= maxPreloadBytes) {
            files.push(r);
          }
        }
      }
    };
    walk(assetsRoot, '');
    return files;
  };

  const getBundle = (assetsRoot: string): { raw: Buffer; gz: Buffer } => {
    if (cachedBundleRaw && cachedBundleGz && cachedBundleRoot === assetsRoot) {
      return { raw: cachedBundleRaw, gz: cachedBundleGz };
    }
    const files = listAssetFiles(assetsRoot);
    const chunks: Buffer[] = [];
    const hdr = Buffer.allocUnsafe(4);
    hdr.writeUInt32LE(files.length, 0);
    chunks.push(hdr);
    for (const rel of files) {
      const pathBuf = Buffer.from(rel, 'utf8');
      const dataBuf = fs.readFileSync(path.join(assetsRoot, rel));
      const pLen = Buffer.allocUnsafe(4);
      pLen.writeUInt32LE(pathBuf.length, 0);
      const dLen = Buffer.allocUnsafe(4);
      dLen.writeUInt32LE(dataBuf.length, 0);
      chunks.push(pLen, pathBuf, dLen, dataBuf);
    }
    cachedBundleRaw = Buffer.concat(chunks);
    cachedBundleGz = zlib.gzipSync(cachedBundleRaw, { level: 1 });
    cachedBundleRoot = assetsRoot;
    return { raw: cachedBundleRaw, gz: cachedBundleGz };
  };

  let cachedPreloadRaw: Buffer | null = null;
  let cachedPreloadGz: Buffer | null = null;
  let cachedPreloadMtime = 0;
  const preloadJsonPath = path.resolve(process.cwd(), 'stream-preload-blocks.json');

  const resolveCaseInsensitive = (rootDir: string, relPath: string): string | null => {
    const direct = path.resolve(rootDir, relPath);
    if (fs.existsSync(direct)) return direct;
    const segs = relPath.split(/[\\/]+/).filter((s) => s && s !== '.' && s !== '..');
    let cur = rootDir;
    for (const seg of segs) {
      let entries: string[];
      try {
        entries = fs.readdirSync(cur);
      } catch {
        return null;
      }
      const target = seg.toLowerCase();
      const match = entries.find((e) => e.toLowerCase() === target);
      if (!match) return null;
      cur = path.join(cur, match);
    }
    return cur;
  };

  const getStreamPreload = (assetsRoot: string): { raw: Buffer; gz: Buffer } | null => {
    if (!fs.existsSync(preloadJsonPath)) return null;
    const mtime = fs.statSync(preloadJsonPath).mtimeMs;
    if (cachedPreloadRaw && cachedPreloadGz && cachedPreloadMtime === mtime) {
      return { raw: cachedPreloadRaw, gz: cachedPreloadGz };
    }
    const spec = JSON.parse(fs.readFileSync(preloadJsonPath, 'utf8')) as {
      blockSize: number;
      files: Record<string, { size: number; blocks: number[] }>;
    };
    const bs = spec.blockSize || 131072;
    const entries = Object.entries(spec.files || {});
    const chunks: Buffer[] = [];
    const fCnt = Buffer.allocUnsafe(4);
    fCnt.writeUInt32LE(entries.length, 0);
    chunks.push(fCnt);
    for (const [rel, meta] of entries) {
      const resolved = resolveCaseInsensitive(assetsRoot, rel);
      const relBuf = Buffer.from(rel, 'utf8');
      const rLen = Buffer.allocUnsafe(4);
      rLen.writeUInt32LE(relBuf.length, 0);
      const szBuf = Buffer.allocUnsafe(8);
      szBuf.writeDoubleLE(meta.size, 0);
      const bCnt = Buffer.allocUnsafe(4);
      const validBlocks = resolved && fs.existsSync(resolved) ? meta.blocks : [];
      bCnt.writeUInt32LE(validBlocks.length, 0);
      chunks.push(rLen, relBuf, szBuf, bCnt);
      if (validBlocks.length > 0 && resolved) {
        const fd = fs.openSync(resolved, 'r');
        try {
          for (const bIdx of validBlocks) {
            const start = bIdx * bs;
            const len = Math.min(bs, Math.max(0, meta.size - start));
            const bBuf = Buffer.allocUnsafe(len);
            const got = len > 0 ? fs.readSync(fd, bBuf, 0, len, start) : 0;
            const slice = got === len ? bBuf : bBuf.subarray(0, got);
            const bHdr = Buffer.allocUnsafe(8);
            bHdr.writeUInt32LE(bIdx, 0);
            bHdr.writeUInt32LE(slice.length, 4);
            chunks.push(bHdr, slice);
          }
        } finally {
          fs.closeSync(fd);
        }
      }
    }
    cachedPreloadRaw = Buffer.concat(chunks);
    cachedPreloadGz = zlib.gzipSync(cachedPreloadRaw, { level: 1 });
    cachedPreloadMtime = mtime;
    return { raw: cachedPreloadRaw, gz: cachedPreloadGz };
  };

  return {
    name: 'gtasa-dev-test-assets',
    configureServer(server) {
      server.middlewares.use((req, res, next) => {
        if (!req.url) return next();
        const assetsRoot = getAssetsRoot();
        if (req.url === '/dev-test/gta_sa.exe' && fs.existsSync(exePath)) {
          sendFileWithRange(req, res, exePath);
          return;
        }
        if (req.url === '/dev-test/assets-bundle.bin' && fs.existsSync(assetsRoot)) {
          const { raw, gz } = getBundle(assetsRoot);
          res.statusCode = 200;
          res.setHeader('Content-Type', 'application/octet-stream');
          res.setHeader('Cross-Origin-Resource-Policy', 'cross-origin');
          res.setHeader('Cache-Control', 'public, max-age=3600');
          if (acceptsGzip(req.headers)) {
            res.setHeader('Content-Encoding', 'gzip');
            res.setHeader('Content-Length', gz.length);
            res.end(gz);
          } else {
            res.setHeader('Content-Length', raw.length);
            res.end(raw);
          }
          return;
        }
        if (req.url === '/dev-test/stream-preload.bin' && fs.existsSync(assetsRoot)) {
          const pre = getStreamPreload(assetsRoot);
          if (!pre) {
            res.statusCode = 404;
            res.end('Not Found');
            return;
          }
          res.statusCode = 200;
          res.setHeader('Content-Type', 'application/octet-stream');
          res.setHeader('Cross-Origin-Resource-Policy', 'cross-origin');
          res.setHeader('Cache-Control', 'public, max-age=3600');
          if (acceptsGzip(req.headers)) {
            res.setHeader('Content-Encoding', 'gzip');
            res.setHeader('Content-Length', pre.gz.length);
            res.end(pre.gz);
          } else {
            res.setHeader('Content-Length', pre.raw.length);
            res.end(pre.raw);
          }
          return;
        }
        if (req.url === '/dev-test/assets-manifest.json' && fs.existsSync(assetsRoot)) {
          const files = listAssetFiles(assetsRoot);
          res.setHeader('Content-Type', 'application/json');
          res.end(JSON.stringify({ root: assetsRoot === realAssetsRoot ? 'real' : 'synthetic', files }));
          return;
        }
        if (req.url.startsWith('/dev-test/assets/') && fs.existsSync(assetsRoot)) {
          const urlPath = req.url.split('?')[0];
          const rel = decodeURIComponent(urlPath.slice('/dev-test/assets/'.length));
          const resolveCaseInsensitive = (rootDir: string, relPath: string): string | null => {
            const direct = path.resolve(rootDir, relPath);
            if (fs.existsSync(direct)) return direct;
            const segs = relPath.split(/[\\/]+/).filter((s) => s && s !== '.' && s !== '..');
            let cur = rootDir;
            for (const seg of segs) {
              let entries: string[];
              try {
                entries = fs.readdirSync(cur);
              } catch {
                return null;
              }
              const target = seg.toLowerCase();
              const match = entries.find((e) => e.toLowerCase() === target);
              if (!match) return null;
              cur = path.join(cur, match);
            }
            return cur;
          };
          const resolved = resolveCaseInsensitive(assetsRoot, rel);
          const realBase = fs.realpathSync(assetsRoot);
          if (resolved && fs.existsSync(resolved)) {
            const resolvedReal = fs.realpathSync(resolved);
            const allowed =
              resolvedReal.startsWith(realBase) ||
              resolvedReal.startsWith('/home/antigravity/gtasa-assets-raw');
            if (allowed && fs.statSync(resolved).isFile()) {
              sendFileWithRange(req, res, resolved);
              return;
            }
          }
          res.statusCode = 404;
          res.end('Not Found');
          return;
        }
        next();
      });
    },
  };
}

export default defineConfig({
  base: process.env.VITE_BASE || '/',
  plugins: [react(), devTestAssetsPlugin()],
  server: {
    port: 5173,
    headers: isolationHeaders,
  },
  preview: {
    port: 4173,
    headers: isolationHeaders,
  },
  build: {
    target: 'es2022',
    sourcemap: true,
  },
  worker: {
    format: 'es',
  },
});
