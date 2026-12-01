#include "ps1_mem.h"
#include "ps1_pal_shim.h"
#include "mgs_addrs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PS1_HAVE_PAL_3DS
void pal_audio_pump(void);
int  pal_audio_pump_one(void);
int  pal_memcard_is_present(int port);
int  pal_memcard_read_sector(int port, u32 sector, u8 *buf);
int  pal_memcard_write_sector(int port, u32 sector, const u8 *buf);
int  pal_memcard_flush(int port);
#else
int  pal_audio_pump_one(void);
#endif

int g_ps1_cur_thread = 0;

#define MAX_BIOS_EVENTS 32
#define MAX_BIOS_THREADS 16
#define FIBER_STACK_WORDS 16384
#define MAX_MC_FDS 8
#define MC_FD_BASE 3
#define MC_SECTOR_SIZE 128u
#define MC_BLOCK_SECTORS 64u
#define MC_BLOCK_BYTES (MC_SECTOR_SIZE * MC_BLOCK_SECTORS)
#define MC_USER_BLOCKS 15u

typedef struct {
    u8   used;
    int  port;
    u32  first_block; /* 0..14 (directory sector 1..15) */
    u32  file_size;
    u32  pos;
} McFileDesc;

typedef struct {
    u8   active;
    int  port;
    u32  next_block;
    char pattern[24];
} McDirSearch;

typedef struct {
    u32 class_id;
    u32 spec;
    u32 mode;
    u32 func;
    u8  active;
    u8  enabled;
    u8  ready;
} Ps1Event;

typedef struct {
    u8   active;
    u8   started;
    u32  pc;
    u32  sp;
    u32  gp;
    u32 *host_stack;
    u32 *host_sp;
    u32  mips_regs[32];
    u32  mips_hi;
    u32  mips_lo;
    u32  crit_depth;
    u32  cop0_sr;
} Ps1Thread;

static struct {
    Ps1Event events[MAX_BIOS_EVENTS];
    Ps1Thread threads[MAX_BIOS_THREADS];
    int cur_thread;
    Ps1Cpu *fiber_cpu;
    u32 rand_state;
    u32 heap_ptr;
    u32 pad_buf1;
    u32 pad_siz1;
    u32 pad_buf2;
    u32 pad_siz2;
    u8  pad_started;
    u32 crit_depth;
    u32 int_rp_head;
    u32 vblank_ticks;
    u8  in_vbl;
    u8  in_audio;
    McFileDesc mc_fds[MAX_MC_FDS];
    McDirSearch mc_dir;
} g_bios;

#ifdef __arm__
__attribute__((naked)) static void ps1_fiber_swap(u32 **old_sp, u32 *new_sp) {
    __asm__ volatile (
        "push {r4-r11, lr}\n"
        "str  sp, [r0]\n"
        "mov  sp, r1\n"
        "pop  {r4-r11, pc}\n"
    );
}
#else
static void ps1_fiber_swap(u32 **old_sp, u32 *new_sp) {
    (void)old_sp; (void)new_sp;
}
#endif

static void ps1_switch_fiber(Ps1Cpu *cpu, int prev, int next) {
    static int s_sw_logs = 0;
    s_sw_logs++;
    if (s_sw_logs <= 15 || s_sw_logs == 50 || s_sw_logs == 200) {
        pal_3ds_log("[SW #%d] %d -> %d (ra=0x%08X sp=0x%08X)\n",
                     s_sw_logs, prev, next, cpu->r[31], cpu->r[29]);
    }
    if (next == 0) {
        pal_3ds_log("[TH -> 0!] from=%d a0=0x%08X pc=0x%08X ra=0x%08X\n",
                     prev, cpu->r[4], cpu->pc, cpu->r[31]);
    }
    Ps1Thread *tp = &g_bios.threads[prev];
    Ps1Thread *tn = &g_bios.threads[next];
    memcpy(tp->mips_regs, cpu->r, sizeof(tp->mips_regs));
    tp->mips_hi = cpu->hi;
    tp->mips_lo = cpu->lo;
    tp->crit_depth = g_bios.crit_depth;
    tp->cop0_sr = cpu->cop0[12];

    memcpy(cpu->r, tn->mips_regs, sizeof(cpu->r));
    cpu->hi = tn->mips_hi;
    cpu->lo = tn->mips_lo;
    g_bios.crit_depth = tn->crit_depth;
    cpu->cop0[12] = tn->cop0_sr;

    g_bios.cur_thread = next;
    g_ps1_cur_thread = next;
    g_bios.in_audio = 0;
    g_bios.fiber_cpu = cpu;
    ps1_fiber_swap(&tp->host_sp, tn->host_sp);
}

static void ps1_fiber_trampoline(void) {
    Ps1Thread *t = &g_bios.threads[g_bios.cur_thread];
    Ps1Cpu *cpu = g_bios.fiber_cpu;
    cpu->r[28] = t->gp;
    cpu->r[29] = t->sp;
    cpu->r[30] = t->sp;
    cpu->r[31] = 0x80000000u;
    cpu->pc    = t->pc;
    ps1_call_indirect(cpu, t->pc);
    pal_3ds_log("[BIOS] thread %d returned (pc=0x%08X)\n", g_bios.cur_thread, t->pc);
    /* Yield back to thread 0 if a thread ever returns */
    if (g_bios.cur_thread != 0) {
        int prev = g_bios.cur_thread;
        g_bios.cur_thread = 0;
        g_ps1_cur_thread = 0;
        ps1_fiber_swap(&g_bios.threads[prev].host_sp, g_bios.threads[0].host_sp);
    }
}

void ps1_bios_init(Ps1Cpu *cpu) {
    for (int i = 0; i < MAX_BIOS_THREADS; i++) {
        free(g_bios.threads[i].host_stack);
    }
    memset(&g_bios, 0, sizeof(g_bios));
    g_bios.threads[0].active = 1;
    g_bios.threads[0].started = 1;
    g_bios.threads[0].cop0_sr = 0x0401u;
    if (cpu) cpu->cop0[12] = 0x0401u;
    g_bios.cur_thread = 0;
    g_ps1_cur_thread = 0;
    g_bios.fiber_cpu = cpu;
    g_bios.rand_state = 1u;
    g_bios.heap_ptr = 0x80100000u;

    /* Populate fake C0 BIOS table at 0x80000600 for GetC0Table() (B0:56) */
    for (u32 i = 0; i < 32u; i++) {
        ps1_w32(cpu, 0x80000600u + i * 4u, 0x8000C000u + i * 4u);
    }

    /* Populate PS1 Table of Tables (ToT) at 0x80000100 for MTS task switching */
    /* TCBH at 0x80000800, TCB[16] (192 bytes each) at 0x80001000 */
    ps1_w32(cpu, 0x80000108u, 0x80000800u);
    ps1_w32(cpu, 0x80000110u, 0x80001000u);
    ps1_w32(cpu, 0x80000800u, 0x80001000u);

    /* Populate PS1 BIOS DCB table (ToT[10] at 0x80000150/0x80000154) with a "bu"
     * Memory Card device entry at 0x80000500 (80 bytes) so libapi's firstfile()
     * wrapper finds the "bu" device and dispatches to B0:0x42 instead of returning NULL. */
    ps1_w32(cpu, 0x80000500u, 0x80000560u); /* dcb->name = "bu" */
    ps1_w8(cpu, 0x80000560u, 'b');
    ps1_w8(cpu, 0x80000561u, 'u');
    ps1_w8(cpu, 0x80000562u, '\0');
    ps1_w32(cpu, 0x80000150u, 0x80000500u); /* DCB table ptr */
    ps1_w32(cpu, 0x80000154u, 80u);         /* DCB table size (1 entry) */
}

/* Helper: read a NUL-terminated string from guest memory */
static void guest_read_str(Ps1Cpu *cpu, u32 addr, char *out, size_t max_len) {
    if (!addr || max_len == 0) {
        if (max_len) out[0] = '\0';
        return;
    }
    size_t i = 0;
    while (i + 1 < max_len) {
        u8 c = ps1_r8(cpu, addr + (u32)i);
        out[i] = (char)c;
        if (c == '\0') return;
        i++;
    }
    out[i] = '\0';
}

