#include "win32_shims.h"
#include "x86_interp.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
EM_JS(int, gtasa_js_stream_open, (const char *rel_path), {
    if (!globalThis.__gtasaStreamOpen) return -1;
    return globalThis.__gtasaStreamOpen(UTF8ToString(rel_path));
});
EM_JS(double, gtasa_js_stream_size, (int id), {
    if (!globalThis.__gtasaStreamSize) return -1;
    return globalThis.__gtasaStreamSize(id);
});
EM_JS(int, gtasa_js_stream_pread, (int id, uint32_t off_lo, uint32_t off_hi, uint32_t dst_ptr, uint32_t len), {
    if (!globalThis.__gtasaStreamPread) return 0;
    return globalThis.__gtasaStreamPread(id, off_lo >>> 0, off_hi >>> 0, dst_ptr >>> 0, len >>> 0);
});
EM_JS(void, gtasa_js_stream_close, (int id), {
    if (globalThis.__gtasaStreamClose) globalThis.__gtasaStreamClose(id);
});
#endif

extern void d3d9_ensure_objects(D3D9State *d3d, CPU *cpu, LoadedPE *pe);

static void guest_free_block(CPU *cpu, uint32_t ptr) {
    Win32State *st = (Win32State *)cpu->userdata;
    if (!st || ptr < GUEST_HEAP_BASE + 16u || ptr >= cpu->heap_ptr) return;
    uint32_t hdr = ptr - 16u;
    if (mem_r32(cpu, hdr + 4u) != 0x48454150u) return;
    uint32_t aligned = mem_r32(cpu, hdr + 8u);
    if (aligned == 0) return;
    mem_w32(cpu, hdr + 4u, 0x46524545u); /* 'FREE' - prevent double-free aliasing */
    if (st->free_count < FREE_LIST_MAX) {
        st->free_blocks[st->free_count].ptr = ptr;
        st->free_blocks[st->free_count].size = aligned;
        st->free_count++;
    }
}

static uint32_t guest_alloc_block(CPU *cpu, uint32_t bytes) {
    Win32State *st = (Win32State *)cpu->userdata;
    /* 16-byte header right before payload stores exact block size + aligned size */
    uint32_t aligned = (bytes + 15u) & ~15u;
    if (aligned == 0) aligned = 16u;
    /* Try best-fit reuse from freed blocks */
    if (st) {
        int best = -1;
        uint32_t best_sz = 0xFFFFFFFFu;
        for (int i = 0; i < st->free_count; i++) {
            uint32_t bsz = st->free_blocks[i].size;
            if (bsz >= aligned && bsz < best_sz && (bsz <= aligned * 2u + 64u)) {
                best = i;
                best_sz = bsz;
                if (bsz == aligned) break;
            }
        }
        if (best >= 0) {
            uint32_t payload = st->free_blocks[best].ptr;
            st->free_blocks[best] = st->free_blocks[--st->free_count];
            mem_w32(cpu, payload - 16u, bytes);
            mem_w32(cpu, payload - 12u, 0x48454150u); /* 'HEAP' */
            memset(cpu->mem + payload, 0, aligned);
            return payload;
        }
    }
    uint32_t total = aligned + 16u;
    if (cpu->heap_ptr + total > GUEST_HEAP_LIMIT) return 0;
    uint32_t hdr = cpu->heap_ptr;
    cpu->heap_ptr += total;
    mem_w32(cpu, hdr, bytes);
    mem_w32(cpu, hdr + 4u, 0x48454150u); /* 'HEAP' magic */
    mem_w32(cpu, hdr + 8u, aligned);
    uint32_t payload = hdr + 16u;
    memset(cpu->mem + payload, 0, aligned);
    return payload;
}

static uint32_t guest_block_size(const CPU *cpu, uint32_t ptr) {
    if (ptr < GUEST_HEAP_BASE + 16u || ptr >= cpu->heap_ptr) return 0;
    uint32_t hdr = ptr - 16u;
    if (mem_r32(cpu, hdr + 4u) != 0x48454150u) return 0;
    return mem_r32(cpu, hdr);
}

static uint32_t arg(const CPU *cpu, int idx) {
    return mem_r32(cpu, cpu->r[REG_ESP] + 4u + (uint32_t)idx * 4u);
}

static void stdcall_ret(CPU *cpu, uint32_t ret_val, int nargs) {
    uint32_t ret_addr = mem_r32(cpu, cpu->r[REG_ESP]);
    cpu->r[REG_ESP] += 4u + (uint32_t)nargs * 4u;
    cpu->r[REG_EAX] = ret_val;
    cpu->eip = ret_addr;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void pump_worker_threads(Win32State *st, CPU *main_cpu) {
    if (st->in_pump) return;
    st->in_pump = 1;
    int saved_cur = st->current_thread;
    uint8_t yielded[MAX_THREADS] = {0};
    for (int pass = 0; pass < 2; pass++) {
        int progressed = 0;
        for (int i = 0; i < MAX_THREADS; i++) {
            ThreadSlot *th = &st->threads[i];
            if (!th->used || !th->started || th->finished || yielded[i]) continue;
            if (th->waiting) {
                uint32_t sem_h = th->waiting_sem;
                int sidx = (int)(sem_h - 0x00020100u);
                if (sidx >= 0 && sidx < MAX_SEMS && st->sems[sidx].used && st->sems[sidx].count > 0) {
                    st->sems[sidx].count--;
                    th->waiting = 0;
                    th->waiting_sem = 0;
                    stdcall_ret(&th->ctx, 0 /* WAIT_OBJECT_0 */, 2);
                } else {
                    continue;
                }
            }
            th->ctx.mem = main_cpu->mem;
            th->ctx.mem_size = main_cpu->mem_size;
            th->ctx.heap_ptr = main_cpu->heap_ptr;
            th->ctx.userdata = st;
            th->ctx.dispatch_thunk = main_cpu->dispatch_thunk;
            th->ctx.halted = 0;
            st->current_thread = i;
            for (int step = 0; step < 100000; step++) {
                if (th->waiting || th->ctx.halted) break;
                if (th->ctx.eip == 0u || th->ctx.eip < 0x00400000u) {
                    th->finished = 1;
                    break;
                }
                if (x86_step(&th->ctx) <= 0) break;
            }
            if (th->ctx.halted) {
                yielded[i] = 1;
                th->ctx.halted = 0;
            }
            main_cpu->heap_ptr = th->ctx.heap_ptr;
            progressed = 1;
        }
        if (!progressed) break;
    }
    st->current_thread = saved_cur;
    st->in_pump = 0;
}

void win32_pump_threads(Win32State *st, CPU *cpu) {
    if (st && cpu && st->current_thread < 0) pump_worker_threads(st, cpu);
}

static void win32_fpu_push(CPU *cpu, double v) {
    cpu->fpu_top = (cpu->fpu_top - 1) & 7;
    cpu->st[cpu->fpu_top] = v;
}

void win32_init(Win32State *st, CPU *cpu, LoadedPE *pe, int log_calls) {
    memset(st, 0, sizeof(*st));
    st->pe = pe;
    st->log_calls = log_calls;
    st->tls_next = 1;
    st->hwnd_main = 0x00010002u;
    st->current_thread = -1;
    for (int i = 0; i < MAX_OPEN_FILES; i++) st->files[i].stream_id = -1;
    d3d9_init(&st->d3d9, cpu, pe);

    const char *cmd = "gta_sa.exe";
    st->cmdline_va = guest_alloc_block(cpu, 32);
    memcpy(cpu->mem + st->cmdline_va, cmd, strlen(cmd) + 1);

    const char *mod = "C:\\GTA San Andreas\\gta_sa.exe";
    st->module_name_va = guest_alloc_block(cpu, 64);
    memcpy(cpu->mem + st->module_name_va, mod, strlen(mod) + 1);

    st->env_str_va = guest_alloc_block(cpu, 64);
    const char *env = "OS=Windows_NT";
    for (size_t i = 0; env[i]; i++) {
        mem_w16(cpu, st->env_str_va + (uint32_t)i * 2u, (uint16_t)env[i]);
    }

    cpu->userdata = st;
    cpu->dispatch_thunk = win32_dispatch_thunk;
}

void win32_set_asset_root(Win32State *st, const char *root_dir) {
    snprintf(st->asset_root, sizeof(st->asset_root), "%s", root_dir ? root_dir : "");
    st->cwd[0] = 0;
}

static void enqueue_win_msg(Win32State *st, uint32_t msg, uint32_t wparam, uint32_t lparam) {
    int next = (st->msg_tail + 1) % MAX_WIN_MSGS;
    if (next == st->msg_head) return;
    st->msg_q[st->msg_tail].msg = msg;
    st->msg_q[st->msg_tail].wparam = wparam;
    st->msg_q[st->msg_tail].lparam = lparam;
    st->msg_tail = next;
}

void win32_set_key(Win32State *st, uint32_t vk, uint32_t dik, int down) {
    uint8_t val = down ? 0x80u : 0x00u;
    int changed = (vk < 256u && st->vk_keys[vk] != val);
    if (vk < 256u) st->vk_keys[vk] = val;
    if (dik < 256u) st->dik_keys[dik] = val;
    if (changed && vk < 256u) {
        uint32_t lparam = ((dik & 0xFFu) << 16) | 1u | (down ? 0u : 0xC0000000u);
        enqueue_win_msg(st, down ? 0x0100u /* WM_KEYDOWN */ : 0x0101u /* WM_KEYUP */, vk, lparam);
    }
}

void win32_set_mouse(Win32State *st, int32_t dx, int32_t dy, uint32_t buttons) {
    st->mouse_dx += dx;
    st->mouse_dy += dy;
    st->mouse_btn[0] = (buttons & 1u) ? 0x80u : 0u;
    st->mouse_btn[1] = (buttons & 2u) ? 0x80u : 0u;
    st->mouse_btn[2] = (buttons & 4u) ? 0x80u : 0u;
    st->mouse_btn[3] = (buttons & 8u) ? 0x80u : 0u;
}

static void join_rel_path(char *dst, size_t dst_sz, const char *base_rel, const char *win_path) {
    char combined[512];
    int is_abs = 0;
    const char *wp = win_path ? win_path : "";
    if ((wp[0] && wp[1] == ':' && (wp[2] == '\\' || wp[2] == '/')) || wp[0] == '\\' || wp[0] == '/') {
        is_abs = 1;
        if (wp[0] && wp[1] == ':') wp += 3;
        else wp += 1;
    }
    if (!is_abs && base_rel && base_rel[0]) {
        snprintf(combined, sizeof(combined), "%s/%s", base_rel, wp);
    } else {
        snprintf(combined, sizeof(combined), "%s", wp);
    }
    /* Normalize slashes and resolve . / .. */
    char parts[32][128];
    int nparts = 0;
    for (char *c = combined; *c; c++) if (*c == '\\') *c = '/';
    char *save = NULL;
    char *tok = strtok_r(combined, "/", &save);
    while (tok) {
        if (strcmp(tok, ".") == 0 || tok[0] == 0) {
            /* skip */
        } else if (strcmp(tok, "..") == 0) {
            if (nparts > 0) nparts--;
        } else if (nparts < 32) {
            snprintf(parts[nparts], sizeof(parts[nparts]), "%s", tok);
            nparts++;
        }
        tok = strtok_r(NULL, "/", &save);
    }
    dst[0] = 0;
    size_t off = 0;
    for (int i = 0; i < nparts && off + 2 < dst_sz; i++) {
        if (i > 0) dst[off++] = '/';
        size_t l = strlen(parts[i]);
        while (l > 0 && (parts[i][l - 1] == ' ' || parts[i][l - 1] == '\t' || parts[i][l - 1] == '\r' || parts[i][l - 1] == '\n')) l--;
        if (l == 0) continue;
        if (off + l >= dst_sz) l = dst_sz - off - 1;
        memcpy(dst + off, parts[i], l);
        off += l;
        dst[off] = 0;
    }
}

static int resolve_host_path(const Win32State *st, const char *win_path, char *out, size_t out_sz) {
    if (!st->asset_root[0] || !win_path || !win_path[0]) return 0;
    char norm[256];
    join_rel_path(norm, sizeof(norm), st->cwd, win_path);
    /* Fast path: try direct lowercase path first (avoids opendir/readdir in MEMFS) */
    char lower[256];
    size_t li = 0;
    for (; norm[li] && li + 1 < sizeof(lower); li++) {
        char c = norm[li];
        lower[li] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    lower[li] = 0;
    snprintf(out, out_sz, "%s/%s", st->asset_root, lower);
    if (access(out, R_OK) == 0) return 1;
    snprintf(out, out_sz, "%s/%s", st->asset_root, norm);
    if (access(out, R_OK) == 0) return 1;

    char *p = norm;
    char cur[512];
    snprintf(cur, sizeof(cur), "%s", st->asset_root);
    char *save = NULL;
    char *tok = strtok_r(p, "/", &save);
    while (tok) {
        if (strcmp(tok, ".") == 0 || tok[0] == 0) {
            tok = strtok_r(NULL, "/", &save);
            continue;
        }
        if (strcmp(tok, "..") == 0) {
            char *slash = strrchr(cur, '/');
            if (slash && strlen(cur) > strlen(st->asset_root)) *slash = 0;
            tok = strtok_r(NULL, "/", &save);
            continue;
        }
        DIR *d = opendir(cur);
        char match[256];
        match[0] = 0;
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                if (strcasecmp(ent->d_name, tok) == 0) {
                    snprintf(match, sizeof(match), "%s", ent->d_name);
                    break;
                }
            }
            closedir(d);
        }
        size_t clen = strlen(cur);
        snprintf(cur + clen, sizeof(cur) - clen, "/%s", match[0] ? match : tok);
        tok = strtok_r(NULL, "/", &save);
    }
    snprintf(out, out_sz, "%s", cur);
    if (access(out, R_OK) != 0 && strncmp(lower, "audio/streams/", 14) == 0 && strcmp(lower, "audio/streams/aa") != 0) {
        return resolve_host_path(st, "AUDIO\\STREAMS\\AA", out, out_sz);
    }
    return 1;
}

