#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "pe_loader.h"
#include "win32_shims.h"
#include "x86_interp.h"

static CPU *alloc_cpu(void) {
    CPU *cpu = (CPU *)calloc(1, sizeof(CPU));
    assert(cpu != NULL);
    cpu->mem_size = GUEST_MEM_SIZE;
    cpu->mem = (uint8_t *)calloc(1, cpu->mem_size);
    assert(cpu->mem != NULL);
    cpu->r[REG_ESP] = GUEST_STACK_TOP;
    cpu->r[REG_EBP] = GUEST_STACK_TOP;
    cpu->fs_base = GUEST_TEB_VA;
    cpu->eflags = 0x202u;
    cpu->fpu_cw = 0x037Fu;
    return cpu;
}

static void free_cpu(CPU *cpu) {
    free(cpu->mem);
    free(cpu);
}

static void test_alu_and_loop(void) {
    CPU *cpu = alloc_cpu();
    /* Sum 1..10 in EAX:
     *   xor eax, eax        ; 31 c0
     *   mov ecx, 10         ; b9 0a 00 00 00
     * loop:
     *   add eax, ecx        ; 01 c8
     *   dec ecx             ; 49
     *   jne loop            ; 75 fb
     *   ret                 ; c3
     */
    const uint8_t code[] = {
        0x31, 0xC0,
        0xB9, 0x0A, 0x00, 0x00, 0x00,
        0x01, 0xC8,
        0x49,
        0x75, 0xFB,
        0xC3,
    };
    uint32_t base = 0x00401000u;
    memcpy(cpu->mem + base, code, sizeof(code));
    cpu_push32(cpu, THUNK_END - 4u);
    cpu->eip = base;
    x86_run(cpu, 1000);
    assert(cpu->halted);
    assert(cpu->r[REG_EAX] == 55u);
    assert(cpu->r[REG_ECX] == 0u);
    free_cpu(cpu);
    printf("[PASS] test_alu_and_loop\n");
}

static void test_fs_teb_and_rep_movsd(void) {
    CPU *cpu = alloc_cpu();
    mem_w32(cpu, GUEST_TEB_VA + 0x18, 0x12345678u);
    mem_w32(cpu, 0x00500000u, 0xAABBCCDDu);
    mem_w32(cpu, 0x00500004u, 0x11223344u);

    /* mov eax, fs:[0x18]    ; 64 a1 18 00 00 00
     * mov esi, 0x500000     ; be 00 00 50 00
     * mov edi, 0x501000     ; bf 00 10 50 00
     * mov ecx, 2            ; b9 02 00 00 00
     * rep movsd             ; f3 a5
     * ret                   ; c3
     */
    const uint8_t code[] = {
        0x64, 0xA1, 0x18, 0x00, 0x00, 0x00,
        0xBE, 0x00, 0x00, 0x50, 0x00,
        0xBF, 0x00, 0x10, 0x50, 0x00,
        0xB9, 0x02, 0x00, 0x00, 0x00,
        0xF3, 0xA5,
        0xC3,
    };
    uint32_t base = 0x00401000u;
    memcpy(cpu->mem + base, code, sizeof(code));
    cpu_push32(cpu, THUNK_END - 4u);
    cpu->eip = base;
    x86_run(cpu, 100);
    assert(cpu->r[REG_EAX] == 0x12345678u);
    assert(mem_r32(cpu, 0x00501000u) == 0xAABBCCDDu);
    assert(mem_r32(cpu, 0x00501004u) == 0x11223344u);
    free_cpu(cpu);
    printf("[PASS] test_fs_teb_and_rep_movsd\n");
}

static void test_x87_fpu(void) {
    CPU *cpu = alloc_cpu();
    float a = 3.5f, b = 2.0f;
    memcpy(cpu->mem + 0x00500000u, &a, 4);
    memcpy(cpu->mem + 0x00500004u, &b, 4);
    /* fld dword [0x500000]  ; d9 05 00 00 50 00
     * fmul dword [0x500004] ; d8 0d 04 00 50 00
     * fstp dword [0x500008] ; d9 1d 08 00 50 00
     * ret                   ; c3
     */
    const uint8_t code[] = {
        0xD9, 0x05, 0x00, 0x00, 0x50, 0x00,
        0xD8, 0x0D, 0x04, 0x00, 0x50, 0x00,
        0xD9, 0x1D, 0x08, 0x00, 0x50, 0x00,
        0xC3,
    };
    uint32_t base = 0x00401000u;
    memcpy(cpu->mem + base, code, sizeof(code));
    cpu_push32(cpu, THUNK_END - 4u);
    cpu->eip = base;
    x86_run(cpu, 100);
    float out = 0.0f;
    memcpy(&out, cpu->mem + 0x00500008u, 4);
    assert(fabsf(out - 7.0f) < 1e-5f);
    free_cpu(cpu);
    printf("[PASS] test_x87_fpu\n");
}

