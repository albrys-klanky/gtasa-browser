#!/usr/bin/env python3
"""
High-speed Hybrid Static x86-32 -> C Recompiler for GTA_SA.EXE.
- Signature: void fn_<va>(CPU *cpu, uint64_t max_steps)
- Supports BOTH forward and backward intra-function branches (loops stay in native C!)
- Direct C calls fn_<t>(cpu, max_steps) between lifted functions (zero dispatcher overhead!)
- Sorted binary-search dispatch table in dispatch.c
- Seamless x86_step() fallback for unsupported instructions (zero missing-code crashes).
"""
import collections
import glob
import os
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
from capstone.x86 import (
    X86_OP_IMM, X86_OP_MEM, X86_OP_REG,
    X86_REG_EAX, X86_REG_ECX, X86_REG_EDX, X86_REG_EBX,
    X86_REG_ESP, X86_REG_EBP, X86_REG_ESI, X86_REG_EDI,
    X86_REG_INVALID, X86_REG_FS,
)

EXE_PATH = "/home/antigravity/gtasa-dvd/GTA_SA.EXE"
OUT_DIR = "/home/antigravity/gtasa-project/recomp/generated"
MAX_FUNCS = 500
UNITS = 10
SEEDS = [
    0x00824570, 0x00748710, 0x00619b60, 0x007f2ab0,
    0x007f2f00, 0x00745560, 0x0053ec50, 0x005bf390,
    0x008286e0,
]

REG_MAP = {
    X86_REG_EAX: "REG_EAX", X86_REG_ECX: "REG_ECX",
    X86_REG_EDX: "REG_EDX", X86_REG_EBX: "REG_EBX",
    X86_REG_ESP: "REG_ESP", X86_REG_EBP: "REG_EBP",
    X86_REG_ESI: "REG_ESI", X86_REG_EDI: "REG_EDI",
}

CC_MAP = {
    "jo": 0x0, "jno": 0x1, "jb": 0x2, "jc": 0x2, "jae": 0x3, "jnc": 0x3,
    "je": 0x4, "jz": 0x4, "jne": 0x5, "jnz": 0x5, "jbe": 0x6, "ja": 0x7,
    "js": 0x8, "jns": 0x9, "jp": 0xA, "jnp": 0xB, "jl": 0xC, "jge": 0xD,
    "jle": 0xE, "jg": 0xF,
}

ALU_BIN = {
    "add": "rc_add32", "sub": "rc_sub32", "and": "rc_and32",
    "or": "rc_or32", "xor": "rc_xor32",
    "shl": "rc_shl32", "sal": "rc_shl32", "shr": "rc_shr32", "sar": "rc_sar32",
}


def mem_ea_expr(op):
    if op.mem.segment == X86_REG_FS:
        return None
    parts = []
    if op.mem.base != X86_REG_INVALID:
        if op.mem.base not in REG_MAP:
            return None
        parts.append(f"cpu->r[{REG_MAP[op.mem.base]}]")
    if op.mem.index != X86_REG_INVALID:
        if op.mem.index not in REG_MAP:
            return None
        parts.append(f"(cpu->r[{REG_MAP[op.mem.index]}] * {op.mem.scale}u)")
    if op.mem.disp != 0 or not parts:
        parts.append(f"0x{(op.mem.disp & 0xFFFFFFFF):08x}u")
    return "(" + " + ".join(parts) + ")"


def read_op32(op):
    if op.type == X86_OP_REG and op.reg in REG_MAP:
        return f"cpu->r[{REG_MAP[op.reg]}]"
    if op.type == X86_OP_IMM:
        return f"0x{(op.imm & 0xFFFFFFFF):08x}u"
    if op.type == X86_OP_MEM and op.size == 4:
        ea = mem_ea_expr(op)
        if ea:
            return f"mem_r32(cpu, {ea})"
    return None


