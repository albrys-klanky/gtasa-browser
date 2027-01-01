#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <emscripten/emscripten.h>
#include "cpu.h"
#include "pe_loader.h"
#include "win32_shims.h"
#include "x86_interp.h"

extern int recomp_run_hybrid(CPU *cpu, uint64_t max_steps);

#define VFS_ROOT "/vfs"

typedef struct {
    CPU *cpu;
    LoadedPE *pe;
    Win32State *ws;
} GtaRuntime;

static void ensure_parent_dirs(const char *full_path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", full_path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

EMSCRIPTEN_KEEPALIVE
void *gtasa_create(void) {
    GtaRuntime *rt = (GtaRuntime *)calloc(1, sizeof(GtaRuntime));
    if (!rt) return NULL;
    rt->cpu = (CPU *)calloc(1, sizeof(CPU));
    rt->pe = (LoadedPE *)calloc(1, sizeof(LoadedPE));
    rt->ws = (Win32State *)calloc(1, sizeof(Win32State));
    if (!rt->cpu || !rt->pe || !rt->ws) return NULL;
    rt->cpu->mem_size = GUEST_MEM_SIZE;
    rt->cpu->mem = (uint8_t *)calloc(1, rt->cpu->mem_size);
    if (!rt->cpu->mem) return NULL;
    mkdir(VFS_ROOT, 0755);
    return rt;
}

EMSCRIPTEN_KEEPALIVE
int gtasa_vfs_register_file(void *h, const char *rel_path, const uint8_t *buf, size_t len) {
    (void)h;
    if (!rel_path || !rel_path[0]) return -1;
    char norm[256];
    size_t j = 0;
    for (size_t i = 0; rel_path[i] && j + 1 < sizeof(norm); i++) {
        char c = rel_path[i];
        if (c == '\\') c = '/';
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        norm[j++] = c;
    }
    norm[j] = 0;
    const char *p = norm;
    while (*p == '/') p++;
    char full[512];
    snprintf(full, sizeof(full), "%s/%s", VFS_ROOT, p);
    ensure_parent_dirs(full);
    FILE *f = fopen(full, "wb");
    if (!f) return -2;
    if (buf && len) fwrite(buf, 1, len, f);
    fclose(f);
    return 0;
}

EMSCRIPTEN_KEEPALIVE
int gtasa_load_pe(void *h, const uint8_t *buf, size_t len) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (!rt || !buf || !len) return -1;
    int rc = pe_load_from_memory(rt->cpu, buf, len, rt->pe);
    if (rc != 0) return rc;
    win32_init(rt->ws, rt->cpu, rt->pe, 0);
    win32_set_asset_root(rt->ws, VFS_ROOT);
    return rt->pe->import_count;
}

EMSCRIPTEN_KEEPALIVE
int gtasa_step_batch(void *h, uint32_t steps) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (!rt || rt->cpu->halted) return 0;
    uint64_t target = rt->cpu->insn_count + (uint64_t)steps;
    recomp_run_hybrid(rt->cpu, target);
    if (!rt->cpu->halted) win32_pump_threads(rt->ws, rt->cpu);
    return rt->cpu->halted ? 0 : 1;
}

EMSCRIPTEN_KEEPALIVE
uint32_t gtasa_get_insn_count(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? (uint32_t)rt->cpu->insn_count : 0;
}

EMSCRIPTEN_KEEPALIVE
uint32_t gtasa_get_api_count(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? rt->ws->api_call_count : 0;
}

EMSCRIPTEN_KEEPALIVE
uint32_t gtasa_get_d3d9_calls(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? rt->ws->d3d9.call_count : 0;
}

EMSCRIPTEN_KEEPALIVE
uint32_t gtasa_get_eip(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? rt->cpu->eip : 0;
}

EMSCRIPTEN_KEEPALIVE
const char *gtasa_get_status_str(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (!rt) return "not initialized";
    if (rt->cpu->halted) return rt->cpu->halt_reason;
    return "running";
}

EMSCRIPTEN_KEEPALIVE
void gtasa_d3d9_emit_demo_frame(void *h, float angle) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (!rt) return;
    d3d9_emit_demo_frame(&rt->ws->d3d9, angle);
}

EMSCRIPTEN_KEEPALIVE
const uint8_t *gtasa_get_cmd_buf_ptr(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? rt->ws->d3d9.cmd_buf : NULL;
}

EMSCRIPTEN_KEEPALIVE
uint32_t gtasa_get_cmd_buf_len(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? rt->ws->d3d9.cmd_len : 0;
}

EMSCRIPTEN_KEEPALIVE
void gtasa_clear_cmd_buf(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (rt) d3d9_clear_cmd_buf(&rt->ws->d3d9);
}

EMSCRIPTEN_KEEPALIVE
uint32_t gtasa_get_present_count(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? rt->ws->d3d9.present_count : 0;
}

EMSCRIPTEN_KEEPALIVE
uint32_t gtasa_get_game_state(void *h) {
    GtaRuntime *rt = (GtaRuntime *)h;
    return rt ? mem_r32(rt->cpu, 0x00c8d4c0u) : 0;
}

EMSCRIPTEN_KEEPALIVE
void gtasa_set_key(void *h, uint32_t vk, uint32_t dik, int down) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (rt) win32_set_key(rt->ws, vk, dik, down);
}

EMSCRIPTEN_KEEPALIVE
void gtasa_set_mouse(void *h, int32_t dx, int32_t dy, uint32_t buttons) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (rt) win32_set_mouse(rt->ws, dx, dy, buttons);
}

EMSCRIPTEN_KEEPALIVE
int gtasa_get_player_pos(void *h, float *out_xyz) {
    GtaRuntime *rt = (GtaRuntime *)h;
    if (!rt || !out_xyz) return 0;
    uint32_t ped = mem_r32(rt->cpu, 0x00B7CD98u);
    if (!ped || !mem_in_bounds(rt->cpu, ped, 0x40)) return 0;
    uint32_t mat = mem_r32(rt->cpu, ped + 0x14u);
    if (!mat || !mem_in_bounds(rt->cpu, mat, 0x40)) return 0;
    uint32_t bx = mem_r32(rt->cpu, mat + 0x30u);
    uint32_t by = mem_r32(rt->cpu, mat + 0x34u);
    uint32_t bz = mem_r32(rt->cpu, mat + 0x38u);
    memcpy(&out_xyz[0], &bx, 4);
    memcpy(&out_xyz[1], &by, 4);
    memcpy(&out_xyz[2], &bz, 4);
    return 1;
}

