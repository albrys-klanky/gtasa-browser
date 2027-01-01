#include "d3d9_shim.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static uint32_t arg(const CPU *cpu, int idx) {
    return mem_r32(cpu, cpu->r[REG_ESP] + 4u + (uint32_t)idx * 4u);
}

static void stdcall_ret(CPU *cpu, uint32_t ret_val, int nargs) {
    uint32_t ret_addr = mem_r32(cpu, cpu->r[REG_ESP]);
    cpu->r[REG_ESP] += 4u + (uint32_t)nargs * 4u;
    cpu->r[REG_EAX] = ret_val;
    cpu->eip = ret_addr;
}

static uint32_t d3d_alloc(CPU *cpu, uint32_t bytes) {
    uint32_t aligned = (bytes + 15u) & ~15u;
    if (aligned == 0) aligned = 16u;
    if (cpu->heap_ptr + aligned > 0x0E000000u) return 0;
    uint32_t p = cpu->heap_ptr;
    cpu->heap_ptr += aligned;
    memset(cpu->mem + p, 0, aligned);
    return p;
}

static uint32_t s_d3d_obj_ptr = 0x0E800000u;
static uint32_t s_d3d_tex_ptr = 0x0F000000u;

static uint32_t d3d_alloc_obj(CPU *cpu, uint32_t bytes) {
    uint32_t aligned = (bytes + 15u) & ~15u;
    if (aligned == 0) aligned = 16u;
    if (s_d3d_obj_ptr + aligned > 0x0EF00000u) return 0;
    uint32_t p = s_d3d_obj_ptr;
    s_d3d_obj_ptr += aligned;
    memset(cpu->mem + p, 0, aligned);
    return p;
}

static uint32_t d3d_alloc_tex_ring(CPU *cpu, uint32_t bytes) {
    uint32_t aligned = (bytes + 255u) & ~255u;
    if (aligned == 0) aligned = 256u;
    if (aligned > (0x0FE00000u - 0x0F000000u)) return d3d_alloc(cpu, bytes);
    if (s_d3d_tex_ptr + aligned > 0x0FE00000u) {
        s_d3d_tex_ptr = 0x0F000000u; /* wrap ring buffer */
    }
    uint32_t p = s_d3d_tex_ptr;
    s_d3d_tex_ptr += aligned;
    memset(cpu->mem + p, 0, aligned);
    return p;
}

static uint32_t reg_vtable_method(LoadedPE *pe, const char *dll, const char *name) {
    const ImportThunk *t = pe_find_export_stub(pe, dll, name);
    return t ? t->thunk_va : 0;
}

static void fill_d3d9_caps(CPU *cpu, uint32_t p) {
    if (!p || !mem_in_bounds(cpu, p, 304)) return;
    memset(cpu->mem + p, 0, 304);
    mem_w32(cpu, p + 0x00u, 1u);          /* D3DDEVTYPE_HAL */
    mem_w32(cpu, p + 56u,   0x0001FFFFu); /* TextureCaps */
    mem_w32(cpu, p + 60u,   0x00000707u); /* TextureFilterCaps */
    mem_w32(cpu, p + 72u,   0x0000003Fu); /* TextureAddressCaps */
    mem_w32(cpu, p + 84u,   2048u);       /* MaxTextureWidth (0x54) */
    mem_w32(cpu, p + 88u,   2048u);       /* MaxTextureHeight (0x58) */
    mem_w32(cpu, p + 92u,   2048u);       /* MaxVolumeExtent (0x5C) */
    mem_w32(cpu, p + 144u,  0x03FFFFFFu); /* TextureOpCaps (0x90) */
    mem_w32(cpu, p + 148u,  8u);
    mem_w32(cpu, p + 152u,  8u);
    mem_w32(cpu, p + 160u,  8u);          /* MaxActiveLights (0xA0) */
    mem_w32(cpu, p + 168u,  8u);
    mem_w32(cpu, p + 184u,  0xFFFFu);     /* MaxPrimitiveCount */
    mem_w32(cpu, p + 188u,  0xFFFFu);     /* MaxVertexIndex */
    mem_w32(cpu, p + 192u,  16u);         /* MaxStreams (0xC0) */
    mem_w32(cpu, p + 196u,  256u);        /* MaxStreamStride (0xC4) */
}

static void cmd_write(D3D9State *d3d, uint32_t opcode, const void *payload, uint32_t payload_bytes) {
    if (d3d->cmd_len + 8u + payload_bytes > D3D9_CMD_BUF_CAP) return;
    memcpy(d3d->cmd_buf + d3d->cmd_len, &opcode, 4);
    memcpy(d3d->cmd_buf + d3d->cmd_len + 4, &payload_bytes, 4);
    if (payload && payload_bytes) {
        memcpy(d3d->cmd_buf + d3d->cmd_len + 8, payload, payload_bytes);
    }
    d3d->cmd_len += 8u + payload_bytes;
}

void d3d9_clear_cmd_buf(D3D9State *d3d) { d3d->cmd_len = 0; }

void d3d9_init(D3D9State *d3d, CPU *cpu, LoadedPE *pe) {
    (void)cpu; (void)pe;
    memset(d3d, 0, sizeof(*d3d));
    d3d->next_tex_id = 10;
    s_d3d_obj_ptr = 0x0E800000u;
    s_d3d_tex_ptr = 0x0F000000u;
}

static D3D9Res *find_res(D3D9Res *arr, uint32_t obj_va) {
    for (int i = 0; i < MAX_D3D9_RES; i++) {
        if (arr[i].used && arr[i].obj_va == obj_va) return &arr[i];
    }
    return NULL;
}

static D3D9Res *alloc_res(D3D9Res *arr) {
    for (int i = 0; i < MAX_D3D9_RES; i++) {
        if (!arr[i].used) { arr[i].used = 1; return &arr[i]; }
    }
    return NULL;
}

static void mat4_identity(float m[16]) {
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat4_rot_xy(float m[16], float ax, float ay) {
    float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay);
    mat4_identity(m);
    m[0] = cy;   m[1] = sx * sy;  m[2] = -cx * sy;
    m[5] = cx;   m[6] = sx;
    m[8] = sy;   m[9] = -sx * cy; m[10] = cx * cy;
}

static void mat4_perspective_lh(float m[16], float fovy, float aspect, float zn, float zf) {
    float y = 1.0f / tanf(fovy * 0.5f), x = y / aspect;
    memset(m, 0, 16 * sizeof(float));
    m[0] = x; m[5] = y; m[10] = zf / (zf - zn); m[11] = 1.0f; m[14] = (-zn * zf) / (zf - zn);
}

static void mat4_translation(float m[16], float tx, float ty, float tz) {
    mat4_identity(m);
    m[12] = tx; m[13] = ty; m[14] = tz;
}