static uint32_t create_dsound8_obj(Win32State *st, CPU *cpu) {
    uint32_t vtbl = guest_alloc_block(cpu, 32 * 4);
    uint32_t obj = guest_alloc_block(cpu, 16);
    mem_w32(cpu, obj, vtbl);
    const ImportThunk *generic = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::Stub");
    const ImportThunk *qi = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::QueryInterface");
    const ImportThunk *ar = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::AddRef");
    const ImportThunk *rel = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::Release");
    const ImportThunk *csb = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::CreateSoundBuffer");
    const ImportThunk *gcaps = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::GetCaps");
    const ImportThunk *scl = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::SetCooperativeLevel");
    const ImportThunk *gsc = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::GetSpeakerConfig");
    const ImportThunk *ssc = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::SetSpeakerConfig");
    const ImportThunk *init = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound8::Initialize");
    for (int i = 0; i < 32; i++) mem_w32(cpu, vtbl + (uint32_t)i * 4u, generic ? generic->thunk_va : 0);
    if (qi) mem_w32(cpu, vtbl + 0 * 4u, qi->thunk_va);
    if (ar) mem_w32(cpu, vtbl + 1 * 4u, ar->thunk_va);
    if (rel) mem_w32(cpu, vtbl + 2 * 4u, rel->thunk_va);
    if (csb) mem_w32(cpu, vtbl + 3 * 4u, csb->thunk_va);
    if (gcaps) mem_w32(cpu, vtbl + 4 * 4u, gcaps->thunk_va);
    if (scl) mem_w32(cpu, vtbl + 6 * 4u, scl->thunk_va);
    if (gsc) mem_w32(cpu, vtbl + 8 * 4u, gsc->thunk_va);
    if (ssc) mem_w32(cpu, vtbl + 9 * 4u, ssc->thunk_va);
    if (init) mem_w32(cpu, vtbl + 10 * 4u, init->thunk_va);
    return obj;
}

