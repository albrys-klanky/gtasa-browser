#include "pe_loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static uint16_t rd_u16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

static uint32_t rd_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static uint32_t rva_to_off(const uint8_t *buf, size_t size, uint32_t sec_table_off,
                           uint16_t num_sections, uint32_t rva) {
    for (uint16_t i = 0; i < num_sections; i++) {
        size_t o = sec_table_off + i * 40u;
        if (o + 40u > size) break;
        uint32_t vsize = rd_u32(buf + o + 8);
        uint32_t vaddr = rd_u32(buf + o + 12);
        uint32_t rsize = rd_u32(buf + o + 16);
        uint32_t raddr = rd_u32(buf + o + 20);
        uint32_t span = vsize > rsize ? vsize : rsize;
        if (rva >= vaddr && rva < vaddr + span) {
            return raddr + (rva - vaddr);
        }
    }
    return 0;
}

int pe_load_from_memory(CPU *cpu, const uint8_t *buf, size_t size, LoadedPE *out) {
    if (!cpu || !cpu->mem || !buf || size < 0x100 || !out) return -1;
    memset(out, 0, sizeof(*out));

    if (buf[0] != 'M' || buf[1] != 'Z') return -2;
    uint32_t pe_off = rd_u32(buf + 0x3C);
    if (pe_off + 24u > size) return -3;
    if (memcmp(buf + pe_off, "PE\0\0", 4) != 0) return -4;

    uint16_t machine = rd_u16(buf + pe_off + 4);
    if (machine != 0x014C) return -5; /* IMAGE_FILE_MACHINE_I386 */
    uint16_t num_sections = rd_u16(buf + pe_off + 6);
    uint16_t opt_size = rd_u16(buf + pe_off + 20);
    uint32_t opt_off = pe_off + 24u;
    if (opt_off + opt_size > size || opt_size < 0x60) return -6;

    uint32_t entry_rva = rd_u32(buf + opt_off + 16);
    uint32_t image_base = rd_u32(buf + opt_off + 28);
    uint32_t size_of_image = rd_u32(buf + opt_off + 56);
    uint32_t size_of_headers = rd_u32(buf + opt_off + 60);

    out->image_base = image_base;
    out->entry_point_va = image_base + entry_rva;
    out->size_of_image = size_of_image;

    if ((uint64_t)image_base + (uint64_t)size_of_image > cpu->mem_size) {
        return -7;
    }

    /* Copy PE headers */
    size_t hdr_copy = size_of_headers < size ? size_of_headers : size;
    memcpy(cpu->mem + image_base, buf, hdr_copy);

    /* Map sections */
    uint32_t sec_table_off = opt_off + opt_size;
    for (uint16_t i = 0; i < num_sections; i++) {
        size_t o = sec_table_off + i * 40u;
        if (o + 40u > size) break;
        uint32_t vsize = rd_u32(buf + o + 8);
        uint32_t vaddr = rd_u32(buf + o + 12);
        uint32_t rsize = rd_u32(buf + o + 16);
        uint32_t raddr = rd_u32(buf + o + 20);
        uint32_t copy_len = rsize;
        if (vsize && copy_len > vsize) copy_len = vsize;
        if (raddr + copy_len > size) continue;
        if ((uint64_t)image_base + vaddr + copy_len <= cpu->mem_size) {
            memcpy(cpu->mem + image_base + vaddr, buf + raddr, copy_len);
        }
    }

    /* Patch Import Address Table (DataDirectory[1] = IMPORT) */
    uint32_t imp_rva = rd_u32(buf + opt_off + 96 + 8);
    if (imp_rva) {
        uint32_t imp_off = rva_to_off(buf, size, sec_table_off, num_sections, imp_rva);
        while (imp_off && imp_off + 20 <= size) {
            uint32_t orig_first_thunk = rd_u32(buf + imp_off);
            uint32_t name_rva = rd_u32(buf + imp_off + 12);
            uint32_t first_thunk = rd_u32(buf + imp_off + 16);
            if (!orig_first_thunk && !name_rva && !first_thunk) break;

            uint32_t dll_off = rva_to_off(buf, size, sec_table_off, num_sections, name_rva);
            const char *dll_name = dll_off ? (const char *)(buf + dll_off) : "unknown.dll";

            uint32_t lookup_rva = orig_first_thunk ? orig_first_thunk : first_thunk;
            uint32_t lookup_off = rva_to_off(buf, size, sec_table_off, num_sections, lookup_rva);
            uint32_t idx = 0;
            while (lookup_off && lookup_off + idx * 4u + 4u <= size) {
                uint32_t val = rd_u32(buf + lookup_off + idx * 4u);
                if (!val) break;
                if (out->import_count >= MAX_IMPORT_THUNKS) break;

                uint32_t tid = (uint32_t)out->import_count;
                uint32_t thunk_va = THUNK_BASE + tid * 4u;
                uint32_t iat_va = image_base + first_thunk + idx * 4u;

                ImportThunk *t = &out->imports[out->import_count++];
                t->thunk_id = tid;
                t->thunk_va = thunk_va;
                t->iat_va = iat_va;
                snprintf(t->dll, sizeof(t->dll), "%s", dll_name);

                if (val & 0x80000000u) {
                    t->is_ordinal = 1;
                    t->ordinal = (uint16_t)(val & 0xFFFFu);
                    snprintf(t->name, sizeof(t->name), "ordinal:%u", t->ordinal);
                } else {
                    uint32_t hint_off = rva_to_off(buf, size, sec_table_off, num_sections, val);
                    if (hint_off && hint_off + 2 < size) {
                        t->ordinal = rd_u16(buf + hint_off);
                        snprintf(t->name, sizeof(t->name), "%s", (const char *)(buf + hint_off + 2));
                    } else {
                        snprintf(t->name, sizeof(t->name), "unknown");
                    }
                }
                mem_w32(cpu, iat_va, thunk_va);
                idx++;
            }
            imp_off += 20;
        }
    }

    /* Setup stack, TEB, PEB, heap */
    cpu->r[REG_ESP] = GUEST_STACK_TOP;
    cpu->r[REG_EBP] = GUEST_STACK_TOP;
    cpu->eip = out->entry_point_va;
    cpu->eflags = 0x202u;
    cpu->fs_base = GUEST_TEB_VA;
    cpu->heap_ptr = GUEST_HEAP_BASE;
    cpu->fpu_cw = 0x037Fu;
    cpu->fpu_sw = 0;
    cpu->fpu_top = 0;

    /* Minimal TEB fields */
    mem_w32(cpu, GUEST_TEB_VA + 0x00, 0xFFFFFFFFu);     /* SEH chain end */
    mem_w32(cpu, GUEST_TEB_VA + 0x04, GUEST_STACK_TOP); /* StackBase */
    mem_w32(cpu, GUEST_TEB_VA + 0x08, GUEST_STACK_BASE);/* StackLimit */
    mem_w32(cpu, GUEST_TEB_VA + 0x18, GUEST_TEB_VA);    /* Self pointer */
    mem_w32(cpu, GUEST_TEB_VA + 0x20, 1000u);           /* ProcessId */
    mem_w32(cpu, GUEST_TEB_VA + 0x24, 1001u);           /* ThreadId */
    mem_w32(cpu, GUEST_TEB_VA + 0x30, GUEST_PEB_VA);    /* PEB pointer */

    /* Minimal PEB fields */
    mem_w32(cpu, GUEST_PEB_VA + 0x08, image_base);      /* ImageBaseAddress */

    /* Sentinel return address on stack (0x7F0FFFFC -> halt) */
    cpu_push32(cpu, THUNK_END - 4u);

    return 0;
}

