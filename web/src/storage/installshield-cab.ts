/**
 * Pure-TypeScript InstallShield v9/v10.5 CAB extractor for GTA: San Andreas DVD installers
 * (DATA1.HDR + DATA1.CAB..DATA4.CAB, e.g. hlm-gtasa/).
 *
 * Uses the exact unobfuscation formula verified against DATA3.CAB:
 *   r = ror8(b ^ 0xd5, 2)
 *   out = (r - (seed % 0x47)) & 0xff
 * and the browser-native DecompressionStream('deflate-raw') API.
 */
import { normalizeGamePath } from '../workers/path-normalizer';

export interface MountedGameFile {
  path: string;
  file: File;
}

export interface CabFileEntry {
  index: number;
  group: string;
  relPath: string;
  flags: number;
  expandedSize: number;
  compressedSize: number;
  dataOffset: number;
  volume: number;
}

export interface ExtractProgress {
  doneFiles: number;
  totalFiles: number;
  currentFile: string;
  bytesWritten: number;
}

const IS_MAGIC = 0x28635349; // "ISc("
const FILE_FLAG_SPLIT = 0x0001;
const FILE_FLAG_OBFUSCATED = 0x0002;
const FILE_FLAG_COMPRESSED = 0x0004;
const OPFS_DIR_NAME = 'gtasa-extracted';

const GAME_GROUPS = new Set([
  'GTA SA EXECUTABLE',
  'Root Data',
  'anim',
  'audio',
  'data',
  'models',
  'text',
]);

const GROUP_PREFIX: Record<string, string> = {
  'GTA SA EXECUTABLE': '',
  'Root Data': '',
  anim: 'anim',
  audio: 'audio',
  data: 'data',
  models: 'models',
  text: 'text',
};

const SKIP_AUDIO_SFX = new Set([
  'pain_a',
  'script',
  'spc_ea',
  'spc_fa',
  'spc_ga',
  'spc_na',
  'spc_pa',
]);

/**
 * Unobfuscates InstallShield v9/v10.5 data in place and returns the next seed (mod 0x47).
 */
export function unobfuscateInPlace(buf: Uint8Array, seedStart = 0): number {
  let seed = ((seedStart % 0x47) + 0x47) % 0x47;
  for (let i = 0; i < buf.length; i++) {
    const v = buf[i] ^ 0xd5;
    const r = ((v >>> 2) | (v << 6)) & 0xff;
    buf[i] = (r - seed) & 0xff;
    seed++;
    if (seed === 0x47) seed = 0;
  }
  return seed;
}

function readCString(bytes: Uint8Array, offset: number): string {
  if (offset < 0 || offset >= bytes.length) return '';
  let end = offset;
  while (end < bytes.length && bytes[end] !== 0) end++;
  return new TextDecoder('latin1').decode(bytes.subarray(offset, end));
}

function readU64(dv: DataView, offset: number): number {
  const lo = dv.getUint32(offset, true);
  const hi = dv.getUint32(offset + 4, true);
  return lo + hi * 0x1_0000_0000;
}

/**
 * Parses an InstallShield v9/v10.5 DATA1.HDR buffer and returns all game file entries.
 */
