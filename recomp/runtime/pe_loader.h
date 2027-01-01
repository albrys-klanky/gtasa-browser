#ifndef GTASA_PE_LOADER_H
#define GTASA_PE_LOADER_H

#include "cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_IMPORT_THUNKS 1024

typedef struct {
    uint32_t thunk_id;
    uint32_t thunk_va;
    uint32_t iat_va;
    char dll[64];
    char name[96];
    uint16_t ordinal;
    int is_ordinal;
} ImportThunk;

typedef struct {
    uint32_t image_base;
    uint32_t entry_point_va;
    uint32_t size_of_image;
    int import_count;
    ImportThunk imports[MAX_IMPORT_THUNKS];
} LoadedPE;

int pe_load_from_memory(CPU *cpu, const uint8_t *buf, size_t size, LoadedPE *out);
int pe_load_from_file(CPU *cpu, const char *path, LoadedPE *out);
const ImportThunk *pe_find_thunk(const LoadedPE *pe, uint32_t thunk_id);
const ImportThunk *pe_find_export_stub(LoadedPE *pe, const char *dll, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* GTASA_PE_LOADER_H */
