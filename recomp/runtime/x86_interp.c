#include "x86_interp.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

static uint8_t fetch8(CPU *cpu) {
    uint8_t v = mem_r8(cpu, cpu->eip);
    cpu->eip += 1;
    return v;
}

static uint16_t fetch16(CPU *cpu) {
    uint16_t v = mem_r16(cpu, cpu->eip);
    cpu->eip += 2;
    return v;
}

static uint32_t fetch32(CPU *cpu) {
    uint32_t v = mem_r32(cpu, cpu->eip);
    cpu->eip += 4;
    return v;
}

static int parity8(uint8_t v) {
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return !(v & 1);
}

static void set_szp(CPU *cpu, uint32_t res, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : (bits == 16) ? 0xFFFFu : 0xFFFFFFFFu;
    uint32_t sign = (bits == 8) ? 0x80u : (bits == 16) ? 0x8000u : 0x80000000u;
    res &= mask;
    cpu->eflags &= ~(FLAG_ZF | FLAG_SF | FLAG_PF);
    if (res == 0) cpu->eflags |= FLAG_ZF;
    if (res & sign) cpu->eflags |= FLAG_SF;
    if (parity8((uint8_t)res)) cpu->eflags |= FLAG_PF;
}

static uint32_t alu_add(CPU *cpu, uint32_t a, uint32_t b, uint32_t cin, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : (bits == 16) ? 0xFFFFu : 0xFFFFFFFFu;
    uint32_t sign = (bits == 8) ? 0x80u : (bits == 16) ? 0x8000u : 0x80000000u;
    a &= mask; b &= mask;
    uint64_t full = (uint64_t)a + (uint64_t)b + (uint64_t)cin;
    uint32_t r = (uint32_t)full & mask;
    cpu->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    if (full > mask) cpu->eflags |= FLAG_CF;
    if (((~(a ^ b)) & (a ^ r)) & sign) cpu->eflags |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u)) cpu->eflags |= FLAG_AF;
    set_szp(cpu, r, bits);
    return r;
}

static uint32_t alu_sub(CPU *cpu, uint32_t a, uint32_t b, uint32_t bin, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : (bits == 16) ? 0xFFFFu : 0xFFFFFFFFu;
    uint32_t sign = (bits == 8) ? 0x80u : (bits == 16) ? 0x8000u : 0x80000000u;
    a &= mask; b &= mask;
    uint64_t sub = (uint64_t)b + (uint64_t)bin;
    uint32_t r = (uint32_t)((uint64_t)a - sub) & mask;
    cpu->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    if ((uint64_t)a < sub) cpu->eflags |= FLAG_CF;
    if (((a ^ b) & (a ^ r)) & sign) cpu->eflags |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u)) cpu->eflags |= FLAG_AF;
    set_szp(cpu, r, bits);
    return r;
}

static uint32_t alu_logic(CPU *cpu, uint32_t r, int bits) {
    cpu->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    set_szp(cpu, r, bits);
    return r;
}

static uint32_t get_r8(const CPU *cpu, int idx) {
    if (idx < 4) return cpu->r[idx] & 0xFFu;
    return (cpu->r[idx - 4] >> 8) & 0xFFu;
}

static void set_r8(CPU *cpu, int idx, uint8_t v) {
    if (idx < 4) cpu->r[idx] = (cpu->r[idx] & ~0xFFu) | v;
    else cpu->r[idx - 4] = (cpu->r[idx - 4] & ~0xFF00u) | ((uint32_t)v << 8);
}

static uint32_t get_r(const CPU *cpu, int idx, int bits) {
    if (bits == 8) return get_r8(cpu, idx);
    if (bits == 16) return cpu->r[idx] & 0xFFFFu;
    return cpu->r[idx];
}

static void set_r(CPU *cpu, int idx, uint32_t v, int bits) {
    if (bits == 8) set_r8(cpu, idx, (uint8_t)v);
    else if (bits == 16) cpu->r[idx] = (cpu->r[idx] & ~0xFFFFu) | (v & 0xFFFFu);
    else cpu->r[idx] = v;
}

static int eval_cc(const CPU *cpu, int cc) {
    int cf = (cpu->eflags & FLAG_CF) != 0;
    int pf = (cpu->eflags & FLAG_PF) != 0;
    int zf = (cpu->eflags & FLAG_ZF) != 0;
    int sf = (cpu->eflags & FLAG_SF) != 0;
    int of = (cpu->eflags & FLAG_OF) != 0;
    switch (cc & 0xF) {
        case 0x0: return of;
        case 0x1: return !of;
        case 0x2: return cf;
        case 0x3: return !cf;
        case 0x4: return zf;
        case 0x5: return !zf;
        case 0x6: return cf || zf;
        case 0x7: return !cf && !zf;
        case 0x8: return sf;
        case 0x9: return !sf;
        case 0xA: return pf;
        case 0xB: return !pf;
        case 0xC: return sf != of;
        case 0xD: return sf == of;
        case 0xE: return zf || (sf != of);
        case 0xF: return !zf && (sf == of);
    }
    return 0;
}

typedef struct {
    int mod;
    int reg;
    int rm;
    int is_mem;
    uint32_t addr;
} ModRM;

static ModRM decode_modrm(CPU *cpu, int has_fs) {
    uint8_t b = fetch8(cpu);
    ModRM m;
    m.mod = (b >> 6) & 3;
    m.reg = (b >> 3) & 7;
    m.rm = b & 7;
    m.addr = 0;
    if (m.mod == 3) { m.is_mem = 0; return m; }
    m.is_mem = 1;
    uint32_t addr = 0;
    if (m.rm == 4) {
        uint8_t sib = fetch8(cpu);
        int scale = (sib >> 6) & 3;
        int index = (sib >> 3) & 7;
        int base = sib & 7;
        addr = (base == 5 && m.mod == 0) ? fetch32(cpu) : cpu->r[base];
        if (index != 4) addr += cpu->r[index] << scale;
    } else if (m.rm == 5 && m.mod == 0) {
        addr = fetch32(cpu);
    } else {
        addr = cpu->r[m.rm];
    }
    if (m.mod == 1) addr += (uint32_t)(int32_t)(int8_t)fetch8(cpu);
    else if (m.mod == 2) addr += fetch32(cpu);
    if (has_fs) addr += cpu->fs_base;
    m.addr = addr;
    return m;
}

static uint32_t rd_rm(const CPU *cpu, const ModRM *m, int bits) {
    if (!m->is_mem) return get_r(cpu, m->rm, bits);
    if (bits == 8) return mem_r8(cpu, m->addr);
    if (bits == 16) return mem_r16(cpu, m->addr);
    return mem_r32(cpu, m->addr);
}

static void wr_rm(CPU *cpu, const ModRM *m, uint32_t v, int bits) {
    if (!m->is_mem) { set_r(cpu, m->rm, v, bits); return; }
    if (bits == 8) mem_w8(cpu, m->addr, (uint8_t)v);
    else if (bits == 16) mem_w16(cpu, m->addr, (uint16_t)v);
    else mem_w32(cpu, m->addr, v);
}

static uint32_t alu_op(CPU *cpu, int op, uint32_t a, uint32_t b, int bits) {
    switch (op & 7) {
        case 0: return alu_add(cpu, a, b, 0, bits);
        case 1: return alu_logic(cpu, a | b, bits);
        case 2: return alu_add(cpu, a, b, (cpu->eflags & FLAG_CF) ? 1u : 0u, bits);
        case 3: return alu_sub(cpu, a, b, (cpu->eflags & FLAG_CF) ? 1u : 0u, bits);
        case 4: return alu_logic(cpu, a & b, bits);
        case 5: return alu_sub(cpu, a, b, 0, bits);
        case 6: return alu_logic(cpu, a ^ b, bits);
        case 7: (void)alu_sub(cpu, a, b, 0, bits); return a;
    }
    return a;
}

