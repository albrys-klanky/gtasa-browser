#ifndef GTASA_WIN32_SHIMS_H
#define GTASA_WIN32_SHIMS_H

#include "cpu.h"
#include "pe_loader.h"
#include "d3d9_shim.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_OPEN_FILES 64
#define MAX_SEMS 32
#define MAX_THREADS 8
#define FREE_LIST_MAX 8192
#define MAX_WIN_MSGS 32

typedef struct {
    uint32_t msg;
    uint32_t wparam;
    uint32_t lparam;
} WinMsg;

typedef struct {
    uint32_t ptr;
    uint32_t size;
} FreeBlock;

typedef struct {
    void *fp;
    char path[256];
    int used;
    int stream_id; /* >= 0 if backed by JS streaming VFS under Emscripten */
    int64_t stream_pos;
} HostFileSlot;

typedef struct {
    int used;
    int32_t count;
    int32_t max_count;
} SemSlot;

typedef struct {
    int used;
    int started;
    int finished;
    int waiting;
    uint32_t waiting_sem;
    uint32_t stack_va;
    uint32_t stack_size;
    CPU ctx;
} ThreadSlot;

typedef struct {
    LoadedPE *pe;
    D3D9State d3d9;
    int log_calls;
    uint32_t api_call_count;
    uint32_t unimplemented_count;
    uint32_t tls_next;
    uint32_t tls_values[64];
    uint32_t last_error;
    uint32_t env_str_va;
    uint32_t cmdline_va;
    uint32_t module_name_va;
    uint32_t hwnd_main;
    uint32_t wndproc_va;
    char asset_root[256];
    char cwd[256];
    uint8_t dik_keys[256];
    uint8_t vk_keys[256];
    int32_t mouse_dx;
    int32_t mouse_dy;
    uint8_t mouse_btn[4];
    HostFileSlot files[MAX_OPEN_FILES];
    SemSlot sems[MAX_SEMS];
    ThreadSlot threads[MAX_THREADS];
    FreeBlock free_blocks[FREE_LIST_MAX];
    int free_count;
    uint32_t dsb8_vtbl;
    uint32_t dsb8_backing;
    WinMsg msg_q[MAX_WIN_MSGS];
    int msg_head;
    int msg_tail;
    int current_thread; /* -1 = main thread, 0..MAX_THREADS-1 = worker */
    int in_pump;
    uint32_t vorbis_info_va;
    const char *recent_api[16];
    uint32_t recent_ret[16];
    uint32_t recent_esp[16];
    uint32_t recent_idx;
} Win32State;

void win32_init(Win32State *st, CPU *cpu, LoadedPE *pe, int log_calls);
void win32_set_asset_root(Win32State *st, const char *root_dir);
void win32_set_key(Win32State *st, uint32_t vk, uint32_t dik, int down);
void win32_set_mouse(Win32State *st, int32_t dx, int32_t dy, uint32_t buttons);
void win32_pump_threads(Win32State *st, CPU *cpu);
int win32_dispatch_thunk(CPU *cpu, uint32_t thunk_id);

#ifdef __cplusplus
}
#endif

#endif /* GTASA_WIN32_SHIMS_H */