/* Guest printf formatter supporting common format specifiers */
static void bios_printf(Ps1Cpu *cpu) {
    u32 fmt_addr = cpu->r[4];
    if (!fmt_addr) return;

    char out[512];
    size_t pos = 0;
    u32 arg_idx = 1; /* 0=a0(fmt), 1=a1, 2=a2, 3=a3, >=4 on stack */

    #define NEXT_ARG() \
        ((arg_idx < 4u) ? cpu->r[4u + arg_idx++] : ps1_r32(cpu, cpu->r[29] + (arg_idx++ * 4u)))

    u32 fi = 0;
    for (;;) {
        u8 ch = ps1_r8(cpu, fmt_addr + fi++);
        if (ch == '\0' || pos + 1 >= sizeof(out)) break;
        if (ch != '%') {
            out[pos++] = (char)ch;
            continue;
        }
        char spec_buf[32];
        size_t si = 0;
        spec_buf[si++] = '%';
        u8 sp = 0;
        while (si + 2 < sizeof(spec_buf)) {
            sp = ps1_r8(cpu, fmt_addr + fi++);
            if (sp == '\0') break;
            spec_buf[si++] = (char)sp;
            if ((sp >= 'a' && sp <= 'z') || (sp >= 'A' && sp <= 'Z') || sp == '%') {
                break;
            }
        }
        spec_buf[si] = '\0';
        if (sp == '%') {
            out[pos++] = '%';
        } else if (sp == 's') {
            u32 s_addr = NEXT_ARG();
            char tmp[256];
            guest_read_str(cpu, s_addr, tmp, sizeof(tmp));
            int n = snprintf(out + pos, sizeof(out) - pos, "%s", tmp);
            if (n > 0) pos += (size_t)n;
        } else if (sp == 'c') {
            u32 c = NEXT_ARG();
            out[pos++] = (char)(c & 0xFFu);
        } else if (sp == 'd' || sp == 'i' || sp == 'u' || sp == 'x' || sp == 'X' || sp == 'p' || sp == 'o') {
            u32 v = NEXT_ARG();
            int n = snprintf(out + pos, sizeof(out) - pos, spec_buf, v);
            if (n > 0) pos += (size_t)n;
        } else {
            out[pos++] = (char)sp;
        }
        if (pos >= sizeof(out) - 1) {
            pos = sizeof(out) - 1;
            break;
        }
    }
    #undef NEXT_ARG

    out[pos] = '\0';
    pal_3ds_log("%s", out);
    cpu->r[2] = (u32)pos;
}

static void update_pad_buffers(Ps1Cpu *cpu) {
    u16 p0_btns = pal_pad_read(0);
    int active_port = pal_pad_get_active_port();
    u16 btns = (active_port == 0) ? p0_btns : pal_pad_read(active_port);
    u8 lx = 128, ly = 128, rx = 128, ry = 128;
    extern void pal_pad_read_analog(int port, u8 *lx, u8 *ly, u8 *rx, u8 *ry);
    pal_pad_read_analog(active_port, &lx, &ly, &rx, &ry);

    /* MGS1 native MTS pad buffers: 0x800C14E0 (MTS_PAD_IN[2]) and 0x800C1480 (PAD_RECV_BUF[2]) */
    if (cpu && cpu->ram) {
        u32 act_in   = MGS_ADDR_MTS_PAD_IN + (u32)active_port * 8u;
        u32 act_recv = MGS_ADDR_MTS_PAD_RECV + (u32)active_port * 0x20u;
        u32 off_in   = MGS_ADDR_MTS_PAD_IN + (u32)(1 - active_port) * 8u;
        u32 off_recv = MGS_ADDR_MTS_PAD_RECV + (u32)(1 - active_port) * 0x20u;

        /* Active port: DualShock analog pad */
        ps1_w16(cpu, act_in + 0u, 2u);      /* flag = MTS_PAD_ANALOG */
        ps1_w16(cpu, act_in + 2u, btns);    /* button (active-low) */
        ps1_w8(cpu,  act_in + 4u, rx);      /* rx (C-Stick X) */
        ps1_w8(cpu,  act_in + 5u, ry);      /* ry (C-Stick Y) */
        ps1_w8(cpu,  act_in + 6u, lx);      /* lx (Circle Pad X) */
        ps1_w8(cpu,  act_in + 7u, ly);      /* ly (Circle Pad Y) */

        /* Active port raw recv buffer */
        ps1_w8(cpu,  act_recv + 0u, 0x00u); /* result = success */
        ps1_w8(cpu,  act_recv + 1u, 0x73u); /* type_size = DualShock analog */
        ps1_w8(cpu,  act_recv + 2u, (u8)((btns >> 8) & 0xFFu));
        ps1_w8(cpu,  act_recv + 3u, (u8)(btns & 0xFFu));
        ps1_w8(cpu,  act_recv + 4u, rx);
        ps1_w8(cpu,  act_recv + 5u, ry);
        ps1_w8(cpu,  act_recv + 6u, lx);
        ps1_w8(cpu,  act_recv + 7u, ly);

        /* Inactive port: disconnected */
        ps1_w16(cpu, off_in + 0u, 0u);      /* flag = MTS_PAD_INACTIVE */
        ps1_w16(cpu, off_in + 2u, 0xFFFFu); /* button = nothing pressed */
        ps1_w8(cpu,  off_in + 4u, 128u);
        ps1_w8(cpu,  off_in + 5u, 128u);
        ps1_w8(cpu,  off_in + 6u, 128u);
        ps1_w8(cpu,  off_in + 7u, 128u);
        ps1_w8(cpu,  off_recv + 0u, 0xFFu); /* result = disconnected */
    }

    /* Standard BIOS InitPAD buffers (if active) */
    if (g_bios.pad_started) {
        u32 act_buf = (active_port == 0) ? g_bios.pad_buf1 : g_bios.pad_buf2;
        u32 act_siz = (active_port == 0) ? g_bios.pad_siz1 : g_bios.pad_siz2;
        u32 off_buf = (active_port == 0) ? g_bios.pad_buf2 : g_bios.pad_buf1;
        u32 off_siz = (active_port == 0) ? g_bios.pad_siz2 : g_bios.pad_siz1;
        if (act_buf && act_siz >= 4u) {
            ps1_w8(cpu, act_buf + 0u, 0x00u);
            ps1_w8(cpu, act_buf + 1u, 0x41u);
            ps1_w8(cpu, act_buf + 2u, (u8)((btns >> 8) & 0xFFu));
            ps1_w8(cpu, act_buf + 3u, (u8)(btns & 0xFFu));
        }
        if (off_buf && off_siz >= 4u) {
            ps1_w8(cpu, off_buf + 0u, 0xFFu);
        }
    }
}

void ps1_bios_refresh_pad(Ps1Cpu *cpu) {
    update_pad_buffers(cpu);
}

static void bios_deliver_event(Ps1Cpu *cpu, u32 cls, u32 spec);

static inline int ps1_irq_disabled(const Ps1Cpu *cpu) {
    return (g_bios.crit_depth > 0u) || ((cpu->cop0[12] & 0x0401u) != 0x0401u);
}

void ps1_pump_audio(Ps1Cpu *cpu) {
    extern int g_ps1_cd_irq_depth;
    if (!cpu || !cpu->ram || g_bios.in_vbl || g_bios.in_audio || g_ps1_cd_irq_depth > 0 || g_ps1_dma_irq_depth > 0 || ps1_irq_disabled(cpu)) return;
    u32 tcb1 = ps1_r32(cpu, MGS_ADDR_MTS_TCB + 32u + 24u);
    u32 idx1 = tcb1 & 0xFFu;
    if ((tcb1 & 0xFF000000u) == 0xFF000000u && idx1 > 0u && idx1 < MAX_BIOS_THREADS &&
        g_bios.cur_thread == (int)idx1) {
        return;
    }

    extern int pal_audio_spu_irq_masked(void);
    extern void ps1_bios_dispatch_irq_tcb(Ps1Cpu *cpu);
    for (int _pass = 0; _pass < 16; _pass++) {
        if (g_bios.in_vbl || g_bios.in_audio || g_ps1_cd_irq_depth > 0 || g_ps1_dma_irq_depth > 0 || ps1_irq_disabled(cpu)) break;
        g_bios.in_audio = 1;
        u32 saved_r[32];
        memcpy(saved_r, cpu->r, sizeof(saved_r));
        u32 saved_hi = cpu->hi;
        u32 saved_lo = cpu->lo;
        u32 saved_crit = g_bios.crit_depth;
        u32 saved_sr = cpu->cop0[12];
        u32 prev_tcb = ps1_r32(cpu, 0x80000800u);

        int switched = 0;
        for (int _a = 0; _a < 64; _a++) {
            ps1_spu_tick(cpu);
            if (ps1_r32(cpu, 0x80000800u) != prev_tcb) { switched = 1; break; }
            if (pal_audio_spu_irq_masked()) break;
            int _did = pal_audio_pump_one();
            ps1_spu_tick(cpu);
            if (ps1_r32(cpu, 0x80000800u) != prev_tcb) { switched = 1; break; }
            if (!_did || pal_audio_spu_irq_masked()) break;
        }
        if (!switched) {
            ps1_spu_tick(cpu);
            if (ps1_r32(cpu, 0x80000800u) != prev_tcb) { switched = 1; }
        }

        memcpy(cpu->r, saved_r, sizeof(cpu->r));
        cpu->hi = saved_hi;
        cpu->lo = saved_lo;
        g_bios.crit_depth = saved_crit;
        cpu->cop0[12] = saved_sr;
        g_bios.in_audio = 0;

        if (switched) {
            ps1_bios_dispatch_irq_tcb(cpu);
            continue;
        }
        break;
    }
}