static uint32_t shift_op(CPU *cpu, int op, uint32_t val, uint32_t count, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : (bits == 16) ? 0xFFFFu : 0xFFFFFFFFu;
    uint32_t sign = (bits == 8) ? 0x80u : (bits == 16) ? 0x8000u : 0x80000000u;
    count &= 31u;
    val &= mask;
    if (count == 0) return val;
    uint32_t r = val;
    int cf = 0;
    switch (op & 7) {
        case 0:
            count %= (uint32_t)bits;
            r = ((val << count) | (val >> (bits - count))) & mask;
            cpu->eflags = (cpu->eflags & ~FLAG_CF) | ((r & 1) ? FLAG_CF : 0);
            return r;
        case 1:
            count %= (uint32_t)bits;
            r = ((val >> count) | (val << (bits - count))) & mask;
            cpu->eflags = (cpu->eflags & ~FLAG_CF) | ((r & sign) ? FLAG_CF : 0);
            return r;
        case 2: /* RCL */
            for (uint32_t i = 0; i < count; i++) {
                int old_cf = (cpu->eflags & FLAG_CF) ? 1 : 0;
                int new_cf = (val & sign) ? 1 : 0;
                val = ((val << 1) | (uint32_t)old_cf) & mask;
                cpu->eflags = (cpu->eflags & ~FLAG_CF) | (new_cf ? FLAG_CF : 0);
            }
            return val;
        case 3: /* RCR */
            for (uint32_t i = 0; i < count; i++) {
                int old_cf = (cpu->eflags & FLAG_CF) ? 1 : 0;
                int new_cf = val & 1;
                val = (val >> 1) | (old_cf ? sign : 0);
                cpu->eflags = (cpu->eflags & ~FLAG_CF) | (new_cf ? FLAG_CF : 0);
            }
            return val;
        case 4: case 6:
            cf = count <= (uint32_t)bits ? ((val >> (bits - count)) & 1) : 0;
            r = (val << count) & mask;
            cpu->eflags = (cpu->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
            if (count == 1 && (((r & sign) != 0) != cf)) cpu->eflags |= FLAG_OF;
            set_szp(cpu, r, bits);
            return r;
        case 5:
            cf = count <= (uint32_t)bits ? ((val >> (count - 1)) & 1) : 0;
            r = val >> count;
            cpu->eflags = (cpu->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
            if (count == 1 && (val & sign)) cpu->eflags |= FLAG_OF;
            set_szp(cpu, r, bits);
            return r;
        case 7: {
            int32_t sv = (bits == 8) ? (int8_t)val : (bits == 16) ? (int16_t)val : (int32_t)val;
            uint32_t sh = count < (uint32_t)bits ? count : (uint32_t)bits - 1;
            cf = (sv >> (sh > 0 ? sh - 1 : 0)) & 1;
            r = (uint32_t)(sv >> sh) & mask;
            cpu->eflags = (cpu->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
            set_szp(cpu, r, bits);
            return r;
        }
    }
    return r;
}

/* x87 helpers */
static double fpu_get(const CPU *cpu, int i) { return cpu->st[(cpu->fpu_top + i) & 7]; }
static void fpu_set(CPU *cpu, int i, double v) { cpu->st[(cpu->fpu_top + i) & 7] = v; }
static void fpu_push(CPU *cpu, double v) {
    cpu->fpu_top = (cpu->fpu_top - 1) & 7;
    cpu->st[cpu->fpu_top] = v;
}
static double fpu_pop(CPU *cpu) {
    double v = cpu->st[cpu->fpu_top];
    cpu->fpu_top = (cpu->fpu_top + 1) & 7;
    return v;
}
static void fpu_cmp(CPU *cpu, double a, double b) {
    cpu->fpu_sw &= ~0x4500u;
    if (isnan(a) || isnan(b)) cpu->fpu_sw |= 0x4500u;
    else if (a > b) {}
    else if (a < b) cpu->fpu_sw |= 0x0100u;
    else cpu->fpu_sw |= 0x4000u;
}
static void fpu_cmpi(CPU *cpu, double a, double b) {
    cpu->eflags &= ~(FLAG_ZF | FLAG_PF | FLAG_CF);
    if (isnan(a) || isnan(b)) cpu->eflags |= (FLAG_ZF | FLAG_PF | FLAG_CF);
    else if (a < b) cpu->eflags |= FLAG_CF;
    else if (a == b) cpu->eflags |= FLAG_ZF;
}
static double rd_f32(const CPU *cpu, uint32_t va) {
    float f = 0.0f;
    if (mem_in_bounds(cpu, va, 4)) memcpy(&f, cpu->mem + va, 4);
    return (double)f;
}
static double rd_f64(const CPU *cpu, uint32_t va) {
    double d = 0.0;
    if (mem_in_bounds(cpu, va, 8)) memcpy(&d, cpu->mem + va, 8);
    return d;
}
static void wr_f32(CPU *cpu, uint32_t va, double v) {
    float f = (float)v;
    if (mem_in_bounds(cpu, va, 4)) memcpy(cpu->mem + va, &f, 4);
}
static void wr_f64(CPU *cpu, uint32_t va, double v) {
    if (mem_in_bounds(cpu, va, 8)) memcpy(cpu->mem + va, &v, 8);
}

static int handle_x87(CPU *cpu, uint8_t op, int has_fs) {
    ModRM m = decode_modrm(cpu, has_fs);
    uint8_t modrm = (uint8_t)((m.mod << 6) | (m.reg << 3) | m.rm);
    switch (op) {
        case 0xD8: {
            double rhs = m.is_mem ? rd_f32(cpu, m.addr) : fpu_get(cpu, m.rm);
            double lhs = fpu_get(cpu, 0);
            switch (m.reg) {
                case 0: fpu_set(cpu, 0, lhs + rhs); break;
                case 1: fpu_set(cpu, 0, lhs * rhs); break;
                case 2: fpu_cmp(cpu, lhs, rhs); break;
                case 3: fpu_cmp(cpu, lhs, rhs); (void)fpu_pop(cpu); break;
                case 4: fpu_set(cpu, 0, lhs - rhs); break;
                case 5: fpu_set(cpu, 0, rhs - lhs); break;
                case 6: fpu_set(cpu, 0, lhs / rhs); break;
                case 7: fpu_set(cpu, 0, rhs / lhs); break;
            }
            return 0;
        }
        case 0xD9:
            if (m.is_mem) {
                switch (m.reg) {
                    case 0: fpu_push(cpu, rd_f32(cpu, m.addr)); break;
                    case 2: wr_f32(cpu, m.addr, fpu_get(cpu, 0)); break;
                    case 3: wr_f32(cpu, m.addr, fpu_pop(cpu)); break;
                    case 5: cpu->fpu_cw = mem_r16(cpu, m.addr); break;
                    case 7: mem_w16(cpu, m.addr, cpu->fpu_cw); break;
                    default: break;
                }
            } else {
                if (m.reg == 0) fpu_push(cpu, fpu_get(cpu, m.rm));
                else if (m.reg == 1) {
                    double a = fpu_get(cpu, 0), b = fpu_get(cpu, m.rm);
                    fpu_set(cpu, 0, b); fpu_set(cpu, m.rm, a);
                } else {
                    switch (modrm) {
                        case 0xD0: break; /* FNOP */
                        case 0xE0: fpu_set(cpu, 0, -fpu_get(cpu, 0)); break;
                        case 0xE1: fpu_set(cpu, 0, fabs(fpu_get(cpu, 0))); break;
                        case 0xE8: fpu_push(cpu, 1.0); break;
                        case 0xE9: fpu_push(cpu, 3.32192809488736234787); break; /* FLDL2T */
                        case 0xEA: fpu_push(cpu, 1.44269504088896340736); break; /* FLDL2E */
                        case 0xEB: fpu_push(cpu, 3.14159265358979323846); break; /* FLDPI */
                        case 0xEC: fpu_push(cpu, 0.30102999566398119521); break; /* FLDLG2 */
                        case 0xED: fpu_push(cpu, 0.69314718055994530942); break; /* FLDLN2 */
                        case 0xEE: fpu_push(cpu, 0.0); break;
                        case 0xF0: fpu_set(cpu, 0, exp2(fpu_get(cpu, 0)) - 1.0); break;
                        case 0xF1: { double x = fpu_pop(cpu); fpu_set(cpu, 0, fpu_get(cpu, 0) * log2(x)); break; }
                        case 0xF2: fpu_set(cpu, 0, tan(fpu_get(cpu, 0))); fpu_push(cpu, 1.0); break;
                        case 0xF3: { double x = fpu_pop(cpu); fpu_set(cpu, 0, atan2(fpu_get(cpu, 0), x)); break; }
                        case 0xFA: fpu_set(cpu, 0, sqrt(fpu_get(cpu, 0))); break;
                        case 0xFB: { double a = fpu_get(cpu, 0); fpu_set(cpu, 0, sin(a)); fpu_push(cpu, cos(a)); break; }
                        case 0xFC: fpu_set(cpu, 0, rint(fpu_get(cpu, 0))); break;
                        case 0xFD: fpu_set(cpu, 0, ldexp(fpu_get(cpu, 0), (int)trunc(fpu_get(cpu, 1)))); break;
                        case 0xFE: fpu_set(cpu, 0, sin(fpu_get(cpu, 0))); break;
                        case 0xFF: fpu_set(cpu, 0, cos(fpu_get(cpu, 0))); break;
                        default: break;
                    }
                }
            }
            return 0;
        case 0xDA:
            if (m.is_mem) {
                double rhs = (double)(int32_t)mem_r32(cpu, m.addr);
                double lhs = fpu_get(cpu, 0);
                switch (m.reg) {
                    case 0: fpu_set(cpu, 0, lhs + rhs); break;
                    case 1: fpu_set(cpu, 0, lhs * rhs); break;
                    case 2: fpu_cmp(cpu, lhs, rhs); break;
                    case 3: fpu_cmp(cpu, lhs, rhs); (void)fpu_pop(cpu); break;
                    case 4: fpu_set(cpu, 0, lhs - rhs); break;
                    case 5: fpu_set(cpu, 0, rhs - lhs); break;
                    case 6: fpu_set(cpu, 0, lhs / rhs); break;
                    case 7: fpu_set(cpu, 0, rhs / lhs); break;
                }
            } else if (modrm == 0xE9) {
                fpu_cmp(cpu, fpu_get(cpu, 0), fpu_get(cpu, 1));
                (void)fpu_pop(cpu); (void)fpu_pop(cpu);
            }
            return 0;
        case 0xDB:
            if (m.is_mem) {
                if (m.reg == 0) fpu_push(cpu, (double)(int32_t)mem_r32(cpu, m.addr));
                else if (m.reg == 1) mem_w32(cpu, m.addr, (uint32_t)(int32_t)trunc(fpu_pop(cpu)));
                else if (m.reg == 2) mem_w32(cpu, m.addr, (uint32_t)(int32_t)lrint(fpu_get(cpu, 0)));
                else if (m.reg == 3) mem_w32(cpu, m.addr, (uint32_t)(int32_t)lrint(fpu_pop(cpu)));
            } else {
                if (modrm == 0xE2) cpu->fpu_sw &= 0x7F00u; /* FNCLEX */
                else if (modrm == 0xE3) { cpu->fpu_cw = 0x037Fu; cpu->fpu_sw = 0; cpu->fpu_top = 0; } /* FNINIT */
                else if (m.reg == 5) fpu_cmpi(cpu, fpu_get(cpu, 0), fpu_get(cpu, m.rm)); /* FUCOMI */
                else if (m.reg == 6) fpu_cmpi(cpu, fpu_get(cpu, 0), fpu_get(cpu, m.rm)); /* FCOMI */
            }
            return 0;
        case 0xDC: {
            double rhs = m.is_mem ? rd_f64(cpu, m.addr) : fpu_get(cpu, m.rm);
            int dst = m.is_mem ? 0 : m.rm;
            double lhs = m.is_mem ? fpu_get(cpu, 0) : rhs;
            if (!m.is_mem) rhs = fpu_get(cpu, 0);
            switch (m.reg) {
                case 0: fpu_set(cpu, dst, lhs + rhs); break;
                case 1: fpu_set(cpu, dst, lhs * rhs); break;
                case 2: fpu_cmp(cpu, lhs, rhs); break;
                case 3: fpu_cmp(cpu, lhs, rhs); (void)fpu_pop(cpu); break;
                case 4: fpu_set(cpu, dst, lhs - rhs); break;
                case 5: fpu_set(cpu, dst, rhs - lhs); break;
                case 6: fpu_set(cpu, dst, lhs / rhs); break;
                case 7: fpu_set(cpu, dst, rhs / lhs); break;
            }
            return 0;
        }
        case 0xDD:
            if (m.is_mem) {
                if (m.reg == 0) fpu_push(cpu, rd_f64(cpu, m.addr));
                else if (m.reg == 1) mem_w64(cpu, m.addr, (uint64_t)(int64_t)trunc(fpu_pop(cpu)));
                else if (m.reg == 2) wr_f64(cpu, m.addr, fpu_get(cpu, 0));
                else if (m.reg == 3) wr_f64(cpu, m.addr, fpu_pop(cpu));
                else if (m.reg == 7) mem_w16(cpu, m.addr, cpu->fpu_sw);
            } else {
                if (m.reg == 2) fpu_set(cpu, m.rm, fpu_get(cpu, 0));
                else if (m.reg == 3) { fpu_set(cpu, m.rm, fpu_get(cpu, 0)); (void)fpu_pop(cpu); }
                else if (m.reg == 4) fpu_cmp(cpu, fpu_get(cpu, 0), fpu_get(cpu, m.rm));
                else if (m.reg == 5) { fpu_cmp(cpu, fpu_get(cpu, 0), fpu_get(cpu, m.rm)); (void)fpu_pop(cpu); }
            }
            return 0;
        case 0xDE:
            if (m.is_mem) {
                double rhs = (double)(int16_t)mem_r16(cpu, m.addr);
                double lhs = fpu_get(cpu, 0);
                switch (m.reg) {
                    case 0: fpu_set(cpu, 0, lhs + rhs); break;
                    case 1: fpu_set(cpu, 0, lhs * rhs); break;
                    case 4: fpu_set(cpu, 0, lhs - rhs); break;
                    case 5: fpu_set(cpu, 0, rhs - lhs); break;
                    case 6: fpu_set(cpu, 0, lhs / rhs); break;
                    case 7: fpu_set(cpu, 0, rhs / lhs); break;
                    default: break;
                }
            } else {
                double st0 = fpu_get(cpu, 0);
                double stm = fpu_get(cpu, m.rm);
                switch (m.reg) {
                    case 0: fpu_set(cpu, m.rm, stm + st0); (void)fpu_pop(cpu); break;
                    case 1: fpu_set(cpu, m.rm, stm * st0); (void)fpu_pop(cpu); break;
                    case 3: fpu_cmp(cpu, st0, stm); (void)fpu_pop(cpu); (void)fpu_pop(cpu); break;
                    case 4: fpu_set(cpu, m.rm, st0 - stm); (void)fpu_pop(cpu); break;
                    case 5: fpu_set(cpu, m.rm, stm - st0); (void)fpu_pop(cpu); break;
                    case 6: fpu_set(cpu, m.rm, st0 / stm); (void)fpu_pop(cpu); break;
                    case 7: fpu_set(cpu, m.rm, stm / st0); (void)fpu_pop(cpu); break;
                }
            }
            return 0;
        case 0xDF:
            if (!m.is_mem) {
                if (m.reg == 4 && m.rm == 0) {
                    cpu->r[REG_EAX] = (cpu->r[REG_EAX] & ~0xFFFFu) | cpu->fpu_sw;
                } else if (m.reg == 5) {
                    fpu_cmpi(cpu, fpu_get(cpu, 0), fpu_get(cpu, m.rm)); (void)fpu_pop(cpu);
                } else if (m.reg == 6) {
                    fpu_cmpi(cpu, fpu_get(cpu, 0), fpu_get(cpu, m.rm)); (void)fpu_pop(cpu);
                }
            } else {
                if (m.reg == 0) fpu_push(cpu, (double)(int16_t)mem_r16(cpu, m.addr));
                else if (m.reg == 2) mem_w16(cpu, m.addr, (uint16_t)(int16_t)lrint(fpu_get(cpu, 0)));
                else if (m.reg == 3) mem_w16(cpu, m.addr, (uint16_t)(int16_t)lrint(fpu_pop(cpu)));
                else if (m.reg == 5) fpu_push(cpu, (double)(int64_t)mem_r64(cpu, m.addr));
                else if (m.reg == 7) mem_w64(cpu, m.addr, (uint64_t)(int64_t)llrint(fpu_pop(cpu)));
            }
            return 0;
    }
    return 0;
}

static float xmm_get_f32(const CPU *cpu, int idx) {
    float f = 0.0f;
    uint32_t bits = (uint32_t)cpu->xmm[idx].lo;
    memcpy(&f, &bits, 4);
    return f;
}
static void xmm_set_f32(CPU *cpu, int idx, float f) {
    uint32_t bits = 0;
    memcpy(&bits, &f, 4);
    cpu->xmm[idx].lo = (cpu->xmm[idx].lo & ~0xFFFFFFFFull) | bits;
}
static double xmm_get_f64(const CPU *cpu, int idx) {
    double d = 0.0;
    memcpy(&d, &cpu->xmm[idx].lo, 8);
    return d;
}
static void xmm_set_f64(CPU *cpu, int idx, double d) {
    memcpy(&cpu->xmm[idx].lo, &d, 8);
}

int x86_step(CPU *cpu) {
    if (cpu->halted) return 0;

    if (cpu->eip >= THUNK_BASE && cpu->eip < THUNK_END) {
        if (cpu->eip == THUNK_END - 4u) {
            cpu->halted = 1;
            snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "returned from entry point");
            return 0;
        }
        uint32_t tid = (cpu->eip - THUNK_BASE) / 4u;
        if (!cpu->dispatch_thunk) {
            cpu->halted = 1;
            snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "no thunk dispatcher for id %u", tid);
            return -1;
        }
        return cpu->dispatch_thunk(cpu, tid);
    }

    if (cpu->eip >= cpu->mem_size) {
        cpu->halted = 1;
        snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "EIP out of bounds: 0x%08x", cpu->eip);
        return -1;
    }

    uint32_t start_eip = cpu->eip;
    int opsize = 32;
    int has_66 = 0;
    int has_fs = 0;
    int rep = 0; /* 0=none, 1=F3, 2=F2 */

    uint8_t op = 0;
    for (;;) {
        op = fetch8(cpu);
        if (op == 0x66) { opsize = 16; has_66 = 1; }
        else if (op == 0x64) has_fs = 1;
        else if (op == 0xF3) rep = 1;
        else if (op == 0xF2) rep = 2;
        else if (op == 0xF0 || op == 0x2E || op == 0x3E || op == 0x26 || op == 0x36 || op == 0x9B) continue;
        else break;
    }

    cpu->insn_count++;

    if ((op & 0xC0u) == 0x00u && (op & 7u) <= 5u && op <= 0x3Du) {
        int alu = (op >> 3) & 7;
        int sub = op & 7;
        if (sub == 0 || sub == 1) {
            int bits = sub ? opsize : 8;
            ModRM m = decode_modrm(cpu, has_fs);
            uint32_t r = alu_op(cpu, alu, rd_rm(cpu, &m, bits), get_r(cpu, m.reg, bits), bits);
            if (alu != 7) wr_rm(cpu, &m, r, bits);
            return 1;
        } else if (sub == 2 || sub == 3) {
            int bits = (sub == 3) ? opsize : 8;
            ModRM m = decode_modrm(cpu, has_fs);
            uint32_t r = alu_op(cpu, alu, get_r(cpu, m.reg, bits), rd_rm(cpu, &m, bits), bits);
            if (alu != 7) set_r(cpu, m.reg, r, bits);
            return 1;
        } else if (sub == 4) {
            uint32_t imm = fetch8(cpu);
            uint32_t r = alu_op(cpu, alu, get_r(cpu, REG_EAX, 8), imm, 8);
            if (alu != 7) set_r(cpu, REG_EAX, r, 8);
            return 1;
        } else {
            uint32_t imm = (opsize == 16) ? fetch16(cpu) : fetch32(cpu);
            uint32_t r = alu_op(cpu, alu, get_r(cpu, REG_EAX, opsize), imm, opsize);
            if (alu != 7) set_r(cpu, REG_EAX, r, opsize);
            return 1;
        }
    }

    if (op >= 0x40 && op <= 0x47) {
        int reg = op & 7;
        uint32_t old_cf = cpu->eflags & FLAG_CF;
        set_r(cpu, reg, alu_add(cpu, get_r(cpu, reg, opsize), 1, 0, opsize), opsize);
        cpu->eflags = (cpu->eflags & ~FLAG_CF) | old_cf;
        return 1;
    }
    if (op >= 0x48 && op <= 0x4F) {
        int reg = op & 7;
        uint32_t old_cf = cpu->eflags & FLAG_CF;
        set_r(cpu, reg, alu_sub(cpu, get_r(cpu, reg, opsize), 1, 0, opsize), opsize);
        cpu->eflags = (cpu->eflags & ~FLAG_CF) | old_cf;
        return 1;
    }
    if (op >= 0x50 && op <= 0x57) { cpu_push32(cpu, cpu->r[op & 7]); return 1; }
    if (op >= 0x58 && op <= 0x5F) { cpu->r[op & 7] = cpu_pop32(cpu); return 1; }
    if (op >= 0x70 && op <= 0x7F) {
        int8_t rel = (int8_t)fetch8(cpu);
        if (eval_cc(cpu, op)) cpu->eip = (uint32_t)((int32_t)cpu->eip + rel);
        return 1;
    }
    if (op >= 0xB0 && op <= 0xB7) { set_r8(cpu, op & 7, fetch8(cpu)); return 1; }
    if (op >= 0xB8 && op <= 0xBF) {
        uint32_t imm = (opsize == 16) ? fetch16(cpu) : fetch32(cpu);
        set_r(cpu, op & 7, imm, opsize);
        return 1;
    }
    if (op >= 0x90 && op <= 0x97) {
        if (op != 0x90) {
            uint32_t t = cpu->r[REG_EAX];
            cpu->r[REG_EAX] = cpu->r[op & 7];
            cpu->r[op & 7] = t;
        }
        return 1;
    }
    if (op >= 0xD8 && op <= 0xDF) {
        return handle_x87(cpu, op, has_fs) == 0 ? 1 : -1;
    }

    switch (op) {
        case 0x60: {
            uint32_t sp = cpu->r[REG_ESP];
            cpu_push32(cpu, cpu->r[REG_EAX]); cpu_push32(cpu, cpu->r[REG_ECX]);
            cpu_push32(cpu, cpu->r[REG_EDX]); cpu_push32(cpu, cpu->r[REG_EBX]);
            cpu_push32(cpu, sp);              cpu_push32(cpu, cpu->r[REG_EBP]);
            cpu_push32(cpu, cpu->r[REG_ESI]); cpu_push32(cpu, cpu->r[REG_EDI]);
            return 1;
        }
        case 0x61: {
            cpu->r[REG_EDI] = cpu_pop32(cpu); cpu->r[REG_ESI] = cpu_pop32(cpu);
            cpu->r[REG_EBP] = cpu_pop32(cpu); (void)cpu_pop32(cpu);
            cpu->r[REG_EBX] = cpu_pop32(cpu); cpu->r[REG_EDX] = cpu_pop32(cpu);
            cpu->r[REG_ECX] = cpu_pop32(cpu); cpu->r[REG_EAX] = cpu_pop32(cpu);
            return 1;
        }
        case 0x68: cpu_push32(cpu, fetch32(cpu)); return 1;
        case 0x6A: cpu_push32(cpu, (uint32_t)(int32_t)(int8_t)fetch8(cpu)); return 1;
        case 0x69: {
            ModRM m = decode_modrm(cpu, has_fs);
            int32_t a = (int32_t)rd_rm(cpu, &m, opsize);
            int32_t b = (int32_t)((opsize == 16) ? (int16_t)fetch16(cpu) : fetch32(cpu));
            set_r(cpu, m.reg, (uint32_t)(a * b), opsize);
            return 1;
        }
        case 0x6B: {
            ModRM m = decode_modrm(cpu, has_fs);
            int32_t a = (int32_t)rd_rm(cpu, &m, opsize);
            int32_t b = (int32_t)(int8_t)fetch8(cpu);
            set_r(cpu, m.reg, (uint32_t)(a * b), opsize);
            return 1;
        }
        case 0x80: case 0x82: case 0x81: case 0x83: {
            int bits = (op == 0x80 || op == 0x82) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            uint32_t imm = (op == 0x80 || op == 0x82) ? fetch8(cpu)
                         : (op == 0x83) ? (uint32_t)(int32_t)(int8_t)fetch8(cpu)
                         : (opsize == 16 ? fetch16(cpu) : fetch32(cpu));
            uint32_t r = alu_op(cpu, m.reg, rd_rm(cpu, &m, bits), imm, bits);
            if (m.reg != 7) wr_rm(cpu, &m, r, bits);
            return 1;
        }
        case 0x84: case 0x85: {
            int bits = (op == 0x84) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            (void)alu_logic(cpu, rd_rm(cpu, &m, bits) & get_r(cpu, m.reg, bits), bits);
            return 1;
        }
        case 0x86: case 0x87: {
            int bits = (op == 0x86) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            uint32_t a = rd_rm(cpu, &m, bits), b = get_r(cpu, m.reg, bits);
            wr_rm(cpu, &m, b, bits); set_r(cpu, m.reg, a, bits);
            return 1;
        }
        case 0x88: case 0x89: {
            int bits = (op == 0x88) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            wr_rm(cpu, &m, get_r(cpu, m.reg, bits), bits);
            return 1;
        }
        case 0x8A: case 0x8B: {
            int bits = (op == 0x8A) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            set_r(cpu, m.reg, rd_rm(cpu, &m, bits), bits);
            return 1;
        }
        case 0x8C: { ModRM m = decode_modrm(cpu, has_fs); wr_rm(cpu, &m, 0x23u, 16); return 1; }
        case 0x8E: { (void)decode_modrm(cpu, has_fs); return 1; }
        case 0x8D: {
            ModRM m = decode_modrm(cpu, 0);
            set_r(cpu, m.reg, m.addr, opsize);
            return 1;
        }
        case 0x8F: { ModRM m = decode_modrm(cpu, has_fs); wr_rm(cpu, &m, cpu_pop32(cpu), 32); return 1; }
        case 0x98:
            if (opsize == 16) set_r(cpu, REG_EAX, (uint32_t)(int16_t)(int8_t)cpu->r[REG_EAX], 16);
            else cpu->r[REG_EAX] = (uint32_t)(int32_t)(int16_t)cpu->r[REG_EAX];
            return 1;
        case 0x99:
            if (opsize == 16) set_r(cpu, REG_EDX, (cpu->r[REG_EAX] & 0x8000u) ? 0xFFFFu : 0u, 16);
            else cpu->r[REG_EDX] = (cpu->r[REG_EAX] & 0x80000000u) ? 0xFFFFFFFFu : 0u;
            return 1;
        case 0x06: cpu_push32(cpu, 0x2Bu); return 1; /* PUSH ES */
        case 0x07: (void)cpu_pop32(cpu); return 1; /* POP ES */
        case 0x0E: cpu_push32(cpu, 0x23u); return 1; /* PUSH CS */
        case 0x16: cpu_push32(cpu, 0x2Bu); return 1; /* PUSH SS */
        case 0x17: (void)cpu_pop32(cpu); return 1; /* POP SS */
        case 0x1E: cpu_push32(cpu, 0x2Bu); return 1; /* PUSH DS */
        case 0x1F: (void)cpu_pop32(cpu); return 1; /* POP DS */
        case 0x9C: cpu_push32(cpu, cpu->eflags); return 1;
        case 0x9D: cpu->eflags = cpu_pop32(cpu); return 1;
        case 0x9E: { /* SAHF */
            uint8_t ah = (uint8_t)((cpu->r[REG_EAX] >> 8) & 0xD5u);
            cpu->eflags = (cpu->eflags & ~0xD5u) | ah;
            return 1;
        }
        case 0x9F: { /* LAHF */
            uint8_t ah = (uint8_t)((cpu->eflags & 0xD5u) | 0x02u);
            set_r8(cpu, 4, ah);
            return 1;
        }
        case 0xA0: case 0xA1: {
            uint32_t va = fetch32(cpu) + (has_fs ? cpu->fs_base : 0);
            if (op == 0xA0) set_r8(cpu, REG_EAX, mem_r8(cpu, va));
            else set_r(cpu, REG_EAX, opsize == 16 ? mem_r16(cpu, va) : mem_r32(cpu, va), opsize);
            return 1;
        }
        case 0xA2: case 0xA3: {
            uint32_t va = fetch32(cpu) + (has_fs ? cpu->fs_base : 0);
            if (op == 0xA2) mem_w8(cpu, va, (uint8_t)get_r8(cpu, REG_EAX));
            else if (opsize == 16) mem_w16(cpu, va, (uint16_t)cpu->r[REG_EAX]);
            else mem_w32(cpu, va, cpu->r[REG_EAX]);
            return 1;
        }
        case 0xA4: case 0xA5: {
            int sz = (op == 0xA4) ? 1 : (opsize == 16 ? 2 : 4);
            int32_t step = (cpu->eflags & FLAG_DF) ? -sz : sz;
            uint32_t cnt = rep ? cpu->r[REG_ECX] : 1u;
            while (cnt--) {
                if (sz == 1) mem_w8(cpu, cpu->r[REG_EDI], mem_r8(cpu, cpu->r[REG_ESI]));
                else if (sz == 2) mem_w16(cpu, cpu->r[REG_EDI], mem_r16(cpu, cpu->r[REG_ESI]));
                else mem_w32(cpu, cpu->r[REG_EDI], mem_r32(cpu, cpu->r[REG_ESI]));
                cpu->r[REG_ESI] += (uint32_t)step;
                cpu->r[REG_EDI] += (uint32_t)step;
            }
            if (rep) cpu->r[REG_ECX] = 0;
            return 1;
        }
        case 0xA6: case 0xA7: {
            int sz = (op == 0xA6) ? 1 : (opsize == 16 ? 2 : 4);
            int bits = sz * 8;
            int32_t step = (cpu->eflags & FLAG_DF) ? -sz : sz;
            uint32_t cnt = rep ? cpu->r[REG_ECX] : 1u;
            while (cnt--) {
                uint32_t a = sz == 1 ? mem_r8(cpu, cpu->r[REG_ESI]) : sz == 2 ? mem_r16(cpu, cpu->r[REG_ESI]) : mem_r32(cpu, cpu->r[REG_ESI]);
                uint32_t b = sz == 1 ? mem_r8(cpu, cpu->r[REG_EDI]) : sz == 2 ? mem_r16(cpu, cpu->r[REG_EDI]) : mem_r32(cpu, cpu->r[REG_EDI]);
                (void)alu_sub(cpu, a, b, 0, bits);
                cpu->r[REG_ESI] += (uint32_t)step;
                cpu->r[REG_EDI] += (uint32_t)step;
                if (rep) {
                    cpu->r[REG_ECX]--;
                    if (rep == 1 && !(cpu->eflags & FLAG_ZF)) break;
                    if (rep == 2 && (cpu->eflags & FLAG_ZF)) break;
                }
            }
            return 1;
        }
        case 0xA8: (void)alu_logic(cpu, get_r8(cpu, REG_EAX) & fetch8(cpu), 8); return 1;
        case 0xA9: {
            uint32_t imm = (opsize == 16) ? fetch16(cpu) : fetch32(cpu);
            (void)alu_logic(cpu, get_r(cpu, REG_EAX, opsize) & imm, opsize);
            return 1;
        }
        case 0xAA: case 0xAB: {
            int sz = (op == 0xAA) ? 1 : (opsize == 16 ? 2 : 4);
            int32_t step = (cpu->eflags & FLAG_DF) ? -sz : sz;
            uint32_t cnt = rep ? cpu->r[REG_ECX] : 1u;
            while (cnt--) {
                if (sz == 1) mem_w8(cpu, cpu->r[REG_EDI], (uint8_t)cpu->r[REG_EAX]);
                else if (sz == 2) mem_w16(cpu, cpu->r[REG_EDI], (uint16_t)cpu->r[REG_EAX]);
                else mem_w32(cpu, cpu->r[REG_EDI], cpu->r[REG_EAX]);
                cpu->r[REG_EDI] += (uint32_t)step;
            }
            if (rep) cpu->r[REG_ECX] = 0;
            return 1;
        }
        case 0xAC: case 0xAD: {
            int sz = (op == 0xAC) ? 1 : (opsize == 16 ? 2 : 4);
            int32_t step = (cpu->eflags & FLAG_DF) ? -sz : sz;
            if (sz == 1) set_r8(cpu, REG_EAX, mem_r8(cpu, cpu->r[REG_ESI]));
            else if (sz == 2) set_r(cpu, REG_EAX, mem_r16(cpu, cpu->r[REG_ESI]), 16);
            else cpu->r[REG_EAX] = mem_r32(cpu, cpu->r[REG_ESI]);
            cpu->r[REG_ESI] += (uint32_t)step;
            return 1;
        }
        case 0xAE: case 0xAF: {
            int sz = (op == 0xAE) ? 1 : (opsize == 16 ? 2 : 4);
            int bits = sz * 8;
            int32_t step = (cpu->eflags & FLAG_DF) ? -sz : sz;
            uint32_t a = get_r(cpu, REG_EAX, bits);
            uint32_t cnt = rep ? cpu->r[REG_ECX] : 1u;
            while (cnt--) {
                uint32_t b = sz == 1 ? mem_r8(cpu, cpu->r[REG_EDI]) : sz == 2 ? mem_r16(cpu, cpu->r[REG_EDI]) : mem_r32(cpu, cpu->r[REG_EDI]);
                (void)alu_sub(cpu, a, b, 0, bits);
                cpu->r[REG_EDI] += (uint32_t)step;
                if (rep) {
                    cpu->r[REG_ECX]--;
                    if (rep == 1 && !(cpu->eflags & FLAG_ZF)) break;
                    if (rep == 2 && (cpu->eflags & FLAG_ZF)) break;
                }
            }
            return 1;
        }
        case 0xC0: case 0xC1: {
            int bits = (op == 0xC0) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            uint32_t cnt = fetch8(cpu);
            wr_rm(cpu, &m, shift_op(cpu, m.reg, rd_rm(cpu, &m, bits), cnt, bits), bits);
            return 1;
        }
        case 0xC2: { uint16_t n = fetch16(cpu); cpu->eip = cpu_pop32(cpu); cpu->r[REG_ESP] += n; return 1; }
        case 0xC3: cpu->eip = cpu_pop32(cpu); return 1;
        case 0xC6: case 0xC7: {
            int bits = (op == 0xC6) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            uint32_t imm = (bits == 8) ? fetch8(cpu) : (bits == 16 ? fetch16(cpu) : fetch32(cpu));
            wr_rm(cpu, &m, imm, bits);
            return 1;
        }
        case 0xC8: { /* ENTER */
            uint16_t sz = fetch16(cpu);
            (void)fetch8(cpu);
            cpu_push32(cpu, cpu->r[REG_EBP]);
            cpu->r[REG_EBP] = cpu->r[REG_ESP];
            cpu->r[REG_ESP] -= sz;
            return 1;
        }
        case 0xC9: cpu->r[REG_ESP] = cpu->r[REG_EBP]; cpu->r[REG_EBP] = cpu_pop32(cpu); return 1;
        case 0xCC:
            cpu->halted = 1;
            snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "INT3 at 0x%08x", start_eip);
            return -1;
        case 0xD0: case 0xD1: {
            int bits = (op == 0xD0) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            wr_rm(cpu, &m, shift_op(cpu, m.reg, rd_rm(cpu, &m, bits), 1, bits), bits);
            return 1;
        }
        case 0xD2: case 0xD3: {
            int bits = (op == 0xD2) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            wr_rm(cpu, &m, shift_op(cpu, m.reg, rd_rm(cpu, &m, bits), cpu->r[REG_ECX], bits), bits);
            return 1;
        }
        case 0xE2: { /* LOOP */
            int8_t rel = (int8_t)fetch8(cpu);
            cpu->r[REG_ECX]--;
            if (cpu->r[REG_ECX] != 0) cpu->eip = (uint32_t)((int32_t)cpu->eip + rel);
            return 1;
        }
        case 0xE3: { /* JECXZ */
            int8_t rel = (int8_t)fetch8(cpu);
            if (cpu->r[REG_ECX] == 0) cpu->eip = (uint32_t)((int32_t)cpu->eip + rel);
            return 1;
        }
        case 0xE8: { int32_t rel = (int32_t)fetch32(cpu); cpu_push32(cpu, cpu->eip); cpu->eip = (uint32_t)((int32_t)cpu->eip + rel); return 1; }
        case 0xE9: { int32_t rel = (int32_t)fetch32(cpu); cpu->eip = (uint32_t)((int32_t)cpu->eip + rel); return 1; }
        case 0xEB: { int8_t rel = (int8_t)fetch8(cpu); cpu->eip = (uint32_t)((int32_t)cpu->eip + rel); return 1; }
        case 0xF5: cpu->eflags ^= FLAG_CF; return 1; /* CMC */
        case 0xF8: cpu->eflags &= ~FLAG_CF; return 1; /* CLC */
        case 0xF9: cpu->eflags |= FLAG_CF; return 1; /* STC */
        case 0xFC: cpu->eflags &= ~FLAG_DF; return 1;
        case 0xFD: cpu->eflags |= FLAG_DF; return 1;
        case 0xF6: case 0xF7: {
            int bits = (op == 0xF6) ? 8 : opsize;
            uint32_t mask = (bits == 8) ? 0xFFu : (bits == 16) ? 0xFFFFu : 0xFFFFFFFFu;
            ModRM m = decode_modrm(cpu, has_fs);
            uint32_t v = rd_rm(cpu, &m, bits);
            switch (m.reg) {
                case 0: case 1: {
                    uint32_t imm = (bits == 8) ? fetch8(cpu) : (bits == 16 ? fetch16(cpu) : fetch32(cpu));
                    (void)alu_logic(cpu, v & imm, bits);
                    break;
                }
                case 2: wr_rm(cpu, &m, ~v & mask, bits); break;
                case 3: wr_rm(cpu, &m, alu_sub(cpu, 0, v, 0, bits), bits); break;
                case 4: {
                    uint64_t p = (uint64_t)get_r(cpu, REG_EAX, bits) * (uint64_t)v;
                    if (bits == 8) set_r(cpu, REG_EAX, (uint32_t)p, 16);
                    else { set_r(cpu, REG_EAX, (uint32_t)p, bits); set_r(cpu, REG_EDX, (uint32_t)(p >> bits), bits); }
                    break;
                }
                case 5: {
                    int64_t sa = (bits == 8) ? (int8_t)cpu->r[REG_EAX] : (bits == 16) ? (int16_t)cpu->r[REG_EAX] : (int32_t)cpu->r[REG_EAX];
                    int64_t sb = (bits == 8) ? (int8_t)v : (bits == 16) ? (int16_t)v : (int32_t)v;
                    int64_t p = sa * sb;
                    if (bits == 8) set_r(cpu, REG_EAX, (uint32_t)p, 16);
                    else { set_r(cpu, REG_EAX, (uint32_t)p, bits); set_r(cpu, REG_EDX, (uint32_t)((uint64_t)p >> bits), bits); }
                    break;
                }
                case 6: {
                    if (v == 0) { cpu->halted = 1; snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "div by zero at 0x%08x", start_eip); return -1; }
                    if (bits == 8) { uint32_t n = cpu->r[REG_EAX] & 0xFFFFu; set_r8(cpu, REG_EAX, (uint8_t)(n / v)); set_r8(cpu, 4, (uint8_t)(n % v)); }
                    else if (bits == 16) { uint32_t n = ((cpu->r[REG_EDX] & 0xFFFFu) << 16) | (cpu->r[REG_EAX] & 0xFFFFu); set_r(cpu, REG_EAX, n / v, 16); set_r(cpu, REG_EDX, n % v, 16); }
                    else { uint64_t n = ((uint64_t)cpu->r[REG_EDX] << 32) | cpu->r[REG_EAX]; cpu->r[REG_EAX] = (uint32_t)(n / v); cpu->r[REG_EDX] = (uint32_t)(n % v); }
                    break;
                }
                case 7: {
                    if (v == 0) { cpu->halted = 1; snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "idiv by zero at 0x%08x", start_eip); return -1; }
                    if (bits == 32) {
                        int64_t n = (int64_t)(((uint64_t)cpu->r[REG_EDX] << 32) | cpu->r[REG_EAX]);
                        int32_t d = (int32_t)v;
                        cpu->r[REG_EAX] = (uint32_t)(n / d);
                        cpu->r[REG_EDX] = (uint32_t)(n % d);
                    } else if (bits == 16) {
                        int32_t n = (int32_t)(((cpu->r[REG_EDX] & 0xFFFFu) << 16) | (cpu->r[REG_EAX] & 0xFFFFu));
                        int16_t d = (int16_t)v;
                        set_r(cpu, REG_EAX, (uint32_t)(n / d), 16);
                        set_r(cpu, REG_EDX, (uint32_t)(n % d), 16);
                    }
                    break;
                }
            }
            return 1;
        }
        case 0xFE: case 0xFF: {
            int bits = (op == 0xFE) ? 8 : opsize;
            ModRM m = decode_modrm(cpu, has_fs);
            switch (m.reg) {
                case 0: {
                    uint32_t old_cf = cpu->eflags & FLAG_CF;
                    wr_rm(cpu, &m, alu_add(cpu, rd_rm(cpu, &m, bits), 1, 0, bits), bits);
                    cpu->eflags = (cpu->eflags & ~FLAG_CF) | old_cf;
                    return 1;
                }
                case 1: {
                    uint32_t old_cf = cpu->eflags & FLAG_CF;
                    wr_rm(cpu, &m, alu_sub(cpu, rd_rm(cpu, &m, bits), 1, 0, bits), bits);
                    cpu->eflags = (cpu->eflags & ~FLAG_CF) | old_cf;
                    return 1;
                }
                case 2: { uint32_t target = rd_rm(cpu, &m, 32); cpu_push32(cpu, cpu->eip); cpu->eip = target; return 1; }
                case 4: cpu->eip = rd_rm(cpu, &m, 32); return 1;
                case 6: cpu_push32(cpu, rd_rm(cpu, &m, 32)); return 1;
                default: break;
            }
            break;
        }
        case 0x0F: {
            uint8_t op2 = fetch8(cpu);
            if (op2 >= 0x80 && op2 <= 0x8F) {
                int32_t rel = (int32_t)fetch32(cpu);
                if (eval_cc(cpu, op2)) cpu->eip = (uint32_t)((int32_t)cpu->eip + rel);
                return 1;
            }
            if (op2 >= 0x90 && op2 <= 0x9F) {
                ModRM m = decode_modrm(cpu, has_fs);
                wr_rm(cpu, &m, eval_cc(cpu, op2) ? 1u : 0u, 8);
                return 1;
            }
            if (op2 >= 0x40 && op2 <= 0x4F) {
                ModRM m = decode_modrm(cpu, has_fs);
                if (eval_cc(cpu, op2)) set_r(cpu, m.reg, rd_rm(cpu, &m, opsize), opsize);
                return 1;
            }
            if (op2 >= 0xC8 && op2 <= 0xCF) { /* BSWAP */
                int reg = op2 & 7;
                cpu->r[reg] = __builtin_bswap32(cpu->r[reg]);
                return 1;
            }
            switch (op2) {
                case 0x10: { /* MOVSS / MOVSD / MOVUPS */
                    ModRM m = decode_modrm(cpu, has_fs);
                    if (rep == 1) xmm_set_f32(cpu, m.reg, m.is_mem ? (float)rd_f32(cpu, m.addr) : xmm_get_f32(cpu, m.rm));
                    else if (rep == 2) xmm_set_f64(cpu, m.reg, m.is_mem ? rd_f64(cpu, m.addr) : xmm_get_f64(cpu, m.rm));
                    else if (m.is_mem) { cpu->xmm[m.reg].lo = mem_r64(cpu, m.addr); cpu->xmm[m.reg].hi = mem_r64(cpu, m.addr + 8); }
                    else cpu->xmm[m.reg] = cpu->xmm[m.rm];
                    return 1;
                }
                case 0x11: { /* MOVSS / MOVSD / MOVUPS store */
                    ModRM m = decode_modrm(cpu, has_fs);
                    if (rep == 1) { if (m.is_mem) wr_f32(cpu, m.addr, xmm_get_f32(cpu, m.reg)); else xmm_set_f32(cpu, m.rm, xmm_get_f32(cpu, m.reg)); }
                    else if (rep == 2) { if (m.is_mem) wr_f64(cpu, m.addr, xmm_get_f64(cpu, m.reg)); else xmm_set_f64(cpu, m.rm, xmm_get_f64(cpu, m.reg)); }
                    else if (m.is_mem) { mem_w64(cpu, m.addr, cpu->xmm[m.reg].lo); mem_w64(cpu, m.addr + 8, cpu->xmm[m.reg].hi); }
                    else cpu->xmm[m.rm] = cpu->xmm[m.reg];
                    return 1;
                }
                case 0x28: { ModRM m = decode_modrm(cpu, has_fs); if (m.is_mem) { cpu->xmm[m.reg].lo = mem_r64(cpu, m.addr); cpu->xmm[m.reg].hi = mem_r64(cpu, m.addr + 8); } else cpu->xmm[m.reg] = cpu->xmm[m.rm]; return 1; }
                case 0x29: { ModRM m = decode_modrm(cpu, has_fs); if (m.is_mem) { mem_w64(cpu, m.addr, cpu->xmm[m.reg].lo); mem_w64(cpu, m.addr + 8, cpu->xmm[m.reg].hi); } else cpu->xmm[m.rm] = cpu->xmm[m.reg]; return 1; }
                case 0x2A: { ModRM m = decode_modrm(cpu, has_fs); int32_t v = (int32_t)rd_rm(cpu, &m, 32); if (rep == 2) xmm_set_f64(cpu, m.reg, (double)v); else xmm_set_f32(cpu, m.reg, (float)v); return 1; }
                case 0x2C: { ModRM m = decode_modrm(cpu, has_fs); if (rep == 2) set_r(cpu, m.reg, (uint32_t)(int32_t)(m.is_mem ? rd_f64(cpu, m.addr) : xmm_get_f64(cpu, m.rm)), 32); else set_r(cpu, m.reg, (uint32_t)(int32_t)(m.is_mem ? rd_f32(cpu, m.addr) : xmm_get_f32(cpu, m.rm)), 32); return 1; }
                case 0x2E: case 0x2F: { /* UCOMISS/COMISS / UCOMISD/COMISD */
                    ModRM m = decode_modrm(cpu, has_fs);
                    if (has_66) fpu_cmpi(cpu, xmm_get_f64(cpu, m.reg), m.is_mem ? rd_f64(cpu, m.addr) : xmm_get_f64(cpu, m.rm));
                    else fpu_cmpi(cpu, xmm_get_f32(cpu, m.reg), m.is_mem ? rd_f32(cpu, m.addr) : xmm_get_f32(cpu, m.rm));
                    return 1;
                }
                case 0x12: { /* MOVLPS / MOVHLPS */
                    ModRM m = decode_modrm(cpu, has_fs);
                    if (m.is_mem) cpu->xmm[m.reg].lo = mem_r64(cpu, m.addr);
                    else cpu->xmm[m.reg].lo = cpu->xmm[m.rm].hi;
                    return 1;
                }
                case 0x14: { /* UNPCKLPS */
                    ModRM m = decode_modrm(cpu, has_fs);
                    XmmReg s = m.is_mem ? (XmmReg){ mem_r64(cpu, m.addr), mem_r64(cpu, m.addr + 8) } : cpu->xmm[m.rm];
                    uint32_t d0 = (uint32_t)cpu->xmm[m.reg].lo, d1 = (uint32_t)(cpu->xmm[m.reg].lo >> 32);
                    uint32_t s0 = (uint32_t)s.lo, s1 = (uint32_t)(s.lo >> 32);
                    cpu->xmm[m.reg].lo = (uint64_t)d0 | ((uint64_t)s0 << 32);
                    cpu->xmm[m.reg].hi = (uint64_t)d1 | ((uint64_t)s1 << 32);
                    return 1;
                }
                case 0x15: { /* UNPCKHPS */
                    ModRM m = decode_modrm(cpu, has_fs);
                    XmmReg s = m.is_mem ? (XmmReg){ mem_r64(cpu, m.addr), mem_r64(cpu, m.addr + 8) } : cpu->xmm[m.rm];
                    uint32_t d2 = (uint32_t)cpu->xmm[m.reg].hi, d3 = (uint32_t)(cpu->xmm[m.reg].hi >> 32);
                    uint32_t s2 = (uint32_t)s.hi, s3 = (uint32_t)(s.hi >> 32);
                    cpu->xmm[m.reg].lo = (uint64_t)d2 | ((uint64_t)s2 << 32);
                    cpu->xmm[m.reg].hi = (uint64_t)d3 | ((uint64_t)s3 << 32);
                    return 1;
                }
                case 0x16: { /* MOVHPS / MOVLHPS */
                    ModRM m = decode_modrm(cpu, has_fs);
                    if (m.is_mem) cpu->xmm[m.reg].hi = mem_r64(cpu, m.addr);
                    else cpu->xmm[m.reg].hi = cpu->xmm[m.rm].lo;
                    return 1;
                }
                case 0x54: { ModRM m = decode_modrm(cpu, has_fs); if (m.is_mem) { cpu->xmm[m.reg].lo &= mem_r64(cpu, m.addr); cpu->xmm[m.reg].hi &= mem_r64(cpu, m.addr + 8); } else { cpu->xmm[m.reg].lo &= cpu->xmm[m.rm].lo; cpu->xmm[m.reg].hi &= cpu->xmm[m.rm].hi; } return 1; }
                case 0x56: { ModRM m = decode_modrm(cpu, has_fs); if (m.is_mem) { cpu->xmm[m.reg].lo |= mem_r64(cpu, m.addr); cpu->xmm[m.reg].hi |= mem_r64(cpu, m.addr + 8); } else { cpu->xmm[m.reg].lo |= cpu->xmm[m.rm].lo; cpu->xmm[m.reg].hi |= cpu->xmm[m.rm].hi; } return 1; }
                case 0x57: { ModRM m = decode_modrm(cpu, has_fs); if (m.is_mem) { cpu->xmm[m.reg].lo ^= mem_r64(cpu, m.addr); cpu->xmm[m.reg].hi ^= mem_r64(cpu, m.addr + 8); } else { cpu->xmm[m.reg].lo ^= cpu->xmm[m.rm].lo; cpu->xmm[m.reg].hi ^= cpu->xmm[m.rm].hi; } return 1; }
                case 0x58: case 0x59: case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
                    ModRM m = decode_modrm(cpu, has_fs);
                    if (rep == 2) {
                        double a = xmm_get_f64(cpu, m.reg);
                        double b = m.is_mem ? rd_f64(cpu, m.addr) : xmm_get_f64(cpu, m.rm);
                        double r = (op2 == 0x58) ? (a + b) : (op2 == 0x59) ? (a * b) : (op2 == 0x5C) ? (a - b) : (op2 == 0x5E) ? (a / b) : (op2 == 0x5D) ? (a < b ? a : b) : (a > b ? a : b);
                        xmm_set_f64(cpu, m.reg, r);
                    } else if (rep == 1 || has_66) {
                        float a = xmm_get_f32(cpu, m.reg);
                        float b = m.is_mem ? rd_f32(cpu, m.addr) : xmm_get_f32(cpu, m.rm);
                        float r = (op2 == 0x58) ? (a + b) : (op2 == 0x59) ? (a * b) : (op2 == 0x5C) ? (a - b) : (op2 == 0x5E) ? (a / b) : (op2 == 0x5D) ? (a < b ? a : b) : (a > b ? a : b);
                        xmm_set_f32(cpu, m.reg, r);
                    } else {
                        float d[4], s[4];
                        memcpy(d, &cpu->xmm[m.reg], 16);
                        if (m.is_mem) memcpy(s, cpu->mem + m.addr, 16);
                        else memcpy(s, &cpu->xmm[m.rm], 16);
                        for (int k = 0; k < 4; k++) {
                            d[k] = (op2 == 0x58) ? (d[k] + s[k]) : (op2 == 0x59) ? (d[k] * s[k]) : (op2 == 0x5C) ? (d[k] - s[k]) : (op2 == 0x5E) ? (d[k] / s[k]) : (op2 == 0x5D) ? (d[k] < s[k] ? d[k] : s[k]) : (d[k] > s[k] ? d[k] : s[k]);
                        }
                        memcpy(&cpu->xmm[m.reg], d, 16);
                    }
                    return 1;
                }
                case 0xC6: { /* SHUFPS / SHUFPD */
                    ModRM m = decode_modrm(cpu, has_fs);
                    uint8_t imm = fetch8(cpu);
                    XmmReg src = m.is_mem ? (XmmReg){ mem_r64(cpu, m.addr), mem_r64(cpu, m.addr + 8) } : cpu->xmm[m.rm];
                    XmmReg dst = cpu->xmm[m.reg];
                    if (has_66) {
                        uint64_t d[2] = { dst.lo, dst.hi };
                        uint64_t s[2] = { src.lo, src.hi };
                        cpu->xmm[m.reg].lo = d[imm & 1];
                        cpu->xmm[m.reg].hi = s[(imm >> 1) & 1];
                    } else {
                        uint32_t d[4] = { (uint32_t)dst.lo, (uint32_t)(dst.lo >> 32), (uint32_t)dst.hi, (uint32_t)(dst.hi >> 32) };
                        uint32_t s[4] = { (uint32_t)src.lo, (uint32_t)(src.lo >> 32), (uint32_t)src.hi, (uint32_t)(src.hi >> 32) };
                        uint32_t o0 = d[imm & 3];
                        uint32_t o1 = d[(imm >> 2) & 3];
                        uint32_t o2 = s[(imm >> 4) & 3];
                        uint32_t o3 = s[(imm >> 6) & 3];
                        cpu->xmm[m.reg].lo = (uint64_t)o0 | ((uint64_t)o1 << 32);
                        cpu->xmm[m.reg].hi = (uint64_t)o2 | ((uint64_t)o3 << 32);
                    }
                    return 1;
                }
                case 0x51: {
                    ModRM m = decode_modrm(cpu, has_fs);
                    if (rep == 2) xmm_set_f64(cpu, m.reg, sqrt(m.is_mem ? rd_f64(cpu, m.addr) : xmm_get_f64(cpu, m.rm)));
                    else if (rep == 1 || has_66) xmm_set_f32(cpu, m.reg, sqrtf(m.is_mem ? rd_f32(cpu, m.addr) : xmm_get_f32(cpu, m.rm)));
                    else {
                        float s[4];
                        if (m.is_mem) memcpy(s, cpu->mem + m.addr, 16);
                        else memcpy(s, &cpu->xmm[m.rm], 16);
                        for (int k = 0; k < 4; k++) s[k] = sqrtf(s[k]);
                        memcpy(&cpu->xmm[m.reg], s, 16);
                    }
                    return 1;
                }
                case 0x6E: { ModRM m = decode_modrm(cpu, has_fs); if (has_66) { cpu->xmm[m.reg].lo = rd_rm(cpu, &m, 32); cpu->xmm[m.reg].hi = 0; } else cpu->mm[m.reg] = rd_rm(cpu, &m, 32); return 1; }
                case 0x7E: { ModRM m = decode_modrm(cpu, has_fs); if (has_66) wr_rm(cpu, &m, (uint32_t)cpu->xmm[m.reg].lo, 32); else wr_rm(cpu, &m, (uint32_t)cpu->mm[m.reg], 32); return 1; }
                case 0x77: return 1; /* EMMS */
                case 0xAE: { (void)decode_modrm(cpu, has_fs); return 1; } /* LDMXCSR/STMXCSR/SFENCE */
                case 0xEF: { ModRM m = decode_modrm(cpu, has_fs); if (has_66) { if (m.is_mem) { cpu->xmm[m.reg].lo ^= mem_r64(cpu, m.addr); cpu->xmm[m.reg].hi ^= mem_r64(cpu, m.addr + 8); } else { cpu->xmm[m.reg].lo ^= cpu->xmm[m.rm].lo; cpu->xmm[m.reg].hi ^= cpu->xmm[m.rm].hi; } } else cpu->mm[m.reg] ^= m.is_mem ? mem_r64(cpu, m.addr) : cpu->mm[m.rm]; return 1; }
                case 0xAF: {
                    ModRM m = decode_modrm(cpu, has_fs);
                    set_r(cpu, m.reg, (uint32_t)((int32_t)get_r(cpu, m.reg, opsize) * (int32_t)rd_rm(cpu, &m, opsize)), opsize);
                    return 1;
                }
                case 0xB0: case 0xB1: { /* CMPXCHG */
                    int bits = (op2 == 0xB0) ? 8 : opsize;
                    ModRM m = decode_modrm(cpu, has_fs);
                    uint32_t dst = rd_rm(cpu, &m, bits);
                    uint32_t acc = get_r(cpu, REG_EAX, bits);
                    (void)alu_sub(cpu, acc, dst, 0, bits);
                    if (acc == dst) wr_rm(cpu, &m, get_r(cpu, m.reg, bits), bits);
                    else set_r(cpu, REG_EAX, dst, bits);
                    return 1;
                }
                case 0xC0: case 0xC1: { /* XADD */
                    int bits = (op2 == 0xC0) ? 8 : opsize;
                    ModRM m = decode_modrm(cpu, has_fs);
                    uint32_t d = rd_rm(cpu, &m, bits);
                    uint32_t s = get_r(cpu, m.reg, bits);
                    wr_rm(cpu, &m, alu_add(cpu, d, s, 0, bits), bits);
                    set_r(cpu, m.reg, d, bits);
                    return 1;
                }
                case 0xB6: { ModRM m = decode_modrm(cpu, has_fs); set_r(cpu, m.reg, rd_rm(cpu, &m, 8), opsize); return 1; }
                case 0xB7: { ModRM m = decode_modrm(cpu, has_fs); set_r(cpu, m.reg, rd_rm(cpu, &m, 16), 32); return 1; }
                case 0xBE: { ModRM m = decode_modrm(cpu, has_fs); set_r(cpu, m.reg, (uint32_t)(int32_t)(int8_t)rd_rm(cpu, &m, 8), opsize); return 1; }
                case 0xBF: { ModRM m = decode_modrm(cpu, has_fs); set_r(cpu, m.reg, (uint32_t)(int32_t)(int16_t)rd_rm(cpu, &m, 16), 32); return 1; }
                case 0x31:
                    cpu->r[REG_EAX] = (uint32_t)(cpu->insn_count * 10u);
                    cpu->r[REG_EDX] = (uint32_t)((cpu->insn_count * 10u) >> 32);
                    return 1;
                case 0xA2:
                    if (cpu->r[REG_EAX] == 0) {
                        cpu->r[REG_EAX] = 1;
                        cpu->r[REG_EBX] = 0x756E6547u;
                        cpu->r[REG_EDX] = 0x49656E69u;
                        cpu->r[REG_ECX] = 0x6C65746Eu;
                    } else {
                        cpu->r[REG_EAX] = 0x00000F20u;
                        cpu->r[REG_EBX] = 0; cpu->r[REG_ECX] = 0;
                        cpu->r[REG_EDX] = (1u << 0) | (1u << 15) | (1u << 23) | (1u << 25) | (1u << 26);
                    }
                    return 1;
                case 0xA3: { ModRM m = decode_modrm(cpu, has_fs); uint32_t v = rd_rm(cpu, &m, 32); uint32_t b = get_r(cpu, m.reg, 32) & 31u; cpu->eflags = (cpu->eflags & ~FLAG_CF) | (((v >> b) & 1u) ? FLAG_CF : 0); return 1; }
                case 0xAB: { ModRM m = decode_modrm(cpu, has_fs); uint32_t v = rd_rm(cpu, &m, 32); uint32_t b = get_r(cpu, m.reg, 32) & 31u; cpu->eflags = (cpu->eflags & ~FLAG_CF) | (((v >> b) & 1u) ? FLAG_CF : 0); wr_rm(cpu, &m, v | (1u << b), 32); return 1; }
                case 0xB3: { ModRM m = decode_modrm(cpu, has_fs); uint32_t v = rd_rm(cpu, &m, 32); uint32_t b = get_r(cpu, m.reg, 32) & 31u; cpu->eflags = (cpu->eflags & ~FLAG_CF) | (((v >> b) & 1u) ? FLAG_CF : 0); wr_rm(cpu, &m, v & ~(1u << b), 32); return 1; }
                case 0xBA: {
                    ModRM m = decode_modrm(cpu, has_fs);
                    uint32_t b = fetch8(cpu) & 31u;
                    uint32_t v = rd_rm(cpu, &m, 32);
                    cpu->eflags = (cpu->eflags & ~FLAG_CF) | (((v >> b) & 1u) ? FLAG_CF : 0);
                    if (m.reg == 5) wr_rm(cpu, &m, v | (1u << b), 32);
                    else if (m.reg == 6) wr_rm(cpu, &m, v & ~(1u << b), 32);
                    else if (m.reg == 7) wr_rm(cpu, &m, v ^ (1u << b), 32);
                    return 1;
                }
                case 0xBC: { ModRM m = decode_modrm(cpu, has_fs); uint32_t v = rd_rm(cpu, &m, 32); if (!v) cpu->eflags |= FLAG_ZF; else { cpu->eflags &= ~FLAG_ZF; set_r(cpu, m.reg, (uint32_t)__builtin_ctz(v), 32); } return 1; }
                case 0xBD: { ModRM m = decode_modrm(cpu, has_fs); uint32_t v = rd_rm(cpu, &m, 32); if (!v) cpu->eflags |= FLAG_ZF; else { cpu->eflags &= ~FLAG_ZF; set_r(cpu, m.reg, 31u - (uint32_t)__builtin_clz(v), 32); } return 1; }
                case 0xA4: { ModRM m = decode_modrm(cpu, has_fs); uint32_t cnt = fetch8(cpu) & 31u; if (cnt) { uint32_t d = rd_rm(cpu, &m, 32); uint32_t s = get_r(cpu, m.reg, 32); wr_rm(cpu, &m, (d << cnt) | (s >> (32 - cnt)), 32); } return 1; }
                case 0xA5: { ModRM m = decode_modrm(cpu, has_fs); uint32_t cnt = cpu->r[REG_ECX] & 31u; if (cnt) { uint32_t d = rd_rm(cpu, &m, 32); uint32_t s = get_r(cpu, m.reg, 32); wr_rm(cpu, &m, (d << cnt) | (s >> (32 - cnt)), 32); } return 1; }
                case 0xAC: { ModRM m = decode_modrm(cpu, has_fs); uint32_t cnt = fetch8(cpu) & 31u; if (cnt) { uint32_t d = rd_rm(cpu, &m, 32); uint32_t s = get_r(cpu, m.reg, 32); wr_rm(cpu, &m, (d >> cnt) | (s << (32 - cnt)), 32); } return 1; }
                case 0xAD: { ModRM m = decode_modrm(cpu, has_fs); uint32_t cnt = cpu->r[REG_ECX] & 31u; if (cnt) { uint32_t d = rd_rm(cpu, &m, 32); uint32_t s = get_r(cpu, m.reg, 32); wr_rm(cpu, &m, (d >> cnt) | (s << (32 - cnt)), 32); } return 1; }
                case 0x1F: (void)decode_modrm(cpu, has_fs); return 1;
                default:
                    cpu->halted = 1;
                    snprintf(cpu->halt_reason, sizeof(cpu->halt_reason),
                             "unhandled 0F %02X at 0x%08x", op2, start_eip);
                    return -1;
            }
        }
        default:
            break;
    }

    cpu->halted = 1;
    snprintf(cpu->halt_reason, sizeof(cpu->halt_reason),
             "unhandled opcode %02X at 0x%08x", op, start_eip);
    return -1;
}

int x86_run(CPU *cpu, uint64_t max_steps) {
    uint64_t i = 0;
    while (!cpu->halted && i < max_steps) {
        int rc = x86_step(cpu);
        if (rc <= 0) return rc;
        i++;
    }
    return 0;
}