export function parseInstallShieldHeader(hdrBuf: ArrayBuffer): CabFileEntry[] {
  const dv = new DataView(hdrBuf);
  const bytes = new Uint8Array(hdrBuf);
  if (hdrBuf.byteLength < 0x240) throw new Error('DATA1.HDR is too small');
  if (dv.getUint32(0, true) !== IS_MAGIC) {
    throw new Error('Invalid InstallShield header magic (expected ISc()');
  }

  const cabDescOff = dv.getUint32(12, true);
  if (cabDescOff + 0x40 > hdrBuf.byteLength) {
    throw new Error('Invalid cab descriptor offset in DATA1.HDR');
  }

  const ftRelOff = dv.getUint32(cabDescOff + 0x0c, true);
  const dirCnt = dv.getUint32(cabDescOff + 0x1c, true);
  const fileCnt = dv.getUint32(cabDescOff + 0x28, true);
  const ftOff = cabDescOff + ftRelOff;
  if (ftOff + dirCnt * 4 + fileCnt * 0x57 > hdrBuf.byteLength) {
    throw new Error('DATA1.HDR file table exceeds buffer bounds');
  }

  const ftBytes = bytes.subarray(ftOff);
  const ftDv = new DataView(hdrBuf, ftOff);

  const dirs: string[] = [];
  for (let i = 0; i < dirCnt; i++) {
    dirs.push(readCString(ftBytes, ftDv.getUint32(i * 4, true)));
  }

  // Scan FileGroup descriptors inside [cabDescOff, ftOff] using the constant 0x1d730000 marker at +0x1c
  const baseBytes = bytes.subarray(cabDescOff, ftOff);
  const baseDv = new DataView(hdrBuf, cabDescOff, ftOff - cabDescOff);
  const groupForFile = new Map<number, string>();
  for (let off = 0; off + 0x20 <= baseBytes.length; off += 2) {
    if (baseDv.getUint32(off + 0x1c, true) !== 0x1d730000) continue;
    const nameOff = baseDv.getUint32(off, true);
    if (nameOff < 0x100 || nameOff >= baseBytes.length) continue;
    const groupName = readCString(baseBytes, nameOff);
    if (!GAME_GROUPS.has(groupName)) continue;
    const firstFile = baseDv.getUint16(off + 0x16, true);
    const lastFile = baseDv.getUint16(off + 0x1a, true);
    if (firstFile <= lastFile && lastFile < fileCnt) {
      for (let idx = firstFile; idx <= lastFile; idx++) {
        groupForFile.set(idx, groupName);
      }
    }
  }

  const entries: CabFileEntry[] = [];
  for (let i = 0; i < fileCnt; i++) {
    const group = groupForFile.get(i);
    if (!group) continue;
    const fdOff = dirCnt * 4 + i * 0x57;
    const flags = ftDv.getUint16(fdOff + 0x00, true);
    const expandedSize = readU64(ftDv, fdOff + 0x02);
    const compressedSize = readU64(ftDv, fdOff + 0x0a);
    const dataOffset = readU64(ftDv, fdOff + 0x12);
    const nameOff = ftDv.getUint32(fdOff + 0x3a, true);
    const dirIdx = ftDv.getUint16(fdOff + 0x3e, true);
    const volume = ftDv.getUint16(fdOff + 0x55, true);
    if (expandedSize === 0 && compressedSize === 0) continue;

    const fileName = readCString(ftBytes, nameOff);
    if (!fileName) continue;
    const subDir = (dirs[dirIdx] || '').replace(/\\/g, '/').replace(/^\/+|\/+$/g, '');
    const prefix = GROUP_PREFIX[group] ?? '';
    const joined = [prefix, subDir, fileName].filter(Boolean).join('/');
    const relPath = normalizeGamePath(joined);

    entries.push({
      index: i,
      group,
      relPath,
      flags,
      expandedSize,
      compressedSize,
      dataOffset,
      volume,
    });
  }
  return entries;
}

/**
 * Returns true if the mounted folder looks like an unpacked InstallShield GTA:SA DVD installer
 * (DATA1.HDR + DATA2.CAB/DATA3.CAB present, models/gta3.img not yet extracted).
 */
export function isInstallShieldInstaller(files: MountedGameFile[]): boolean {
  let hasHdr = false;
  let hasCab = false;
  let hasGta3Img = false;
  for (const f of files) {
    const norm = normalizeGamePath(f.path);
    if (norm === 'data1.hdr' || norm.endsWith('/data1.hdr')) hasHdr = true;
    else if (
      norm === 'data2.cab' ||
      norm.endsWith('/data2.cab') ||
      norm === 'data3.cab' ||
      norm.endsWith('/data3.cab')
    ) {
      hasCab = true;
    } else if (norm === 'models/gta3.img' || norm.endsWith('/models/gta3.img')) {
      hasGta3Img = true;
    }
  }
  return hasHdr && hasCab && !hasGta3Img;
}

/**
 * Inflates a single raw DEFLATE chunk using the browser's DecompressionStream API.
 */
export async function inflateRawChunk(chunk: Uint8Array): Promise<Uint8Array> {
  const ds = new DecompressionStream('deflate-raw');
  const writer = ds.writable.getWriter();
  const ab = chunk.slice().buffer;
  const writePromise = writer.write(ab).then(() => writer.close());
  const reader = ds.readable.getReader();
  const parts: Uint8Array[] = [];
  let total = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    if (value && value.byteLength > 0) {
      parts.push(value);
      total += value.byteLength;
    }
  }
  await writePromise;
  if (parts.length === 1) return parts[0];
  const out = new Uint8Array(total);
  let pos = 0;
  for (const p of parts) {
    out.set(p, pos);
    pos += p.byteLength;
  }
  return out;
}