int pe_load_from_file(CPU *cpu, const char *path, LoadedPE *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return -2;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return -3;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    int rc = (got == (size_t)sz) ? pe_load_from_memory(cpu, buf, got, out) : -4;
    free(buf);
    return rc;
}

const ImportThunk *pe_find_thunk(const LoadedPE *pe, uint32_t thunk_id) {
    if (!pe || thunk_id >= (uint32_t)pe->import_count) return NULL;
    return &pe->imports[thunk_id];
}

const ImportThunk *pe_find_export_stub(LoadedPE *pe, const char *dll, const char *name) {
    if (!pe || !dll || !name) return NULL;
    for (int i = 0; i < pe->import_count; i++) {
        if (strcasecmp(pe->imports[i].dll, dll) == 0 &&
            strcmp(pe->imports[i].name, name) == 0) {
            return &pe->imports[i];
        }
    }
    if (pe->import_count >= MAX_IMPORT_THUNKS) return NULL;
    uint32_t tid = (uint32_t)pe->import_count;
    ImportThunk *t = &pe->imports[pe->import_count++];
    t->thunk_id = tid;
    t->thunk_va = THUNK_BASE + tid * 4u;
    t->iat_va = 0;
    snprintf(t->dll, sizeof(t->dll), "%s", dll);
    snprintf(t->name, sizeof(t->name), "%s", name);
    t->ordinal = 0;
    t->is_ordinal = 0;
    return t;
}
