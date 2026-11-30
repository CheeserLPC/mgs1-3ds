#ifndef PS1_OVERLAY_H
#define PS1_OVERLAY_H

#include "ps1_cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize overlay runtime and register ps1_overlay_dispatch as indirect call handler. */
void ps1_overlay_init(Ps1Cpu *cpu);

/* Indirect call / jump-register dispatcher: checks active overlay first, then main recomp table. */
void ps1_overlay_dispatch(Ps1Cpu *cpu, u32 addr);

/* Inspect overlay RAM at PS1_OVERLAY_LOAD_ADDR and activate matching lifted overlay. Returns 1 if matched, 0 otherwise. */
int ps1_overlay_detect(Ps1Cpu *cpu);

/* Explicitly activate a lifted overlay by stage name (e.g. "s00a"). Returns 1 if found, 0 otherwise. */
int ps1_overlay_activate_by_name(const char *name);

/* Return the currently active overlay stage name, or NULL if none is active. */
const char *ps1_overlay_active_name(void);

#ifdef __cplusplus
}
#endif

#endif /* PS1_OVERLAY_H */