function shouldExtractEntry(entry: CabFileEntry, haveExternalExe: boolean): boolean {
  if (entry.flags & FILE_FLAG_SPLIT) return false;
  if (entry.relPath === 'gta_sa.exe' && haveExternalExe) return false;
  if (entry.relPath === 'movies/gtatitles.mpg' || entry.relPath.endsWith('.mpg')) return false;
  if (entry.relPath.startsWith('audio/sfx/')) {
    const base = entry.relPath.slice('audio/sfx/'.length);
    if (SKIP_AUDIO_SFX.has(base)) return false;
  }
  return true;
}

/**
 * Streams a single CAB file entry to a writer callback using bounded memory buffers.
 */
export async function extractCabEntryToWriter(
  entry: CabFileEntry,
  volumes: Map<number, File>,
  writeChunk: (chunk: Uint8Array) => Promise<void>,
): Promise<void> {
  const vol = volumes.get(entry.volume);
  if (!vol) {
    throw new Error(`Missing volume DATA${entry.volume}.CAB for ${entry.relPath}`);
  }
  const obfuscated = (entry.flags & FILE_FLAG_OBFUSCATED) !== 0;
  const compressed = (entry.flags & FILE_FLAG_COMPRESSED) !== 0;

  if (!compressed) {
    const sliceLen = 2 * 1024 * 1024;
    let seed = 0;
    for (let off = 0; off < entry.expandedSize; off += sliceLen) {
      const end = Math.min(entry.expandedSize, off + sliceLen);
      const buf = new Uint8Array(await vol.slice(entry.dataOffset + off, entry.dataOffset + end).arrayBuffer());
      if (obfuscated) seed = unobfuscateInPlace(buf, seed);
      await writeChunk(buf);
    }
    return;
  }

  const readBlock = 4 * 1024 * 1024;
  let readPos = 0;
  let seed = 0;
  let pending = new Uint8Array(0);
  let pendingPos = 0;

  const ensureBytes = async (needed: number): Promise<boolean> => {
    while (pending.byteLength - pendingPos < needed) {
      if (readPos >= entry.compressedSize) return false;
      const take = Math.min(readBlock, entry.compressedSize - readPos);
      const next = new Uint8Array(
        await vol.slice(entry.dataOffset + readPos, entry.dataOffset + readPos + take).arrayBuffer(),
      );
      readPos += take;
      if (obfuscated) seed = unobfuscateInPlace(next, seed);
      const rem = pending.byteLength - pendingPos;
      const merged = new Uint8Array(rem + next.byteLength);
      if (rem > 0) merged.set(pending.subarray(pendingPos), 0);
      merged.set(next, rem);
      pending = merged;
      pendingPos = 0;
    }
    return true;
  };

  while (await ensureBytes(2)) {
    const clen = pending[pendingPos] | (pending[pendingPos + 1] << 8);
    pendingPos += 2;
    if (clen === 0) break;
    if (!(await ensureBytes(clen))) break;
    const compChunk = pending.subarray(pendingPos, pendingPos + clen);
    pendingPos += clen;
    const inflated = await inflateRawChunk(compChunk);
    await writeChunk(inflated);
  }
}

async function getOpfsRootDir(create: boolean): Promise<FileSystemDirectoryHandle | null> {
  if (!navigator.storage || !navigator.storage.getDirectory) return null;
  try {
    const root = await navigator.storage.getDirectory();
    return await root.getDirectoryHandle(OPFS_DIR_NAME, { create });
  } catch {
    return null;
  }
}

async function openOpfsFileWritable(
  baseDir: FileSystemDirectoryHandle,
  relPath: string,
): Promise<FileSystemWritableFileStream> {
  const parts = relPath.split('/').filter(Boolean);
  let cur = baseDir;
  for (let i = 0; i < parts.length - 1; i++) {
    cur = await cur.getDirectoryHandle(parts[i], { create: true });
  }
  const fh = await cur.getFileHandle(parts[parts.length - 1], { create: true });
  return await fh.createWritable();
}

async function walkOpfsDir(
  dir: FileSystemDirectoryHandle,
  prefix: string,
  out: MountedGameFile[],
): Promise<void> {
  const iter = dir as unknown as {
    entries: () => AsyncIterable<[string, FileSystemHandle]>;
  };
  for await (const [name, handle] of iter.entries()) {
    const rel = prefix ? `${prefix}/${name}` : name;
    if (handle.kind === 'file') {
      out.push({ path: rel, file: await (handle as FileSystemFileHandle).getFile() });
    } else if (handle.kind === 'directory') {
      await walkOpfsDir(handle as FileSystemDirectoryHandle, rel, out);
    }
  }
}

/**
 * Loads previously extracted GTA:SA files from OPFS (if present and complete).
 */