void d3d9_emit_demo_frame(D3D9State *d3d, float angle) {
    d3d9_clear_cmd_buf(d3d);
    struct { uint32_t flags, argb; float z; uint32_t stencil; } clr = { 3u, 0xFF0F1622u, 1.0f, 0u };
    cmd_write(d3d, D3D9_CMD_CLEAR, &clr, sizeof(clr));
    struct { uint32_t x, y, w, h; float minZ, maxZ; } vp = { 0, 0, 960, 540, 0.0f, 1.0f };
    cmd_write(d3d, D3D9_CMD_SET_VIEWPORT, &vp, sizeof(vp));
    uint32_t rs[2];
    rs[0] = 7u; rs[1] = 1u; cmd_write(d3d, D3D9_CMD_SET_RENDER_STATE, rs, 8);
    rs[0] = 22u; rs[1] = 3u; cmd_write(d3d, D3D9_CMD_SET_RENDER_STATE, rs, 8);
    rs[0] = 27u; rs[1] = 1u; cmd_write(d3d, D3D9_CMD_SET_RENDER_STATE, rs, 8); /* ALPHABLENDENABLE */

    if (!d3d->tex_uploaded) {
        d3d->tex_uploaded = 1;
        uint8_t tex_pkt[16 + 8];
        uint32_t tex_id = 1, tw = 4, th = 4, fmt = 1;
        memcpy(tex_pkt + 0, &tex_id, 4); memcpy(tex_pkt + 4, &tw, 4);
        memcpy(tex_pkt + 8, &th, 4); memcpy(tex_pkt + 12, &fmt, 4);
        uint16_t c0 = 0xFCA0u, c1 = 0x1D59u; uint32_t bits = 0x55AA55AAu;
        memcpy(tex_pkt + 16, &c0, 2); memcpy(tex_pkt + 18, &c1, 2); memcpy(tex_pkt + 20, &bits, 4);
        cmd_write(d3d, D3D9_CMD_CREATE_TEXTURE, tex_pkt, sizeof(tex_pkt));
    }
    uint32_t st_tex[2] = { 0u, 1u };
    cmd_write(d3d, D3D9_CMD_SET_TEXTURE, st_tex, 8);

    struct { uint32_t state; float m[16]; } tr;
    tr.state = 256u; mat4_rot_xy(tr.m, angle * 0.7f, angle); cmd_write(d3d, D3D9_CMD_SET_TRANSFORM, &tr, sizeof(tr));
    tr.state = 2u;   mat4_translation(tr.m, 0.0f, 0.0f, 3.6f); cmd_write(d3d, D3D9_CMD_SET_TRANSFORM, &tr, sizeof(tr));
    tr.state = 3u;   mat4_perspective_lh(tr.m, 0.9f, 960.0f / 540.0f, 0.1f, 100.0f); cmd_write(d3d, D3D9_CMD_SET_TRANSFORM, &tr, sizeof(tr));

    typedef struct { float x, y, z, r, g, b, a, u, v; } Vert;
    static const Vert verts[8] = {
        {-0.9f,-0.9f,-0.9f, 1.0f,0.65f,0.25f,1.0f, 0.0f,1.0f},
        { 0.9f,-0.9f,-0.9f, 0.25f,0.85f,1.0f,1.0f, 1.0f,1.0f},
        { 0.9f, 0.9f,-0.9f, 0.45f,1.0f,0.65f,1.0f, 1.0f,0.0f},
        {-0.9f, 0.9f,-0.9f, 1.0f,0.45f,0.55f,1.0f, 0.0f,0.0f},
        {-0.9f,-0.9f, 0.9f, 0.35f,0.65f,1.0f,1.0f, 1.0f,1.0f},
        { 0.9f,-0.9f, 0.9f, 1.0f,0.85f,0.35f,1.0f, 0.0f,1.0f},
        { 0.9f, 0.9f, 0.9f, 0.85f,0.55f,1.0f,1.0f, 0.0f,0.0f},
        {-0.9f, 0.9f, 0.9f, 0.35f,1.0f,0.85f,1.0f, 1.0f,0.0f},
    };
    static const uint16_t indices[36] = {
        0,2,1, 0,3,2,  4,5,6, 4,6,7,
        0,1,5, 0,5,4,  2,3,7, 2,7,6,
        0,4,7, 0,7,3,  1,2,6, 1,6,5
    };
    uint8_t draw_pkt[20 + sizeof(verts) + sizeof(indices)];
    uint32_t prim = 4u, nv = 8u, ni = 36u, stride = (uint32_t)sizeof(Vert), fvf = 0x102u; /* XYZ|TEX1 */
    memcpy(draw_pkt + 0, &prim, 4); memcpy(draw_pkt + 4, &nv, 4);
    memcpy(draw_pkt + 8, &ni, 4);   memcpy(draw_pkt + 12, &stride, 4);
    memcpy(draw_pkt + 16, &fvf, 4);
    memcpy(draw_pkt + 20, verts, sizeof(verts));
    memcpy(draw_pkt + 20 + sizeof(verts), indices, sizeof(indices));
    cmd_write(d3d, D3D9_CMD_DRAW_INDEXED_UP, draw_pkt, sizeof(draw_pkt));

    d3d->present_count++; d3d->draw_count++;
    uint32_t frame = d3d->present_count;
    cmd_write(d3d, D3D9_CMD_PRESENT, &frame, 4);
}

