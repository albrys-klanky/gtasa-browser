import { describe, expect, it } from 'vitest';
import {
  D3D9Cmd,
  decodeDxt1ToRgba,
  decodeDxt3ToRgba,
  decodeDxt5ToRgba,
  inspectCommandBuffer,
  mulMat4,
} from './d3d9-ffp-webgl2';

describe('D3D9 FFP helpers', () => {
  it('decodes a 4x4 DXT1 block into 16 RGBA pixels', () => {
    const block = new Uint8Array(8);
    block[0] = 0xff; block[1] = 0xff; // c0 = white
    block[2] = 0x00; block[3] = 0x00; // c1 = black
    block[4] = 0x00; block[5] = 0x55;
    const rgba = decodeDxt1ToRgba(block, 4, 4);
    expect(rgba.byteLength).toBe(64);
    expect(rgba[0]).toBe(255);
    expect(rgba[3]).toBe(255);
    expect(rgba[16]).toBe(0);
    expect(rgba[19]).toBe(255);
  });

  it('decodes a 4x4 DXT3 block with explicit 4-bit alpha', () => {
    const block = new Uint8Array(16);
    block[0] = 0xF0; // pixel(0,0) alpha=0, pixel(1,0) alpha=15 (255)
    block[8] = 0xff; block[9] = 0xff; // c0 = white
    const rgba = decodeDxt3ToRgba(block, 4, 4);
    expect(rgba[3]).toBe(0);
    expect(rgba[7]).toBe(255);
  });

  it('decodes a 4x4 DXT5 block with interpolated alpha', () => {
    const block = new Uint8Array(16);
    block[0] = 200; block[1] = 50; // a0=200, a1=50
    block[2] = 0x08; // pixel0 -> idx 0 (200), pixel1 -> idx 1 (50)
    block[8] = 0xff; block[9] = 0xff;
    const rgba = decodeDxt5ToRgba(block, 4, 4);
    expect(rgba[3]).toBe(200);
    expect(rgba[7]).toBe(50);
  });

  it('multiplies identity and translation matrices properly', () => {
    const id = new Float32Array([1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]);
    const tr = new Float32Array([1,0,0,0, 0,1,0,0, 0,0,1,0, 3,4,5,1]);
    const m = mulMat4(id, tr);
    expect(m[12]).toBe(3);
    expect(m[13]).toBe(4);
    expect(m[14]).toBe(5);
  });

  it('parses binary D3D9 command buffers accurately', () => {
    const buf = new Uint8Array(8 + 16 + 8 + 4);
    const dv = new DataView(buf.buffer);
    dv.setUint32(0, D3D9Cmd.Clear, true);
    dv.setUint32(4, 16, true);
    dv.setUint32(24, D3D9Cmd.Present, true);
    dv.setUint32(28, 4, true);
    expect(inspectCommandBuffer(buf)).toEqual({
      total: 2, clears: 1, draws: 0, presents: 1, textures: 0,
    });
  });
});
