#ifndef GTASA_X86_INTERP_H
#define GTASA_X86_INTERP_H

#include "cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

int x86_step(CPU *cpu);
int x86_run(CPU *cpu, uint64_t max_steps);

#ifdef __cplusplus
}
#endif

#endif /* GTASA_X86_INTERP_H */