#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

extern int recomp_run_hybrid(CPU *cpu, uint64_t max_steps);

static void test_hybrid_equivalence(const char *exe_path) {
    CPU *c1 = alloc_cpu();
    CPU *c2 = alloc_cpu();
    LoadedPE *p1 = (LoadedPE *)calloc(1, sizeof(LoadedPE));
    LoadedPE *p2 = (LoadedPE *)calloc(1, sizeof(LoadedPE));
    Win32State *w1 = (Win32State *)calloc(1, sizeof(Win32State));
    Win32State *w2 = (Win32State *)calloc(1, sizeof(Win32State));
    if (pe_load_from_file(c1, exe_path, p1) != 0 || pe_load_from_file(c2, exe_path, p2) != 0) {
        printf("[SKIP] test_hybrid_equivalence\n");
        free(w1); free(w2); free(p1); free(p2); free_cpu(c1); free_cpu(c2);
        return;
    }
    win32_init(w1, c1, p1, 0);
    win32_init(w2, c2, p2, 0);

    const uint64_t N = 50000;
    double t0 = now_ms();
    while (!c1->halted && c1->insn_count < N) x86_step(c1);
    double t1 = now_ms();
    recomp_run_hybrid(c2, N);
    double t2 = now_ms();

    if (c1->eip != c2->eip || c1->eflags != c2->eflags) {
        fprintf(stderr, "MISMATCH: c1 eip=0x%08x ef=0x%08x (insns=%llu) c2 eip=0x%08x ef=0x%08x (insns=%llu)\n",
                c1->eip, c1->eflags, (unsigned long long)c1->insn_count,
                c2->eip, c2->eflags, (unsigned long long)c2->insn_count);
    }
    assert(c1->eip == c2->eip);
    assert(c1->eflags == c2->eflags);
    for (int i = 0; i < 8; i++) assert(c1->r[i] == c2->r[i]);

    double dt_i = (t1 - t0) > 0.001 ? (t1 - t0) : 0.001;
    double dt_h = (t2 - t1) > 0.001 ? (t2 - t1) : 0.001;
    printf("[PASS] test_hybrid_equivalence (50000 insns exact match | interp=%.2f MIPS, hybrid=%.2f MIPS, speedup=%.2fx)\n",
           (double)c1->insn_count / (dt_i * 1000.0),
           (double)c2->insn_count / (dt_h * 1000.0),
           dt_i / dt_h);
    free(w1); free(w2); free(p1); free(p2); free_cpu(c1); free_cpu(c2);
}