int win32_dispatch_thunk(CPU *cpu, uint32_t thunk_id) {
    Win32State *st = (Win32State *)cpu->userdata;
    if (!st || !st->pe) return -1;
    const ImportThunk *t = pe_find_thunk(st->pe, thunk_id);
    if (!t) {
        cpu->halted = 1;
        snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "unknown thunk %u", thunk_id);
        return -1;
    }

    st->api_call_count++;
    uint32_t ret_va = mem_r32(cpu, cpu->r[REG_ESP]);
    const char *n = t->name;
    uint32_t ri = st->recent_idx++ & 15u;
    st->recent_api[ri] = n;
    st->recent_ret[ri] = ret_va;
    st->recent_esp[ri] = cpu->r[REG_ESP];

    if (st->log_calls) {
        int noisy = (strcmp(n, "HeapAlloc") == 0 || strcmp(n, "HeapFree") == 0 ||
                     strcmp(n, "HeapSize") == 0 || strcmp(n, "HeapReAlloc") == 0 ||
                     strcmp(n, "EnterCriticalSection") == 0 || strcmp(n, "LeaveCriticalSection") == 0 ||
                     strcmp(n, "InitializeCriticalSection") == 0 || strcmp(n, "GetLastError") == 0);
        if (!noisy && st->api_call_count <= 2000) {
            printf("[Win32 #%u] %s!%s (ret=0x%08x)\n", st->api_call_count, t->dll, n, ret_va);
        }
    }

    /* D3D9 COM & factory */
    if (strcmp(n, "Direct3DCreate9") == 0) {
        d3d9_ensure_objects(&st->d3d9, cpu, st->pe);
        return d3d9_handle_thunk(&st->d3d9, cpu, t->dll, n, st->log_calls);
    }
    if (strcmp(t->dll, "d3d9.com") == 0 ||
        strncmp(n, "IDirect3D9::", 12) == 0 ||
        strncmp(n, "IDirect3DDevice9::", 18) == 0) {
        return d3d9_handle_thunk(&st->d3d9, cpu, t->dll, n, st->log_calls);
    }

    /* DirectX legacy init stubs (allow RenderWare/WinMain to advance straight to D3D9) */
    if (strcmp(n, "DirectDrawCreateEx") == 0) {
        uint32_t ppDD = arg(cpu, 1);
        uint32_t vtbl = guest_alloc_block(cpu, 64 * 4);
        uint32_t obj = guest_alloc_block(cpu, 16);
        mem_w32(cpu, obj, vtbl);
        const ImportThunk *generic = pe_find_export_stub(st->pe, "ddraw.com", "IDirectDraw7::Stub");
        const ImportThunk *rel = pe_find_export_stub(st->pe, "ddraw.com", "IDirectDraw7::Release");
        const ImportThunk *addref = pe_find_export_stub(st->pe, "ddraw.com", "IDirectDraw7::AddRef");
        const ImportThunk *gvm = pe_find_export_stub(st->pe, "ddraw.com", "IDirectDraw7::GetAvailableVidMem");
        const ImportThunk *gdm = pe_find_export_stub(st->pe, "ddraw.com", "IDirectDraw7::GetDisplayMode");
        for (int i = 0; i < 64; i++) mem_w32(cpu, vtbl + (uint32_t)i * 4u, generic ? generic->thunk_va : 0);
        if (addref) mem_w32(cpu, vtbl + 1 * 4u, addref->thunk_va);
        if (rel) mem_w32(cpu, vtbl + 2 * 4u, rel->thunk_va);
        if (gdm) mem_w32(cpu, vtbl + 12 * 4u, gdm->thunk_va);
        if (gvm) mem_w32(cpu, vtbl + 23 * 4u, gvm->thunk_va);
        if (ppDD) mem_w32(cpu, ppDD, obj);
        stdcall_ret(cpu, 0 /* DD_OK */, 4); return 1;
    }
    if (strncmp(n, "IDirectDraw7::", 14) == 0) {
        const char *m = n + 14;
        if (strcmp(m, "AddRef") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
        if (strcmp(m, "Release") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
        if (strcmp(m, "GetAvailableVidMem") == 0) {
            uint32_t pTotal = arg(cpu, 2), pFree = arg(cpu, 3);
            if (pTotal) mem_w32(cpu, pTotal, 256u * 1024u * 1024u);
            if (pFree) mem_w32(cpu, pFree, 256u * 1024u * 1024u);
            stdcall_ret(cpu, 0 /* DD_OK */, 4); return 1;
        }
        if (strcmp(m, "GetDisplayMode") == 0) {
            uint32_t p = arg(cpu, 1);
            if (p && mem_in_bounds(cpu, p, 124)) {
                mem_w32(cpu, p + 8, 720);
                mem_w32(cpu, p + 12, 1280);
            }
            stdcall_ret(cpu, 0, 2); return 1;
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "DirectDrawEnumerateExA") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
    if (strcmp(n, "DirectInput8Create") == 0) {
        uint32_t ppOut = arg(cpu, 3);
        uint32_t vtbl = guest_alloc_block(cpu, 32 * 4);
        uint32_t obj = guest_alloc_block(cpu, 16);
        mem_w32(cpu, obj, vtbl);
        const ImportThunk *generic = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInput8::Stub");
        const ImportThunk *rel = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInput8::Release");
        const ImportThunk *cdev = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInput8::CreateDevice");
        const ImportThunk *edev = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInput8::EnumDevices");
        for (int i = 0; i < 32; i++) mem_w32(cpu, vtbl + (uint32_t)i * 4u, generic ? generic->thunk_va : 0);
        if (rel) mem_w32(cpu, vtbl + 2 * 4u, rel->thunk_va);
        if (cdev) mem_w32(cpu, vtbl + 3 * 4u, cdev->thunk_va);
        if (edev) mem_w32(cpu, vtbl + 4 * 4u, edev->thunk_va);
        if (ppOut) mem_w32(cpu, ppOut, obj);
        stdcall_ret(cpu, 0 /* DI_OK */, 5); return 1;
    }
    if (strncmp(n, "IDirectInput8::", 15) == 0) {
        const char *m = n + 15;
        if (strcmp(m, "CreateDevice") == 0) {
            uint32_t ppDev = arg(cpu, 2);
            uint32_t vtbl = guest_alloc_block(cpu, 36 * 4);
            uint32_t obj = guest_alloc_block(cpu, 16);
            mem_w32(cpu, obj, vtbl);
            const ImportThunk *g = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::Stub");
            const ImportThunk *rel = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::Release");
            const ImportThunk *gcaps = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::GetCapabilities");
            const ImportThunk *sprop = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::SetProperty");
            const ImportThunk *acq = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::Acquire");
            const ImportThunk *unacq = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::Unacquire");
            const ImportThunk *gds = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::GetDeviceState");
            const ImportThunk *gdd = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::GetDeviceData");
            const ImportThunk *sdf = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::SetDataFormat");
            const ImportThunk *scl = pe_find_export_stub(st->pe, "dinput8.com", "IDirectInputDevice8::SetCooperativeLevel");
            for (int i = 0; i < 36; i++) mem_w32(cpu, vtbl + (uint32_t)i * 4u, g ? g->thunk_va : 0);
            if (rel) mem_w32(cpu, vtbl + 2 * 4u, rel->thunk_va);
            if (gcaps) mem_w32(cpu, vtbl + 3 * 4u, gcaps->thunk_va);
            if (sprop) mem_w32(cpu, vtbl + 6 * 4u, sprop->thunk_va);
            if (acq) mem_w32(cpu, vtbl + 7 * 4u, acq->thunk_va);
            if (unacq) mem_w32(cpu, vtbl + 8 * 4u, unacq->thunk_va);
            if (gds) mem_w32(cpu, vtbl + 9 * 4u, gds->thunk_va);
            if (gdd) mem_w32(cpu, vtbl + 10 * 4u, gdd->thunk_va);
            if (sdf) mem_w32(cpu, vtbl + 11 * 4u, sdf->thunk_va);
            if (scl) mem_w32(cpu, vtbl + 13 * 4u, scl->thunk_va);
            if (ppDev) mem_w32(cpu, ppDev, obj);
            stdcall_ret(cpu, 0 /* DI_OK */, 4); return 1;
        }
        if (strcmp(m, "EnumDevices") == 0) { stdcall_ret(cpu, 0, 5); return 1; }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strncmp(n, "IDirectInputDevice8::", 21) == 0) {
        const char *m = n + 21;
        if (strcmp(m, "GetCapabilities") == 0) {
            uint32_t pCaps = arg(cpu, 1);
            if (pCaps && mem_in_bounds(cpu, pCaps, 44)) {
                mem_w32(cpu, pCaps + 12, 2); /* dwAxes */
                mem_w32(cpu, pCaps + 16, 3); /* dwButtons */
            }
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "SetProperty") == 0 || strcmp(m, "SetCooperativeLevel") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "SetDataFormat") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "GetDeviceState") == 0) {
            uint32_t cb = arg(cpu, 1), lpData = arg(cpu, 2);
            if (lpData && mem_in_bounds(cpu, lpData, cb)) {
                memset(cpu->mem + lpData, 0, cb);
                if (cb == 256u) {
                    memcpy(cpu->mem + lpData, st->dik_keys, 256);
                } else if (cb == 16u || cb == 20u) {
                    int32_t dx = st->mouse_dx, dy = st->mouse_dy, dz = 0;
                    st->mouse_dx = 0; st->mouse_dy = 0;
                    memcpy(cpu->mem + lpData + 0, &dx, 4);
                    memcpy(cpu->mem + lpData + 4, &dy, 4);
                    memcpy(cpu->mem + lpData + 8, &dz, 4);
                    memcpy(cpu->mem + lpData + 12, st->mouse_btn, cb == 20u ? 4 : 4);
                }
            }
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "GetDeviceData") == 0) {
            uint32_t pdwInOut = arg(cpu, 3);
            if (pdwInOut) mem_w32(cpu, pdwInOut, 0);
            stdcall_ret(cpu, 0, 5); return 1;
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "WMCreateSyncReader") == 0) {
        uint32_t pp = arg(cpu, 2);
        if (pp) mem_w32(cpu, pp, 0);
        stdcall_ret(cpu, 0x80004005u /* E_FAIL */, 3); return 1;
    }
    if (strcmp(n, "DirectSoundCreate8") == 0 ||
        (strcasecmp(t->dll, "EAX.DLL") == 0 && strcmp(n, "ordinal:6") == 0)) {
        uint32_t ppDS = arg(cpu, 1);
        if (ppDS) mem_w32(cpu, ppDS, create_dsound8_obj(st, cpu));
        stdcall_ret(cpu, 0 /* DS_OK */, 3); return 1;
    }
    if (strncmp(n, "IDirectSound8::", 15) == 0) {
        const char *m = n + 15;
        if (strcmp(m, "QueryInterface") == 0) {
            uint32_t self = arg(cpu, 0), ppv = arg(cpu, 2);
            if (ppv) mem_w32(cpu, ppv, self);
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "AddRef") == 0 || strcmp(m, "Release") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
        if (strcmp(m, "CreateSoundBuffer") == 0) {
            uint32_t pDesc = arg(cpu, 1);
            uint32_t ppBuf = arg(cpu, 2);
            uint32_t buf_bytes = 65536u;
            if (pDesc && mem_in_bounds(cpu, pDesc, 12)) {
                uint32_t db = mem_r32(cpu, pDesc + 8);
                if (db >= 4096u) buf_bytes = db > (8u * 1024u * 1024u) ? (8u * 1024u * 1024u) : db;
            }
            if (!st->dsb8_vtbl) {
                st->dsb8_vtbl = guest_alloc_block(cpu, 32 * 4);
                st->dsb8_backing = 0x0E000000u; /* Isolated 8 MiB scratch audio buffer (0x0E000000..0x0E800000) */
                const ImportThunk *g = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Stub");
                const ImportThunk *qi = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::QueryInterface");
                const ImportThunk *ar = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::AddRef");
                const ImportThunk *rel = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Release");
                const ImportThunk *gc = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::GetCaps");
                const ImportThunk *gcp = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::GetCurrentPosition");
                const ImportThunk *gf = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::GetFormat");
                const ImportThunk *g2 = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::GetParam");
                const ImportThunk *gst = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::GetStatus");
                const ImportThunk *ini = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Initialize");
                const ImportThunk *lck = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Lock");
                const ImportThunk *ply = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Play");
                const ImportThunk *s2 = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::SetParam");
                const ImportThunk *stp = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Stop");
                const ImportThunk *ulck = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Unlock");
                const ImportThunk *rst = pe_find_export_stub(st->pe, "dsound.com", "IDirectSoundBuffer8::Restore");
                for (int i = 0; i < 32; i++) mem_w32(cpu, st->dsb8_vtbl + (uint32_t)i * 4u, g ? g->thunk_va : 0);
                if (qi) mem_w32(cpu, st->dsb8_vtbl + 0 * 4u, qi->thunk_va);
                if (ar) mem_w32(cpu, st->dsb8_vtbl + 1 * 4u, ar->thunk_va);
                if (rel) mem_w32(cpu, st->dsb8_vtbl + 2 * 4u, rel->thunk_va);
                if (gc) mem_w32(cpu, st->dsb8_vtbl + 3 * 4u, gc->thunk_va);
                if (gcp) mem_w32(cpu, st->dsb8_vtbl + 4 * 4u, gcp->thunk_va);
                if (gf) mem_w32(cpu, st->dsb8_vtbl + 5 * 4u, gf->thunk_va);
                for (int i = 6; i <= 8; i++) if (g2) mem_w32(cpu, st->dsb8_vtbl + (uint32_t)i * 4u, g2->thunk_va);
                if (gst) mem_w32(cpu, st->dsb8_vtbl + 9 * 4u, gst->thunk_va);
                if (ini) mem_w32(cpu, st->dsb8_vtbl + 10 * 4u, ini->thunk_va);
                if (lck) mem_w32(cpu, st->dsb8_vtbl + 11 * 4u, lck->thunk_va);
                if (ply) mem_w32(cpu, st->dsb8_vtbl + 12 * 4u, ply->thunk_va);
                for (int i = 13; i <= 17; i++) if (s2) mem_w32(cpu, st->dsb8_vtbl + (uint32_t)i * 4u, s2->thunk_va);
                if (stp) mem_w32(cpu, st->dsb8_vtbl + 18 * 4u, stp->thunk_va);
                if (ulck) mem_w32(cpu, st->dsb8_vtbl + 19 * 4u, ulck->thunk_va);
                if (rst) mem_w32(cpu, st->dsb8_vtbl + 20 * 4u, rst->thunk_va);
            }
            uint32_t obj = guest_alloc_block(cpu, 24);
            if (obj) {
                mem_w32(cpu, obj + 0, st->dsb8_vtbl);
                mem_w32(cpu, obj + 4, st->dsb8_backing);
                mem_w32(cpu, obj + 8, buf_bytes);
                mem_w32(cpu, obj + 12, 0u);
                mem_w32(cpu, obj + 16, 0u);
            }
            if (ppBuf) mem_w32(cpu, ppBuf, obj);
            stdcall_ret(cpu, 0 /* DS_OK */, 4); return 1;
        }
        if (strcmp(m, "GetCaps") == 0) {
            uint32_t pCaps = arg(cpu, 1);
            if (pCaps && mem_in_bounds(cpu, pCaps, 96)) {
                mem_w32(cpu, pCaps + 4, 0x0000003Fu); /* DSCAPS flags */
                mem_w32(cpu, pCaps + 8, 8000);
                mem_w32(cpu, pCaps + 12, 48000);
            }
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "SetCooperativeLevel") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "GetSpeakerConfig") == 0) {
            uint32_t p = arg(cpu, 1);
            if (p) mem_w32(cpu, p, 2u /* DSSPEAKER_STEREO */);
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "SetSpeakerConfig") == 0 || strcmp(m, "Initialize") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strncmp(n, "IDirectSoundBuffer8::", 21) == 0) {
        const char *m = n + 21;
        if (strcmp(m, "QueryInterface") == 0) {
            uint32_t self = arg(cpu, 0), riid = arg(cpu, 1), ppv = arg(cpu, 2);
            uint32_t iid0 = (riid && mem_in_bounds(cpu, riid, 4)) ? mem_r32(cpu, riid) : 0;
            if (iid0 == 0x279AFA84u /* IID_IDirectSound3DListener */) {
                uint32_t vtbl = guest_alloc_block(cpu, 24 * 4);
                uint32_t obj = guest_alloc_block(cpu, 16);
                mem_w32(cpu, obj, vtbl);
                const ImportThunk *g = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound3DL::Stub1");
                const ImportThunk *s3 = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound3DL::Stub3");
                const ImportThunk *s5 = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound3DL::Stub5");
                const ImportThunk *s8 = pe_find_export_stub(st->pe, "dsound.com", "IDirectSound3DL::Stub8");
                for (int i = 0; i < 24; i++) mem_w32(cpu, vtbl + (uint32_t)i * 4u, g ? g->thunk_va : 0);
                if (s3) {
                    mem_w32(cpu, vtbl + 11 * 4u, s3->thunk_va); /* SetDistanceFactor(3) */
                    mem_w32(cpu, vtbl + 12 * 4u, s3->thunk_va); /* SetDopplerFactor(3) */
                    mem_w32(cpu, vtbl + 15 * 4u, s3->thunk_va); /* SetRolloffFactor(3) */
                }
                if (s8) mem_w32(cpu, vtbl + 13 * 4u, s8->thunk_va); /* SetOrientation(8) */
                if (s5) {
                    mem_w32(cpu, vtbl + 14 * 4u, s5->thunk_va); /* SetPosition(5) */
                    mem_w32(cpu, vtbl + 16 * 4u, s5->thunk_va); /* SetVelocity(5) */
                }
                if (ppv) mem_w32(cpu, ppv, obj);
                stdcall_ret(cpu, 0, 3); return 1;
            }
            if (iid0 == 0x00000000u || iid0 == 0x279AFA85u || iid0 == 0x6825A449u) {
                if (ppv) mem_w32(cpu, ppv, self);
                stdcall_ret(cpu, 0, 3); return 1;
            }
            if (ppv) mem_w32(cpu, ppv, 0);
            stdcall_ret(cpu, 0x80004002u /* E_NOINTERFACE */, 3); return 1;
        }
        if (strcmp(m, "AddRef") == 0 || strcmp(m, "Release") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
        if (strcmp(m, "GetCaps") == 0) {
            uint32_t self = arg(cpu, 0), p = arg(cpu, 1);
            uint32_t buf_sz = self ? mem_r32(cpu, self + 8) : 65536u;
            if (buf_sz < 4096u) buf_sz = 65536u;
            if (p && mem_in_bounds(cpu, p, 20)) mem_w32(cpu, p + 8, buf_sz);
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "GetCurrentPosition") == 0) {
            uint32_t self = arg(cpu, 0), pc = arg(cpu, 1), pw = arg(cpu, 2);
            uint32_t pos = 0, wpos = 0;
            if (self) {
                uint32_t buf_sz = mem_r32(cpu, self + 8);
                if (buf_sz < 4096u) buf_sz = 65536u;
                uint32_t flags = mem_r32(cpu, self + 12);
                if (flags & 1u) {
                    uint32_t now_ms = (uint32_t)(now_ns() / 1000000ull);
                    uint32_t dt_ms = now_ms - mem_r32(cpu, self + 16);
                    pos = (uint32_t)(((uint64_t)dt_ms * 176ull) % (uint64_t)buf_sz) & ~3u;
                    wpos = (pos + 4096u) % buf_sz;
                }
            }
            if (pc) mem_w32(cpu, pc, pos);
            if (pw) mem_w32(cpu, pw, wpos);
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "GetStatus") == 0) {
            uint32_t self = arg(cpu, 0), pOut = arg(cpu, 1);
            uint32_t flags = self ? mem_r32(cpu, self + 12) : 0u;
            uint32_t status = (flags & 1u) ? (1u | ((flags & 2u) ? 4u : 0u)) : 0u;
            if (pOut) mem_w32(cpu, pOut, status);
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "GetFormat") == 0) {
            uint32_t pw = arg(cpu, 3);
            if (pw) mem_w32(cpu, pw, 0);
            stdcall_ret(cpu, 0, 4); return 1;
        }
        if (strcmp(m, "GetParam") == 0) {
            uint32_t p = arg(cpu, 1);
            if (p) mem_w32(cpu, p, 0);
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "Initialize") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "Lock") == 0) {
            uint32_t self = arg(cpu, 0), bytes = arg(cpu, 2), pp1 = arg(cpu, 3), pb1 = arg(cpu, 4), pp2 = arg(cpu, 5), pb2 = arg(cpu, 6);
            uint32_t backing = self ? mem_r32(cpu, self + 4) : 0;
            uint32_t max_b = 8u * 1024u * 1024u;
            if (pp1) mem_w32(cpu, pp1, backing);
            if (pb1) mem_w32(cpu, pb1, bytes > max_b ? max_b : bytes);
            if (pp2) mem_w32(cpu, pp2, 0);
            if (pb2) mem_w32(cpu, pb2, 0);
            stdcall_ret(cpu, 0, 8); return 1;
        }
        if (strcmp(m, "Play") == 0) {
            uint32_t self = arg(cpu, 0), dwFlags = arg(cpu, 3);
            if (self) {
                mem_w32(cpu, self + 12, 1u | ((dwFlags & 1u) ? 2u : 0u));
                mem_w32(cpu, self + 16, (uint32_t)(now_ns() / 1000000ull));
            }
            stdcall_ret(cpu, 0, 4); return 1;
        }
        if (strcmp(m, "SetParam") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "Stop") == 0) {
            uint32_t self = arg(cpu, 0);
            if (self) mem_w32(cpu, self + 12, 0u);
            stdcall_ret(cpu, 0, 1); return 1;
        }
        if (strcmp(m, "Restore") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
        if (strcmp(m, "Unlock") == 0) { stdcall_ret(cpu, 0, 5); return 1; }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strncmp(n, "IDirectSound3DL::", 17) == 0) {
        const char *m = n + 17;
        if (strcmp(m, "Stub3") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "Stub5") == 0) { stdcall_ret(cpu, 0, 5); return 1; }
        if (strcmp(m, "Stub8") == 0) { stdcall_ret(cpu, 0, 8); return 1; }
        stdcall_ret(cpu, 0, 1); return 1;
    }

    /* KERNEL32 */
    if (strcmp(n, "GetVersion") == 0) { stdcall_ret(cpu, 0x0A280105u, 0); return 1; }
    if (strcmp(n, "GetVersionExA") == 0) {
        uint32_t p = arg(cpu, 0);
        if (p && mem_in_bounds(cpu, p, 0x94)) {
            mem_w32(cpu, p + 0x04, 5);
            mem_w32(cpu, p + 0x08, 1);
            mem_w32(cpu, p + 0x0C, 2600);
            mem_w32(cpu, p + 0x10, 2);
            mem_w8(cpu, p + 0x14, 0);
        }
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "HeapCreate") == 0) { stdcall_ret(cpu, 0x00010000u, 3); return 1; }
    if (strcmp(n, "HeapAlloc") == 0) { stdcall_ret(cpu, guest_alloc_block(cpu, arg(cpu, 2)), 3); return 1; }
    if (strcmp(n, "HeapReAlloc") == 0) {
        uint32_t old = arg(cpu, 2);
        uint32_t sz = arg(cpu, 3);
        uint32_t np = guest_alloc_block(cpu, sz);
        uint32_t old_sz = guest_block_size(cpu, old);
        if (old && np && old_sz) {
            uint32_t cp = old_sz < sz ? old_sz : sz;
            memcpy(cpu->mem + np, cpu->mem + old, cp);
        }
        if (old) guest_free_block(cpu, old);
        stdcall_ret(cpu, np, 4); return 1;
    }
    if (strcmp(n, "HeapFree") == 0) { guest_free_block(cpu, arg(cpu, 2)); stdcall_ret(cpu, 1, 3); return 1; }
    if (strcmp(n, "HeapSize") == 0) { stdcall_ret(cpu, guest_block_size(cpu, arg(cpu, 2)), 3); return 1; }
    if (strcmp(n, "VirtualAlloc") == 0) {
        uint32_t lpAddr = arg(cpu, 0);
        uint32_t sz = arg(cpu, 1);
        if (lpAddr && lpAddr >= GUEST_HEAP_BASE && lpAddr + sz < GUEST_HEAP_LIMIT) {
            memset(cpu->mem + lpAddr, 0, sz);
            stdcall_ret(cpu, lpAddr, 4);
            return 1;
        }
        stdcall_ret(cpu, guest_alloc_block(cpu, sz), 4); return 1;
    }
    if (strcmp(n, "VirtualFree") == 0) { guest_free_block(cpu, arg(cpu, 0)); stdcall_ret(cpu, 1, 3); return 1; }
    if (strcmp(n, "GlobalAlloc") == 0 || strcmp(n, "LocalAlloc") == 0) {
        stdcall_ret(cpu, guest_alloc_block(cpu, arg(cpu, 1)), 2); return 1;
    }
    if (strcmp(n, "GlobalFree") == 0 || strcmp(n, "LocalFree") == 0) { guest_free_block(cpu, arg(cpu, 0)); stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "GlobalMemoryStatus") == 0) {
        uint32_t p = arg(cpu, 0);
        if (p && mem_in_bounds(cpu, p, 32)) {
            mem_w32(cpu, p + 0, 32);
            mem_w32(cpu, p + 4, 20);
            mem_w32(cpu, p + 8, 512u * 1024u * 1024u);
            mem_w32(cpu, p + 12, 384u * 1024u * 1024u);
            mem_w32(cpu, p + 16, 1024u * 1024u * 1024u);
            mem_w32(cpu, p + 20, 768u * 1024u * 1024u);
            mem_w32(cpu, p + 24, 0x7FFF0000u);
            mem_w32(cpu, p + 28, 0x70000000u);
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "GetStartupInfoA") == 0) {
        uint32_t p = arg(cpu, 0);
        if (p && mem_in_bounds(cpu, p, 0x44)) { memset(cpu->mem + p, 0, 0x44); mem_w32(cpu, p, 0x44); }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "GetCommandLineA") == 0) { stdcall_ret(cpu, st->cmdline_va, 0); return 1; }
    if (strcmp(n, "GetEnvironmentStringsW") == 0) { stdcall_ret(cpu, st->env_str_va, 0); return 1; }
    if (strcmp(n, "FreeEnvironmentStringsW") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "GetModuleHandleA") == 0) {
        stdcall_ret(cpu, arg(cpu, 0) == 0 ? st->pe->image_base : 0, 1); return 1;
    }
    if (strcmp(n, "GetModuleFileNameA") == 0) {
        uint32_t buf = arg(cpu, 1), max = arg(cpu, 2);
        const char *s = "C:\\GTA San Andreas\\gta_sa.exe";
        uint32_t len = (uint32_t)strlen(s);
        if (buf && max > 0) {
            uint32_t cp = len < max - 1 ? len : max - 1;
            memcpy(cpu->mem + buf, s, cp); mem_w8(cpu, buf + cp, 0); len = cp;
        }
        stdcall_ret(cpu, len, 3); return 1;
    }
    if (strcmp(n, "GetStdHandle") == 0) { stdcall_ret(cpu, 0xFFFFFFFFu, 1); return 1; }
    if (strcmp(n, "GetFileType") == 0) {
        uint32_t h = arg(cpu, 0);
        int idx = (int)(h - 0x1000u);
        if (idx >= 0 && idx < MAX_OPEN_FILES && st->files[idx].used) {
            stdcall_ret(cpu, 1 /* FILE_TYPE_DISK */, 1);
            return 1;
        }
        stdcall_ret(cpu, 0 /* FILE_TYPE_UNKNOWN */, 1);
        return 1;
    }
    if (strcmp(n, "GetACP") == 0 || strcmp(n, "GetOEMCP") == 0) { stdcall_ret(cpu, 1252, 0); return 1; }
    if (strcmp(n, "GetCPInfo") == 0) {
        uint32_t p = arg(cpu, 1);
        if (p && mem_in_bounds(cpu, p, 20)) { memset(cpu->mem + p, 0, 20); mem_w32(cpu, p, 1); mem_w8(cpu, p + 4, '?'); }
        stdcall_ret(cpu, 1, 2); return 1;
    }
    if (strcmp(n, "MultiByteToWideChar") == 0) {
        uint32_t src = arg(cpu, 2); int cbMulti = (int)arg(cpu, 3);
        uint32_t dst = arg(cpu, 4); int cchWide = (int)arg(cpu, 5);
        int len = cbMulti < 0 ? (int)strlen((const char *)(cpu->mem + src)) + 1 : cbMulti;
        if (cchWide == 0 || !dst) { stdcall_ret(cpu, (uint32_t)len, 6); return 1; }
        int cp = len < cchWide ? len : cchWide;
        for (int i = 0; i < cp; i++) mem_w16(cpu, dst + (uint32_t)i * 2u, mem_r8(cpu, src + (uint32_t)i));
        stdcall_ret(cpu, (uint32_t)cp, 6); return 1;
    }
    if (strcmp(n, "WideCharToMultiByte") == 0) {
        uint32_t src = arg(cpu, 2); int cchWide = (int)arg(cpu, 3);
        uint32_t dst = arg(cpu, 4); int cbMulti = (int)arg(cpu, 5);
        int len = 0;
        if (cchWide < 0) { while (mem_r16(cpu, src + (uint32_t)len * 2u) != 0) len++; len++; }
        else len = cchWide;
        if (cbMulti == 0 || !dst) { stdcall_ret(cpu, (uint32_t)len, 8); return 1; }
        int cp = len < cbMulti ? len : cbMulti;
        for (int i = 0; i < cp; i++) mem_w8(cpu, dst + (uint32_t)i, (uint8_t)mem_r16(cpu, src + (uint32_t)i * 2u));
        stdcall_ret(cpu, (uint32_t)cp, 8); return 1;
    }
    if (strcmp(n, "InitializeCriticalSection") == 0 ||
        strcmp(n, "EnterCriticalSection") == 0 ||
        strcmp(n, "DeleteCriticalSection") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "LeaveCriticalSection") == 0) {
        stdcall_ret(cpu, 0, 1);
        if (st->current_thread < 0 && (st->api_call_count & 31u) == 0) {
            pump_worker_threads(st, cpu);
        }
        return 1;
    }
    if (strcmp(n, "TlsAlloc") == 0) {
        stdcall_ret(cpu, st->tls_next < 64 ? st->tls_next++ : 0xFFFFFFFFu, 0); return 1;
    }
    if (strcmp(n, "TlsGetValue") == 0) {
        uint32_t idx = arg(cpu, 0); stdcall_ret(cpu, idx < 64 ? st->tls_values[idx] : 0, 1); return 1;
    }
    if (strcmp(n, "TlsSetValue") == 0) {
        uint32_t idx = arg(cpu, 0), val = arg(cpu, 1);
        if (idx < 64) st->tls_values[idx] = val;
        stdcall_ret(cpu, 1, 2); return 1;
    }
    if (strcmp(n, "TlsFree") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "GetCurrentThreadId") == 0) { stdcall_ret(cpu, 1001, 0); return 1; }
    if (strcmp(n, "GetCurrentProcessId") == 0) { stdcall_ret(cpu, 1000, 0); return 1; }
    if (strcmp(n, "GetCurrentProcess") == 0) { stdcall_ret(cpu, 0xFFFFFFFFu, 0); return 1; }
    if (strcmp(n, "GetCurrentThread") == 0) { stdcall_ret(cpu, 0xFFFFFFFEu, 0); return 1; }
    if (strcmp(n, "GetProcessAffinityMask") == 0) {
        uint32_t pm = arg(cpu, 1), sm = arg(cpu, 2);
        if (pm) mem_w32(cpu, pm, 1);
        if (sm) mem_w32(cpu, sm, 1);
        stdcall_ret(cpu, 1, 3); return 1;
    }
    if (strcmp(n, "lstrlenA") == 0) {
        uint32_t s = arg(cpu, 0);
        uint32_t len = (s && mem_in_bounds(cpu, s, 1)) ? (uint32_t)strlen((const char *)(cpu->mem + s)) : 0u;
        stdcall_ret(cpu, len, 1); return 1;
    }
    if (strcmp(n, "lstrcpyA") == 0) {
        uint32_t d = arg(cpu, 0), s = arg(cpu, 1);
        if (d && s) strcpy((char *)(cpu->mem + d), (const char *)(cpu->mem + s));
        stdcall_ret(cpu, d, 2); return 1;
    }
    if (strcmp(n, "lstrcatA") == 0) {
        uint32_t d = arg(cpu, 0), s = arg(cpu, 1);
        if (d && s) strcat((char *)(cpu->mem + d), (const char *)(cpu->mem + s));
        stdcall_ret(cpu, d, 2); return 1;
    }
    if (strcmp(n, "lstrcmpA") == 0) {
        uint32_t a = arg(cpu, 0), b = arg(cpu, 1);
        int r = (a && b) ? strcmp((const char *)(cpu->mem + a), (const char *)(cpu->mem + b)) : 0;
        stdcall_ret(cpu, (uint32_t)r, 2); return 1;
    }
    if (strcmp(n, "lstrcmpiA") == 0) {
        uint32_t a = arg(cpu, 0), b = arg(cpu, 1);
        int r = (a && b) ? strcasecmp((const char *)(cpu->mem + a), (const char *)(cpu->mem + b)) : 0;
        stdcall_ret(cpu, (uint32_t)r, 2); return 1;
    }
    if (strcmp(n, "wsprintfA") == 0) {
        /* cdecl: caller pops args */
        uint32_t out = arg(cpu, 0), fmt = arg(cpu, 1);
        uint32_t len = 0;
        if (out && fmt && mem_in_bounds(cpu, out, 1) && mem_in_bounds(cpu, fmt, 1)) {
            const char *f = (const char *)(cpu->mem + fmt);
            char *dst = (char *)(cpu->mem + out);
            size_t di = 0;
            int ai = 2;
            for (size_t fi = 0; f[fi] && di < 511; fi++) {
                if (f[fi] == '%' && f[fi + 1]) {
                    fi++;
                    if (f[fi] == '%') { dst[di++] = '%'; }
                    else if (f[fi] == 's') {
                        uint32_t sp = arg(cpu, ai++);
                        const char *s = (sp && mem_in_bounds(cpu, sp, 1)) ? (const char *)(cpu->mem + sp) : "";
                        while (*s && di < 511) dst[di++] = *s++;
                    } else if (f[fi] == 'd' || f[fi] == 'i') {
                        di += (size_t)snprintf(dst + di, 512 - di, "%d", (int32_t)arg(cpu, ai++));
                    } else if (f[fi] == 'u') {
                        di += (size_t)snprintf(dst + di, 512 - di, "%u", arg(cpu, ai++));
                    } else if (f[fi] == 'x' || f[fi] == 'X') {
                        di += (size_t)snprintf(dst + di, 512 - di, f[fi] == 'x' ? "%x" : "%X", arg(cpu, ai++));
                    } else if (f[fi] == 'c') {
                        dst[di++] = (char)(arg(cpu, ai++) & 0xFFu);
                    }
                } else {
                    dst[di++] = f[fi];
                }
            }
            dst[di] = 0;
            len = (uint32_t)di;
        }
        stdcall_ret(cpu, len, 0); return 1;
    }
    if (strcmp(n, "GetLastError") == 0) { stdcall_ret(cpu, st->last_error, 0); return 1; }
    if (strcmp(n, "SetLastError") == 0) { st->last_error = arg(cpu, 0); stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "QueryPerformanceFrequency") == 0) {
        uint32_t p = arg(cpu, 0); if (p) mem_w64(cpu, p, 1000000000ull);
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "QueryPerformanceCounter") == 0) {
        if (st->current_thread < 0 && (st->api_call_count & 63u) == 0) pump_worker_threads(st, cpu);
        uint32_t p = arg(cpu, 0); if (p) mem_w64(cpu, p, now_ns());
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "GetTickCount") == 0) {
        if (st->current_thread < 0 && (st->api_call_count & 63u) == 0) pump_worker_threads(st, cpu);
        stdcall_ret(cpu, (uint32_t)(now_ns() / 1000000ull), 0); return 1;
    }
    if (strcmp(n, "GetSystemTimeAsFileTime") == 0) {
        uint32_t p = arg(cpu, 0); if (p) mem_w64(cpu, p, 134000000000000000ull);
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "GetLocalTime") == 0 || strcmp(n, "GetSystemTime") == 0) {
        uint32_t p = arg(cpu, 0);
        if (p && mem_in_bounds(cpu, p, 16)) {
            memset(cpu->mem + p, 0, 16);
            mem_w16(cpu, p + 0, 2026); mem_w16(cpu, p + 2, 12); mem_w16(cpu, p + 6, 28);
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "SetUnhandledExceptionFilter") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "LoadLibraryA") == 0) {
        uint32_t lpName = arg(cpu, 0);
        const char *dll = lpName ? (const char *)(cpu->mem + lpName) : "";
        if (st->log_calls) printf("  -> LoadLibraryA(\"%s\")\n", dll);
        if (strcasecmp(dll, "d3d9.dll") == 0) stdcall_ret(cpu, 0x71000001u, 1);
        else if (strcasecmp(dll, "dsound.dll") == 0) stdcall_ret(cpu, 0x72000001u, 1);
        else if (strstr(dll, "QuickTime") || strstr(dll, "quicktime") || strstr(dll, "qtml") ||
                 strcasecmp(dll, "WMVCore.dll") == 0 || strcasecmp(dll, "wmvcore.dll") == 0) stdcall_ret(cpu, 0u, 1);
        else stdcall_ret(cpu, 0x70000001u, 1);
        return 1;
    }
    if (strcmp(n, "GetProcAddress") == 0) {
        uint32_t hMod = arg(cpu, 0);
        uint32_t lpName = arg(cpu, 1);
        const char *fn = (lpName > 0xFFFFu) ? (const char *)(cpu->mem + lpName) : "ordinal";
        char ord_buf[64];
        if (lpName <= 0xFFFFu) {
            if (hMod == 0x72000001u && lpName == 11u) fn = "DirectSoundCreate8";
            else if (hMod == 0x72000001u && lpName == 1u) fn = "DirectSoundCreate";
            else { snprintf(ord_buf, sizeof(ord_buf), "ordinal:%u", lpName); fn = ord_buf; }
        }
        if (st->log_calls) printf("  -> GetProcAddress(\"%s\")\n", fn);
        const ImportThunk *stub = pe_find_export_stub(st->pe, "dyn.dll", fn);
        stdcall_ret(cpu, stub ? stub->thunk_va : 0, 2); return 1;
    }
    if (strcmp(n, "GetStringTypeA") == 0 || strcmp(n, "GetStringTypeW") == 0) { stdcall_ret(cpu, 1, 5); return 1; }
    if (strcmp(n, "LCMapStringA") == 0 || strcmp(n, "LCMapStringW") == 0) { stdcall_ret(cpu, 0, 6); return 1; }
    if (strcmp(n, "IsBadReadPtr") == 0 || strcmp(n, "IsBadWritePtr") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
    if (strcmp(n, "SetHandleCount") == 0) { stdcall_ret(cpu, arg(cpu, 0), 1); return 1; }
    if (strcmp(n, "GetProcessHeap") == 0) { stdcall_ret(cpu, 0x00010000u, 0); return 1; }
    if (strcmp(n, "SetStdHandle") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetTimeZoneInformation") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "GetLocaleInfoA") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "GetUserDefaultLCID") == 0 || strcmp(n, "GetSystemDefaultLCID") == 0) { stdcall_ret(cpu, 0x0409u, 0); return 1; }
    if (strcmp(n, "GetUserDefaultLangID") == 0 || strcmp(n, "GetSystemDefaultLangID") == 0) { stdcall_ret(cpu, 0x0409u, 0); return 1; }
    if (strcmp(n, "FindWindowA") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
    if (strcmp(n, "SetForegroundWindow") == 0 || strcmp(n, "IsWindow") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "GetWindowLongA") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
    if (strcmp(n, "SetWindowLongA") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
    if (strcmp(n, "GetDC") == 0) { stdcall_ret(cpu, 0x00010010u, 1); return 1; }
    if (strcmp(n, "ReleaseDC") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetCursorPos") == 0) { uint32_t p = arg(cpu, 0); if (p) { mem_w32(cpu, p, 640); mem_w32(cpu, p + 4, 360); } stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "SetCursorPos") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetKeyboardLayout") == 0) { stdcall_ret(cpu, 0x04090409u, 1); return 1; }
    if (strcmp(n, "GetKeyboardLayoutNameA") == 0) { uint32_t p = arg(cpu, 0); if (p) strcpy((char *)(cpu->mem + p), "00000409"); stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "GetKeyState") == 0 || strcmp(n, "GetAsyncKeyState") == 0) {
        uint32_t vk = arg(cpu, 0) & 0xFFu;
        stdcall_ret(cpu, st->vk_keys[vk] ? 0x8000u : 0u, 1); return 1;
    }
    if (strcmp(n, "GetKeyboardState") == 0) {
        uint32_t p = arg(cpu, 0);
        if (p && mem_in_bounds(cpu, p, 256)) memcpy(cpu->mem + p, st->vk_keys, 256);
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "ClipCursor") == 0 || strcmp(n, "SetCapture") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "ReleaseCapture") == 0) { stdcall_ret(cpu, 1, 0); return 1; }
    if (strcmp(n, "ClientToScreen") == 0 || strcmp(n, "ScreenToClient") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetWindowThreadProcessId") == 0) { uint32_t p = arg(cpu, 1); if (p) mem_w32(cpu, p, 1000); stdcall_ret(cpu, 1001, 2); return 1; }
    if (strcmp(n, "GetWindowPlacement") == 0) {
        uint32_t p = arg(cpu, 1);
        if (p && mem_in_bounds(cpu, p, 44)) {
            memset(cpu->mem + p, 0, 44);
            mem_w32(cpu, p + 0, 44u);
            mem_w32(cpu, p + 8, 1u); /* SW_SHOWNORMAL */
            mem_w32(cpu, p + 36, 800u);
            mem_w32(cpu, p + 40, 600u);
        }
        stdcall_ret(cpu, 1, 2); return 1;
    }
    if (strcmp(n, "GetStockObject") == 0) { stdcall_ret(cpu, 0x00010020u, 1); return 1; }
    if (strcmp(n, "CoCreateInstance") == 0) {
        uint32_t rclsid = arg(cpu, 0), ppv = arg(cpu, 4);
        uint32_t clsid0 = (rclsid && mem_in_bounds(cpu, rclsid, 4)) ? mem_r32(cpu, rclsid) : 0;
        if (clsid0 == 0x3901CC3Fu || clsid0 == 0x47D4D946u) {
            if (ppv) mem_w32(cpu, ppv, create_dsound8_obj(st, cpu));
            stdcall_ret(cpu, 0 /* S_OK */, 5); return 1;
        }
        stdcall_ret(cpu, 0x80040154u /* REGDB_E_CLASSNOTREG */, 5); return 1;
    }
    if (strcmp(n, "GetLocaleInfoW") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "GetSystemMetrics") == 0) { uint32_t idx = arg(cpu, 0); stdcall_ret(cpu, idx == 0 ? 800 : idx == 1 ? 600 : 0, 1); return 1; }
    if (strcmp(n, "OpenFile") == 0) { stdcall_ret(cpu, 0xFFFFFFFFu, 3); return 1; }
    if (strcmp(n, "GetShortPathNameA") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
    if (strcmp(n, "GetPrivateProfileStringA") == 0) { stdcall_ret(cpu, 0, 6); return 1; }
    if (strcmp(n, "GetPrivateProfileIntA") == 0) { stdcall_ret(cpu, arg(cpu, 2), 4); return 1; }
    if (strcmp(n, "WritePrivateProfileStringA") == 0) { stdcall_ret(cpu, 1, 4); return 1; }
    if (strcmp(n, "EnumDisplayDevicesA") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "GetMonitorInfoA") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
    if (strcmp(n, "MonitorFromWindow") == 0) { stdcall_ret(cpu, 0x00010001u, 2); return 1; }
    if (strcmp(n, "SetWindowTextA") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "InvalidateRect") == 0) { stdcall_ret(cpu, 1, 3); return 1; }
    if (strcmp(n, "GetParent") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "IsIconic") == 0 || strcmp(n, "IsZoomed") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "PostQuitMessage") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "SendMessageA") == 0 || strcmp(n, "PostMessageA") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "MapVirtualKeyA") == 0) { stdcall_ret(cpu, arg(cpu, 0), 2); return 1; }
    if (strcmp(n, "ToAscii") == 0) { stdcall_ret(cpu, 0, 5); return 1; }
    if (strcmp(n, "LoadStringA") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "SetEnvironmentVariableA") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetEnvironmentVariableA") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
    if (strcmp(n, "FreeLibrary") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "CompareStringA") == 0 || strcmp(n, "CompareStringW") == 0) { stdcall_ret(cpu, 2 /* CSTR_EQUAL */, 6); return 1; }
    if (strcmp(n, "IsDBCSLeadByte") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "CharUpperA") == 0 || strcmp(n, "CharLowerA") == 0) { stdcall_ret(cpu, arg(cpu, 0), 1); return 1; }
    if (strcmp(n, "GetTimeFormatA") == 0 || strcmp(n, "GetDateFormatA") == 0) { stdcall_ret(cpu, 0, 6); return 1; }
    if (strcmp(n, "GetFullPathNameA") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "GetModuleHandleW") == 0) { stdcall_ret(cpu, arg(cpu, 0) == 0 ? st->pe->image_base : 0, 1); return 1; }
    if (strcmp(n, "GetFileAttributesW") == 0) { st->last_error = 2; stdcall_ret(cpu, 0xFFFFFFFFu, 1); return 1; }
    if (strcmp(n, "GetStdHandle") == 0) { stdcall_ret(cpu, 0xFFFFFFFFu, 1); return 1; }
    if (strcmp(n, "IsProcessorFeaturePresent") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "FlushInstructionCache") == 0) { stdcall_ret(cpu, 1, 3); return 1; }
    if (strcmp(n, "OutputDebugStringA") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "Sleep") == 0) {
        stdcall_ret(cpu, 0, 1);
        if (st->current_thread >= 0) {
            cpu->halted = 1; /* yield worker thread back to caller */
        }
        return 1;
    }
    if (strcmp(n, "CreateMutexA") == 0) { stdcall_ret(cpu, 0x00020001u, 3); return 1; }
    if (strcmp(n, "ReleaseMutex") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "ReleaseSemaphore") == 0) {
        uint32_t h = arg(cpu, 0);
        int32_t rel_cnt = (int32_t)arg(cpu, 1);
        uint32_t prev = arg(cpu, 2);
        int sidx = (int)(h - 0x00020100u);
        if (sidx >= 0 && sidx < MAX_SEMS && st->sems[sidx].used) {
            if (prev) mem_w32(cpu, prev, (uint32_t)st->sems[sidx].count);
            st->sems[sidx].count += (rel_cnt > 0 ? rel_cnt : 1);
            if (st->sems[sidx].max_count > 0 && st->sems[sidx].count > st->sems[sidx].max_count) {
                st->sems[sidx].count = st->sems[sidx].max_count;
            }
            if (st->current_thread < 0) pump_worker_threads(st, cpu);
        } else {
            if (prev) mem_w32(cpu, prev, 0);
        }
        stdcall_ret(cpu, 1, 3); return 1;
    }
    if (strcmp(n, "SetThreadPriority") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "CreateEventA") == 0) { stdcall_ret(cpu, 0x00020002u, 4); return 1; }
    if (strcmp(n, "SetEvent") == 0 || strcmp(n, "ResetEvent") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "WaitForSingleObject") == 0) {
        uint32_t h = arg(cpu, 0);
        int sidx = (int)(h - 0x00020100u);
        if (sidx >= 0 && sidx < MAX_SEMS && st->sems[sidx].used) {
            if (st->sems[sidx].count > 0) {
                st->sems[sidx].count--;
                stdcall_ret(cpu, 0, 2); return 1;
            }
            if (st->current_thread >= 0 && st->current_thread < MAX_THREADS) {
                ThreadSlot *th = &st->threads[st->current_thread];
                th->waiting = 1;
                th->waiting_sem = h;
                cpu->halted = 2; /* yield cooperatively without advancing past wait */
                return 0;
            }
            pump_worker_threads(st, cpu);
            if (st->sems[sidx].count > 0) st->sems[sidx].count--;
        }
        stdcall_ret(cpu, 0, 2); return 1;
    }
    if (strcmp(n, "WaitForMultipleObjects") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "GetCurrentDirectoryA") == 0) {
        uint32_t max = arg(cpu, 0), buf = arg(cpu, 1);
        char cwd[320];
        if (st->cwd[0]) {
            snprintf(cwd, sizeof(cwd), "C:\\GTA San Andreas\\%s", st->cwd);
            for (char *c = cwd; *c; c++) if (*c == '/') *c = '\\';
        } else {
            snprintf(cwd, sizeof(cwd), "C:\\GTA San Andreas");
        }
        uint32_t len = (uint32_t)strlen(cwd);
        if (buf && max > len) { memcpy(cpu->mem + buf, cwd, len + 1); stdcall_ret(cpu, len, 2); }
        else stdcall_ret(cpu, len + 1, 2);
        return 1;
    }
    if (strcmp(n, "SetCurrentDirectoryA") == 0) {
        uint32_t lp = arg(cpu, 0);
        const char *wp = lp ? (const char *)(cpu->mem + lp) : "";
        if (wp[0]) {
            /* Strip fake C:\GTA San Andreas prefix if game passes back GetCurrentDirectoryA result */
            const char *rel = wp;
            if (strncasecmp(rel, "C:\\GTA San Andreas", 18) == 0) {
                rel += 18;
                if (*rel == '\\' || *rel == '/') rel++;
                st->cwd[0] = 0;
            }
            char next_cwd[256];
            join_rel_path(next_cwd, sizeof(next_cwd), st->cwd, rel);
            snprintf(st->cwd, sizeof(st->cwd), "%s", next_cwd);
        }
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "CreateDirectoryA") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetDriveTypeA") == 0) { stdcall_ret(cpu, 3 /* DRIVE_FIXED */, 1); return 1; }
    if (strcmp(n, "GetLogicalDriveStringsA") == 0) {
        uint32_t max = arg(cpu, 0), buf = arg(cpu, 1);
        const char drv[5] = { 'C', ':', '\\', '\0', '\0' };
        if (buf && max >= 5 && mem_in_bounds(cpu, buf, 5)) memcpy(cpu->mem + buf, drv, 5);
        stdcall_ret(cpu, 4u, 2); return 1;
    }
    if (strcmp(n, "GetDiskFreeSpaceA") == 0) {
        uint32_t spc = arg(cpu, 1), bps = arg(cpu, 2), nfc = arg(cpu, 3), tnc = arg(cpu, 4);
        if (spc) mem_w32(cpu, spc, 8);
        if (bps) mem_w32(cpu, bps, 512);
        if (nfc) mem_w32(cpu, nfc, 1000000);
        if (tnc) mem_w32(cpu, tnc, 2000000);
        stdcall_ret(cpu, 1, 5); return 1;
    }
    if (strcmp(n, "GetVolumeInformationA") == 0) { stdcall_ret(cpu, 1, 8); return 1; }
    if (strcmp(n, "GetSystemInfo") == 0) {
        uint32_t p = arg(cpu, 0);
        if (p && mem_in_bounds(cpu, p, 36)) {
            memset(cpu->mem + p, 0, 36);
            mem_w32(cpu, p + 4, 4096);  /* dwPageSize */
            mem_w32(cpu, p + 20, 1);    /* dwNumberOfProcessors */
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "GetWindowsDirectoryA") == 0 || strcmp(n, "GetSystemDirectoryA") == 0 || strcmp(n, "GetTempPathA") == 0) {
        uint32_t buf = arg(cpu, 0), sz = arg(cpu, 1);
        if (strcmp(n, "GetTempPathA") == 0) { buf = arg(cpu, 1); sz = arg(cpu, 0); }
        const char *d = "C:\\Windows";
        uint32_t len = (uint32_t)strlen(d);
        if (buf && sz > len) { memcpy(cpu->mem + buf, d, len + 1); }
        stdcall_ret(cpu, len, 2); return 1;
    }
    if (strcmp(n, "GetFileAttributesA") == 0) {
        uint32_t lp = arg(cpu, 0);
        const char *wp = lp ? (const char *)(cpu->mem + lp) : "";
        char hp[512];
        if (resolve_host_path(st, wp, hp, sizeof(hp))) {
            FILE *f = fopen(hp, "rb");
            if (f) { fclose(f); stdcall_ret(cpu, 0x20u, 1); return 1; }
        }
#ifdef __EMSCRIPTEN__
        {
            char rel[256];
            join_rel_path(rel, sizeof(rel), st->cwd, wp);
            int sid = gtasa_js_stream_open(rel);
            if (sid >= 0) {
                gtasa_js_stream_close(sid);
                stdcall_ret(cpu, 0x20u, 1); return 1;
            }
        }
#endif
        st->last_error = 2; /* ERROR_FILE_NOT_FOUND */
        stdcall_ret(cpu, 0xFFFFFFFFu, 1); return 1;
    }
    if (strcmp(n, "CreateFileA") == 0) {
        uint32_t lp = arg(cpu, 0);
        const char *wp = lp ? (const char *)(cpu->mem + lp) : "";
        char hp[512];
        if (st->log_calls) printf("  -> CreateFileA(\"%s\")\n", wp);
        if (resolve_host_path(st, wp, hp, sizeof(hp))) {
            FILE *f = fopen(hp, "rb");
            if (f) {
                for (int i = 0; i < MAX_OPEN_FILES; i++) {
                    if (!st->files[i].used) {
                        st->files[i].used = 1;
                        st->files[i].fp = f;
                        st->files[i].stream_id = -1;
                        st->files[i].stream_pos = 0;
                        snprintf(st->files[i].path, sizeof(st->files[i].path), "%s", hp);
                        stdcall_ret(cpu, 0x1000u + (uint32_t)i, 7);
                        return 1;
                    }
                }
                fclose(f);
            }
        }
#ifdef __EMSCRIPTEN__
        {
            char rel[256];
            join_rel_path(rel, sizeof(rel), st->cwd, wp);
            int sid = gtasa_js_stream_open(rel);
            if (sid >= 0) {
                for (int i = 0; i < MAX_OPEN_FILES; i++) {
                    if (!st->files[i].used) {
                        st->files[i].used = 1;
                        st->files[i].fp = NULL;
                        st->files[i].stream_id = sid;
                        st->files[i].stream_pos = 0;
                        snprintf(st->files[i].path, sizeof(st->files[i].path), "%s", rel);
                        stdcall_ret(cpu, 0x1000u + (uint32_t)i, 7);
                        return 1;
                    }
                }
                gtasa_js_stream_close(sid);
            }
        }
#endif
        st->last_error = 2;
        stdcall_ret(cpu, 0xFFFFFFFFu, 7); return 1;
    }
    if (strcmp(n, "ReadFile") == 0) {
        uint32_t h = arg(cpu, 0), buf = arg(cpu, 1), toRead = arg(cpu, 2), lpRead = arg(cpu, 3), lpOv = arg(cpu, 4);
        int idx = (int)(h - 0x1000u);
        if (idx < 0 || idx >= MAX_OPEN_FILES || !st->files[idx].used) {
            if (lpRead) mem_w32(cpu, lpRead, 0);
            st->last_error = 6; /* ERROR_INVALID_HANDLE */
            stdcall_ret(cpu, 0, 5); return 1;
        }
        uint32_t got = 0;
        if (st->files[idx].stream_id >= 0) {
#ifdef __EMSCRIPTEN__
            int64_t off = st->files[idx].stream_pos;
            if (lpOv && mem_in_bounds(cpu, lpOv, 20)) {
                uint64_t off_lo = mem_r32(cpu, lpOv + 8);
                uint64_t off_hi = mem_r32(cpu, lpOv + 12);
                off = (int64_t)((off_hi << 32) | off_lo);
            }
            if (off >= 0 && mem_in_bounds(cpu, buf, toRead)) {
                int r = gtasa_js_stream_pread(
                    st->files[idx].stream_id,
                    (uint32_t)((uint64_t)off & 0xFFFFFFFFu),
                    (uint32_t)((uint64_t)off >> 32),
                    (uint32_t)(uintptr_t)(cpu->mem + buf), toRead);
                if (r > 0) got = (uint32_t)r;
                st->files[idx].stream_pos = off + (int64_t)got;
            }
#endif
        } else {
            FILE *fp = (FILE *)st->files[idx].fp;
            if (lpOv && mem_in_bounds(cpu, lpOv, 20)) {
                uint64_t off_lo = mem_r32(cpu, lpOv + 8);
                uint64_t off_hi = mem_r32(cpu, lpOv + 12);
                int64_t offset = (int64_t)((off_hi << 32) | off_lo);
                fseeko(fp, (off_t)offset, SEEK_SET);
            }
            if (mem_in_bounds(cpu, buf, toRead)) {
                got = (uint32_t)fread(cpu->mem + buf, 1, toRead, fp);
            }
        }
        if (lpOv && mem_in_bounds(cpu, lpOv, 20)) {
            mem_w32(cpu, lpOv + 0, 0u); /* Internal = STATUS_SUCCESS */
            mem_w32(cpu, lpOv + 4, got); /* InternalHigh = bytes transferred */
        }
        if (lpRead) mem_w32(cpu, lpRead, got);
        stdcall_ret(cpu, 1, 5); return 1;
    }
    if (strcmp(n, "WriteFile") == 0) {
        uint32_t toWrite = arg(cpu, 2), lpW = arg(cpu, 3);
        if (lpW) mem_w32(cpu, lpW, toWrite);
        stdcall_ret(cpu, 1, 5); return 1;
    }
    if (strcmp(n, "SetFilePointer") == 0) {
        uint32_t h = arg(cpu, 0);
        uint32_t dist_lo = arg(cpu, 1);
        uint32_t lpHigh = arg(cpu, 2);
        uint32_t method = arg(cpu, 3);
        int idx = (int)(h - 0x1000u);
        if (idx >= 0 && idx < MAX_OPEN_FILES && st->files[idx].used) {
            int64_t dist = (lpHigh && mem_in_bounds(cpu, lpHigh, 4))
                ? (int64_t)(((uint64_t)mem_r32(cpu, lpHigh) << 32) | (uint64_t)dist_lo)
                : (int64_t)(int32_t)dist_lo;
            int64_t pos = 0;
            if (st->files[idx].stream_id >= 0) {
#ifdef __EMSCRIPTEN__
                int64_t sz = (int64_t)gtasa_js_stream_size(st->files[idx].stream_id);
                if (method == 1) pos = st->files[idx].stream_pos + dist;
                else if (method == 2) pos = sz + dist;
                else pos = dist;
                if (pos < 0) pos = 0;
                st->files[idx].stream_pos = pos;
#endif
            } else {
                int whence = (method == 1) ? SEEK_CUR : (method == 2) ? SEEK_END : SEEK_SET;
                fseeko((FILE *)st->files[idx].fp, (off_t)dist, whence);
                pos = (int64_t)ftello((FILE *)st->files[idx].fp);
            }
            if (lpHigh && mem_in_bounds(cpu, lpHigh, 4)) {
                mem_w32(cpu, lpHigh, (uint32_t)((uint64_t)pos >> 32));
            }
            stdcall_ret(cpu, (uint32_t)(pos & 0xFFFFFFFFll), 4);
            return 1;
        }
        stdcall_ret(cpu, 0xFFFFFFFFu, 4); return 1;
    }
    if (strcmp(n, "GetFileSize") == 0) {
        uint32_t h = arg(cpu, 0), lpHigh = arg(cpu, 1);
        int idx = (int)(h - 0x1000u);
        if (idx >= 0 && idx < MAX_OPEN_FILES && st->files[idx].used) {
            int64_t sz = 0;
            if (st->files[idx].stream_id >= 0) {
#ifdef __EMSCRIPTEN__
                sz = (int64_t)gtasa_js_stream_size(st->files[idx].stream_id);
#endif
            } else {
                FILE *fp = (FILE *)st->files[idx].fp;
                off_t cur = ftello(fp);
                fseeko(fp, 0, SEEK_END);
                sz = (int64_t)ftello(fp);
                fseeko(fp, cur, SEEK_SET);
            }
            if (lpHigh && mem_in_bounds(cpu, lpHigh, 4)) {
                mem_w32(cpu, lpHigh, (uint32_t)((uint64_t)sz >> 32));
            }
            stdcall_ret(cpu, (uint32_t)(sz & 0xFFFFFFFFll), 2); return 1;
        }
        stdcall_ret(cpu, 0xFFFFFFFFu, 2); return 1;
    }
    if (strcmp(n, "CloseHandle") == 0) {
        uint32_t h = arg(cpu, 0);
        int idx = (int)(h - 0x1000u);
        if (idx >= 0 && idx < MAX_OPEN_FILES && st->files[idx].used) {
            if (st->files[idx].stream_id >= 0) {
#ifdef __EMSCRIPTEN__
                gtasa_js_stream_close(st->files[idx].stream_id);
#endif
            } else if (st->files[idx].fp) {
                fclose((FILE *)st->files[idx].fp);
            }
            st->files[idx].used = 0; st->files[idx].fp = NULL; st->files[idx].stream_id = -1; st->files[idx].stream_pos = 0;
        }
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "GetOverlappedResult") == 0) {
        uint32_t lpOv = arg(cpu, 1), lpBytes = arg(cpu, 2);
        uint32_t got = (lpOv && mem_in_bounds(cpu, lpOv, 8)) ? mem_r32(cpu, lpOv + 4) : 0u;
        if (lpBytes) mem_w32(cpu, lpBytes, got);
        stdcall_ret(cpu, 1, 4); return 1;
    }
    if (strcmp(n, "SetErrorMode") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "GetLogicalDrives") == 0) { stdcall_ret(cpu, 0x04u /* C: */, 0); return 1; }
    if (strcmp(n, "CreateSemaphoreA") == 0) {
        int32_t init_cnt = (int32_t)arg(cpu, 1);
        int32_t max_cnt = (int32_t)arg(cpu, 2);
        for (int i = 0; i < MAX_SEMS; i++) {
            if (!st->sems[i].used) {
                st->sems[i].used = 1;
                st->sems[i].count = init_cnt;
                st->sems[i].max_count = max_cnt;
                stdcall_ret(cpu, 0x00020100u + (uint32_t)i, 4);
                return 1;
            }
        }
        stdcall_ret(cpu, 0x00020003u, 4); return 1;
    }
    if (strcmp(n, "SetThreadPriority") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetThreadPriority") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "SetPriorityClass") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "GetPriorityClass") == 0) { stdcall_ret(cpu, 0x20u, 1); return 1; }
    if (strcmp(n, "GetExitCodeThread") == 0) { uint32_t p = arg(cpu, 1); if (p) mem_w32(cpu, p, 0); stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "VirtualProtect") == 0) { uint32_t p = arg(cpu, 3); if (p) mem_w32(cpu, p, 0x40); stdcall_ret(cpu, 1, 4); return 1; }
    if (strcmp(n, "FlushFileBuffers") == 0 || strcmp(n, "SetEndOfFile") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "InterlockedCompareExchange") == 0) {
        uint32_t p = arg(cpu, 0), ex = arg(cpu, 1), cmp = arg(cpu, 2);
        uint32_t old = mem_r32(cpu, p);
        if (old == cmp) mem_w32(cpu, p, ex);
        stdcall_ret(cpu, old, 3); return 1;
    }
    if (strcmp(n, "SetThreadAffinityMask") == 0) { stdcall_ret(cpu, 1, 2); return 1; }
    if (strcmp(n, "ResumeThread") == 0) {
        uint32_t h = arg(cpu, 0);
        int tidx = (int)(h - 0x00020200u);
        if (tidx >= 0 && tidx < MAX_THREADS && st->threads[tidx].used) {
            st->threads[tidx].started = 1;
            if (st->current_thread < 0) pump_worker_threads(st, cpu);
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "CreateThread") == 0) {
        uint32_t start_va = arg(cpu, 2);
        uint32_t param = arg(cpu, 3);
        uint32_t flags = arg(cpu, 4);
        uint32_t lpTid = arg(cpu, 5);
        for (int i = 0; i < MAX_THREADS; i++) {
            if (!st->threads[i].used) {
                ThreadSlot *th = &st->threads[i];
                memset(th, 0, sizeof(*th));
                th->used = 1;
                th->started = (flags & 4u /* CREATE_SUSPENDED */) ? 0 : 1;
                th->stack_size = 65536u;
                th->stack_va = guest_alloc_block(cpu, th->stack_size);
                th->ctx = *cpu;
                memset(th->ctx.r, 0, sizeof(th->ctx.r));
                th->ctx.r[REG_ESP] = th->stack_va + th->stack_size - 16u;
                th->ctx.eip = start_va;
                th->ctx.halted = 0;
                mem_w32(cpu, th->ctx.r[REG_ESP], 0u); /* return sentinel */
                mem_w32(cpu, th->ctx.r[REG_ESP] + 4u, param);
                if (lpTid) mem_w32(cpu, lpTid, 1002u + (uint32_t)i);
                if (th->started && st->current_thread < 0) pump_worker_threads(st, cpu);
                stdcall_ret(cpu, 0x00020200u + (uint32_t)i, 6);
                return 1;
            }
        }
        if (lpTid) mem_w32(cpu, lpTid, 1002);
        stdcall_ret(cpu, 0x00020004u, 6); return 1;
    }
    if (strcmp(n, "FindFirstFileA") == 0) { st->last_error = 2; stdcall_ret(cpu, 0xFFFFFFFFu, 2); return 1; }
    if (strcmp(n, "FindNextFileA") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
    if (strcmp(n, "FindClose") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "InterlockedIncrement") == 0) {
        uint32_t p = arg(cpu, 0); uint32_t v = mem_r32(cpu, p) + 1u; mem_w32(cpu, p, v);
        stdcall_ret(cpu, v, 1); return 1;
    }
    if (strcmp(n, "InterlockedDecrement") == 0) {
        uint32_t p = arg(cpu, 0); uint32_t v = mem_r32(cpu, p) - 1u; mem_w32(cpu, p, v);
        stdcall_ret(cpu, v, 1); return 1;
    }
    if (strcmp(n, "InterlockedExchange") == 0) {
        uint32_t p = arg(cpu, 0), nv = arg(cpu, 1); uint32_t old = mem_r32(cpu, p); mem_w32(cpu, p, nv);
        stdcall_ret(cpu, old, 2); return 1;
    }
    if (strcmp(n, "GetSystemMetrics") == 0) {
        uint32_t idx = arg(cpu, 0);
        uint32_t v = (idx == 0) ? 800 : (idx == 1) ? 600 : 0;
        stdcall_ret(cpu, v, 1); return 1;
    }
    if (strcmp(n, "RegisterClassA") == 0) {
        uint32_t wc = arg(cpu, 0);
        if (wc && mem_in_bounds(cpu, wc, 8)) st->wndproc_va = mem_r32(cpu, wc + 4);
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "RegisterClassExA") == 0) {
        uint32_t wc = arg(cpu, 0);
        if (wc && mem_in_bounds(cpu, wc, 12)) st->wndproc_va = mem_r32(cpu, wc + 8);
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(n, "CreateWindowExA") == 0) { stdcall_ret(cpu, st->hwnd_main, 12); return 1; }
    if (strcmp(n, "ShowWindow") == 0) {
        enqueue_win_msg(st, 0x001Cu /* WM_ACTIVATEAPP */, 1u, 0u);
        enqueue_win_msg(st, 0x0006u /* WM_ACTIVATE */, 1u, 0u);
        enqueue_win_msg(st, 0x0007u /* WM_SETFOCUS */, 0u, 0u);
        stdcall_ret(cpu, 1, 2); return 1;
    }
    if (strcmp(n, "UpdateWindow") == 0 || strcmp(n, "DestroyWindow") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "GetDesktopWindow") == 0 || strcmp(n, "GetForegroundWindow") == 0 || strcmp(n, "GetActiveWindow") == 0) {
        stdcall_ret(cpu, st->hwnd_main, 0); return 1;
    }
    if (strcmp(n, "GetClientRect") == 0 || strcmp(n, "GetWindowRect") == 0) {
        uint32_t p = arg(cpu, 1);
        if (p && mem_in_bounds(cpu, p, 16)) { mem_w32(cpu, p, 0); mem_w32(cpu, p + 4, 0); mem_w32(cpu, p + 8, 800); mem_w32(cpu, p + 12, 600); }
        stdcall_ret(cpu, 1, 2); return 1;
    }
    if (strcmp(n, "AdjustWindowRect") == 0) { stdcall_ret(cpu, 1, 3); return 1; }
    if (strcmp(n, "SetWindowPos") == 0) { stdcall_ret(cpu, 1, 7); return 1; }
    if (strcmp(n, "MoveWindow") == 0) { stdcall_ret(cpu, 1, 6); return 1; }
    if (strcmp(n, "PeekMessageA") == 0) {
        uint32_t lpMsg = arg(cpu, 0);
        uint32_t wRemove = arg(cpu, 4);
        if (st->msg_head != st->msg_tail) {
            WinMsg *m = &st->msg_q[st->msg_head];
            if (lpMsg && mem_in_bounds(cpu, lpMsg, 28)) {
                memset(cpu->mem + lpMsg, 0, 28);
                mem_w32(cpu, lpMsg + 0, st->hwnd_main);
                mem_w32(cpu, lpMsg + 4, m->msg);
                mem_w32(cpu, lpMsg + 8, m->wparam);
                mem_w32(cpu, lpMsg + 12, m->lparam);
            }
            if (wRemove & 1u /* PM_REMOVE */) {
                st->msg_head = (st->msg_head + 1) % MAX_WIN_MSGS;
            }
            stdcall_ret(cpu, 1, 5); return 1;
        }
        stdcall_ret(cpu, 0, 5); return 1;
    }
    if (strcmp(n, "TranslateMessage") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "DispatchMessageA") == 0) {
        uint32_t lpMsg = arg(cpu, 0);
        if (st->wndproc_va && lpMsg && mem_in_bounds(cpu, lpMsg, 16)) {
            uint32_t hwnd = mem_r32(cpu, lpMsg + 0);
            uint32_t msg = mem_r32(cpu, lpMsg + 4);
            uint32_t wparam = mem_r32(cpu, lpMsg + 8);
            uint32_t lparam = mem_r32(cpu, lpMsg + 12);
            /* Tail-call WndProc(hwnd, msg, wparam, lparam) using caller's return address */
            uint32_t ret_addr = mem_r32(cpu, cpu->r[REG_ESP]);
            cpu->r[REG_ESP] += 8u; /* pop ret_addr + lpMsg */
            cpu->r[REG_ESP] -= 20u;
            mem_w32(cpu, cpu->r[REG_ESP] + 0, ret_addr);
            mem_w32(cpu, cpu->r[REG_ESP] + 4, hwnd);
            mem_w32(cpu, cpu->r[REG_ESP] + 8, msg);
            mem_w32(cpu, cpu->r[REG_ESP] + 12, wparam);
            mem_w32(cpu, cpu->r[REG_ESP] + 16, lparam);
            cpu->eip = st->wndproc_va;
            return 1;
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(n, "DefWindowProcA") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
    if (strcmp(n, "LoadIconA") == 0 || strcmp(n, "LoadCursorA") == 0) { stdcall_ret(cpu, 0x00010001u, 2); return 1; }
    if (strcmp(n, "SetCursor") == 0 || strcmp(n, "ShowCursor") == 0 || strcmp(n, "SetFocus") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
    if (strcmp(n, "SystemParametersInfoA") == 0) { stdcall_ret(cpu, 1, 4); return 1; }
    if (strcmp(n, "EnumDisplaySettingsA") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
    if (strcmp(n, "ChangeDisplaySettingsA") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
    if (strcmp(n, "MessageBoxA") == 0) {
        uint32_t txt = arg(cpu, 1), cap = arg(cpu, 2);
        printf("[MessageBoxA] %s: %s\n", cap ? (const char *)(cpu->mem + cap) : "", txt ? (const char *)(cpu->mem + txt) : "");
        stdcall_ret(cpu, 1 /* IDOK */, 4); return 1;
    }
    if (strcmp(n, "RegOpenKeyExA") == 0) { stdcall_ret(cpu, 2 /* ERROR_FILE_NOT_FOUND */, 5); return 1; }
    if (strcmp(n, "RegCloseKey") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "RegQueryValueExA") == 0) { stdcall_ret(cpu, 2, 6); return 1; }
    if (strcmp(n, "timeGetTime") == 0) {
        if (st->current_thread < 0 && (st->api_call_count & 63u) == 0) pump_worker_threads(st, cpu);
        stdcall_ret(cpu, (uint32_t)(now_ns() / 1000000ull), 0); return 1;
    }
    if (strcmp(n, "timeBeginPeriod") == 0 || strcmp(n, "timeEndPeriod") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "timeGetDevCaps") == 0) {
        uint32_t p = arg(cpu, 0), cb = arg(cpu, 1);
        if (p && cb >= 8 && mem_in_bounds(cpu, p, 8)) {
            mem_w32(cpu, p + 0, 1u);
            mem_w32(cpu, p + 4, 1000000u);
        }
        stdcall_ret(cpu, 0 /* TIMERR_NOERROR */, 2); return 1;
    }
    /* vorbisfile.dll (cdecl: caller cleans stack, so nargs=0) */
    if (strcmp(n, "ov_open_callbacks") == 0) {
        uint32_t vf = arg(cpu, 1);
        if (vf && mem_in_bounds(cpu, vf, 4)) mem_w32(cpu, vf, 0u);
        stdcall_ret(cpu, 0, 0); return 1;
    }
    if (strcmp(n, "ov_clear") == 0) {
        stdcall_ret(cpu, 0, 0); return 1;
    }
    if (strcmp(n, "ov_info") == 0) {
        if (!st->vorbis_info_va) {
            st->vorbis_info_va = guest_alloc_block(cpu, 32);
            if (st->vorbis_info_va && mem_in_bounds(cpu, st->vorbis_info_va, 32)) {
                mem_w32(cpu, st->vorbis_info_va + 0, 0u);       /* version */
                mem_w32(cpu, st->vorbis_info_va + 4, 2u);       /* channels */
                mem_w32(cpu, st->vorbis_info_va + 8, 44100u);   /* rate */
                mem_w32(cpu, st->vorbis_info_va + 12, 128000u); /* bitrate_upper */
                mem_w32(cpu, st->vorbis_info_va + 16, 128000u); /* bitrate_nominal */
                mem_w32(cpu, st->vorbis_info_va + 20, 128000u); /* bitrate_lower */
                mem_w32(cpu, st->vorbis_info_va + 24, 0u);      /* bitrate_window */
                mem_w32(cpu, st->vorbis_info_va + 28, 0u);      /* codec_setup */
            }
        }
        stdcall_ret(cpu, st->vorbis_info_va, 0); return 1;
    }
    if (strcmp(n, "ov_time_total") == 0) {
        win32_fpu_push(cpu, 30.0);
        stdcall_ret(cpu, 0, 0); return 1;
    }
    if (strcmp(n, "ov_time_tell") == 0) {
        uint32_t vf = arg(cpu, 0);
        uint32_t pos = (vf && mem_in_bounds(cpu, vf, 4)) ? mem_r32(cpu, vf) : 0u;
        win32_fpu_push(cpu, (double)pos / 176400.0);
        stdcall_ret(cpu, 0, 0); return 1;
    }
    if (strcmp(n, "ov_time_seek") == 0) {
        uint32_t vf = arg(cpu, 0);
        uint64_t bits = (uint64_t)arg(cpu, 1) | ((uint64_t)arg(cpu, 2) << 32);
        double sec = 0.0;
        memcpy(&sec, &bits, 8);
        if (sec < 0.0) sec = 0.0;
        if (sec > 30.0) sec = 30.0;
        if (vf && mem_in_bounds(cpu, vf, 4)) mem_w32(cpu, vf, (uint32_t)(sec * 176400.0));
        stdcall_ret(cpu, 0, 0); return 1;
    }
    if (strcmp(n, "ov_read") == 0) {
        uint32_t vf = arg(cpu, 0), buf = arg(cpu, 1), len = arg(cpu, 2), bs = arg(cpu, 6);
        uint32_t pos = (vf && mem_in_bounds(cpu, vf, 4)) ? mem_r32(cpu, vf) : 0u;
        const uint32_t total = 5292000u; /* 30s * 44100 * 2ch * 2B */
        uint32_t avail = (pos < total) ? (total - pos) : 0u;
        uint32_t cnt = (len < avail) ? len : avail;
        if (cnt > 0u && buf && mem_in_bounds(cpu, buf, cnt)) memset(cpu->mem + buf, 0, cnt);
        if (bs && mem_in_bounds(cpu, bs, 4)) mem_w32(cpu, bs, 0u);
        if (vf && mem_in_bounds(cpu, vf, 4)) mem_w32(cpu, vf, pos + cnt);
        stdcall_ret(cpu, cnt, 0); return 1;
    }
    if (strcmp(n, "CoInitialize") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(n, "CoUninitialize") == 0) { stdcall_ret(cpu, 0, 0); return 1; }
    if (strcmp(n, "GetDeviceCaps") == 0) { stdcall_ret(cpu, 32, 2); return 1; }
    if (strcmp(n, "ExitProcess") == 0) {
        cpu->halted = 1;
        cpu->exit_code = (int)arg(cpu, 0);
        snprintf(cpu->halt_reason, sizeof(cpu->halt_reason), "ExitProcess(%d)", cpu->exit_code);
        return 0;
    }

    st->unimplemented_count++;
    cpu->halted = 1;
    snprintf(cpu->halt_reason, sizeof(cpu->halt_reason),
             "unimplemented Win32 API: %s!%s (ret=0x%08x)", t->dll, n, ret_va);
    return 0;
}
