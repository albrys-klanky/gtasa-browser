#ifndef GTASA_CPU_H
#define GTASA_CPU_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REG_EAX 0
#define REG_ECX 1
#define REG_EDX 2
#define REG_EBX 3
#define REG_ESP 4
#define REG_EBP 5
#define REG_ESI 6
#define REG_EDI 7

#define FLAG_CF (1u << 0)
#define FLAG_PF (1u << 2)
#define FLAG_AF (1u << 4)
#define FLAG_ZF (1u << 6)
#define FLAG_SF (1u << 7)
#define FLAG_DF (1u << 10)
#define FLAG_OF (1u << 11)

#define THUNK_BASE 0x7F000000u
#define THUNK_END  0x7F100000u

/* Default guest virtual address space sizes */
#define GUEST_MEM_SIZE   (256u * 1024u * 1024u) /* 256 MiB flat low space */
#define GUEST_STACK_BASE 0x00100000u
#define GUEST_STACK_SIZE 0x00100000u
#define GUEST_STACK_TOP  (GUEST_STACK_BASE + GUEST_STACK_SIZE - 16u)
#define GUEST_HEAP_BASE  0x02000000u
#define GUEST_HEAP_LIMIT 0x0E000000u
#define GUEST_TEB_VA     0x0FF00000u
#define GUEST_PEB_VA     0x0FF04000u

typedef struct CPU CPU;
typedef int (*Win32ThunkFn)(CPU *cpu, uint32_t thunk_id);

typedef struct {
    uint64_t lo;
    uint64_t hi;
} XmmReg;

struct CPU {
    uint32_t r[8];          /* EAX..EDI */
    uint32_t eip;
    uint32_t eflags;
    uint32_t fs_base;

    /* x87 FPU */
    double st[8];
    int fpu_top;
    uint16_t fpu_cw;
    uint16_t fpu_sw;

    /* MMX / SSE */
    uint64_t mm[8];
    XmmReg xmm[8];

    /* Guest memory (mapped flat at offset 0 for VA < mem_size) */
    uint8_t *mem;
    size_t mem_size;

    /* Simple bump heap allocator */
    uint32_t heap_ptr;

    /* Runtime control */
    int halted;
    int exit_code;
    char halt_reason[256];
    uint64_t insn_count;

    /* Thunk dispatch */
    Win32ThunkFn dispatch_thunk;
    void *userdata;
};

static inline int mem_in_bounds(const CPU *cpu, uint32_t va, size_t n) {
    return (uint64_t)va + (uint64_t)n <= (uint64_t)cpu->mem_size;
}

static inline uint8_t mem_r8(const CPU *cpu, uint32_t va) {
    if (va >= cpu->mem_size) return 0;
    return cpu->mem[va];
}

static inline uint16_t mem_r16(const CPU *cpu, uint32_t va) {
    uint16_t v = 0;
    if (mem_in_bounds(cpu, va, 2)) memcpy(&v, cpu->mem + va, 2);
    return v;
}

static inline uint32_t mem_r32(const CPU *cpu, uint32_t va) {
    uint32_t v = 0;
    if (mem_in_bounds(cpu, va, 4)) memcpy(&v, cpu->mem + va, 4);
    return v;
}

static inline uint64_t mem_r64(const CPU *cpu, uint32_t va) {
    uint64_t v = 0;
    if (mem_in_bounds(cpu, va, 8)) memcpy(&v, cpu->mem + va, 8);
    return v;
}

static inline void mem_w8(CPU *cpu, uint32_t va, uint8_t v) {
    if (va < cpu->mem_size) cpu->mem[va] = v;
}

static inline void mem_w16(CPU *cpu, uint32_t va, uint16_t v) {
    if (mem_in_bounds(cpu, va, 2)) memcpy(cpu->mem + va, &v, 2);
}

static inline void mem_w32(CPU *cpu, uint32_t va, uint32_t v) {
    if (mem_in_bounds(cpu, va, 4)) memcpy(cpu->mem + va, &v, 4);
}

static inline void mem_w64(CPU *cpu, uint32_t va, uint64_t v) {
    if (mem_in_bounds(cpu, va, 8)) memcpy(cpu->mem + va, &v, 8);
}

static inline void cpu_push32(CPU *cpu, uint32_t v) {
    cpu->r[REG_ESP] -= 4;
    mem_w32(cpu, cpu->r[REG_ESP], v);
}

static inline uint32_t cpu_pop32(CPU *cpu) {
    uint32_t v = mem_r32(cpu, cpu->r[REG_ESP]);
    cpu->r[REG_ESP] += 4;
    return v;
}

#ifdef __cplusplus
}
#endif

#endif /* GTASA_CPU_H */