static u32 s_vbl_blocked = 0;

void ps1_pump_vblank(Ps1Cpu *cpu) {
    extern int g_ps1_cd_irq_depth;
    if (!cpu || !cpu->ram) return;
    if (g_bios.in_vbl || g_bios.in_audio || g_ps1_cd_irq_depth > 0 || g_ps1_dma_irq_depth > 0 || ps1_irq_disabled(cpu)) {
        if (!g_bios.in_vbl && ++s_vbl_blocked == 180u) {
            pal_3ds_log("[VBL BLOCKED] in_vbl=%u in_audio=%u crit=%u sr=0x%04X cur=%d ra=0x%08X pc=0x%08X\n",
                        g_bios.in_vbl, g_bios.in_audio, g_bios.crit_depth, cpu->cop0[12] & 0xFFFFu,
                        g_bios.cur_thread, cpu->r[31], cpu->pc);
        }
        return;
    }
    s_vbl_blocked = 0;
    g_bios.in_vbl = 1;

    u32 saved_r[32];
    memcpy(saved_r, cpu->r, sizeof(saved_r));
    u32 saved_hi = cpu->hi;
    u32 saved_lo = cpu->lo;
    u32 saved_sr = cpu->cop0[12];

    g_bios.vblank_ticks++;
    u32 prev_tcb = ps1_r32(cpu, 0x80000800u);
    update_pad_buffers(cpu);
    ps1_cd_tick(cpu);
    ps1_dma_irq_dispatch(cpu);
    ps1_w32(cpu, 0x1F801070u, ps1_r32(cpu, 0x1F801070u) | 1u); /* I_STAT |= VBlank */

    u32 vbl_cb = ps1_r32(cpu, MGS_ADDR_IRQ_CB_TABLE);
    static int s_vbl_logs = 0;
    if (s_vbl_logs < 5 || g_bios.vblank_ticks == 50u || g_bios.vblank_ticks == 200u ||
        g_bios.vblank_ticks == 400u || g_bios.vblank_ticks == 700u || g_bios.vblank_ticks == 1000u ||
        g_bios.vblank_ticks == 1500u || (g_bios.vblank_ticks >= 2000u && (g_bios.vblank_ticks % 1000u) == 0u)) {
        s_vbl_logs++;
        pal_3ds_log("[VBL] tick=%u cb=0x%08X cnt=0x%08X ra=0x%08X cur=%d tcb=0x%08X\n",
                     g_bios.vblank_ticks, vbl_cb, ps1_r32(cpu, 0x800AB160u), cpu->r[31],
                     g_bios.cur_thread, prev_tcb);
    }
    if (vbl_cb >= 0x80010000u && vbl_cb < 0x80200000u) {
        ps1_call_indirect(cpu, vbl_cb);
    }

    if (g_bios.int_rp_head) {
        u32 node = g_bios.int_rp_head;
        int guard = 0;
        while (node && guard++ < 8) {
            u32 fn1 = ps1_r32(cpu, node + 4u);
            u32 fn2 = ps1_r32(cpu, node + 8u);
            if (fn1) {
                ps1_call_indirect(cpu, fn1);
                if (cpu->r[2] && fn2) {
                    ps1_call_indirect(cpu, fn2);
                }
            } else if (fn2) {
                ps1_call_indirect(cpu, fn2);
            }
            node = ps1_r32(cpu, node);
        }
    }

    static u32 s_stale_vbls = 0;
    static u32 s_prev_ot_cnt = 0;
    extern u32 pal_gfx_get_ot_count(void) __attribute__((weak));
    u32 cur_ot_cnt = pal_gfx_get_ot_count ? pal_gfx_get_ot_count() : g_bios.vblank_ticks;
    if (g_ps1_has_pending_ot) {
        ps1_mmio_flush_pending_ot(cpu);
    }
    if (ps1_mmio_consume_gfx_dirty() || pal_gfx_has_dirty_dispbuf()) {
        pal_gfx_end_frame();
        pal_gfx_begin_frame();
    }
    if (cur_ot_cnt != s_prev_ot_cnt) {
        s_prev_ot_cnt = cur_ot_cnt;
        s_stale_vbls = 0;
    } else if (g_bios.vblank_ticks > 300u) {
        s_stale_vbls++;
        if (s_stale_vbls == 300u) {
            pal_3ds_log("[STALL vbl=%u] cur=%d prev=%08X next=%08X ra=%08X crit=%u act=%u rdy=%X cd_st=%02X\n",
                        g_bios.vblank_ticks, g_bios.cur_thread, prev_tcb, ps1_r32(cpu, 0x80000800u),
                        cpu->r[31], g_bios.crit_depth, ps1_r32(cpu, MGS_ADDR_MTS_ACT),
                        ps1_r32(cpu, MGS_ADDR_MTS_RDY), ps1_r8(cpu, MGS_ADDR_CD_STATUS));
            for (u32 t = 0; t < 11u; t++) {
                u32 base = MGS_ADDR_MTS_TCB + t * 32u;
                u8 st = ps1_r8(cpu, base + 0u);
                u32 tid = ps1_r32(cpu, base + 24u);
                if (st != 0 || tid != 0) {
                    u32 ti = tid & 0xFFu;
                    u32 tra = (ti > 0u && ti < MAX_BIOS_THREADS && g_bios.threads[ti].active)
                              ? g_bios.threads[ti].mips_regs[31] : 0u;
                    u32 tsp = (ti > 0u && ti < MAX_BIOS_THREADS && g_bios.threads[ti].active)
                              ? g_bios.threads[ti].mips_regs[29] : 0u;
                    u32 cra = (tsp >= 0x80010000u && tsp < 0x80200000u)
                              ? ps1_r32(cpu, tsp + 24u) : 0u;
                    pal_3ds_log("  M[%u]: st=%u tid=%08X w1=%08X w2=%08X ra=%08X cra=%08X\n",
                                t, st, tid, ps1_r32(cpu, base + 4u), ps1_r32(cpu, base + 8u), tra, cra);
                }
            }
        }
    }
    pal_vsync_wait();

    if (g_bios.vblank_ticks >= 5u && ps1_r8(cpu, MGS_ADDR_CD_STATUS) == 0u) {
        ps1_w8(cpu, MGS_ADDR_CD_STATUS, 2u); /* CdlComplete */
    }

    static u32 s_prev_str_st = 0;
    static int s_str_logs = 0;
    u32 cur_str_st = ps1_r32(cpu, 0x800BF16Cu);
    if (cur_str_st != s_prev_str_st && s_str_logs < 60) {
        s_str_logs++;
        pal_3ds_log("[STR vbl=%u] %u -> %u act=%u rdy=%X\n",
                    g_bios.vblank_ticks, s_prev_str_st, cur_str_st,
                    ps1_r32(cpu, MGS_ADDR_MTS_ACT), ps1_r32(cpu, MGS_ADDR_MTS_RDY));
    }
    s_prev_str_st = cur_str_st;

    static int s_desync_logged = 0;
    if (!s_desync_logged && ps1_r8(cpu, MGS_ADDR_MTS_TCB + 3u * 32u) == 4u &&
        g_bios.threads[3].active && g_bios.threads[3].mips_regs[31] == 0x800897F4u) {
        s_desync_logged = 1;
        pal_3ds_log("[DESYNC vbl=%u] M[3].st=4 at 800897F4! cur=%d act=%u rdy=%X next=%08X\n",
                    g_bios.vblank_ticks, g_bios.cur_thread,
                    ps1_r32(cpu, MGS_ADDR_MTS_ACT), ps1_r32(cpu, MGS_ADDR_MTS_RDY),
                    ps1_r32(cpu, 0x80000800u));
    }

    u32 next_tcb = ps1_r32(cpu, 0x80000800u);

    /* Restore preempted thread's MIPS registers before returning or swapping */
    memcpy(cpu->r, saved_r, sizeof(cpu->r));
    cpu->hi = saved_hi;
    cpu->lo = saved_lo;
    cpu->cop0[12] = saved_sr;
    g_bios.in_vbl = 0;

    /* Pump audio every VBlank (60 Hz) before dispatching VBL target so NDSP never starves */
    ps1_pump_audio(cpu);
    next_tcb = ps1_r32(cpu, 0x80000800u);

    /* If MTS switched TCBH->entry inside IRQ/VSyncCallback, swap to that fiber! */
    if (next_tcb >= 0x80001000u) {
        u32 next_idx = (next_tcb - 0x80001000u) / 0xC0u;
        if (next_idx > 0 && next_idx < MAX_BIOS_THREADS && g_bios.threads[next_idx].active && (int)next_idx != g_bios.cur_thread) {
            ps1_switch_fiber(cpu, g_bios.cur_thread, (int)next_idx);
        }
    } else if (g_bios.cur_thread == 2) {
        u32 act = ps1_r32(cpu, MGS_ADDR_MTS_ACT);
        u32 rdy = ps1_r32(cpu, MGS_ADDR_MTS_RDY) & 0x7FFu;
        if (act >= 11u && rdy != 0u) {
            for (u32 t = 0; t < 11u; t++) {
                if (rdy & (1u << t)) { act = t; break; }
            }
            ps1_w32(cpu, MGS_ADDR_MTS_ACT, act);
        }
        if (act < 11u) {
            u32 tid = ps1_r32(cpu, MGS_ADDR_MTS_TCB + act * 32u + 24u);
            u32 next_idx = tid & 0xFFu;
            if (next_idx > 0 && next_idx < MAX_BIOS_THREADS && g_bios.threads[next_idx].active && (int)next_idx != g_bios.cur_thread) {
                ps1_w32(cpu, 0x80000800u, 0x80001000u + next_idx * 0xC0u);
                ps1_switch_fiber(cpu, g_bios.cur_thread, (int)next_idx);
            }
        }
    }
}

