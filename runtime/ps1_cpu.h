#ifndef PS1_CPU_H
#define PS1_CPU_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#if defined(__has_include)
#if __has_include(<3ds/types.h>)
#include <3ds/types.h>
#define PS1_HAVE_LIBCTRU_TYPES 1
#endif
#endif

#ifndef PS1_HAVE_LIBCTRU_TYPES
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* MIPS R3000A + COP0 + COP2 (GTE) guest CPU state */
typedef struct Ps1Cpu {
    u32 r[32];
    u32 hi;
    u32 lo;
    u32 pc;
    u32 cop0[32];
    u32 cop2_d[32];
    u32 cop2_c[32];
    u8 *ram;
    u8 *scratch;
} Ps1Cpu;

/* Indirect call / jump-register dispatch */
typedef void (*Ps1DispatchFn)(Ps1Cpu *cpu, u32 addr);
void ps1_set_dispatch_fn(Ps1DispatchFn fn);
void ps1_call_indirect(Ps1Cpu *cpu, u32 addr);

/* BIOS & syscall handlers */
void ps1_bios_init(Ps1Cpu *cpu);
void ps1_bios_a0(Ps1Cpu *cpu);
void ps1_bios_b0(Ps1Cpu *cpu);
void ps1_bios_c0(Ps1Cpu *cpu);
void ps1_syscall(Ps1Cpu *cpu, u32 code);

/* COP2 GTE interface */
void ps1_gte_exec(Ps1Cpu *cpu, u32 op);
u32  ps1_gte_mfc2_irgb(const Ps1Cpu *cpu);
void ps1_gte_mtc2_special(Ps1Cpu *cpu, u32 reg, u32 val);

static inline u32 ps1_gte_mfc2(const Ps1Cpu *cpu, u32 reg) {
    reg &= 31u;
    if (reg == 15u) return cpu->cop2_d[14];
    if (reg == 28u || reg == 29u) return ps1_gte_mfc2_irgb(cpu);
    return cpu->cop2_d[reg];
}

static inline void ps1_gte_mtc2(Ps1Cpu *cpu, u32 reg, u32 val) {
    reg &= 31u;
    if (reg == 15u || (reg >= 16u && reg <= 19u) ||
        (reg >= 8u && reg <= 11u) || reg >= 28u) {
        ps1_gte_mtc2_special(cpu, reg, val);
        return;
    }
    cpu->cop2_d[reg] = val;
}

static inline u32 ps1_gte_cfc2(const Ps1Cpu *cpu, u32 reg) {
    return cpu->cop2_c[reg & 31u];
}

static inline void ps1_gte_ctc2(Ps1Cpu *cpu, u32 reg, u32 val) {
    reg &= 31u;
    if (reg == 31u) {
        u32 f = val & 0x7FFFF000u;
        if (f & 0x7F87E000u) f |= 0x80000000u;
        cpu->cop2_c[31] = f;
        return;
    }
    cpu->cop2_c[reg] = val;
}

/* Recompiled entry point (weakly stubbed in runtime, overridden by recomp) */
void ps1_recomp_entry(Ps1Cpu *cpu);

#ifdef __cplusplus
}
#endif

#endif /* PS1_CPU_H */