static void build_res_vtables(D3D9State *d3d, CPU *cpu, LoadedPE *pe) {
    if (d3d->vb_vtbl_va) return;
    uint32_t stub = reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Stub");
    d3d->vb_vtbl_va = d3d_alloc_obj(cpu, 16 * 4);
    d3d->ib_vtbl_va = d3d_alloc_obj(cpu, 16 * 4);
    d3d->tex_vtbl_va = d3d_alloc_obj(cpu, 24 * 4);
    d3d->surf_vtbl_va = d3d_alloc_obj(cpu, 20 * 4);
    for (int i = 0; i < 16; i++) {
        mem_w32(cpu, d3d->vb_vtbl_va + (uint32_t)i * 4u, stub);
        mem_w32(cpu, d3d->ib_vtbl_va + (uint32_t)i * 4u, stub);
    }
    for (int i = 0; i < 24; i++) mem_w32(cpu, d3d->tex_vtbl_va + (uint32_t)i * 4u, stub);
    for (int i = 0; i < 20; i++) mem_w32(cpu, d3d->surf_vtbl_va + (uint32_t)i * 4u, stub);
    mem_w32(cpu, d3d->vb_vtbl_va + 2 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Release"));
    mem_w32(cpu, d3d->vb_vtbl_va + 11 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DVB9::Lock"));
    mem_w32(cpu, d3d->vb_vtbl_va + 12 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Unlock"));
    mem_w32(cpu, d3d->ib_vtbl_va + 2 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Release"));
    mem_w32(cpu, d3d->ib_vtbl_va + 11 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DIB9::Lock"));
    mem_w32(cpu, d3d->ib_vtbl_va + 12 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Unlock"));
    mem_w32(cpu, d3d->tex_vtbl_va + 2 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Release"));
    mem_w32(cpu, d3d->tex_vtbl_va + 13 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DTex9::GetLevelCount"));
    mem_w32(cpu, d3d->tex_vtbl_va + 17 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DTex9::GetLevelDesc"));
    mem_w32(cpu, d3d->tex_vtbl_va + 18 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DTex9::GetSurfaceLevel"));
    mem_w32(cpu, d3d->tex_vtbl_va + 19 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DTex9::LockRect"));
    mem_w32(cpu, d3d->tex_vtbl_va + 20 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DTex9::UnlockRect"));
    mem_w32(cpu, d3d->surf_vtbl_va + 1 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Release"));
    mem_w32(cpu, d3d->surf_vtbl_va + 2 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Release"));
    mem_w32(cpu, d3d->surf_vtbl_va + 12 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DSurf9::GetDesc"));
    mem_w32(cpu, d3d->surf_vtbl_va + 13 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DSurf9::LockRect"));
    mem_w32(cpu, d3d->surf_vtbl_va + 14 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DSurf9::UnlockRect"));
    d3d->decl_vtbl_va = d3d_alloc_obj(cpu, 8 * 4);
    for (int i = 0; i < 8; i++) mem_w32(cpu, d3d->decl_vtbl_va + (uint32_t)i * 4u, stub);
    mem_w32(cpu, d3d->decl_vtbl_va + 1 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Release"));
    mem_w32(cpu, d3d->decl_vtbl_va + 2 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DRes::Release"));
    mem_w32(cpu, d3d->decl_vtbl_va + 3 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDecl9::GetDevice"));
    mem_w32(cpu, d3d->decl_vtbl_va + 4 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDecl9::GetDeclaration"));
}

static void build_d3d9_object(D3D9State *d3d, CPU *cpu, LoadedPE *pe) {
    if (d3d->d3d9_obj_va) return;
    build_res_vtables(d3d, cpu, pe);
    d3d->d3d9_vtbl_va = d3d_alloc_obj(cpu, 20 * 4);
    d3d->d3d9_obj_va = d3d_alloc_obj(cpu, 16);
    mem_w32(cpu, d3d->d3d9_obj_va, d3d->d3d9_vtbl_va);
    const char *methods[17] = {
        "IDirect3D9::QueryInterface", "IDirect3D9::AddRef", "IDirect3D9::Release",
        "IDirect3D9::RegisterSoftwareDevice", "IDirect3D9::GetAdapterCount",
        "IDirect3D9::GetAdapterIdentifier", "IDirect3D9::GetAdapterModeCount",
        "IDirect3D9::EnumAdapterModes", "IDirect3D9::GetAdapterDisplayMode",
        "IDirect3D9::CheckDeviceType", "IDirect3D9::CheckDeviceFormat",
        "IDirect3D9::CheckDeviceMultiSampleType", "IDirect3D9::CheckDepthStencilMatch",
        "IDirect3D9::CheckDeviceFormatConversion", "IDirect3D9::GetDeviceCaps",
        "IDirect3D9::GetAdapterMonitor", "IDirect3D9::CreateDevice",
    };
    for (int i = 0; i < 17; i++) {
        mem_w32(cpu, d3d->d3d9_vtbl_va + (uint32_t)i * 4u, reg_vtable_method(pe, "d3d9.com", methods[i]));
    }
}

static void build_device_object(D3D9State *d3d, CPU *cpu, LoadedPE *pe) {
    if (d3d->dev_obj_va) return;
    build_res_vtables(d3d, cpu, pe);
    d3d->dev_vtbl_va = d3d_alloc_obj(cpu, 128 * 4);
    d3d->dev_obj_va = d3d_alloc_obj(cpu, 16);
    mem_w32(cpu, d3d->dev_obj_va, d3d->dev_vtbl_va);
    static const uint8_t dev_nargs[119] = {
        3,1,1,1,1,1,2,2,3,2, /* 0..9 */
        4,4,2,3,3,1,2,5,5,3, /* 10..19 */
        2,4,3,9,10,8,7,7,9,9, /* 20..29 */
        5,3,3,3,6,4,7,3,3,2, /* 30..39 */
        2,1,1,7,3,3,3,2,2,2, /* 40..49 */
        2,3,3,3,3,3,3,3,3,3, /* 50..59 */
        1,2,2,2,3,3,4,4,4,4, /* 60..69 */
        2,3,3,2,2,2,2,2,1,2, /* 70..79 */
        1,4,7,5,9,7,3,2,2,2, /* 80..89 */
        2,3,2,2,4,4,4,4,4,4, /* 90..99 */
        5,5,3,3,2,2,3,2,2,4, /* 100..109 */
        4,4,4,4,4,4,4,2,3    /* 110..118 */
    };
    uint32_t stub_n[11] = {0};
    for (int k = 1; k <= 10; k++) {
        char sname[32];
        snprintf(sname, sizeof(sname), "IDirect3DDevice9::Stub%d", k);
        stub_n[k] = reg_vtable_method(pe, "d3d9.com", sname);
    }
    uint32_t generic = stub_n[1];
    for (int i = 0; i < 128; i++) {
        uint8_t na = (i < 119) ? dev_nargs[i] : 1u;
        mem_w32(cpu, d3d->dev_vtbl_va + (uint32_t)i * 4u, (na >= 1 && na <= 10) ? stub_n[na] : generic);
    }
    mem_w32(cpu, d3d->dev_vtbl_va + 1 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::AddRef"));
    mem_w32(cpu, d3d->dev_vtbl_va + 2 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::Release"));
    mem_w32(cpu, d3d->dev_vtbl_va + 3 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::TestCooperativeLevel"));
    mem_w32(cpu, d3d->dev_vtbl_va + 4 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetAvailableTextureMem"));
    mem_w32(cpu, d3d->dev_vtbl_va + 5 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::EvictManagedResources"));
    mem_w32(cpu, d3d->dev_vtbl_va + 7 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetDeviceCaps"));
    mem_w32(cpu, d3d->dev_vtbl_va + 14 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetSwapChain"));
    mem_w32(cpu, d3d->dev_vtbl_va + 16 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::Reset"));
    mem_w32(cpu, d3d->dev_vtbl_va + 17 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::Present"));
    mem_w32(cpu, d3d->dev_vtbl_va + 18 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetBackBuffer"));
    mem_w32(cpu, d3d->dev_vtbl_va + 12 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::ShowCursor"));
    mem_w32(cpu, d3d->dev_vtbl_va + 23 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateTexture"));
    mem_w32(cpu, d3d->dev_vtbl_va + 26 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateVertexBuffer"));
    mem_w32(cpu, d3d->dev_vtbl_va + 27 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateIndexBuffer"));
    mem_w32(cpu, d3d->dev_vtbl_va + 28 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateRenderTarget"));
    mem_w32(cpu, d3d->dev_vtbl_va + 29 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateDepthStencilSurface"));
    mem_w32(cpu, d3d->dev_vtbl_va + 30 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::UpdateSurface"));
    mem_w32(cpu, d3d->dev_vtbl_va + 31 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::UpdateTexture"));
    mem_w32(cpu, d3d->dev_vtbl_va + 32 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetRenderTargetData"));
    mem_w32(cpu, d3d->dev_vtbl_va + 33 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetFrontBufferData"));
    mem_w32(cpu, d3d->dev_vtbl_va + 34 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::StretchRect"));
    mem_w32(cpu, d3d->dev_vtbl_va + 35 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::ColorFill"));
    mem_w32(cpu, d3d->dev_vtbl_va + 37 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetRenderTarget"));
    mem_w32(cpu, d3d->dev_vtbl_va + 38 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetRenderTarget"));
    mem_w32(cpu, d3d->dev_vtbl_va + 39 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetDepthStencilSurface"));
    mem_w32(cpu, d3d->dev_vtbl_va + 40 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::GetDepthStencilSurface"));
    mem_w32(cpu, d3d->dev_vtbl_va + 41 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::BeginScene"));
    mem_w32(cpu, d3d->dev_vtbl_va + 42 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::EndScene"));
    mem_w32(cpu, d3d->dev_vtbl_va + 43 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::Clear"));
    mem_w32(cpu, d3d->dev_vtbl_va + 44 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetTransform"));
    mem_w32(cpu, d3d->dev_vtbl_va + 47 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetViewport"));
    mem_w32(cpu, d3d->dev_vtbl_va + 49 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetMaterial"));
    mem_w32(cpu, d3d->dev_vtbl_va + 51 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetLight"));
    mem_w32(cpu, d3d->dev_vtbl_va + 53 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::LightEnable"));
    mem_w32(cpu, d3d->dev_vtbl_va + 57 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetRenderState"));
    mem_w32(cpu, d3d->dev_vtbl_va + 59 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateStateBlock"));
    mem_w32(cpu, d3d->dev_vtbl_va + 65 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetTexture"));
    mem_w32(cpu, d3d->dev_vtbl_va + 67 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetTextureStageState"));
    mem_w32(cpu, d3d->dev_vtbl_va + 69 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetSamplerState"));
    mem_w32(cpu, d3d->dev_vtbl_va + 81 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::DrawPrimitive"));
    mem_w32(cpu, d3d->dev_vtbl_va + 82 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::DrawIndexedPrimitive"));
    mem_w32(cpu, d3d->dev_vtbl_va + 83 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::DrawPrimitiveUP"));
    mem_w32(cpu, d3d->dev_vtbl_va + 84 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::DrawIndexedPrimitiveUP"));
    mem_w32(cpu, d3d->dev_vtbl_va + 86 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateVertexDeclaration"));
    mem_w32(cpu, d3d->dev_vtbl_va + 87 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetVertexDeclaration"));
    mem_w32(cpu, d3d->dev_vtbl_va + 89 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetFVF"));
    mem_w32(cpu, d3d->dev_vtbl_va + 91 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateVertexShader"));
    mem_w32(cpu, d3d->dev_vtbl_va + 92 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetVertexShader"));
    mem_w32(cpu, d3d->dev_vtbl_va + 100 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetStreamSource"));
    mem_w32(cpu, d3d->dev_vtbl_va + 104 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetIndices"));
    mem_w32(cpu, d3d->dev_vtbl_va + 106 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreatePixelShader"));
    mem_w32(cpu, d3d->dev_vtbl_va + 107 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetPixelShader"));
    mem_w32(cpu, d3d->dev_vtbl_va + 75 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::SetScissorRect"));
    mem_w32(cpu, d3d->dev_vtbl_va + 118 * 4u, reg_vtable_method(pe, "d3d9.com", "IDirect3DDevice9::CreateQuery"));
}

int d3d9_handle_thunk(D3D9State *d3d, CPU *cpu, const char *dll, const char *name, int log_calls) {
    (void)dll;
    if (strcmp(name, "Direct3DCreate9") == 0) {
        d3d->created = 1; d3d->call_count++;
        if (log_calls) printf("[D3D9] Direct3DCreate9(SDK=%u)\n", arg(cpu, 0));
        stdcall_ret(cpu, d3d->d3d9_obj_va, 1); return 1;
    }
    if (strcmp(name, "IDirect3DRes::Release") == 0) {
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strcmp(name, "IDirect3DRes::Unlock") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(name, "IDirect3DRes::Stub") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
    if (strcmp(name, "IDirect3DDecl9::GetDevice") == 0) {
        uint32_t pp = arg(cpu, 1);
        if (pp && mem_in_bounds(cpu, pp, 4)) mem_w32(cpu, pp, d3d->dev_obj_va);
        stdcall_ret(cpu, 0, 2); return 1;
    }
    if (strcmp(name, "IDirect3DDecl9::GetDeclaration") == 0) {
        uint32_t decl = arg(cpu, 0), pDecl = arg(cpu, 1), pNum = arg(cpu, 2);
        uint32_t num = 0u;
        if (decl && mem_in_bounds(cpu, decl + 24, 4)) num = mem_r32(cpu, decl + 24);
        if (pNum && mem_in_bounds(cpu, pNum, 4)) mem_w32(cpu, pNum, num);
        if (pDecl && num > 0u && num <= 32u && mem_in_bounds(cpu, decl + 32, num * 8u) && mem_in_bounds(cpu, pDecl, num * 8u)) {
            memcpy(cpu->mem + pDecl, cpu->mem + decl + 32, num * 8u);
        }
        stdcall_ret(cpu, 0, 3); return 1;
    }
    if (strcmp(name, "IDirect3DVB9::Lock") == 0) {
        D3D9Res *r = find_res(d3d->vbs, arg(cpu, 0));
        uint32_t off = arg(cpu, 1), pp = arg(cpu, 3);
        if (r && pp) mem_w32(cpu, pp, r->data_va + off);
        stdcall_ret(cpu, 0, 5); return 1;
    }
    if (strcmp(name, "IDirect3DIB9::Lock") == 0) {
        D3D9Res *r = find_res(d3d->ibs, arg(cpu, 0));
        uint32_t off = arg(cpu, 1), pp = arg(cpu, 3);
        if (r && pp) mem_w32(cpu, pp, r->data_va + off);
        stdcall_ret(cpu, 0, 5); return 1;
    }
    if (strcmp(name, "IDirect3DTex9::GetLevelCount") == 0) {
        stdcall_ret(cpu, 1, 1); return 1;
    }
    if (strcmp(name, "IDirect3DTex9::GetLevelDesc") == 0) {
        D3D9Res *r = find_res(d3d->texs, arg(cpu, 0));
        uint32_t pDesc = arg(cpu, 2);
        if (pDesc && mem_in_bounds(cpu, pDesc, 32)) {
            memset(cpu->mem + pDesc, 0, 32);
            mem_w32(cpu, pDesc + 0, r && r->d3d_format ? r->d3d_format : 21u); /* Format */
            mem_w32(cpu, pDesc + 4, 3u); /* D3DRTYPE_TEXTURE */
            mem_w32(cpu, pDesc + 8, 0u); /* Usage */
            mem_w32(cpu, pDesc + 12, 1u); /* D3DPOOL_MANAGED */
            mem_w32(cpu, pDesc + 24, r ? r->width : 0u);
            mem_w32(cpu, pDesc + 28, r ? r->height : 0u);
        }
        stdcall_ret(cpu, 0, 3); return 1;
    }
    if (strcmp(name, "IDirect3DTex9::GetSurfaceLevel") == 0) {
        D3D9Res *r = find_res(d3d->texs, arg(cpu, 0));
        uint32_t ppSurf = arg(cpu, 2);
        if (ppSurf) {
            uint32_t surf_obj = d3d_alloc_obj(cpu, 16);
            mem_w32(cpu, surf_obj, d3d->surf_vtbl_va);
            mem_w32(cpu, surf_obj + 4, r ? r->obj_va : 0);
            mem_w32(cpu, ppSurf, surf_obj);
        }
        stdcall_ret(cpu, 0, 3); return 1;
    }
    if (strcmp(name, "IDirect3DSurf9::GetDesc") == 0) {
        uint32_t surf_obj = arg(cpu, 0);
        uint32_t parent_tex = surf_obj ? mem_r32(cpu, surf_obj + 4) : 0;
        D3D9Res *r = parent_tex ? find_res(d3d->texs, parent_tex) : NULL;
        uint32_t pDesc = arg(cpu, 1);
        if (pDesc && mem_in_bounds(cpu, pDesc, 32)) {
            memset(cpu->mem + pDesc, 0, 32);
            mem_w32(cpu, pDesc + 0, r && r->d3d_format ? r->d3d_format : 21u); /* Format */
            mem_w32(cpu, pDesc + 4, 1u); /* D3DRTYPE_SURFACE */
            mem_w32(cpu, pDesc + 8, 0u); /* Usage */
            mem_w32(cpu, pDesc + 12, 1u); /* D3DPOOL_MANAGED */
            mem_w32(cpu, pDesc + 24, r ? r->width : 800u);
            mem_w32(cpu, pDesc + 28, r ? r->height : 600u);
        }
        stdcall_ret(cpu, 0, 2); return 1;
    }
    if (strcmp(name, "IDirect3DSurf9::LockRect") == 0) {
        uint32_t surf_obj = arg(cpu, 0);
        uint32_t parent_tex = surf_obj ? mem_r32(cpu, surf_obj + 4) : 0;
        D3D9Res *r = parent_tex ? find_res(d3d->texs, parent_tex) : NULL;
        uint32_t pLocked = arg(cpu, 1);
        if (pLocked && mem_in_bounds(cpu, pLocked, 8)) {
            if (r) {
                uint32_t bpp = (r->d3d_format == 23u || r->d3d_format == 25u || r->d3d_format == 26u) ? 2u : 4u;
                uint32_t pitch = (r->format >= 1 && r->format <= 3)
                    ? ((r->width + 3u) / 4u) * (r->format == 1 ? 8u : 16u)
                    : (r->width * bpp);
                mem_w32(cpu, pLocked + 0, pitch);
                mem_w32(cpu, pLocked + 4, r->data_va);
            } else {
                uint32_t tmp = d3d_alloc(cpu, 256 * 256 * 4);
                mem_w32(cpu, pLocked + 0, 256 * 4);
                mem_w32(cpu, pLocked + 4, tmp);
            }
        }
        stdcall_ret(cpu, 0, 4); return 1;
    }
    if (strcmp(name, "IDirect3DSurf9::UnlockRect") == 0 || strcmp(name, "IDirect3DTex9::UnlockRect") == 0) {
        int is_surf = (strcmp(name, "IDirect3DSurf9::UnlockRect") == 0);
        uint32_t obj = arg(cpu, 0);
        uint32_t tex_va = is_surf ? (obj ? mem_r32(cpu, obj + 4) : 0) : obj;
        D3D9Res *r = tex_va ? find_res(d3d->texs, tex_va) : NULL;
        if (r) {
            uint32_t out_sz = (r->format >= 1 && r->format <= 3) ? r->size : (r->width * r->height * 4u);
            if (out_sz + 16u + 8u <= D3D9_CMD_BUF_CAP && d3d->cmd_len + 8u + 16u + out_sz <= D3D9_CMD_BUF_CAP) {
                uint8_t hdr[16];
                memcpy(hdr + 0, &r->tex_id, 4); memcpy(hdr + 4, &r->width, 4);
                memcpy(hdr + 8, &r->height, 4); memcpy(hdr + 12, &r->format, 4);
                uint32_t op = D3D9_CMD_CREATE_TEXTURE, sz = 16u + out_sz;
                memcpy(d3d->cmd_buf + d3d->cmd_len, &op, 4);
                memcpy(d3d->cmd_buf + d3d->cmd_len + 4, &sz, 4);
                memcpy(d3d->cmd_buf + d3d->cmd_len + 8, hdr, 16);
                uint8_t *dst = d3d->cmd_buf + d3d->cmd_len + 24;
                const uint8_t *src = cpu->mem + r->data_va;
                if (r->format >= 1 && r->format <= 3) {
                    memcpy(dst, src, out_sz);
                } else {
                    uint32_t npix = r->width * r->height;
                    if (r->d3d_format == 23u /* R5G6B5 */) {
                        for (uint32_t i = 0; i < npix; i++) {
                            uint16_t p = (uint16_t)(src[i * 2] | (src[i * 2 + 1] << 8));
                            dst[i * 4 + 0] = (uint8_t)((((p >> 11) & 0x1Fu) * 255u) / 31u);
                            dst[i * 4 + 1] = (uint8_t)((((p >> 5) & 0x3Fu) * 255u) / 63u);
                            dst[i * 4 + 2] = (uint8_t)(((p & 0x1Fu) * 255u) / 31u);
                            dst[i * 4 + 3] = 255u;
                        }
                    } else if (r->d3d_format == 25u /* A1R5G5B5 */) {
                        for (uint32_t i = 0; i < npix; i++) {
                            uint16_t p = (uint16_t)(src[i * 2] | (src[i * 2 + 1] << 8));
                            dst[i * 4 + 0] = (uint8_t)((((p >> 10) & 0x1Fu) * 255u) / 31u);
                            dst[i * 4 + 1] = (uint8_t)((((p >> 5) & 0x1Fu) * 255u) / 31u);
                            dst[i * 4 + 2] = (uint8_t)(((p & 0x1Fu) * 255u) / 31u);
                            dst[i * 4 + 3] = (p & 0x8000u) ? 255u : 0u;
                        }
                    } else if (r->d3d_format == 26u /* A4R4G4B4 */) {
                        for (uint32_t i = 0; i < npix; i++) {
                            uint16_t p = (uint16_t)(src[i * 2] | (src[i * 2 + 1] << 8));
                            dst[i * 4 + 0] = (uint8_t)(((p >> 8) & 0xFu) * 17u);
                            dst[i * 4 + 1] = (uint8_t)(((p >> 4) & 0xFu) * 17u);
                            dst[i * 4 + 2] = (uint8_t)((p & 0xFu) * 17u);
                            dst[i * 4 + 3] = (uint8_t)(((p >> 12) & 0xFu) * 17u);
                        }
                    } else {
                        /* A8R8G8B8 (21) / X8R8G8B8 (22): memory order is B, G, R, A -> swizzle to R, G, B, A */
                        int force_opaque = (r->d3d_format == 22u);
                        for (uint32_t i = 0; i < npix; i++) {
                            dst[i * 4 + 0] = src[i * 4 + 2];
                            dst[i * 4 + 1] = src[i * 4 + 1];
                            dst[i * 4 + 2] = src[i * 4 + 0];
                            dst[i * 4 + 3] = force_opaque ? 255u : src[i * 4 + 3];
                        }
                    }
                }
                d3d->cmd_len += 8u + sz;
            }
        }
        stdcall_ret(cpu, 0, is_surf ? 1 : 2); return 1;
    }
    if (strcmp(name, "IDirect3DTex9::LockRect") == 0) {
        D3D9Res *r = find_res(d3d->texs, arg(cpu, 0));
        uint32_t pLocked = arg(cpu, 2);
        if (r && pLocked && mem_in_bounds(cpu, pLocked, 8)) {
            uint32_t bpp = (r->d3d_format == 23u || r->d3d_format == 25u || r->d3d_format == 26u) ? 2u : 4u;
            uint32_t pitch = (r->format >= 1 && r->format <= 3)
                ? ((r->width + 3u) / 4u) * (r->format == 1 ? 8u : 16u)
                : (r->width * bpp);
            mem_w32(cpu, pLocked + 0, pitch);
            mem_w32(cpu, pLocked + 4, r->data_va);
        }
        stdcall_ret(cpu, 0, 5); return 1;
    }
    if (strncmp(name, "IDirect3D9::", 12) == 0) {
        d3d->call_count++;
        const char *m = name + 12;
        if (strcmp(m, "AddRef") == 0 || strcmp(m, "Release") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
        if (strcmp(m, "GetAdapterCount") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
        if (strcmp(m, "GetAdapterIdentifier") == 0) {
            uint32_t out = arg(cpu, 3);
            if (out && mem_in_bounds(cpu, out, 1024)) {
                memset(cpu->mem + out, 0, 1024);
                strcpy((char *)(cpu->mem + out), "gtasa-web-gpu");
                strcpy((char *)(cpu->mem + out + 512), "GTA:SA Browser D3D9 FFP");
            }
            stdcall_ret(cpu, 0, 4); return 1;
        }
        if (strcmp(m, "GetAdapterModeCount") == 0) {
            uint32_t fmt = arg(cpu, 2);
            /* D3DFMT_X8R8G8B8 (22), D3DFMT_A8R8G8B8 (21), D3DFMT_R5G6B5 (23) */
            stdcall_ret(cpu, (fmt == 22u || fmt == 21u || fmt == 23u) ? 3u : 0u, 3);
            return 1;
        }
        if (strcmp(m, "EnumAdapterModes") == 0) {
            uint32_t fmt = arg(cpu, 2);
            uint32_t idx = arg(cpu, 3);
            uint32_t p = arg(cpu, 4);
            static const uint32_t modes[3][2] = {
                { 800u, 600u },
                { 1024u, 768u },
                { 1280u, 720u },
            };
            if (idx >= 3u) { stdcall_ret(cpu, 0x8876086Cu /* D3DERR_INVALIDCALL */, 5); return 1; }
            if (p && mem_in_bounds(cpu, p, 16)) {
                mem_w32(cpu, p, modes[idx][0]);
                mem_w32(cpu, p + 4, modes[idx][1]);
                mem_w32(cpu, p + 8, 60u);
                mem_w32(cpu, p + 12, fmt ? fmt : 22u);
            }
            stdcall_ret(cpu, 0, 5); return 1;
        }
        if (strcmp(m, "GetAdapterDisplayMode") == 0) {
            uint32_t p = arg(cpu, 2);
            if (p && mem_in_bounds(cpu, p, 16)) { mem_w32(cpu, p, 800u); mem_w32(cpu, p + 4, 600u); mem_w32(cpu, p + 8, 60u); mem_w32(cpu, p + 12, 22u); }
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "CheckDeviceType") == 0 || strcmp(m, "CheckDepthStencilMatch") == 0) { stdcall_ret(cpu, 0, 6); return 1; }
        if (strcmp(m, "CheckDeviceFormat") == 0 || strcmp(m, "CheckDeviceMultiSampleType") == 0) { stdcall_ret(cpu, 0, 7); return 1; }
        if (strcmp(m, "CheckDeviceFormatConversion") == 0) { stdcall_ret(cpu, 0, 5); return 1; }
        if (strcmp(m, "GetDeviceCaps") == 0) {
            fill_d3d9_caps(cpu, arg(cpu, 3));
            stdcall_ret(cpu, 0, 4); return 1;
        }
        if (strcmp(m, "GetAdapterMonitor") == 0) { stdcall_ret(cpu, 0x00010001u, 2); return 1; }
        if (strcmp(m, "CreateDevice") == 0) {
            d3d->device_created = 1;
            uint32_t ppDev = arg(cpu, 6);
            if (ppDev) mem_w32(cpu, ppDev, d3d->dev_obj_va);
            if (log_calls) printf("[D3D9] CreateDevice -> dev=0x%08x\n", d3d->dev_obj_va);
            stdcall_ret(cpu, 0, 7); return 1;
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    if (strncmp(name, "IDirect3DDevice9::", 18) == 0) {
        d3d->call_count++;
        const char *m = name + 18;
        if (strcmp(m, "AddRef") == 0 || strcmp(m, "Release") == 0) { stdcall_ret(cpu, 1, 1); return 1; }
        if (strcmp(m, "TestCooperativeLevel") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
        if (strcmp(m, "GetAvailableTextureMem") == 0) { stdcall_ret(cpu, 256u * 1024u * 1024u, 1); return 1; }
        if (strcmp(m, "Reset") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "Present") == 0) { d3d->present_count++; uint32_t f = d3d->present_count; cmd_write(d3d, D3D9_CMD_PRESENT, &f, 4); stdcall_ret(cpu, 0, 5); return 1; }
        if (strcmp(m, "BeginScene") == 0 || strcmp(m, "EndScene") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
        if (strcmp(m, "Clear") == 0) {
            d3d->clear_count++;
            uint32_t zbits = arg(cpu, 5);
            float zval = 1.0f;
            memcpy(&zval, &zbits, 4);
            struct { uint32_t flags, argb; float z; uint32_t stencil; } clr = { arg(cpu, 3), arg(cpu, 4), zval, arg(cpu, 6) };
            cmd_write(d3d, D3D9_CMD_CLEAR, &clr, sizeof(clr));
            stdcall_ret(cpu, 0, 7); return 1;
        }
        if (strcmp(m, "SetRenderState") == 0) { uint32_t rs[2] = { arg(cpu, 1), arg(cpu, 2) }; cmd_write(d3d, D3D9_CMD_SET_RENDER_STATE, rs, 8); stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "SetTransform") == 0) {
            uint32_t state = arg(cpu, 1), pm = arg(cpu, 2);
            if (pm && mem_in_bounds(cpu, pm, 64)) { struct { uint32_t state; float m[16]; } tr; tr.state = state; memcpy(tr.m, cpu->mem + pm, 64); cmd_write(d3d, D3D9_CMD_SET_TRANSFORM, &tr, sizeof(tr)); }
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "SetViewport") == 0) {
            uint32_t p = arg(cpu, 1);
            if (p && mem_in_bounds(cpu, p, 24)) cmd_write(d3d, D3D9_CMD_SET_VIEWPORT, cpu->mem + p, 24);
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "SetTexture") == 0) {
            uint32_t st = arg(cpu, 1), pTex = arg(cpu, 2);
            D3D9Res *r = find_res(d3d->texs, pTex);
            uint32_t pkt[2] = { st, r ? r->tex_id : 0u };
            cmd_write(d3d, D3D9_CMD_SET_TEXTURE, pkt, 8);
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "SetFVF") == 0) { d3d->cur_fvf = arg(cpu, 1); d3d->decl_active = 0; stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "SetStreamSource") == 0) {
            D3D9Res *r = find_res(d3d->vbs, arg(cpu, 2));
            d3d->cur_vb_data = r ? r->data_va + arg(cpu, 3) : 0;
            d3d->cur_vb_stride = arg(cpu, 4);
            stdcall_ret(cpu, 0, 5); return 1;
        }
        if (strcmp(m, "SetIndices") == 0) {
            D3D9Res *r = find_res(d3d->ibs, arg(cpu, 1));
            d3d->cur_ib_data = r ? r->data_va : 0;
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "CreateVertexBuffer") == 0) {
            uint32_t len = arg(cpu, 1), ppVB = arg(cpu, 5);
            D3D9Res *r = alloc_res(d3d->vbs);
            if (r) { r->obj_va = d3d_alloc_obj(cpu, 16); r->data_va = d3d_alloc(cpu, len); r->size = len; mem_w32(cpu, r->obj_va, d3d->vb_vtbl_va); if (ppVB) mem_w32(cpu, ppVB, r->obj_va); }
            stdcall_ret(cpu, 0, 7); return 1;
        }
        if (strcmp(m, "CreateIndexBuffer") == 0) {
            uint32_t len = arg(cpu, 1), ppIB = arg(cpu, 5);
            D3D9Res *r = alloc_res(d3d->ibs);
            if (r) { r->obj_va = d3d_alloc_obj(cpu, 16); r->data_va = d3d_alloc(cpu, len); r->size = len; mem_w32(cpu, r->obj_va, d3d->ib_vtbl_va); if (ppIB) mem_w32(cpu, ppIB, r->obj_va); }
            stdcall_ret(cpu, 0, 7); return 1;
        }
        if (strcmp(m, "CreateTexture") == 0) {
            uint32_t w = arg(cpu, 1), h = arg(cpu, 2), fmt = arg(cpu, 5), ppTex = arg(cpu, 7);
            D3D9Res *r = alloc_res(d3d->texs);
            if (r) {
                if (w == 0) w = 4;
                if (h == 0) h = 4;
                uint32_t out_fmt = 0, sz = w * h * 4u;
                if (fmt == 0x31545844u /* DXT1 */) {
                    out_fmt = 1; sz = ((w + 3u) / 4u) * ((h + 3u) / 4u) * 8u;
                } else if (fmt == 0x33545844u /* DXT3 */) {
                    out_fmt = 2; sz = ((w + 3u) / 4u) * ((h + 3u) / 4u) * 16u;
                } else if (fmt == 0x35545844u /* DXT5 */) {
                    out_fmt = 3; sz = ((w + 3u) / 4u) * ((h + 3u) / 4u) * 16u;
                }
                uint32_t alloc_sz = (sz > w * h * 4u ? sz : w * h * 4u) + 4096u;
                r->obj_va = d3d_alloc_obj(cpu, 16);
                r->width = w; r->height = h; r->format = out_fmt; r->d3d_format = fmt; r->size = sz;
                uint32_t raw_va = d3d_alloc_tex_ring(cpu, alloc_sz);
                r->data_va = raw_va ? raw_va + 2048u : 0;
                r->tex_id = d3d->next_tex_id++;
                if (r->obj_va && raw_va) {
                    mem_w32(cpu, r->obj_va, d3d->tex_vtbl_va);
                }
                if (ppTex) mem_w32(cpu, ppTex, r->obj_va);
            }
            stdcall_ret(cpu, 0, 9); return 1;
        }
        if (strcmp(m, "EvictManagedResources") == 0) { stdcall_ret(cpu, 0, 1); return 1; }
        if (strcmp(m, "CreateRenderTarget") == 0 || strcmp(m, "CreateDepthStencilSurface") == 0) {
            uint32_t pp = arg(cpu, 7);
            if (pp) {
                uint32_t obj = d3d_alloc_obj(cpu, 16);
                mem_w32(cpu, obj, d3d->surf_vtbl_va);
                mem_w32(cpu, pp, obj);
            }
            stdcall_ret(cpu, 0, 9); return 1;
        }
        if (strcmp(m, "UpdateSurface") == 0) { stdcall_ret(cpu, 0, 5); return 1; }
        if (strcmp(m, "UpdateTexture") == 0 || strcmp(m, "GetRenderTargetData") == 0 || strcmp(m, "GetFrontBufferData") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "StretchRect") == 0) { stdcall_ret(cpu, 0, 6); return 1; }
        if (strcmp(m, "ColorFill") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
        if (strcmp(m, "GetDeviceCaps") == 0) {
            fill_d3d9_caps(cpu, arg(cpu, 1));
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "ShowCursor") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "GetSwapChain") == 0) {
            uint32_t pp = arg(cpu, 2);
            if (pp) {
                uint32_t obj = d3d_alloc_obj(cpu, 16);
                mem_w32(cpu, obj, d3d->surf_vtbl_va);
                mem_w32(cpu, pp, obj);
            }
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "GetBackBuffer") == 0) {
            uint32_t pp = arg(cpu, 4);
            if (pp) {
                uint32_t obj = d3d_alloc_obj(cpu, 16);
                mem_w32(cpu, obj, d3d->surf_vtbl_va);
                mem_w32(cpu, pp, obj);
            }
            stdcall_ret(cpu, 0, 5); return 1;
        }
        if (strcmp(m, "SetRenderTarget") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "GetRenderTarget") == 0) {
            uint32_t pp = arg(cpu, 2);
            if (pp) {
                uint32_t obj = d3d_alloc_obj(cpu, 16);
                mem_w32(cpu, obj, d3d->surf_vtbl_va);
                mem_w32(cpu, pp, obj);
            }
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "SetDepthStencilSurface") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "GetDepthStencilSurface") == 0) {
            uint32_t pp = arg(cpu, 1);
            if (pp) {
                uint32_t obj = d3d_alloc_obj(cpu, 16);
                mem_w32(cpu, obj, d3d->surf_vtbl_va);
                mem_w32(cpu, pp, obj);
            }
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "SetMaterial") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "SetLight") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "LightEnable") == 0) { stdcall_ret(cpu, 0, 3); return 1; }
        if (strcmp(m, "SetTextureStageState") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
        if (strcmp(m, "SetSamplerState") == 0) { stdcall_ret(cpu, 0, 4); return 1; }
        if (strcmp(m, "SetScissorRect") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "CreateVertexDeclaration") == 0) {
            uint32_t elems = arg(cpu, 1), pp = arg(cpu, 2);
            uint32_t fvf = 0;
            uint32_t pos_off = 0, diff_off = 0, uv_off = 0, flags = 0;
            uint32_t num_elems = 0;
            int has_end = 0;
            if (elems && mem_in_bounds(cpu, elems, 8)) {
                for (uint32_t i = 0; i < 32; i++) {
                    uint32_t ea = elems + i * 8u;
                    if (!mem_in_bounds(cpu, ea, 8)) break;
                    uint16_t stream = mem_r16(cpu, ea + 0);
                    uint8_t type = cpu->mem[ea + 4];
                    num_elems = i + 1u;
                    if (stream == 0xFFu || type == 17u) { has_end = 1; break; }
                    uint16_t offset = mem_r16(cpu, ea + 2);
                    uint8_t usage = cpu->mem[ea + 6];
                    uint8_t usage_idx = cpu->mem[ea + 7];
                    if (stream != 0u) continue;
                    if (usage == 9u && usage_idx == 0u) {
                        fvf |= D3D9_FVF_XYZRHW; pos_off = offset; flags |= 1u;
                    } else if (usage == 0u && usage_idx == 0u) {
                        fvf |= 0x02u; pos_off = offset;
                    } else if (usage == 3u && usage_idx == 0u) {
                        fvf |= 0x10u;
                    } else if (usage == 10u && usage_idx == 0u) {
                        fvf |= 0x40u; diff_off = offset; flags |= 2u;
                    } else if (usage == 5u && usage_idx == 0u) {
                        fvf |= 0x100u; uv_off = offset; flags |= 4u;
                    }
                }
            }
            if (pp) {
                uint32_t obj = d3d_alloc_obj(cpu, 32 + 32 * 8);
                mem_w32(cpu, obj, d3d->decl_vtbl_va);
                mem_w32(cpu, obj + 4, fvf);
                mem_w32(cpu, obj + 8, pos_off);
                mem_w32(cpu, obj + 12, diff_off);
                mem_w32(cpu, obj + 16, uv_off);
                mem_w32(cpu, obj + 20, flags);
                if (elems && num_elems > 0u && mem_in_bounds(cpu, elems, num_elems * 8u)) {
                    memcpy(cpu->mem + obj + 32, cpu->mem + elems, num_elems * 8u);
                }
                if (!has_end && num_elems < 32u) {
                    uint32_t ea = obj + 32u + num_elems * 8u;
                    mem_w16(cpu, ea + 0, 0x00FFu);
                    mem_w16(cpu, ea + 2, 0u);
                    cpu->mem[ea + 4] = 17u; /* D3DDECLTYPE_UNUSED */
                    cpu->mem[ea + 5] = 0u;
                    cpu->mem[ea + 6] = 0u;
                    cpu->mem[ea + 7] = 0u;
                    num_elems++;
                }
                mem_w32(cpu, obj + 24, num_elems);
                mem_w32(cpu, pp, obj);
            }
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "SetVertexDeclaration") == 0) {
            uint32_t decl = arg(cpu, 1);
            if (decl && mem_in_bounds(cpu, decl + 4, 20)) {
                d3d->cur_fvf = mem_r32(cpu, decl + 4);
                d3d->decl_pos_off = mem_r32(cpu, decl + 8);
                d3d->decl_diff_off = mem_r32(cpu, decl + 12);
                d3d->decl_uv_off = mem_r32(cpu, decl + 16);
                uint32_t flags = mem_r32(cpu, decl + 20);
                d3d->decl_has_rhw = (flags & 1u) != 0;
                d3d->decl_has_diff = (flags & 2u) != 0;
                d3d->decl_has_uv = (flags & 4u) != 0;
                d3d->decl_active = 1;
            }
            stdcall_ret(cpu, 0, 2); return 1;
        }
        if (strcmp(m, "SetVertexShader") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "SetPixelShader") == 0) { stdcall_ret(cpu, 0, 2); return 1; }
        if (strcmp(m, "CreateVertexShader") == 0 || strcmp(m, "CreatePixelShader") == 0 || strcmp(m, "CreateStateBlock") == 0) {
            uint32_t pp = arg(cpu, 2);
            if (pp && mem_in_bounds(cpu, pp, 4)) {
                uint32_t obj = d3d_alloc_obj(cpu, 16);
                mem_w32(cpu, obj, d3d->surf_vtbl_va);
                mem_w32(cpu, pp, obj);
            }
            stdcall_ret(cpu, 0, 3); return 1;
        }
        if (strcmp(m, "CreateQuery") == 0) {
            stdcall_ret(cpu, 0x8876086Au /* D3DERR_NOTAVAILABLE */, 3); return 1;
        }
        if (strcmp(m, "DrawPrimitive") == 0 || strcmp(m, "DrawIndexedPrimitive") == 0 ||
            strcmp(m, "DrawPrimitiveUP") == 0 || strcmp(m, "DrawIndexedPrimitiveUP") == 0) {
            d3d->draw_count++;
            uint32_t prim_type = arg(cpu, 1);
            uint32_t vb_va = 0, ib_va = 0, stride = d3d->cur_vb_stride, num_verts = 0, num_idx = 0, is_u32_idx = 0, min_v = 0;
            int nargs = 4;
            if (strcmp(m, "DrawPrimitive") == 0) {
                uint32_t start_v = arg(cpu, 2), prim_cnt = arg(cpu, 3);
                num_verts = (prim_type == 2u) ? prim_cnt * 2u :
                            (prim_type == 3u) ? (prim_cnt + 1u) :
                            (prim_type == 4u) ? prim_cnt * 3u : (prim_cnt + 2u);
                vb_va = d3d->cur_vb_data + start_v * stride;
                nargs = 4;
            } else if (strcmp(m, "DrawIndexedPrimitive") == 0) {
                int32_t base_v = (int32_t)arg(cpu, 2);
                min_v = arg(cpu, 3);
                num_verts = arg(cpu, 4);
                uint32_t start_i = arg(cpu, 5), prim_cnt = arg(cpu, 6);
                num_idx = (prim_type == 2u) ? prim_cnt * 2u :
                          (prim_type == 3u) ? (prim_cnt + 1u) :
                          (prim_type == 4u) ? prim_cnt * 3u : (prim_cnt + 2u);
                vb_va = d3d->cur_vb_data + (uint32_t)((base_v + (int32_t)min_v) * (int32_t)stride);
                ib_va = d3d->cur_ib_data + start_i * 2u;
                nargs = 7;
            } else if (strcmp(m, "DrawPrimitiveUP") == 0) {
                uint32_t prim_cnt = arg(cpu, 2);
                vb_va = arg(cpu, 3); stride = arg(cpu, 4);
                num_verts = (prim_type == 2u) ? prim_cnt * 2u :
                            (prim_type == 3u) ? (prim_cnt + 1u) :
                            (prim_type == 4u) ? prim_cnt * 3u : (prim_cnt + 2u);
                nargs = 5;
            } else { /* DrawIndexedPrimitiveUP */
                min_v = arg(cpu, 2);
                num_verts = arg(cpu, 3);
                uint32_t prim_cnt = arg(cpu, 4);
                ib_va = arg(cpu, 5);
                is_u32_idx = (arg(cpu, 6) == 102u); /* D3DFMT_INDEX32 */
                vb_va = arg(cpu, 7) + min_v * arg(cpu, 8);
                stride = arg(cpu, 8);
                num_idx = (prim_type == 2u) ? prim_cnt * 2u :
                          (prim_type == 3u) ? (prim_cnt + 1u) :
                          (prim_type == 4u) ? prim_cnt * 3u : (prim_cnt + 2u);
                nargs = 9;
            }
            /* Serialize vertices as 9 floats: x, y, z, r, g, b, a, u, v */
            if (vb_va && stride >= 12u && num_verts > 0 && num_verts <= 16384u &&
                mem_in_bounds(cpu, vb_va, num_verts * stride)) {
                uint32_t out_ni = num_idx ? num_idx : num_verts;
                if (out_ni <= 49152u) {
                    uint32_t fvf = d3d->cur_fvf;
                    int has_rhw, has_diff, has_uv;
                    uint32_t pos_off, diff_off, uv_off;
                    if (d3d->decl_active) {
                        has_rhw = d3d->decl_has_rhw;
                        has_diff = d3d->decl_has_diff;
                        has_uv = d3d->decl_has_uv;
                        pos_off = d3d->decl_pos_off;
                        diff_off = d3d->decl_diff_off;
                        uv_off = d3d->decl_uv_off;
                    } else {
                        has_rhw = (fvf & D3D9_FVF_XYZRHW) != 0;
                        int has_norm = (fvf & 0x10u) != 0;
                        has_diff = (fvf & 0x40u) != 0;
                        int has_spec = (fvf & 0x80u) != 0;
                        has_uv = ((fvf >> 8) & 0xFu) > 0;
                        pos_off = 0u;
                        diff_off = (has_rhw ? 16u : 12u) + (has_norm ? 12u : 0u);
                        uv_off = diff_off + (has_diff ? 4u : 0u) + (has_spec ? 4u : 0u);
                    }
                    uint32_t vbytes = num_verts * 36u;
                    uint32_t ibytes = out_ni * 2u;
                    if (d3d->cmd_len + 8u + 20u + vbytes + ibytes <= D3D9_CMD_BUF_CAP) {
                        uint32_t op = D3D9_CMD_DRAW_INDEXED_UP;
                        uint32_t payload_sz = 20u + vbytes + ibytes;
                        uint32_t out_stride = 36u;
                        memcpy(d3d->cmd_buf + d3d->cmd_len + 0, &op, 4);
                        memcpy(d3d->cmd_buf + d3d->cmd_len + 4, &payload_sz, 4);
                        memcpy(d3d->cmd_buf + d3d->cmd_len + 8, &prim_type, 4);
                        memcpy(d3d->cmd_buf + d3d->cmd_len + 12, &num_verts, 4);
                        memcpy(d3d->cmd_buf + d3d->cmd_len + 16, &out_ni, 4);
                        memcpy(d3d->cmd_buf + d3d->cmd_len + 20, &out_stride, 4);
                        memcpy(d3d->cmd_buf + d3d->cmd_len + 24, &fvf, 4);
                        float *dst_v = (float *)(d3d->cmd_buf + d3d->cmd_len + 28);
                        for (uint32_t i = 0; i < num_verts; i++) {
                            const uint8_t *src = cpu->mem + vb_va + i * stride;
                            if (pos_off + 12u <= stride) {
                                memcpy(dst_v + 0, src + pos_off, 12);
                            } else {
                                dst_v[0] = dst_v[1] = dst_v[2] = 0.0f;
                            }
                            float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
                            if (has_diff && diff_off + 4u <= stride) {
                                uint32_t argb = 0xFFFFFFFFu;
                                memcpy(&argb, src + diff_off, 4);
                                b = (float)(argb & 0xFFu) / 255.0f;
                                g = (float)((argb >> 8) & 0xFFu) / 255.0f;
                                r = (float)((argb >> 16) & 0xFFu) / 255.0f;
                                a = (float)((argb >> 24) & 0xFFu) / 255.0f;
                            }
                            dst_v[3] = r; dst_v[4] = g; dst_v[5] = b; dst_v[6] = a;
                            float u = 0.0f, v = 0.0f;
                            if (has_uv && uv_off + 8u <= stride) {
                                memcpy(&u, src + uv_off, 4);
                                memcpy(&v, src + uv_off + 4, 4);
                            }
                            dst_v[7] = u; dst_v[8] = v;
                            dst_v += 9;
                        }
                        uint16_t *dst_i = (uint16_t *)(d3d->cmd_buf + d3d->cmd_len + 28 + vbytes);
                        if (ib_va && num_idx > 0 && mem_in_bounds(cpu, ib_va, num_idx * (is_u32_idx ? 4u : 2u))) {
                            if (is_u32_idx) {
                                for (uint32_t i = 0; i < out_ni; i++) {
                                    uint32_t idx32 = 0;
                                    memcpy(&idx32, cpu->mem + ib_va + i * 4u, 4);
                                    dst_i[i] = (uint16_t)((idx32 - min_v) & 0xFFFFu);
                                }
                            } else if (min_v == 0u) {
                                memcpy(dst_i, cpu->mem + ib_va, ibytes);
                            } else {
                                for (uint32_t i = 0; i < out_ni; i++) {
                                    uint16_t idx16 = 0;
                                    memcpy(&idx16, cpu->mem + ib_va + i * 2u, 2);
                                    dst_i[i] = (uint16_t)(idx16 - (uint16_t)min_v);
                                }
                            }
                        } else {
                            for (uint32_t i = 0; i < out_ni; i++) dst_i[i] = (uint16_t)i;
                        }
                        d3d->cmd_len += 8u + payload_sz;
                    }
                }
            }
            stdcall_ret(cpu, 0, nargs); return 1;
        }
        if (strncmp(m, "Stub", 4) == 0 && m[4] >= '1' && m[4] <= '9') {
            int na = 0;
            for (const char *p = m + 4; *p >= '0' && *p <= '9'; p++) na = na * 10 + (*p - '0');
            if (na < 1 || na > 16) na = 1;
            stdcall_ret(cpu, 0, na); return 1;
        }
        stdcall_ret(cpu, 0, 1); return 1;
    }
    return 0;
}

void d3d9_ensure_objects(D3D9State *d3d, CPU *cpu, LoadedPE *pe) {
    build_d3d9_object(d3d, cpu, pe);
    build_device_object(d3d, cpu, pe);
}