void ps1_bios_a0(Ps1Cpu *cpu) {
    u32 fn = cpu->r[9] & 0xFFu;
    static int s_a0_logs = 0;
    if (s_a0_logs < 25) { s_a0_logs++; pal_3ds_log("[BIOS A0] fn=0x%02X a0=0x%08X ra=0x%08X\n", fn, cpu->r[4], cpu->r[31]); }
    switch (fn) {
    case 0x15: { /* strcat(dst, src) */
        u32 dst = cpu->r[4], src = cpu->r[5];
        u32 d = dst;
        while (ps1_r8(cpu, d) != 0) d++;
        for (;;) {
            u8 c = ps1_r8(cpu, src++);
            ps1_w8(cpu, d++, c);
            if (c == 0) break;
        }
        cpu->r[2] = dst;
        break;
    }
    case 0x16: { /* strncat(dst, src, n) */
        u32 dst = cpu->r[4], src = cpu->r[5], n = cpu->r[6];
        u32 d = dst;
        while (ps1_r8(cpu, d) != 0) d++;
        for (u32 i = 0; i < n; i++) {
            u8 c = ps1_r8(cpu, src + i);
            ps1_w8(cpu, d++, c);
            if (c == 0) break;
        }
        ps1_w8(cpu, d, 0);
        cpu->r[2] = dst;
        break;
    }
    case 0x17: { /* strcmp(s1, s2) */
        u32 s1 = cpu->r[4], s2 = cpu->r[5];
        s32 res = 0;
        for (;;) {
            u8 c1 = ps1_r8(cpu, s1++);
            u8 c2 = ps1_r8(cpu, s2++);
            if (c1 != c2) { res = (s32)c1 - (s32)c2; break; }
            if (c1 == 0) break;
        }
        cpu->r[2] = (u32)res;
        break;
    }
    case 0x18: { /* strncmp(s1, s2, n) */
        u32 s1 = cpu->r[4], s2 = cpu->r[5], n = cpu->r[6];
        s32 res = 0;
        for (u32 i = 0; i < n; i++) {
            u8 c1 = ps1_r8(cpu, s1 + i);
            u8 c2 = ps1_r8(cpu, s2 + i);
            if (c1 != c2) { res = (s32)c1 - (s32)c2; break; }
            if (c1 == 0) break;
        }
        cpu->r[2] = (u32)res;
        break;
    }
    case 0x19: { /* strcpy(dst, src) */
        u32 dst = cpu->r[4], src = cpu->r[5];
        u32 i = 0;
        for (;;) {
            u8 c = ps1_r8(cpu, src + i);
            ps1_w8(cpu, dst + i, c);
            if (c == 0) break;
            i++;
        }
        cpu->r[2] = dst;
        break;
    }
    case 0x1A: { /* strncpy(dst, src, n) */
        u32 dst = cpu->r[4], src = cpu->r[5], n = cpu->r[6];
        u32 i = 0;
        for (; i < n; i++) {
            u8 c = ps1_r8(cpu, src + i);
            ps1_w8(cpu, dst + i, c);
            if (c == 0) {
                for (i++; i < n; i++) ps1_w8(cpu, dst + i, 0);
                break;
            }
        }
        cpu->r[2] = dst;
        break;
    }
    case 0x1B: { /* strlen(s) */
        u32 s = cpu->r[4], len = 0;
        if (s) {
            while (ps1_r8(cpu, s + len) != 0) len++;
        }
        cpu->r[2] = len;
        break;
    }
    case 0x1E: { /* strchr(s, c) */
        u32 s = cpu->r[4];
        u8 target = (u8)cpu->r[5];
        cpu->r[2] = 0;
        for (;;) {
            u8 c = ps1_r8(cpu, s);
            if (c == target) { cpu->r[2] = s; break; }
            if (c == 0) break;
            s++;
        }
        break;
    }
    case 0x27: { /* bzero(dst, n) */
        u32 dst = cpu->r[4], n = cpu->r[5];
        for (u32 i = 0; i < n; i++) ps1_w8(cpu, dst + i, 0);
        break;
    }
    case 0x2A: { /* memcpy(dst, src, n) */
        u32 dst = cpu->r[4], src = cpu->r[5], n = cpu->r[6];
        for (u32 i = 0; i < n; i++) ps1_w8(cpu, dst + i, ps1_r8(cpu, src + i));
        cpu->r[2] = dst;
        break;
    }
    case 0x2B: { /* memset(dst, c, n) */
        u32 dst = cpu->r[4], c = cpu->r[5], n = cpu->r[6];
        for (u32 i = 0; i < n; i++) ps1_w8(cpu, dst + i, c);
        cpu->r[2] = dst;
        break;
    }
    case 0x2C: { /* memmove(dst, src, n) */
        u32 dst = cpu->r[4], src = cpu->r[5], n = cpu->r[6];
        if (dst < src) {
            for (u32 i = 0; i < n; i++) ps1_w8(cpu, dst + i, ps1_r8(cpu, src + i));
        } else if (dst > src) {
            for (u32 i = n; i > 0; i--) ps1_w8(cpu, dst + i - 1u, ps1_r8(cpu, src + i - 1u));
        }
        cpu->r[2] = dst;
        break;
    }
    case 0x2D: { /* memcmp(s1, s2, n) */
        u32 s1 = cpu->r[4], s2 = cpu->r[5], n = cpu->r[6];
        s32 res = 0;
        for (u32 i = 0; i < n; i++) {
            u8 c1 = ps1_r8(cpu, s1 + i), c2 = ps1_r8(cpu, s2 + i);
            if (c1 != c2) { res = (s32)c1 - (s32)c2; break; }
        }
        cpu->r[2] = (u32)res;
        break;
    }
    case 0x2F: /* rand() */
        g_bios.rand_state = g_bios.rand_state * 1103515245u + 12345u;
        cpu->r[2] = (g_bios.rand_state >> 16) & 0x7FFFu;
        break;
    case 0x30: /* srand(seed) */
        g_bios.rand_state = cpu->r[4];
        break;
    case 0x33: { /* malloc(size) */
        u32 sz = (cpu->r[4] + 7u) & ~7u;
        u32 ptr = g_bios.heap_ptr;
        g_bios.heap_ptr += sz;
        cpu->r[2] = ptr;
        break;
    }
    case 0x34: /* free(ptr) */
        break;
    case 0x39: /* InitHeap(addr, size) */
        g_bios.heap_ptr = (cpu->r[4] + 7u) & ~7u;
        break;
    case 0x3C: /* putchar(c) */
        pal_3ds_log("%c", (char)(cpu->r[4] & 0xFFu));
        cpu->r[2] = cpu->r[4];
        break;
    case 0x3E: { /* puts(s) */
        char tmp[256];
        guest_read_str(cpu, cpu->r[4], tmp, sizeof(tmp));
        pal_3ds_log("%s\n", tmp);
        cpu->r[2] = 0;
        break;
    }
    case 0x3F: /* printf(...) */
        bios_printf(cpu);
        break;
    case 0x44: /* FlushCache() */
        break;
    case 0x4B: /* VSync / frame pump */
        update_pad_buffers(cpu);
        if (ps1_mmio_consume_gfx_dirty()) {
            pal_gfx_end_frame();
            pal_gfx_begin_frame();
        }
        cpu->r[2] = 0;
        break;
    case 0x70: /* _bu_init() */
        cpu->r[2] = 1;
        break;
    case 0x9F: /* SetMem(size) */
        cpu->r[2] = 2u * 1024u * 1024u;
        break;
    case 0xAA: /* _card_clear(chan) */
    case 0xAB: /* _card_info(chan) */
    case 0xAC: { /* _card_load(chan) */
        int port = (cpu->r[4] == 0x10u || cpu->r[4] == 1u) ? 1 : 0;
        u32 spec = pal_memcard_is_present(port) ? 0x0004u : 0x0100u; /* EvSpIOE : EvSpTIMOUT */
        bios_deliver_event(cpu, 0xF0000011u, spec);
        bios_deliver_event(cpu, 0xF4000001u, spec);
        cpu->r[2] = 1;
        break;
    }
    default:
        cpu->r[2] = 0;
        break;
    }
}