def decode_function(md: Cs, pe: pefile.PE, image_base: int, fn_va: int):
    rva = fn_va - image_base
    if rva < 0 or rva >= pe.OPTIONAL_HEADER.SizeOfImage:
        return None, set()
    chunk = pe.get_data(rva, 2048)
    if not chunk:
        return None, set()

    emitted = []
    callees = set()
    for insn in md.disasm(chunk, fn_va):
        emitted.append(insn)
        m = insn.mnemonic
        ops = insn.operands
        if m == "call" and ops and ops[0].type == X86_OP_IMM:
            t = ops[0].imm & 0xFFFFFFFF
            if 0x00401000 <= t < 0x00857000:
                callees.add(t)
        if m in ("ret", "retn", "int3"):
            break
        if len(emitted) >= 180:
            break
    if not emitted:
        return None, set()
    return emitted, callees


def emit_function(fn_va: int, raw_insns, lifted_set: set):
    emitted_insns = []
    for insn in raw_insns:
        emitted_insns.append(insn)
        m, ops = insn.mnemonic, insn.operands
        if m in ("ret", "retn", "int3"):
            break
        if m in ("jmp", "call") and not (len(ops) == 1 and ops[0].type == X86_OP_IMM):
            break
    valid_vas = {i.address for i in emitted_insns}
    used_labels = set()
    for insn in emitted_insns:
        m = insn.mnemonic
        ops = insn.operands
        if (m == "jmp" or m in CC_MAP) and len(ops) == 1 and ops[0].type == X86_OP_IMM:
            t = ops[0].imm & 0xFFFFFFFF
            if t in valid_vas:
                used_labels.add(t)

    lines = [f"void fn_{fn_va:08x}(CPU *cpu, uint64_t max_steps) {{", "    (void)max_steps;"]
    lifted = 0
    fallback = 0
    pending = 0

    def flush_pending():
        nonlocal pending
        if pending > 0:
            lines.append(f"    cpu->insn_count += {pending}u;")
            pending = 0

    for insn in emitted_insns:
        va = insn.address
        m = insn.mnemonic
        ops = insn.operands
        if va in used_labels:
            flush_pending()
            lines.append(f"L_{va:08x}:;")

        if m == "nop":
            pending += 1
            lifted += 1
            continue

        if m == "mov" and len(ops) == 2 and ops[0].size == 4:
            src = read_op32(ops[1])
            if src is not None:
                if ops[0].type == X86_OP_REG and ops[0].reg in REG_MAP:
                    lines.append(f"    cpu->r[{REG_MAP[ops[0].reg]}] = {src};")
                    pending += 1; lifted += 1; continue
                if ops[0].type == X86_OP_MEM:
                    ea = mem_ea_expr(ops[0])
                    if ea:
                        lines.append(f"    mem_w32(cpu, {ea}, {src});")
                        pending += 1; lifted += 1; continue

        if m == "lea" and len(ops) == 2 and ops[0].type == X86_OP_REG and ops[0].reg in REG_MAP and ops[1].type == X86_OP_MEM:
            ea = mem_ea_expr(ops[1])
            if ea:
                lines.append(f"    cpu->r[{REG_MAP[ops[0].reg]}] = {ea};")
                pending += 1; lifted += 1; continue

        if m == "push" and len(ops) == 1:
            src = read_op32(ops[0])
            if src is not None:
                lines.append(f"    cpu_push32(cpu, {src});")
                pending += 1; lifted += 1; continue

        if m == "pop" and len(ops) == 1 and ops[0].type == X86_OP_REG and ops[0].reg in REG_MAP:
            lines.append(f"    cpu->r[{REG_MAP[ops[0].reg]}] = cpu_pop32(cpu);")
            pending += 1; lifted += 1; continue

        if m == "inc" and len(ops) == 1 and ops[0].type == X86_OP_REG and ops[0].reg in REG_MAP:
            d = REG_MAP[ops[0].reg]
            lines.append(f"    cpu->r[{d}] = rc_inc32(cpu, cpu->r[{d}]);")
            pending += 1; lifted += 1; continue

        if m == "dec" and len(ops) == 1 and ops[0].type == X86_OP_REG and ops[0].reg in REG_MAP:
            d = REG_MAP[ops[0].reg]
            lines.append(f"    cpu->r[{d}] = rc_dec32(cpu, cpu->r[{d}]);")
            pending += 1; lifted += 1; continue

        if m in ALU_BIN and len(ops) == 2 and ops[0].type == X86_OP_REG and ops[0].reg in REG_MAP:
            src = read_op32(ops[1])
            if src is not None:
                d = REG_MAP[ops[0].reg]
                lines.append(f"    cpu->r[{d}] = {ALU_BIN[m]}(cpu, cpu->r[{d}], {src});")
                pending += 1; lifted += 1; continue

        if m in ("cmp", "test") and len(ops) == 2 and ops[0].size == 4:
            a, b = read_op32(ops[0]), read_op32(ops[1])
            if a is not None and b is not None:
                fn = "rc_cmp32" if m == "cmp" else "rc_test32"
                lines.append(f"    {fn}(cpu, {a}, {b});")
                pending += 1; lifted += 1; continue

        if m == "leave":
            lines.append("    cpu->r[REG_ESP] = cpu->r[REG_EBP]; cpu->r[REG_EBP] = cpu_pop32(cpu);")
            pending += 1; lifted += 1; continue

        if m in ("ret", "retn"):
            imm = ops[0].imm if (ops and ops[0].type == X86_OP_IMM) else 0
            pending += 1
            flush_pending()
            lines.append(f"    cpu->eip = cpu_pop32(cpu); cpu->r[REG_ESP] += {imm}u; return;")
            lifted += 1; break

        if m == "jmp" and len(ops) == 1 and ops[0].type == X86_OP_IMM:
            t = ops[0].imm & 0xFFFFFFFF
            pending += 1
            flush_pending()
            if t in used_labels:
                if t <= va:
                    lines.append(f"    if (cpu->insn_count >= max_steps) {{ cpu->eip = 0x{t:08x}u; return; }} goto L_{t:08x};")
                else:
                    lines.append(f"    goto L_{t:08x};")
                lifted += 1; continue
            lines.append(f"    cpu->eip = 0x{t:08x}u; return;")
            lifted += 1; continue

        if m in CC_MAP and len(ops) == 1 and ops[0].type == X86_OP_IMM:
            t = ops[0].imm & 0xFFFFFFFF
            cc = CC_MAP[m]
            pending += 1
            flush_pending()
            if t in used_labels:
                if t <= va:
                    lines.append(f"    if (rc_eval_cc(cpu, {cc})) {{ if (cpu->insn_count >= max_steps) {{ cpu->eip = 0x{t:08x}u; return; }} goto L_{t:08x}; }}")
                else:
                    lines.append(f"    if (rc_eval_cc(cpu, {cc})) goto L_{t:08x};")
                lifted += 1; continue
            lines.append(f"    if (rc_eval_cc(cpu, {cc})) {{ cpu->eip = 0x{t:08x}u; return; }}")
            lifted += 1; continue

        if m == "call" and len(ops) == 1 and ops[0].type == X86_OP_IMM:
            t = ops[0].imm & 0xFFFFFFFF
            next_va = va + insn.size
            pending += 1
            flush_pending()
            if t in lifted_set:
                lines.append(
                    f"    cpu_push32(cpu, 0x{next_va:08x}u); "
                    f"if (cpu->insn_count >= max_steps) {{ cpu->eip = 0x{t:08x}u; return; }} "
                    f"fn_{t:08x}(cpu, max_steps); "
                    f"if (cpu->halted || cpu->insn_count >= max_steps || cpu->eip != 0x{next_va:08x}u) return;"
                )
            else:
                lines.append(f"    cpu_push32(cpu, 0x{next_va:08x}u); cpu->eip = 0x{t:08x}u; return;")
            lifted += 1; continue

        flush_pending()
        lines.append(f"    cpu->eip = 0x{va:08x}u; if (x86_step(cpu) <= 0) return;")
        fallback += 1
        if m in ("jmp", "call", "int3"):
            lines.append("    return;")
            break

    flush_pending()
    lines.append("}")
    return "\n".join(lines), lifted, fallback


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    for old in glob.glob(os.path.join(OUT_DIR, "*.c")):
        os.remove(old)

    with open(EXE_PATH, "rb") as f:
        pe = pefile.PE(data=f.read())
    image_base = pe.OPTIONAL_HEADER.ImageBase
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True

    visited = set()
    queue = collections.deque(SEEDS)
    decoded = []

    while queue and len(decoded) < MAX_FUNCS:
        va = queue.popleft()
        if va in visited:
            continue
        visited.add(va)
        insns, callees = decode_function(md, pe, image_base, va)
        if not insns:
            continue
        decoded.append((va, insns))
        for c in sorted(callees):
            if c not in visited:
                queue.append(c)

    decoded.sort(key=lambda x: x[0])
    lifted_set = {va for va, _ in decoded}
    all_decls = [f"void fn_{va:08x}(CPU *cpu, uint64_t max_steps);" for va, _ in decoded]

    funcs = []
    total_lifted = 0
    total_fallback = 0
    for va, insns in decoded:
        body, lc, fc = emit_function(va, insns, lifted_set)
        total_lifted += lc
        total_fallback += fc
        funcs.append((va, f"fn_{va:08x}", body))

    per_unit = max(1, (len(funcs) + UNITS - 1) // UNITS)
    for u in range(UNITS):
        chunk = funcs[u * per_unit:(u + 1) * per_unit]
        if not chunk:
            break
        with open(os.path.join(OUT_DIR, f"unit_{u:02d}.c"), "w", encoding="utf-8") as f:
            f.write('#include "recomp_helpers.h"\n\n')
            f.write("\n".join(all_decls) + "\n\n")
            for _, _, body in chunk:
                f.write(body + "\n\n")

    with open(os.path.join(OUT_DIR, "dispatch.c"), "w", encoding="utf-8") as f:
        f.write('#include "cpu.h"\n#include "x86_interp.h"\n\n')
        f.write("typedef void (*RecompFn)(CPU *cpu, uint64_t max_steps);\n")
        f.write("\n".join(all_decls) + "\n\n")
        f.write("typedef struct { uint32_t va; RecompFn fn; } FnEntry;\n")
        f.write("static const FnEntry kFnTable[] = {\n")
        for va, fn_name, _ in funcs:
            f.write(f"    {{ 0x{va:08x}u, {fn_name} }},\n")
        f.write("};\n")
        f.write(f"static const int kFnCount = {len(funcs)};\n\n")
        f.write("RecompFn recomp_lookup(uint32_t va) {\n")
        f.write("    int lo = 0, hi = kFnCount - 1;\n")
        f.write("    while (lo <= hi) {\n")
        f.write("        int mid = (lo + hi) >> 1;\n")
        f.write("        uint32_t mva = kFnTable[mid].va;\n")
        f.write("        if (mva == va) return kFnTable[mid].fn;\n")
        f.write("        if (mva < va) lo = mid + 1; else hi = mid - 1;\n")
        f.write("    }\n    return NULL;\n}\n\n")
        f.write("int recomp_run_hybrid(CPU *cpu, uint64_t max_steps) {\n")
        f.write("    while (!cpu->halted && cpu->insn_count < max_steps) {\n")
        f.write("        RecompFn fn = recomp_lookup(cpu->eip);\n")
        f.write("        if (fn) { fn(cpu, max_steps); }\n")
        f.write("        else { if (x86_step(cpu) <= 0) return -1; }\n")
        f.write("    }\n    return 0;\n}\n")

    pct = 100.0 * total_lifted / max(1, total_lifted + total_fallback)
    print(f"Lifted {len(funcs)} functions across {UNITS} units (sorted binary-search table)")
    print(f"Instructions: {total_lifted} direct C ({pct:.1f}%), {total_fallback} x86_step fallback")


if __name__ == "__main__":
    main()
