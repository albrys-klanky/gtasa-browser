#ifndef GTASA_RECOMP_HELPERS_H
#define GTASA_RECOMP_HELPERS_H

#include "cpu.h"
#include "x86_interp.h"

static inline int rc_parity8(uint8_t v) {
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return !(v & 1);
}

static inline void rc_set_szp32(CPU *cpu, uint32_t res) {
    cpu->eflags &= ~(FLAG_ZF | FLAG_SF | FLAG_PF);
    if (res == 0) cpu->eflags |= FLAG_ZF;
    if (res & 0x80000000u) cpu->eflags |= FLAG_SF;
    if (rc_parity8((uint8_t)res)) cpu->eflags |= FLAG_PF;
}

static inline uint32_t rc_add32(CPU *cpu, uint32_t a, uint32_t b) {
    uint64_t full = (uint64_t)a + (uint64_t)b;
    uint32_t r = (uint32_t)full;
    cpu->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    if (full > 0xFFFFFFFFull) cpu->eflags |= FLAG_CF;
    if (((~(a ^ b)) & (a ^ r)) & 0x80000000u) cpu->eflags |= FLAG_OF;
    if ((a ^ b ^ r) & 0x10u) cpu->eflags |= FLAG_AF;
    rc_set_szp32(cpu, r);
    return r;
}

static inline uint32_t rc_sub32(CPU *cpu, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    cpu->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    if (a < b) cpu->eflags |= FLAG_CF;
    if (((a ^ b) & (a ^ r)) & 0x80000000u) cpu->eflags |= FLAG_OF;
    if ((a ^ b ^ r) & 0x10u) cpu->eflags |= FLAG_AF;
    rc_set_szp32(cpu, r);
    return r;
}

static inline void rc_cmp32(CPU *cpu, uint32_t a, uint32_t b) {
    (void)rc_sub32(cpu, a, b);
}

static inline uint32_t rc_logic32(CPU *cpu, uint32_t r) {
    cpu->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    rc_set_szp32(cpu, r);
    return r;
}

static inline uint32_t rc_and32(CPU *cpu, uint32_t a, uint32_t b) { return rc_logic32(cpu, a & b); }
static inline uint32_t rc_or32(CPU *cpu, uint32_t a, uint32_t b)  { return rc_logic32(cpu, a | b); }
static inline uint32_t rc_xor32(CPU *cpu, uint32_t a, uint32_t b) { return rc_logic32(cpu, a ^ b); }
static inline void rc_test32(CPU *cpu, uint32_t a, uint32_t b)    { (void)rc_logic32(cpu, a & b); }

static inline uint32_t rc_inc32(CPU *cpu, uint32_t a) {
    uint32_t old_cf = cpu->eflags & FLAG_CF;
    uint32_t r = rc_add32(cpu, a, 1u);
    cpu->eflags = (cpu->eflags & ~FLAG_CF) | old_cf;
    return r;
}

static inline uint32_t rc_dec32(CPU *cpu, uint32_t a) {
    uint32_t old_cf = cpu->eflags & FLAG_CF;
    uint32_t r = rc_sub32(cpu, a, 1u);
    cpu->eflags = (cpu->eflags & ~FLAG_CF) | old_cf;
    return r;
}

static inline uint32_t rc_shl32(CPU *cpu, uint32_t val, uint32_t count) {
    count &= 31u;
    if (count == 0) return val;
    int cf = (int)((val >> (32u - count)) & 1u);
    uint32_t r = val << count;
    cpu->eflags = (cpu->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
    if (count == 1 && (((r & 0x80000000u) != 0) != cf)) cpu->eflags |= FLAG_OF;
    rc_set_szp32(cpu, r);
    return r;
}

static inline uint32_t rc_shr32(CPU *cpu, uint32_t val, uint32_t count) {
    count &= 31u;
    if (count == 0) return val;
    int cf = (int)((val >> (count - 1u)) & 1u);
    uint32_t r = val >> count;
    cpu->eflags = (cpu->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
    if (count == 1 && (val & 0x80000000u)) cpu->eflags |= FLAG_OF;
    rc_set_szp32(cpu, r);
    return r;
}

static inline uint32_t rc_sar32(CPU *cpu, uint32_t val, uint32_t count) {
    count &= 31u;
    if (count == 0) return val;
    int32_t sv = (int32_t)val;
    int cf = (sv >> (count - 1u)) & 1;
    uint32_t r = (uint32_t)(sv >> count);
    cpu->eflags = (cpu->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
    rc_set_szp32(cpu, r);
    return r;
}

static inline int rc_eval_cc(const CPU *cpu, int cc) {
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

#endif /* GTASA_RECOMP_HELPERS_H */
