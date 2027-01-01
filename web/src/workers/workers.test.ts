import { describe, expect, it } from 'vitest';
import { BLOCK_SIZE, FileBlockCache } from './lru-cache';
import { normalizeGamePath } from './path-normalizer';
import { createAssetChannel, decodeOffset, encodeOffset, Slot } from './asset-protocol';

describe('FileBlockCache (4x128 KiB LRU)', () => {
  it('coalesces sequential 2 KiB reads into 128 KiB block fetches', () => {
    const fileSize = 512 * 1024;
    const src = new Uint8Array(fileSize);
    for (let i = 0; i < fileSize; i++) src[i] = i & 0xff;

    let fetchCount = 0;
    const fetchBlock = (off: number, len: number) => {
      fetchCount++;
      return src.slice(off, off + len);
    };

    const cache = new FileBlockCache(fileSize);
    for (let off = 0; off < BLOCK_SIZE * 2; off += 2048) {
      const out = cache.readSync(off, 2048, fetchBlock);
      expect(out.byteLength).toBe(2048);
      expect(out[0]).toBe(src[off]);
      expect(out[2047]).toBe(src[off + 2047]);
    }
    expect(fetchCount).toBe(2);
    expect(cache.stats.misses).toBe(2);
    expect(cache.stats.hits).toBe(126);
  });

  it('handles cross-block reads and LRU eviction beyond 4 slots', () => {
    const fileSize = 8 * BLOCK_SIZE;
    const src = new Uint8Array(fileSize);
    for (let i = 0; i < fileSize; i++) src[i] = (i >> 8) & 0xff;

    const cache = new FileBlockCache(fileSize, BLOCK_SIZE, 4);
    const fetchBlock = (off: number, len: number) => src.slice(off, off + len);

    // Cross boundary between block 0 and 1
    const cross = cache.readSync(BLOCK_SIZE - 16, 64, fetchBlock);
    expect(cross.byteLength).toBe(64);
    expect(cross[0]).toBe(src[BLOCK_SIZE - 16]);
    expect(cross[32]).toBe(src[BLOCK_SIZE + 16]);

    // Touch blocks 2, 3, 4 (evicting block 0)
    cache.readSync(2 * BLOCK_SIZE, 16, fetchBlock);
    cache.readSync(3 * BLOCK_SIZE, 16, fetchBlock);
    cache.readSync(4 * BLOCK_SIZE, 16, fetchBlock);
    const missesBefore = cache.stats.misses;

    // Block 1 should still be cached (hit)
    cache.readSync(1 * BLOCK_SIZE, 16, fetchBlock);
    expect(cache.stats.misses).toBe(missesBefore);

    // Block 0 was evicted (miss)
    cache.readSync(0, 16, fetchBlock);
    expect(cache.stats.misses).toBe(missesBefore + 1);
  });
});

describe('normalizeGamePath', () => {
  it('normalizes Windows paths, casing, drive prefixes, and relative segments', () => {
    expect(normalizeGamePath('C:\\Program Files\\models\\GTA3.IMG')).toBe(
      'program files/models/gta3.img',
    );
    expect(normalizeGamePath('./DATA//maps/../timecyc.dat')).toBe('data/timecyc.dat');
    expect(normalizeGamePath('\\AUDIO\\SFX\\GENRL')).toBe('audio/sfx/genrl');
  });
});

describe('asset-protocol offsets', () => {
  it('encodes and decodes offsets above 4 GiB accurately', () => {
    const { ctrl } = createAssetChannel(4096);
    const big = 5_123_456_789;
    encodeOffset(ctrl, big);
    expect(decodeOffset(ctrl)).toBe(big);
    expect(Atomics.load(ctrl, Slot.OffsetHi)).toBe(1);
  });
});
