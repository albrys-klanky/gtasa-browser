/**
 * OPFS save manager for GTA:SA save files (GTASAsf*.b) and settings (gta_sa.set).
 */
export interface SaveStorageStatus {
  persisted: boolean;
  opfsAvailable: boolean;
  files: string[];
}

const SAVE_DIR = 'gtasa-saves';

async function getSaveDir(): Promise<FileSystemDirectoryHandle | null> {
  if (!navigator.storage?.getDirectory) return null;
  const root = await navigator.storage.getDirectory();
  return root.getDirectoryHandle(SAVE_DIR, { create: true });
}

export async function requestPersistence(): Promise<boolean> {
  try {
    if (navigator.storage?.persist) {
      return await navigator.storage.persist();
    }
  } catch {
    // ignore
  }
  return false;
}

export async function listSaveFiles(): Promise<SaveStorageStatus> {
  const persisted = (await navigator.storage?.persisted?.()) ?? false;
  const dir = await getSaveDir();
  if (!dir) return { persisted, opfsAvailable: false, files: [] };
  const files: string[] = [];
  for await (const [name] of (dir as unknown as { entries: () => AsyncIterable<[string, FileSystemHandle]> }).entries()) {
    files.push(name);
  }
  return { persisted, opfsAvailable: true, files: files.sort() };
}

export async function writeSaveFile(name: string, data: Uint8Array): Promise<void> {
  const dir = await getSaveDir();
  if (!dir) throw new Error('OPFS not available');
  const fh = await dir.getFileHandle(name, { create: true });
  const w = await fh.createWritable();
  const copy = new Uint8Array(data.byteLength);
  copy.set(data);
  await w.write(copy);
  await w.close();
}

export async function readSaveFile(name: string): Promise<Uint8Array | null> {
  const dir = await getSaveDir();
  if (!dir) return null;
  try {
    const fh = await dir.getFileHandle(name);
    const f = await fh.getFile();
    return new Uint8Array(await f.arrayBuffer());
  } catch {
    return null;
  }
}
