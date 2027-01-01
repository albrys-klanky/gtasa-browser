/**
 * SharedArrayBuffer + Atomics RPC protocol between Wasm/Main thread and Dedicated Asset Worker.
 *
 * Control region layout (Int32Array):
 *   [0] SEQ / FLAG: 0 = idle, 1 = request ready, 2 = response ready, -1 = shutdown
 *   [1] OPCODE: AssetOp
 *   [2] HANDLE: open file handle id
 *   [3] OFFSET_LO: uint32 low bits of file offset
 *   [4] OFFSET_HI: uint32 high bits of file offset
 *   [5] LENGTH: requested byte count (read) or path byte length (open/stat)
 *   [6] RESULT: bytes read / handle id / file size low, or negative error code
 *   [7] RESULT_HI: file size high (for STAT)
 *
 * Payload buffer immediately follows header (starts at CONTROL_HEADER_BYTES = 64).
 */
export const CONTROL_HEADER_BYTES = 64;
export const DEFAULT_PAYLOAD_BYTES = 1024 * 1024; // 1 MiB transfer window
export const TOTAL_SAB_BYTES = CONTROL_HEADER_BYTES + DEFAULT_PAYLOAD_BYTES;

export const enum Slot {
  State = 0,
  Op = 1,
  Handle = 2,
  OffsetLo = 3,
  OffsetHi = 4,
  Length = 5,
  Result = 6,
  ResultHi = 7,
}

export const enum State {
  Idle = 0,
  Request = 1,
  Response = 2,
  Shutdown = -1,
}

export const enum AssetOp {
  Open = 1,
  Read = 2,
  Stat = 3,
  Close = 4,
  ListCount = 5,
}

export const enum AssetErr {
  NotFound = -2,
  BadHandle = -9,
  IoError = -5,
  TooLarge = -7,
}

export function createAssetChannel(payloadBytes: number = DEFAULT_PAYLOAD_BYTES): {
  sab: SharedArrayBuffer;
  ctrl: Int32Array;
  payload: Uint8Array;
} {
  const sab = new SharedArrayBuffer(CONTROL_HEADER_BYTES + payloadBytes);
  const ctrl = new Int32Array(sab, 0, CONTROL_HEADER_BYTES / 4);
  const payload = new Uint8Array(sab, CONTROL_HEADER_BYTES, payloadBytes);
  return { sab, ctrl, payload };
}

export function encodeOffset(ctrl: Int32Array, offset: number): void {
  const lo = offset >>> 0;
  const hi = Math.floor(offset / 0x1_0000_0000) >>> 0;
  Atomics.store(ctrl, Slot.OffsetLo, lo | 0);
  Atomics.store(ctrl, Slot.OffsetHi, hi | 0);
}

export function decodeOffset(ctrl: Int32Array): number {
  const lo = Atomics.load(ctrl, Slot.OffsetLo) >>> 0;
  const hi = Atomics.load(ctrl, Slot.OffsetHi) >>> 0;
  return hi * 0x1_0000_0000 + lo;
}