export async function loadExtractedFromOpfs(): Promise<MountedGameFile[]> {
  const dir = await getOpfsRootDir(false);
  if (!dir) return [];
  const out: MountedGameFile[] = [];
  await walkOpfsDir(dir, '', out);
  return out;
}

/**
 * Returns true if OPFS already contains an extracted gta_sa.exe and models/gta3.img.
 */
export async function hasExtractedInOpfs(): Promise<boolean> {
  const files = await loadExtractedFromOpfs();
  let hasExe = false;
  let hasImg = false;
  for (const f of files) {
    const norm = normalizeGamePath(f.path);
    if (norm === 'gta_sa.exe') hasExe = true;
    else if (norm === 'models/gta3.img') hasImg = true;
  }
  return hasExe && hasImg;
}

/**
 * Extracts essential GTA:SA game files from an InstallShield DVD folder into OPFS
 * and returns the resulting MountedGameFile array ready for mountFiles() / Boot.
 */
export async function extractInstallerToOpfs(
  mountedFiles: MountedGameFile[],
  onProgress?: (p: ExtractProgress) => void,
): Promise<MountedGameFile[]> {
  const opfsDir = await getOpfsRootDir(true);
  if (!opfsDir) {
    throw new Error('OPFS (navigator.storage.getDirectory) is unavailable in this browser.');
  }

  let hdrFile: File | null = null;
  let externalExe: File | null = null;
  let looseStreamAa: File | null = null;
  const volumes = new Map<number, File>();

  for (const mf of mountedFiles) {
    const norm = normalizeGamePath(mf.path);
    const base = norm.includes('/') ? norm.slice(norm.lastIndexOf('/') + 1) : norm;
    if (base === 'data1.hdr') hdrFile = mf.file;
    else if (base === 'data1.cab') volumes.set(1, mf.file);
    else if (base === 'data2.cab') volumes.set(2, mf.file);
    else if (base === 'data3.cab') volumes.set(3, mf.file);
    else if (base === 'data4.cab') volumes.set(4, mf.file);
    else if (norm === 'audio/streams/aa' || norm.endsWith('/audio/streams/aa')) {
      looseStreamAa = mf.file;
    } else if (base === 'gta_sa.exe' && mf.file.size > 1_000_000) {
      // Prefer unpacked HOODLUM/gta_sa.exe when present
      if (!externalExe || norm.includes('hoodlum')) externalExe = mf.file;
    }
  }

  if (!hdrFile) throw new Error('DATA1.HDR not found in mounted installer folder.');
  if (volumes.size === 0) throw new Error('No DATA*.CAB volumes found in mounted installer folder.');

  const allEntries = parseInstallShieldHeader(await hdrFile.arrayBuffer());
  const selected = allEntries.filter((e) => shouldExtractEntry(e, Boolean(externalExe)));
  const totalFiles = selected.length + (externalExe ? 1 : 0) + (looseStreamAa ? 1 : 0);
  let doneFiles = 0;
  let bytesWritten = 0;

  if (externalExe) {
    onProgress?.({ doneFiles, totalFiles, currentFile: 'gta_sa.exe', bytesWritten });
    const writable = await openOpfsFileWritable(opfsDir, 'gta_sa.exe');
    const exeBytes = new Uint8Array(await externalExe.arrayBuffer());
    await writable.write(exeBytes);
    await writable.close();
    bytesWritten += exeBytes.byteLength;
    doneFiles++;
  }

  if (looseStreamAa) {
    onProgress?.({ doneFiles, totalFiles, currentFile: 'audio/streams/aa', bytesWritten });
    const writable = await openOpfsFileWritable(opfsDir, 'audio/streams/aa');
    const aaBytes = new Uint8Array(await looseStreamAa.arrayBuffer());
    await writable.write(aaBytes);
    await writable.close();
    bytesWritten += aaBytes.byteLength;
    doneFiles++;
  }

  for (const entry of selected) {
    onProgress?.({ doneFiles, totalFiles, currentFile: entry.relPath, bytesWritten });
    const writable = await openOpfsFileWritable(opfsDir, entry.relPath);
    try {
      await extractCabEntryToWriter(entry, volumes, async (chunk) => {
        const copy = chunk.slice();
        await writable.write(copy.buffer);
        bytesWritten += copy.byteLength;
      });
    } finally {
      await writable.close();
    }
    doneFiles++;
  }

  onProgress?.({ doneFiles: totalFiles, totalFiles, currentFile: 'Complete', bytesWritten });
  return await loadExtractedFromOpfs();
}
