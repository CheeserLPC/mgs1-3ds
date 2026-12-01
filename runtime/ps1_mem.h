#ifndef PS1_MEM_H
#define PS1_MEM_H

#include "ps1_cpu.h"
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS1_RAM_SIZE     (2u * 1024u * 1024u)
#define PS1_RAM_MASK     (PS1_RAM_SIZE - 1u)
#define PS1_SCRATCH_SIZE 1024u
#define PS1_SCRATCH_MASK (PS1_SCRATCH_SIZE - 1u)

/* Guest memory read/write */
u8   ps1_r8(Ps1Cpu *cpu, u32 addr);
u16  ps1_r16(Ps1Cpu *cpu, u32 addr);
u32  ps1_r32(Ps1Cpu *cpu, u32 addr);

void ps1_w8(Ps1Cpu *cpu, u32 addr, u32 val);
void ps1_w16(Ps1Cpu *cpu, u32 addr, u32 val);
void ps1_w32(Ps1Cpu *cpu, u32 addr, u32 val);

#ifdef PS1_INLINE_MEM
static inline u8 ps1_r8_inl(Ps1Cpu *cpu, u32 addr) {
    if (__builtin_expect(addr >= 0xFFFE0000u, 0)) {
        return 0;
    }
    u32 phys = addr & 0x1FFFFFFFu;
    if (__builtin_expect(phys < 0x00800000u, 1)) {
        return cpu->ram[phys & PS1_RAM_MASK];
    }
    if (__builtin_expect(phys >= 0x1F800000u && phys < 0x1F800400u, 0)) {
        return cpu->scratch[phys & PS1_SCRATCH_MASK];
    }
    return (ps1_r8)(cpu, addr);
}

static inline void ps1_w8_inl(Ps1Cpu *cpu, u32 addr, u32 val) {
    if (__builtin_expect(addr >= 0xFFFE0000u, 0)) return;
    if (__builtin_expect(cpu->cop0[12] & 0x00010000u, 0)) return;
    u32 phys = addr & 0x1FFFFFFFu;
    if (__builtin_expect(phys < 0x00800000u, 1)) {
        cpu->ram[phys & PS1_RAM_MASK] = (u8)val;
        return;
    }
    if (__builtin_expect(phys >= 0x1F800000u && phys < 0x1F800400u, 0)) {
        cpu->scratch[phys & PS1_SCRATCH_MASK] = (u8)val;
        return;
    }
    (ps1_w8)(cpu, addr, val);
}

static inline void ps1_w16_inl(Ps1Cpu *cpu, u32 addr, u32 val) {
    if (__builtin_expect(addr >= 0xFFFE0000u, 0)) return;
    if (__builtin_expect(cpu->cop0[12] & 0x00010000u, 0)) return;
    u32 phys = addr & 0x1FFFFFFFu;
    u16 v16 = (u16)val;
    if (__builtin_expect(phys < 0x00800000u, 1)) {
        memcpy(cpu->ram + (phys & PS1_RAM_MASK), &v16, sizeof(v16));
        return;
    }
    if (__builtin_expect(phys >= 0x1F800000u && phys < 0x1F800400u, 0)) {
        memcpy(cpu->scratch + (phys & PS1_SCRATCH_MASK), &v16, sizeof(v16));
        return;
    }
    (ps1_w16)(cpu, addr, val);
}

static inline void ps1_w32_inl(Ps1Cpu *cpu, u32 addr, u32 val) {
    if (__builtin_expect(addr >= 0xFFFE0000u, 0)) return;
    if (__builtin_expect(cpu->cop0[12] & 0x00010000u, 0)) return;
    u32 phys = addr & 0x1FFFFFFFu;
    if (__builtin_expect(phys < 0x00800000u, 1)) {
        memcpy(cpu->ram + (phys & PS1_RAM_MASK), &val, sizeof(val));
        return;
    }
    if (__builtin_expect(phys >= 0x1F800000u && phys < 0x1F800400u, 0)) {
        memcpy(cpu->scratch + (phys & PS1_SCRATCH_MASK), &val, sizeof(val));
        return;
    }
    (ps1_w32)(cpu, addr, val);
}

#define ps1_r8  ps1_r8_inl
#define ps1_w8  ps1_w8_inl
#define ps1_w16 ps1_w16_inl
#define ps1_w32 ps1_w32_inl
#endif

/* Helper: translate guest RAM address (KUSEG/KSEG0/KSEG1) to host pointer, or NULL if not RAM */
static inline u8 *ps1_ram_ptr(Ps1Cpu *cpu, u32 addr) {
    u32 phys = addr & 0x1FFFFFFFu;
    if (phys < 0x00800000u) {
        return cpu->ram + (phys & PS1_RAM_MASK);
    }
    if (phys >= 0x1F800000u && phys < 0x1F800400u) {
        return cpu->scratch + (phys & PS1_SCRATCH_MASK);
    }
    return NULL;
}

/* MMIO dispatch (0x1F801000 .. 0x1F802FFF) */
void ps1_mmio_init(Ps1Cpu *cpu);
u32  ps1_mmio_read(Ps1Cpu *cpu, u32 phys_addr, int size);
void ps1_mmio_write(Ps1Cpu *cpu, u32 phys_addr, u32 val, int size);
void ps1_pump_vblank(Ps1Cpu *cpu);
void ps1_cd_tick(Ps1Cpu *cpu);
void ps1_spu_tick(Ps1Cpu *cpu);
int  ps1_mmio_consume_gfx_dirty(void);
extern u8 g_ps1_has_pending_ot;
void ps1_mmio_flush_pending_ot(Ps1Cpu *cpu);
extern int g_ps1_dma_irq_depth;
void ps1_dma_irq_dispatch(Ps1Cpu *cpu);

#ifdef __cplusplus
}
#endif

#endif /* PS1_MEM_H */
