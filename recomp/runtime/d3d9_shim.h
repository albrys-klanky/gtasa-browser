#ifndef GTASA_D3D9_SHIM_H
#define GTASA_D3D9_SHIM_H

#include "cpu.h"
#include "pe_loader.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Binary command stream opcodes (header: uint32_t opcode, uint32_t payload_bytes) */
#define D3D9_CMD_CLEAR           1u
#define D3D9_CMD_SET_VIEWPORT    2u
#define D3D9_CMD_SET_TRANSFORM   3u
#define D3D9_CMD_SET_RENDER_STATE 4u
#define D3D9_CMD_CREATE_TEXTURE  5u
#define D3D9_CMD_SET_TEXTURE     6u
#define D3D9_CMD_DRAW_INDEXED_UP 7u
#define D3D9_CMD_PRESENT         8u

#define D3D9_FVF_XYZRHW 0x04u

#define D3D9_CMD_BUF_CAP (16u * 1024u * 1024u)
#define MAX_D3D9_RES 4096

typedef struct {
    uint32_t obj_va;
    uint32_t data_va;
    uint32_t size;
    uint32_t width;
    uint32_t height;
    uint32_t format; /* 0=RGBA8, 1=DXT1, 2=DXT3, 3=DXT5 */
    uint32_t d3d_format; /* original D3DFORMAT */
    uint32_t tex_id;
    int used;
} D3D9Res;

typedef struct {
    int created;
    int device_created;
    uint32_t d3d9_obj_va;
    uint32_t d3d9_vtbl_va;
    uint32_t dev_obj_va;
    uint32_t dev_vtbl_va;
    uint32_t vb_vtbl_va;
    uint32_t ib_vtbl_va;
    uint32_t tex_vtbl_va;
    uint32_t surf_vtbl_va;
    uint32_t decl_vtbl_va;
    uint32_t cur_vb_data;
    uint32_t cur_vb_stride;
    uint32_t cur_ib_data;
    uint32_t cur_fvf;
    int decl_active;
    uint32_t decl_pos_off;
    uint32_t decl_diff_off;
    uint32_t decl_uv_off;
    int decl_has_rhw;
    int decl_has_diff;
    int decl_has_uv;
    uint32_t next_tex_id;
    D3D9Res vbs[MAX_D3D9_RES];
    D3D9Res ibs[MAX_D3D9_RES];
    D3D9Res texs[MAX_D3D9_RES];
    uint32_t call_count;
    uint32_t present_count;
    uint32_t draw_count;
    uint32_t clear_count;
    int tex_uploaded;
    uint32_t cmd_len;
    uint8_t cmd_buf[D3D9_CMD_BUF_CAP];
} D3D9State;

void d3d9_init(D3D9State *d3d, CPU *cpu, LoadedPE *pe);
int d3d9_handle_thunk(D3D9State *d3d, CPU *cpu, const char *dll, const char *name, int log_calls);
void d3d9_clear_cmd_buf(D3D9State *d3d);
void d3d9_emit_demo_frame(D3D9State *d3d, float angle);

#ifdef __cplusplus
}
#endif

#endif /* GTASA_D3D9_SHIM_H */