static void bios_deliver_event(Ps1Cpu *cpu, u32 cls, u32 spec) {
    for (int i = 0; i < MAX_BIOS_EVENTS; i++) {
        Ps1Event *e = &g_bios.events[i];
        if (e->active && e->enabled && e->class_id == cls && e->spec == spec) {
            e->ready = 1;
            pal_3ds_log("[EVT] cls=0x%08X spec=0x%04X mode=0x%04X fn=0x%08X\n",
                         cls, spec, e->mode, e->func);
            if (e->mode == 0x1000u && e->func >= 0x80010000u && e->func < 0x80200000u) {
                ps1_call_indirect(cpu, e->func);
            }
        }
    }
}

/* =========================================================================
 * PS1 Memory Card Filesystem Helpers (bu00: / bu10:)
 * ========================================================================= */

static u8 mc_xor_checksum(const u8 sec[128]) {
    u8 x = 0;
    for (u32 i = 0; i < 127u; i++) {
        x ^= sec[i];
    }
    return x;
}

static u32 mc_r32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u16 mc_r16_le(const u8 *p) {
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static void mc_w32_le(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
    p[2] = (u8)((v >> 16) & 0xFFu);
    p[3] = (u8)((v >> 24) & 0xFFu);
}

static void mc_w16_le(u8 *p, u16 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
}

/* Parse "bu00:..." or "bu10:..." into port (0 or 1) and filename pointer. */
static int mc_parse_path(const char *path, int *port_out, const char **name_out) {
    if (!path) return 0;
    if ((path[0] == 'b' || path[0] == 'B') &&
        (path[1] == 'u' || path[1] == 'U') &&
        (path[2] == '0' || path[2] == '1') &&
        path[3] == '0' && path[4] == ':') {
        *port_out = (path[2] == '1') ? 1 : 0;
        *name_out = path + 5;
        return 1;
    }
    return 0;
}

static int mc_wildcard_match(const char *pat, const char *str) {
    while (*pat) {
        if (*pat == '*') {
            while (*pat == '*') pat++;
            if (!*pat) return 1;
            while (*str) {
                if (mc_wildcard_match(pat, str)) return 1;
                str++;
            }
            return 0;
        }
        if (*pat == '?') {
            if (!*str) return 0;
        } else if (*pat != *str) {
            return 0;
        }
        pat++;
        str++;
    }
    return (*str == '\0');
}

/* Find a file's starting block (0..14) by exact name. Returns -1 if not found. */
static int mc_find_file(int port, const char *fname, u32 *size_out) {
    u8 sec[128];
    for (u32 b = 0; b < MC_USER_BLOCKS; b++) {
        if (pal_memcard_read_sector(port, 1u + b, sec) != 0) return -1;
        if (sec[0] == 0x51u) {
            char entry_name[21];
            memcpy(entry_name, sec + 0x0A, 20);
            entry_name[20] = '\0';
            if (strncmp(entry_name, fname, 20) == 0) {
                if (size_out) *size_out = mc_r32_le(sec + 4);
                return (int)b;
            }
        }
    }
    return -1;
}

/* Follow block chain from first_block to target block index. */
static int mc_resolve_block(int port, u32 first_block, u32 block_offset) {
    u32 cur = first_block;
    u8 sec[128];
    for (u32 i = 0; i < block_offset; i++) {
        if (cur >= MC_USER_BLOCKS) return -1;
        if (pal_memcard_read_sector(port, 1u + cur, sec) != 0) return -1;
        u16 next = mc_r16_le(sec + 8);
        if (next >= MC_USER_BLOCKS) return -1;
        cur = next;
    }
    return (int)cur;
}

static void mc_fill_direntry(Ps1Cpu *cpu, u32 dir_addr, const u8 sec[128], u32 block_idx) {
    for (u32 i = 0; i < 20u; i++) {
        ps1_w8(cpu, dir_addr + i, sec[0x0Au + i]);
    }
    ps1_w32(cpu, dir_addr + 0x14u, (u32)sec[0]);          /* attr */
    ps1_w32(cpu, dir_addr + 0x18u, mc_r32_le(sec + 4));   /* size */
    ps1_w32(cpu, dir_addr + 0x1Cu, 0u);                   /* next */
    ps1_w32(cpu, dir_addr + 0x20u, block_idx);            /* head */
    ps1_w32(cpu, dir_addr + 0x24u, 0u);                   /* system */
}

static u32 mc_open(Ps1Cpu *cpu, const char *path, u32 mode) {
    int port = 0;
    const char *fname = NULL;
    if (!mc_parse_path(path, &port, &fname) || !fname[0]) {
        return 0xFFFFFFFFu;
    }
    if (!pal_memcard_is_present(port)) {
        return 0xFFFFFFFFu;
    }

    int slot = -1;
    for (int i = 0; i < MAX_MC_FDS; i++) {
        if (!g_bios.mc_fds[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return 0xFFFFFFFFu;

    u32 fsize = 0;
    int first = mc_find_file(port, fname, &fsize);

    if (mode & 0x0200u) { /* O_CREAT */
        if (first >= 0) {
            /* File already exists: reuse existing allocation */
            g_bios.mc_fds[slot].used = 1;
            g_bios.mc_fds[slot].port = port;
            g_bios.mc_fds[slot].first_block = (u32)first;
            g_bios.mc_fds[slot].file_size = fsize;
            g_bios.mc_fds[slot].pos = 0;
            return (u32)(MC_FD_BASE + slot);
        }
        u32 blocks = (mode >> 16) & 0xFFFFu;
        if (blocks == 0u) blocks = 1u;
        if (blocks > MC_USER_BLOCKS) return 0xFFFFFFFFu;

        u32 free_list[MC_USER_BLOCKS];
        u32 found = 0;
        u8 sec[128];
        for (u32 b = 0; b < MC_USER_BLOCKS && found < blocks; b++) {
            if (pal_memcard_read_sector(port, 1u + b, sec) != 0) return 0xFFFFFFFFu;
            if ((sec[0] & 0xF0u) == 0xA0u) {
                free_list[found++] = b;
            }
        }
        if (found < blocks) return 0xFFFFFFFFu;

        fsize = blocks * MC_BLOCK_BYTES;
        for (u32 i = 0; i < blocks; i++) {
            memset(sec, 0, sizeof(sec));
            u32 state = (i == 0u) ? 0x51u : ((i + 1u == blocks) ? 0x53u : 0x52u);
            mc_w32_le(sec + 0, state);
            mc_w32_le(sec + 4, (i == 0u) ? fsize : 0u);
            mc_w16_le(sec + 8, (i + 1u < blocks) ? (u16)free_list[i + 1u] : 0xFFFFu);
            if (i == 0u) {
                strncpy((char *)(sec + 0x0A), fname, 20);
            }
            sec[127] = mc_xor_checksum(sec);
            if (pal_memcard_write_sector(port, 1u + free_list[i], sec) != 0) {
                return 0xFFFFFFFFu;
            }
        }
        pal_memcard_flush(port);
        first = (int)free_list[0];
        pal_3ds_log("[MC] open_creat port=%d blk=%d name=%s\n", port, first, fname);
    } else if (first < 0) {
        return 0xFFFFFFFFu;
    }

    g_bios.mc_fds[slot].used = 1;
    g_bios.mc_fds[slot].port = port;
    g_bios.mc_fds[slot].first_block = (u32)first;
    g_bios.mc_fds[slot].file_size = fsize;
    g_bios.mc_fds[slot].pos = 0;
    return (u32)(MC_FD_BASE + slot);
}

static u32 mc_rw(Ps1Cpu *cpu, int idx, u32 buf_addr, u32 count, int is_write) {
    McFileDesc *f = &g_bios.mc_fds[idx];
    if (f->pos >= f->file_size) return 0;
    u32 rem = f->file_size - f->pos;
    if (count > rem) count = rem;

    u32 done = 0;
    u8 sec[128];
    while (done < count) {
        u32 block_off = f->pos / MC_BLOCK_BYTES;
        u32 in_block  = f->pos % MC_BLOCK_BYTES;
        u32 sec_in_blk = in_block / MC_SECTOR_SIZE;
        u32 off_in_sec = in_block % MC_SECTOR_SIZE;
        u32 chunk = MC_SECTOR_SIZE - off_in_sec;
        if (chunk > (count - done)) chunk = count - done;

        int phys_blk = mc_resolve_block(f->port, f->first_block, block_off);
        if (phys_blk < 0) break;
        u32 abs_sec = (u32)(phys_blk + 1) * MC_BLOCK_SECTORS + sec_in_blk;

        if (is_write) {
            if (chunk < MC_SECTOR_SIZE) {
                if (pal_memcard_read_sector(f->port, abs_sec, sec) != 0) break;
            }
            for (u32 i = 0; i < chunk; i++) {
                sec[off_in_sec + i] = ps1_r8(cpu, buf_addr + done + i);
            }
            if (pal_memcard_write_sector(f->port, abs_sec, sec) != 0) break;
        } else {
            if (pal_memcard_read_sector(f->port, abs_sec, sec) != 0) break;
            for (u32 i = 0; i < chunk; i++) {
                ps1_w8(cpu, buf_addr + done + i, sec[off_in_sec + i]);
            }
        }

        done += chunk;
        f->pos += chunk;
        bios_deliver_event(cpu, 0xF0000011u, 0x0004u); /* HwCARD EvSpIOE per sector */
    }

    if (is_write && done > 0u) {
        pal_memcard_flush(f->port);
    }
    if (count > 0u) {
        bios_deliver_event(cpu, 0xF4000001u, 0x0004u); /* SwCARD EvSpIOE on completion */
    }
    return done;
}

void ps1_bios_b0(Ps1Cpu *cpu) {
    u32 fn = cpu->r[9] & 0xFFu;
    static int s_b0_logs = 0;
    if ((s_b0_logs < 40 || fn == 0x0Eu) && fn != 0x10u) { s_b0_logs++; pal_3ds_log("[BIOS B0] fn=0x%02X a0=0x%08X ra=0x%08X\n", fn, cpu->r[4], cpu->r[31]); }
    switch (fn) {
    case 0x07: { /* DeliverEvent(class, spec) */
        bios_deliver_event(cpu, cpu->r[4], cpu->r[5]);
        break;
    }
    case 0x08: { /* OpenEvent(class, spec, mode, func) */
        u32 handle = 0xFFFFFFFFu;
        for (int i = 0; i < MAX_BIOS_EVENTS; i++) {
            if (!g_bios.events[i].active) {
                g_bios.events[i].class_id = cpu->r[4];
                g_bios.events[i].spec     = cpu->r[5];
                g_bios.events[i].mode     = cpu->r[6];
                g_bios.events[i].func     = cpu->r[7];
                g_bios.events[i].active   = 1;
                g_bios.events[i].enabled  = 0;
                g_bios.events[i].ready    = 0;
                handle = 0xF1000000u | (u32)i;
                break;
            }
        }
        cpu->r[2] = handle;
        break;
    }
    case 0x09: { /* CloseEvent(event) */
        u32 idx = cpu->r[4] & 0x1Fu;
        if (idx < MAX_BIOS_EVENTS) g_bios.events[idx].active = 0;
        cpu->r[2] = 1;
        break;
    }
    case 0x0A: { /* WaitEvent(event) */
        u32 idx = cpu->r[4] & 0x1Fu;
        if (idx < MAX_BIOS_EVENTS && g_bios.events[idx].active) {
            /* Pump a frame so VSync-waiting loops advance cleanly */
            update_pad_buffers(cpu);
            if (ps1_mmio_consume_gfx_dirty()) {
                pal_gfx_end_frame();
                pal_gfx_begin_frame();
            }
            g_bios.events[idx].ready = 0;
            cpu->r[2] = 1;
        } else {
            cpu->r[2] = 0;
        }
        break;
    }
    case 0x0B: { /* TestEvent(event) */
        u32 idx = cpu->r[4] & 0x1Fu;
        if (idx < MAX_BIOS_EVENTS && g_bios.events[idx].active && g_bios.events[idx].ready) {
            g_bios.events[idx].ready = 0;
            cpu->r[2] = 1;
        } else {
            cpu->r[2] = 1; /* Avoid spin-deadlocks on unimplemented HW events */
        }
        break;
    }
    case 0x0C: { /* EnableEvent(event) */
        u32 idx = cpu->r[4] & 0x1Fu;
        if (idx < MAX_BIOS_EVENTS && g_bios.events[idx].active) {
            g_bios.events[idx].enabled = 1;
            cpu->r[2] = 1;
        } else {
            cpu->r[2] = 0;
        }
        break;
    }
    case 0x0D: { /* DisableEvent(event) */
        u32 idx = cpu->r[4] & 0x1Fu;
        if (idx < MAX_BIOS_EVENTS && g_bios.events[idx].active) {
            g_bios.events[idx].enabled = 0;
            cpu->r[2] = 1;
        } else {
            cpu->r[2] = 0;
        }
        break;
    }
    case 0x0E: { /* OpenTh(pc, sp, gp) */
        u32 handle = 0xFFFFFFFFu;
        for (int i = 1; i < MAX_BIOS_THREADS; i++) {
            if (!g_bios.threads[i].active) {
                Ps1Thread *t = &g_bios.threads[i];
                t->active = 1;
                t->started = 1;
                t->pc = cpu->r[4];
                t->sp = cpu->r[5];
                t->gp = cpu->r[6];
                t->host_stack = (u32 *)malloc(FIBER_STACK_WORDS * sizeof(u32));
                if (!t->host_stack) {
                    t->active = 0;
                    break;
                }
                u32 *sp = t->host_stack + FIBER_STACK_WORDS;
                *(--sp) = (u32)(uintptr_t)ps1_fiber_trampoline; /* pop -> pc */
                for (int r = 0; r < 8; r++) *(--sp) = 0;        /* r4..r11 */
                t->host_sp = sp;
                memset(t->mips_regs, 0, sizeof(t->mips_regs));
                t->mips_regs[28] = t->gp;
                t->mips_regs[29] = t->sp;
                t->mips_regs[30] = t->sp;
                t->mips_regs[31] = 0x80000000u;
                t->mips_hi = 0;
                t->mips_lo = 0;
                t->crit_depth = 0;
                t->cop0_sr = 0x0401u;
                handle = 0xFF000000u | (u32)i;
                break;
            }
        }
        cpu->r[2] = handle;
        break;
    }
    case 0x0F: { /* CloseTh(handle) */
        u32 idx = cpu->r[4] & 0xFFu;
        if (idx > 0 && idx < MAX_BIOS_THREADS && g_bios.threads[idx].active) {
            free(g_bios.threads[idx].host_stack);
            g_bios.threads[idx].host_stack = NULL;
            g_bios.threads[idx].active = 0;
            cpu->r[2] = 1;
        } else {
            cpu->r[2] = 0;
        }
        break;
    }
    case 0x10: { /* ChangeTh(handle) */
        static u32 s_switch_count = 0;
        u32 idx = cpu->r[4] & 0xFFu;
        if (idx == 0) {
            static int s_c0 = 0;
            if (s_c0 < 3) {
                s_c0++;
                pal_3ds_log("[ChangeTh 0] cur=%d a0=0x%08X ra=0x%08X act=%u rdy=0x%X\n",
                             g_bios.cur_thread, cpu->r[4], cpu->r[31],
                             ps1_r32(cpu, MGS_ADDR_MTS_ACT), ps1_r32(cpu, MGS_ADDR_MTS_RDY));
            }
        }
        if (idx > 0 && idx < MAX_BIOS_THREADS && g_bios.threads[idx].active && (int)idx != g_bios.cur_thread) {
            static int s_sw_logs = 0;
            s_sw_logs++;
            if (s_sw_logs <= 5 || s_sw_logs == 30 || s_sw_logs == 31 || s_sw_logs == 100 || s_sw_logs == 101 || s_sw_logs == 500 || s_sw_logs == 2000) {
                pal_3ds_log("[TH #%d] %d -> %u (ra=0x%08X sp=0x%08X stk=%08X,%08X,%08X,%08X,%08X,%08X)\n",
                             s_sw_logs, g_bios.cur_thread, idx, cpu->r[31], cpu->r[29],
                             ps1_r32(cpu, cpu->r[29] + 16u), ps1_r32(cpu, cpu->r[29] + 20u),
                             ps1_r32(cpu, cpu->r[29] + 24u), ps1_r32(cpu, cpu->r[29] + 28u),
                             ps1_r32(cpu, cpu->r[29] + 32u), ps1_r32(cpu, cpu->r[29] + 36u));
            }
            ps1_w32(cpu, 0x80000800u, 0x80001000u + idx * 0xC0u);
            extern int g_ps1_cd_irq_depth;
            if (g_bios.in_vbl || g_bios.in_audio || g_ps1_cd_irq_depth > 0) {
                cpu->r[2] = 1;
                break;
            }
            ps1_switch_fiber(cpu, g_bios.cur_thread, (int)idx);
            update_pad_buffers(cpu);
            cpu->r[2] = 1;
        } else {
            cpu->r[2] = 0;
        }
        if (g_bios.cur_thread == 2) {
            ps1_pump_vblank(cpu);
        } else {
            if ((++s_switch_count & 63u) == 0u) {
                ps1_pump_vblank(cpu);
            } else {
                ps1_pump_audio(cpu);
            }
        }
        break;
    }
    case 0x12: /* InitPAD(buf1, siz1, buf2, siz2) */
        g_bios.pad_buf1 = cpu->r[4];
        g_bios.pad_siz1 = cpu->r[5];
        g_bios.pad_buf2 = cpu->r[6];
        g_bios.pad_siz2 = cpu->r[7];
        cpu->r[2] = 1;
        break;
    case 0x13: /* StartPAD() */
        g_bios.pad_started = 1;
        update_pad_buffers(cpu);
        cpu->r[2] = 1;
        break;
    case 0x14: /* StopPAD() */
        g_bios.pad_started = 0;
        break;
    case 0x17: /* ReturnFromException() */
        cpu->cop0[12] |= 1u;
        break;
    case 0x32: { /* open(filename, accessmode) */
        char path[64];
        guest_read_str(cpu, cpu->r[4], path, sizeof(path));
        cpu->r[2] = mc_open(cpu, path, cpu->r[5]);
        break;
    }
    case 0x33: { /* lseek(fd, offset, whence) */
        u32 fd = cpu->r[4];
        s32 off = (s32)cpu->r[5];
        u32 whence = cpu->r[6];
        int idx = (int)fd - MC_FD_BASE;
        if (idx >= 0 && idx < MAX_MC_FDS && g_bios.mc_fds[idx].used) {
            McFileDesc *f = &g_bios.mc_fds[idx];
            s32 new_pos = (s32)f->pos;
            if (whence == 0u) new_pos = off;
            else if (whence == 1u) new_pos = (s32)f->pos + off;
            else if (whence == 2u) new_pos = (s32)f->file_size + off;
            if (new_pos < 0) new_pos = 0;
            f->pos = (u32)new_pos;
            cpu->r[2] = f->pos;
        } else {
            cpu->r[2] = 0xFFFFFFFFu;
        }
        break;
    }
    case 0x34: { /* read(fd, buf, count) */
        u32 fd = cpu->r[4];
        int idx = (int)fd - MC_FD_BASE;
        if (idx >= 0 && idx < MAX_MC_FDS && g_bios.mc_fds[idx].used) {
            cpu->r[2] = mc_rw(cpu, idx, cpu->r[5], cpu->r[6], 0);
        } else {
            cpu->r[2] = 0;
        }
        break;
    }
    case 0x35: { /* write(fd, buf, count) */
        u32 fd = cpu->r[4];
        u32 buf = cpu->r[5];
        u32 cnt = cpu->r[6];
        int idx = (int)fd - MC_FD_BASE;
        if (idx >= 0 && idx < MAX_MC_FDS && g_bios.mc_fds[idx].used) {
            cpu->r[2] = mc_rw(cpu, idx, buf, cnt, 1);
            break;
        }
        if ((fd == 1u || fd == 2u) && buf && cnt > 0u) {
            char tmp[256];
            u32 n = cnt < 255u ? cnt : 255u;
            for (u32 i = 0; i < n; i++) {
                tmp[i] = (char)ps1_r8(cpu, buf + i);
            }
            tmp[n] = '\0';
            pal_3ds_log("%s", tmp);
        }
        cpu->r[2] = cnt;
        break;
    }
    case 0x36: { /* close(fd) */
        u32 fd = cpu->r[4];
        int idx = (int)fd - MC_FD_BASE;
        if (idx >= 0 && idx < MAX_MC_FDS && g_bios.mc_fds[idx].used) {
            g_bios.mc_fds[idx].used = 0;
            cpu->r[2] = fd;
        } else {
            cpu->r[2] = 0xFFFFFFFFu;
        }
        break;
    }
    case 0x3D: /* putchar(c) */
        pal_3ds_log("%c", (char)(cpu->r[4] & 0xFFu));
        cpu->r[2] = cpu->r[4];
        break;
    case 0x3F: { /* puts(s) */
        char tmp[256];
        guest_read_str(cpu, cpu->r[4], tmp, sizeof(tmp));
        pal_3ds_log("%s\n", tmp);
        cpu->r[2] = 0;
        break;
    }
    case 0x41: { /* format(dev) */
        char path[64];
        const char *dummy = NULL;
        int port = 0;
        guest_read_str(cpu, cpu->r[4], path, sizeof(path));
        if (mc_parse_path(path, &port, &dummy) && pal_memcard_is_present(port)) {
            u8 sec[128];
            memset(sec, 0, sizeof(sec));
            sec[0] = 'M';
            sec[1] = 'C';
            sec[127] = 0x0Eu;
            pal_memcard_write_sector(port, 0u, sec);
            for (u32 s = 1u; s < 16u; s++) {
                memset(sec, 0, sizeof(sec));
                sec[0] = 0xA0u;
                sec[8] = 0xFFu;
                sec[9] = 0xFFu;
                sec[127] = mc_xor_checksum(sec);
                pal_memcard_write_sector(port, s, sec);
            }
            pal_memcard_flush(port);
            cpu->r[2] = 1;
        } else {
            cpu->r[2] = 0;
        }
        break;
    }
    case 0x42: { /* firstfile(pattern, dir) */
        char path[64];
        const char *pat = NULL;
        int port = 0;
        u32 dir_addr = cpu->r[5];
        guest_read_str(cpu, cpu->r[4], path, sizeof(path));
        g_bios.mc_dir.active = 0;
        cpu->r[2] = 0;
        if (mc_parse_path(path, &port, &pat) && pal_memcard_is_present(port)) {
            g_bios.mc_dir.active = 1;
            g_bios.mc_dir.port = port;
            g_bios.mc_dir.next_block = 0;
            strncpy(g_bios.mc_dir.pattern, pat[0] ? pat : "*", sizeof(g_bios.mc_dir.pattern) - 1);
            g_bios.mc_dir.pattern[sizeof(g_bios.mc_dir.pattern) - 1] = '\0';

            u8 sec[128];
            while (g_bios.mc_dir.next_block < MC_USER_BLOCKS) {
                u32 b = g_bios.mc_dir.next_block++;
                if (pal_memcard_read_sector(port, 1u + b, sec) != 0) break;
                if (sec[0] == 0x51u) {
                    char ename[21];
                    memcpy(ename, sec + 0x0A, 20);
                    ename[20] = '\0';
                    if (mc_wildcard_match(g_bios.mc_dir.pattern, ename)) {
                        mc_fill_direntry(cpu, dir_addr, sec, b);
                        cpu->r[2] = dir_addr;
                        break;
                    }
                }
            }
        }
        break;
    }
    case 0x43: { /* nextfile(dir) */
        u32 dir_addr = cpu->r[4];
        cpu->r[2] = 0;
        if (g_bios.mc_dir.active) {
            u8 sec[128];
            while (g_bios.mc_dir.next_block < MC_USER_BLOCKS) {
                u32 b = g_bios.mc_dir.next_block++;
                if (pal_memcard_read_sector(g_bios.mc_dir.port, 1u + b, sec) != 0) break;
                if (sec[0] == 0x51u) {
                    char ename[21];
                    memcpy(ename, sec + 0x0A, 20);
                    ename[20] = '\0';
                    if (mc_wildcard_match(g_bios.mc_dir.pattern, ename)) {
                        mc_fill_direntry(cpu, dir_addr, sec, b);
                        cpu->r[2] = dir_addr;
                        break;
                    }
                }
            }
        }
        break;
    }
    case 0x45: { /* erase(filename) */
        char path[64];
        const char *fname = NULL;
        int port = 0;
        guest_read_str(cpu, cpu->r[4], path, sizeof(path));
        cpu->r[2] = 0;
        if (mc_parse_path(path, &port, &fname) && pal_memcard_is_present(port)) {
            int cur = mc_find_file(port, fname, NULL);
            if (cur >= 0) {
                u8 sec[128];
                while (cur >= 0 && (u32)cur < MC_USER_BLOCKS) {
                    if (pal_memcard_read_sector(port, 1u + (u32)cur, sec) != 0) break;
                    u16 next = mc_r16_le(sec + 8);
                    memset(sec, 0, sizeof(sec));
                    sec[0] = 0xA0u;
                    sec[8] = 0xFFu;
                    sec[9] = 0xFFu;
                    sec[127] = mc_xor_checksum(sec);
                    pal_memcard_write_sector(port, 1u + (u32)cur, sec);
                    cur = (next < MC_USER_BLOCKS) ? (int)next : -1;
                }
                pal_memcard_flush(port);
                pal_3ds_log("[MC] erase port=%d name=%s ok\n", port, fname);
                cpu->r[2] = 1;
            } else {
                pal_3ds_log("[MC] erase port=%d name=%s NOT FOUND\n", port, fname);
            }
        }
        break;
    }
    case 0x4A: /* InitCARD(val) */
    case 0x4B: /* StartCARD() */
    case 0x4C: /* StopCARD() */
        cpu->r[2] = 1;
        break;
    case 0x4D: { /* _card_write(chan, sector, buf) */
        int port = (cpu->r[4] == 0x10u || cpu->r[4] == 1u) ? 1 : 0;
        u32 sector = cpu->r[5];
        u32 buf = cpu->r[6];
        u8 sec_buf[128];
        for (u32 i = 0; i < 128u; i++) {
            sec_buf[i] = ps1_r8(cpu, buf + i);
        }
        u32 spec = (pal_memcard_write_sector(port, sector, sec_buf) == 0 && pal_memcard_flush(port) == 0) ? 0x0004u : 0x0100u;
        bios_deliver_event(cpu, 0xF0000011u, spec);
        bios_deliver_event(cpu, 0xF4000001u, spec);
        cpu->r[2] = 1;
        break;
    }
    case 0x4E: { /* _card_info(chan) */
        int port = (cpu->r[4] == 0x10u || cpu->r[4] == 1u) ? 1 : 0;
        u32 spec = pal_memcard_is_present(port) ? 0x0004u : 0x0100u;
        bios_deliver_event(cpu, 0xF0000011u, spec);
        bios_deliver_event(cpu, 0xF4000001u, spec);
        cpu->r[2] = 1;
        break;
    }
    case 0x4F: { /* _card_read(chan, sector, buf) */
        int port = (cpu->r[4] == 0x10u || cpu->r[4] == 1u) ? 1 : 0;
        u32 sector = cpu->r[5];
        u32 buf = cpu->r[6];
        u8 sec_buf[128];
        u32 spec = 0x0100u;
        if (pal_memcard_read_sector(port, sector, sec_buf) == 0) {
            for (u32 i = 0; i < 128u; i++) {
                ps1_w8(cpu, buf + i, sec_buf[i]);
            }
            spec = 0x0004u;
        }
        bios_deliver_event(cpu, 0xF0000011u, spec);
        bios_deliver_event(cpu, 0xF4000001u, spec);
        cpu->r[2] = 1;
        break;
    }
    case 0x50: /* _new_card() */
        cpu->r[2] = 1;
        break;
    case 0x56: /* GetC0Table() */
        cpu->r[2] = 0x80000600u;
        break;
    case 0x5B: /* ChangeClearPAD(int) */
        cpu->r[2] = 0;
        break;
    case 0x5C: /* _card_status(drv) */
    case 0x5D: /* _card_wait(drv) */
        cpu->r[2] = 1;
        break;
    default:
        cpu->r[2] = 0;
        break;
    }
}

void ps1_bios_c0(Ps1Cpu *cpu) {
    u32 fn = cpu->r[9] & 0xFFu;
    switch (fn) {
    case 0x02: { /* SysEnqIntRP(priority, struc) */
        u32 node = cpu->r[5];
        if (node) {
            ps1_w32(cpu, node, g_bios.int_rp_head);
            g_bios.int_rp_head = node;
        }
        cpu->r[2] = 1;
        break;
    }
    case 0x03: { /* SysDeqIntRP(priority, struc) */
        g_bios.int_rp_head = 0;
        cpu->r[2] = 1;
        break;
    }
    case 0x0A: /* ChangeClearRCnt(t, flag) */
        cpu->r[2] = 0;
        break;
    default:
        cpu->r[2] = 0;
        break;
    }
}

void ps1_bios_dispatch_irq_tcb(Ps1Cpu *cpu);

void ps1_syscall(Ps1Cpu *cpu, u32 code) {
    static int s_sys_logs = 0;
    if (s_sys_logs < 25) { s_sys_logs++; pal_3ds_log("[SYSCALL] code=0x%X a0=0x%08X ra=0x%08X\n", code, cpu->r[4], cpu->r[31]); }
    if (code & 0x80000000u) {
        pal_3ds_log("[BREAK] code=0x%X pc=0x%08X\n", code & 0xFFFFFu, cpu->pc);
        return;
    }
    switch (cpu->r[4]) {
    case 0: /* NoFunction */
        break;
    case 1: /* EnterCriticalSection */
        cpu->r[2] = (g_bios.crit_depth == 0) ? 1u : 0u;
        g_bios.crit_depth = 1u;
        cpu->cop0[12] &= ~0x0401u;
        break;
    case 2: /* ExitCriticalSection */
        g_bios.crit_depth = 0u;
        cpu->cop0[12] |= 0x0401u;
        cpu->r[2] = 1u;
        ps1_dma_irq_dispatch(cpu);
        ps1_bios_dispatch_irq_tcb(cpu);
        break;
    case 3: /* ChangeThreadSubFunction */
        break;
    default:
        break;
    }
}

u32 ps1_bios_get_crit(void) {
    return g_bios.crit_depth;
}

void ps1_bios_set_crit(u32 v) {
    g_bios.crit_depth = v;
}

void ps1_bios_dispatch_irq_tcb(Ps1Cpu *cpu) {
    extern int g_ps1_cd_irq_depth;
    if (!cpu || !cpu->ram) return;
    if (g_bios.in_vbl || g_bios.in_audio || g_ps1_cd_irq_depth > 0 || g_ps1_dma_irq_depth > 0 || ps1_irq_disabled(cpu)) return;
    u32 next_tcb = ps1_r32(cpu, 0x80000800u);
    if (next_tcb < 0x80001000u) return;
    u32 next_idx = (next_tcb - 0x80001000u) / 0xC0u;
    if (next_idx == 0u || next_idx >= MAX_BIOS_THREADS) return;
    if (!g_bios.threads[next_idx].active || (int)next_idx == g_bios.cur_thread) return;
    ps1_switch_fiber(cpu, g_bios.cur_thread, (int)next_idx);
}

void ps1_bios_dispatch_spu_task(Ps1Cpu *cpu) {
    ps1_bios_dispatch_irq_tcb(cpu);
}