static void test_gtasa_boot(const char *exe_path) {
    CPU *cpu = alloc_cpu();
    LoadedPE *pe = (LoadedPE *)calloc(1, sizeof(LoadedPE));
    Win32State *ws = (Win32State *)calloc(1, sizeof(Win32State));
    int rc = pe_load_from_file(cpu, exe_path, pe);
    if (rc != 0) {
        printf("[SKIP] test_gtasa_boot: could not load %s (rc=%d)\n", exe_path, rc);
        free(ws);
        free(pe);
        free_cpu(cpu);
        return;
    }
    assert(pe->import_count == 214);
    win32_init(ws, cpu, pe, 1);
    const char *asset_root = "/home/antigravity/gtasa-test-assets";
    FILE *probe = fopen("/home/antigravity/gtasa-assets/models/gta3.img", "rb");
    if (probe) { fclose(probe); asset_root = "/home/antigravity/gtasa-assets"; }
    win32_set_asset_root(ws, asset_root);
    printf("[INFO] Using asset root: %s\n", asset_root);

    printf("[INFO] Loaded GTA_SA.EXE: ImageBase=0x%08x EP=0x%08x Imports=%d\n",
           pe->image_base, pe->entry_point_va, pe->import_count);

    uint32_t last_present = 0;
    uint32_t last_gs = 0xFFFFFFFFu;
    int menu_stage = 0;
    uint32_t menu_pres_mark = 0;
    uint64_t key_release_at = 0;
    int key_down = 0;
    for (uint64_t i = 0; i < 400000000ull && !cpu->halted; i++) {
        if ((i & 0x3FFFu) == 0) {
            uint32_t gs = mem_r32(cpu, 0x00c8d4c0u);
            if (gs != last_gs) {
                last_gs = gs;
                if (gs == 7 && menu_stage == 0) {
                    menu_stage = 1;
                    menu_pres_mark = ws->d3d9.present_count;
                }
            }
        }
        if (i == 80000000) {
            win32_set_key(ws, 0x0Du /* VK_RETURN */, 0x1Cu /* DIK_RETURN */, 1);
            win32_set_key(ws, 0x20u /* VK_SPACE */, 0x39u /* DIK_SPACE */, 1);
            win32_set_mouse(ws, 0, 0, 1);
        } else if (i == 85000000) {
            win32_set_key(ws, 0x0Du, 0x1Cu, 0);
            win32_set_key(ws, 0x20u, 0x39u, 0);
            win32_set_mouse(ws, 0, 0, 0);
        }
        if (key_down && i >= key_release_at) {
            win32_set_key(ws, 0x0Du, 0x1Cu, 0);
            key_down = 0;
        }
        if (!key_down && menu_stage == 1 && ws->d3d9.present_count >= menu_pres_mark + 400) {
            win32_set_key(ws, 0x0Du, 0x1Cu, 1);
            key_down = 1; key_release_at = i + 2000000ull;
            menu_stage = 2; menu_pres_mark = ws->d3d9.present_count;
        } else if (!key_down && menu_stage == 2 && ws->d3d9.present_count >= menu_pres_mark + 120) {
            win32_set_key(ws, 0x0Du, 0x1Cu, 1);
            key_down = 1; key_release_at = i + 2000000ull;
            menu_stage = 3; menu_pres_mark = ws->d3d9.present_count;
        } else if (!key_down && menu_stage == 3 && last_gs == 7 && ws->d3d9.present_count >= menu_pres_mark + 120) {
            win32_set_key(ws, 0x0Du, 0x1Cu, 1);
            key_down = 1; key_release_at = i + 2000000ull;
            menu_stage = 4; menu_pres_mark = ws->d3d9.present_count;
        }
        if (x86_step(cpu) <= 0) break;
        if (ws->d3d9.present_count != last_present) {
            last_present = ws->d3d9.present_count;
            d3d9_clear_cmd_buf(&ws->d3d9);
            if (last_gs == 9 && last_present >= menu_pres_mark + 100) break;
            if (last_present >= 4000) break;
        }
        if (cpu->eip < 0x00400000u) {
            cpu->halted = 1;
            snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "jumped below ImageBase 0x%08x", cpu->eip);
            break;
        }
    }
    printf("[INFO] Executed %llu insns, %u Win32 API calls, heap=0x%08x, D3D9 created=%d dev=%d calls=%u clear=%u draw=%u present=%u cmd_len=%u. Final EIP=0x%08x Reason: %s\n",
           (unsigned long long)cpu->insn_count,
           ws->api_call_count,
           cpu->heap_ptr,
           ws->d3d9.created,
           ws->d3d9.device_created,
           ws->d3d9.call_count,
           ws->d3d9.clear_count,
           ws->d3d9.draw_count,
           ws->d3d9.present_count,
           ws->d3d9.cmd_len,
           cpu->eip,
           cpu->halted ? cpu->halt_reason : "(step limit reached)");
    assert(ws->api_call_count >= 1);

    free(ws);
    free(pe);
    free_cpu(cpu);
    printf("[PASS] test_gtasa_boot\n");
}

int main(void) {
    test_alu_and_loop();
    test_fs_teb_and_rep_movsd();
    test_x87_fpu();
#ifndef __EMSCRIPTEN__
    test_hybrid_equivalence("/home/antigravity/gtasa-dvd/GTA_SA.EXE");
    test_gtasa_boot("/home/antigravity/gtasa-dvd/GTA_SA.EXE");
#endif
    printf("ALL TESTS PASSED!\n");
    return 0;
}
