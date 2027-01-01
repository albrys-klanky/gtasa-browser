/**
 * 4 x 128 KiB aligned read-ahead LRU cache per open file handle.
 * Matches TabStationToo / PDF recommendation to avoid fine-grained IPC stalls.
 */
export const BLOCK_SIZE = 128 * 1024; // 128 KiB
export const SLOTS_PER_FILE = 4;

interface CacheSlot {
  blockIndex: number;
  data: Uint8Array;
  lastUsed: number;
}

export interface FileBlockCacheStats {
  hits: number;
  misses: number;
  bytesReadFromSource: number;
  bytesServed: number;
}

export class FileBlockCache {
  private readonly slots: CacheSlot[] = [];
  private tick = 0;
  readonly stats: FileBlockCacheStats = {
    hits: 0,
    misses: 0,
    bytesReadFromSource: 0,
    bytesServed: 0,
  };

  constructor(
    private readonly fileSize: number,
    private readonly blockSize: number = BLOCK_SIZE,
    private readonly maxSlots: number = SLOTS_PER_FILE,
  ) {}

  readSync(
    offset: number,
    length: number,
    fetchBlock: (blockOffset: number, blockLen: number) => Uint8Array,
  ): Uint8Array {
    if (offset < 0 || length <= 0 || offset >= this.fileSize) {
      return new Uint8Array(0);
    }
    const clampedLen = Math.min(length, this.fileSize - offset);
    const out = new Uint8Array(clampedLen);
    let written = 0;
    let curOffset = offset;

    while (written < clampedLen) {
      const blockIndex = Math.floor(curOffset / this.blockSize);
      const blockOffset = blockIndex * this.blockSize;
      const inBlockOffset = curOffset - blockOffset;
      const toCopy = Math.min(this.blockSize - inBlockOffset, clampedLen - written);

      const slot = this.getOrFetch(blockIndex, blockOffset, fetchBlock);
      const copyEnd = Math.min(inBlockOffset + toCopy, slot.data.byteLength);
      const actual = Math.max(0, copyEnd - inBlockOffset);
      if (actual === 0) break;

      out.set(slot.data.subarray(inBlockOffset, inBlockOffset + actual), written);
      written += actual;
      curOffset += actual;
    }

    this.stats.bytesServed += written;
    return written === out.byteLength ? out : out.subarray(0, written);
  }

  private getOrFetch(
    blockIndex: number,
    blockOffset: number,
    fetchBlock: (blockOffset: number, blockLen: number) => Uint8Array,
  ): CacheSlot {
    for (const slot of this.slots) {
      if (slot.blockIndex === blockIndex) {
        slot.lastUsed = ++this.tick;
        this.stats.hits++;
        return slot;
      }
    }

    this.stats.misses++;
    const reqLen = Math.min(this.blockSize, this.fileSize - blockOffset);
    const data = fetchBlock(blockOffset, reqLen);
    this.stats.bytesReadFromSource += data.byteLength;

    if (this.slots.length < this.maxSlots) {
      const slot: CacheSlot = { blockIndex, data, lastUsed: ++this.tick };
      this.slots.push(slot);
      return slot;
    }

    // Evict least recently used slot
    let lru = this.slots[0];
    for (let i = 1; i < this.slots.length; i++) {
      if (this.slots[i].lastUsed < lru.lastUsed) {
        lru = this.slots[i];
      }
    }
    lru.blockIndex = blockIndex;
    lru.data = data;
    lru.lastUsed = ++this.tick;
    return lru;
  }

  clear(): void {
    this.slots.length = 0;
  }
}
