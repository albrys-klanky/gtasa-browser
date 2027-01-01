import json
import os
from collections import Counter
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_32

EXE_PATH = "/home/antigravity/gtasa-dvd/GTA_SA.EXE"
OUT_DIR = "/home/antigravity/gtasa-project/analysis"


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    with open(EXE_PATH, "rb") as f:
        raw = f.read()
    pe = pefile.PE(data=raw)
    image_base = pe.OPTIONAL_HEADER.ImageBase
    ep_va = image_base + pe.OPTIONAL_HEADER.AddressOfEntryPoint

    # 1. Full IAT report with exact IAT VA
    iat_report = {
        "image_base": hex(image_base),
        "entry_point_va": hex(ep_va),
        "total_imports": 0,
        "dlls": {},
    }
    for entry in pe.DIRECTORY_ENTRY_IMPORT:
        dll = entry.dll.decode("latin1", errors="replace")
        entries = []
        for imp in entry.imports:
            name = imp.name.decode("latin1", errors="replace") if imp.name else f"ordinal:{imp.ordinal}"
            entries.append({
                "name": name,
                "ordinal": imp.ordinal,
                "iat_va": hex(imp.address),
                "iat_rva": hex(imp.address - image_base),
            })
        iat_report["dlls"][dll] = {"count": len(entries), "imports": entries}
        iat_report["total_imports"] += len(entries)

    with open(os.path.join(OUT_DIR, "iat_report.json"), "w", encoding="utf-8") as f:
        json.dump(iat_report, f, indent=2)

    # 2. Disassemble first 150 instructions from entry point
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = False
    ep_rva = pe.OPTIONAL_HEADER.AddressOfEntryPoint
    ep_data = pe.get_data(ep_rva, 1024)
    lines = [f"; Entry point disassembly of GTA_SA.EXE starting at {hex(ep_va)}"]
    count = 0
    for insn in md.disasm(ep_data, ep_va):
        bhex = " ".join(f"{b:02x}" for b in insn.bytes)
        lines.append(f"{insn.address:08x}:  {bhex:<24s}  {insn.mnemonic} {insn.op_str}")
        count += 1
        if count >= 150:
            break
    with open(os.path.join(OUT_DIR, "entry_disasm.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")

    # 3. Scan primary .text (0x401000..0x857000) for direct E8 calls and top mnemonics
    text_sec = pe.sections[0]
    text_va = image_base + text_sec.VirtualAddress
    text_data = text_sec.get_data()
    text_end = text_va + len(text_data)

    call_targets = set()
    ext_refs_text2 = 0
    ext_refs_hoodlum = 0
    ext_refs_init = 0
    for i in range(len(text_data) - 5):
        if text_data[i] == 0xE8:
            rel = int.from_bytes(text_data[i + 1:i + 5], "little", signed=True)
            target = (text_va + i + 5 + rel) & 0xFFFFFFFF
            if text_va <= target < text_end:
                call_targets.add(target)
            elif 0x00CB1000 <= target < 0x012FB000:
                ext_refs_text2 += 1
            elif 0x012FB000 <= target < 0x01301000:
                ext_refs_init += 1
            elif 0x01556000 <= target < 0x01577000:
                ext_refs_hoodlum += 1

    # Also check raw 32-bit absolute refs to .text2 / .HOODLUM inside .text
    abs_text2 = 0
    abs_hoodlum = 0
    for i in range(0, len(text_data) - 4, 1):
        val = int.from_bytes(text_data[i:i + 4], "little")
        if 0x00CB1000 <= val < 0x012FB000:
            abs_text2 += 1
        elif 0x01556000 <= val < 0x01577000:
            abs_hoodlum += 1

    # Linear mnemonic histogram (sample up to 250k instructions across .text)
    mnemonic_counts = Counter()
    total_insns = 0
    # Sample 50 evenly spaced 8KB slices for fast, representative histogram
    step = max(8192, len(text_data) // 50)
    for offset in range(0, len(text_data) - 8192, step):
        chunk = text_data[offset:offset + 8192]
        for insn in md.disasm(chunk, text_va + offset):
            mnemonic_counts[insn.mnemonic] += 1
            total_insns += 1

    summary = {
        "primary_text_va": hex(text_va),
        "primary_text_end": hex(text_end),
        "primary_text_size": len(text_data),
        "direct_call_targets_in_text": len(call_targets),
        "cross_refs_from_text1": {
            "e8_calls_to_text2_0xcb1000": ext_refs_text2,
            "e8_calls_to_init_0x12fb000": ext_refs_init,
            "e8_calls_to_hoodlum_0x1556000": ext_refs_hoodlum,
            "raw_u32_in_text2_range": abs_text2,
            "raw_u32_in_hoodlum_range": abs_hoodlum,
        },
        "sampled_instructions": total_insns,
        "top_50_mnemonics": mnemonic_counts.most_common(50),
    }
    with open(os.path.join(OUT_DIR, "functions_summary.json"), "w", encoding="utf-8") as f:
        json.dump(summary, f, indent=2)

    print(f"IAT total imports: {iat_report['total_imports']} across {len(iat_report['dlls'])} DLLs")
    print(f"Direct E8 call targets in .text: {len(call_targets)}")
    print(f"Cross-refs from .text1: {summary['cross_refs_from_text1']}")
    print(f"Sampled {total_insns} instructions; top 15 mnemonics: {mnemonic_counts.most_common(15)}")
    print(f"Entry point first 25 lines:")
    for line in lines[:25]:
        print(" ", line)


if __name__ == "__main__":
    main()
