import { describe, expect, it } from 'vitest';
import {
  isInstallShieldInstaller,
  parseInstallShieldHeader,
  unobfuscateInPlace,
} from './installshield-cab';

describe('installshield-cab', () => {
  it('unobfuscates the verified DATA3.CAB gta.dat chunk length header (0x42,0xd9 -> 741)', () => {
    const sample = new Uint8Array([0x42, 0xd9]);
    const nextSeed = unobfuscateInPlace(sample, 0);
    const clen = sample[0] | (sample[1] << 8);
    expect(clen).toBe(741);
    expect(nextSeed).toBe(2);
  });

  it('parses a minimal synthetic ISc( header with FileGroup and FileDescriptor', () => {
    const buf = new ArrayBuffer(0x500);
    const dv = new DataView(buf);
    const bytes = new Uint8Array(buf);
    const enc = new TextEncoder();

    const cabDescOff = 0x200;
    const ftRelOff = 0x140;
    const ftOff = cabDescOff + ftRelOff;

    // Header magic "ISc(" and cabDescOff
    dv.setUint32(0, 0x28635349, true);
    dv.setUint32(12, cabDescOff, true);

    // CabDescriptor fields
    dv.setUint32(cabDescOff + 0x0c, ftRelOff, true);
    dv.setUint32(cabDescOff + 0x1c, 1, true); // dirCnt = 1
    dv.setUint32(cabDescOff + 0x28, 1, true); // fileCnt = 1

    // Group name "data\0" inside [cabDescOff, ftOff] at offset >= 0x100
    const groupNameRel = 0x110;
    bytes.set(enc.encode('data\0'), cabDescOff + groupNameRel);

    // Synthetic FileGroup entry at cabDescOff + 0x60 with marker 0x1d730000 at +0x1c
    const fgOff = cabDescOff + 0x60;
    dv.setUint32(fgOff + 0x00, groupNameRel, true);
    dv.setUint16(fgOff + 0x16, 0, true); // firstFile = 0
    dv.setUint16(fgOff + 0x1a, 0, true); // lastFile = 0
    dv.setUint32(fgOff + 0x1c, 0x1d730000, true);

    // FileTable: dir offset[0], then 1 FileDescriptor (0x57 bytes), then strings
    const stringsRel = 4 + 0x57;
    dv.setUint32(ftOff + 0, stringsRel, true); // dirs[0] = "\0"
    bytes[ftOff + stringsRel] = 0;
    const fileNameRel = stringsRel + 1;
    bytes.set(enc.encode('gta.dat\0'), ftOff + fileNameRel);

    const fdOff = ftOff + 4;
    dv.setUint16(fdOff + 0x00, 0x0006, true); // obfuscated + compressed
    dv.setUint32(fdOff + 0x02, 3776, true);   // expandedSize
    dv.setUint32(fdOff + 0x0a, 743, true);    // compressedSize
    dv.setUint32(fdOff + 0x12, 0x200, true);  // dataOffset
    dv.setUint32(fdOff + 0x3a, fileNameRel, true);
    dv.setUint16(fdOff + 0x3e, 0, true);      // dirIdx = 0
    dv.setUint16(fdOff + 0x55, 3, true);      // volume = 3

    const entries = parseInstallShieldHeader(buf);
    expect(entries).toHaveLength(1);
    expect(entries[0]).toMatchObject({
      group: 'data',
      relPath: 'data/gta.dat',
      flags: 6,
      expandedSize: 3776,
      compressedSize: 743,
      dataOffset: 0x200,
      volume: 3,
    });
  });

  it('detects unpacked InstallShield installer folders', () => {
    const dummy = new File([new Uint8Array(1)], 'x');
    expect(
      isInstallShieldInstaller([
        { path: 'hlm-gtasa/DATA1.HDR', file: dummy },
        { path: 'hlm-gtasa/DATA2.CAB', file: dummy },
      ]),
    ).toBe(true);
    expect(
      isInstallShieldInstaller([
        { path: 'models/gta3.img', file: dummy },
        { path: 'DATA1.HDR', file: dummy },
        { path: 'DATA2.CAB', file: dummy },
      ]),
    ).toBe(false);
  });
});
