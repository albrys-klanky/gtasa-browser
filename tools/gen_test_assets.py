#!/usr/bin/env python3
"""Generate tiny valid synthetic GTA:SA asset files for boot & CI testing."""
import os
import struct

ROOT = "/home/antigravity/gtasa-test-assets"

def write_file(rel: str, data: bytes):
    path = os.path.join(ROOT, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)

def make_minimal_gxt() -> bytes:
    # GTA:SA GXT format: u16 version=4, u16 bits=8, 'TABL', u32 size, entries (8s name, u32 offset)
    # Then 'TKEY' + u32 size + (u32 offset, u32 hash) + 'TDAT' + u32 size + null-terminated text
    tdat_payload = b"OK\x00\x00"
    tkey_payload = struct.pack("<II", 0, 0x12345678)
    main_off = 4 + 4 + 4 + 12  # after header + TABL
    tabl_entry = struct.pack("<8sI", b"MAIN\x00\x00\x00\x00", main_off)
    header = struct.pack("<HH", 4, 8) + b"TABL" + struct.pack("<I", len(tabl_entry)) + tabl_entry
    main_block = b"TKEY" + struct.pack("<I", len(tkey_payload)) + tkey_payload
    main_block += b"TDAT" + struct.pack("<I", len(tdat_payload)) + tdat_payload
    return header + main_block

def main():
    os.makedirs(ROOT, exist_ok=True)
    # Empty valid IMG v2 archive
    write_file("models/gta3.img", b"VER2" + struct.pack("<I", 0))
    write_file("models/gta_int.img", b"VER2" + struct.pack("<I", 0))
    write_file("models/player.img", b"VER2" + struct.pack("<I", 0))
    gxt = make_minimal_gxt()
    write_file("text/american.gxt", gxt)
    write_file("american.gxt", gxt)
    write_file("stream.ini", b"memory 13500\ndevkit_memory 13500\nvehicles 12\n")
    write_file("data/gta.dat", b"# synthetic gta.dat\n")
    write_file("data/default.dat", b"# synthetic default.dat\n")
    write_file("data/timecyc.dat", b"// synthetic timecyc.dat\n")
    # Minimal valid COL3 collision entry (fourcc='COL3', fileSize=len-8, 22-byte name, u16 modelId, 40-byte bounds, counts=0)
    col_rest = b"ped\x00".ljust(22, b"\x00") + struct.pack("<H", 0)
    col_rest += struct.pack("<10f", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0)  # bbox+bsphere
    col_rest += struct.pack("<16I", *([0] * 16))  # counts + offsets + flags
    write_file("models/coll/peds.col", b"COL3" + struct.pack("<I", len(col_rest)) + col_rest)
    print(f"Generated synthetic test assets in {ROOT}")

if __name__ == "__main__":
    main()
