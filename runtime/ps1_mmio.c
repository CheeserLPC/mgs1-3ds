#include "ps1_mem.h"
#include "ps1_pal_shim.h"
#ifdef __3DS__
#include <3ds.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef PS1_HAVE_PAL_3DS
/* Weak fallback stubs so runtime C files can link standalone before PAL is ready */
__attribute__((weak)) void pal_3ds_log(const char *fmt, ...) {
    (void)fmt;
}
__attribute__((weak)) void pal_gfx_init(void) {}
__attribute__((weak)) void pal_gfx_begin_frame(void) {}
__attribute__((weak)) void pal_gfx_end_frame(void) {}
__attribute__((weak)) void pal_gfx_gp0(u32 word) { (void)word; }
__attribute__((weak)) u32  pal_gfx_gp0_read(void) { return 0; }
__attribute__((weak)) void pal_gfx_gp1(u32 word) { (void)word; }
__attribute__((weak)) void pal_gfx_dma2_ram_to_gpu(const u32 *words, u32 count) {
    for (u32 i = 0; i < count; i++) pal_gfx_gp0(words[i]);
}
__attribute__((weak)) int  pal_gfx_has_dirty_dispbuf(void) { return 0; }
__attribute__((weak)) void pal_gfx_draw_ot(u32 ot_addr, const u8 *guest_ram) {
    (void)ot_addr;
    (void)guest_ram;
}
__attribute__((weak)) void pal_gfx_load_image(u16 x, u16 y, u16 w, u16 h, const u16 *src) {
    (void)x; (void)y; (void)w; (void)h; (void)src;
}
__attribute__((weak)) void pal_gfx_store_image(u16 x, u16 y, u16 w, u16 h, u16 *dst) {
    (void)x; (void)y; (void)w; (void)h; (void)dst;
}
__attribute__((weak)) u16 pal_pad_read(int port) {
    (void)port;
    return 0xFFFFu; /* PS1 active-low: all buttons released */
}
__attribute__((weak)) int pal_pad_get_active_port(void) { return 0; }
__attribute__((weak)) void pal_bottom_draw_disc_button(int disc_num) { (void)disc_num; }
__attribute__((weak)) void pal_vsync_wait(void) {}
__attribute__((weak)) void pal_audio_init(void) {}
__attribute__((weak)) void pal_audio_pump(void) {}
__attribute__((weak)) int  pal_audio_pump_one(void) { return 0; }
__attribute__((weak)) int  pal_audio_consume_spu_irq(void) { return 0; }
__attribute__((weak)) void pal_audio_spu_write_reg(u32 addr, u16 val) { (void)addr; (void)val; }
__attribute__((weak)) u16  pal_audio_spu_read_reg(u32 addr) { (void)addr; return 0; }
__attribute__((weak)) void pal_audio_spu_dma_write(const u8 *src, u32 bytes) { (void)src; (void)bytes; }
__attribute__((weak)) void pal_audio_spu_dma_read(u8 *dst, u32 bytes) { (void)dst; (void)bytes; }
__attribute__((weak)) void pal_audio_xa_start(int start_lba) { (void)start_lba; }
__attribute__((weak)) void pal_audio_xa_stop(void) {}
__attribute__((weak)) void pal_audio_xa_feed_sector(const u8 *raw2352, int lba) { (void)raw2352; (void)lba; }
__attribute__((weak)) int  pal_audio_xa_need_sectors(void) { return 0; }
__attribute__((weak)) int  pal_audio_xa_get_lba(int fallback_lba) { return fallback_lba; }
__attribute__((weak)) void pal_mdec_reset(void) {}
__attribute__((weak)) void pal_mdec_write_cmd(u32 word) { (void)word; }
__attribute__((weak)) void pal_mdec_write_ctrl(u32 word) { (void)word; }
__attribute__((weak)) u32  pal_mdec_read_data(void) { return 0; }
__attribute__((weak)) u32  pal_mdec_read_status(void) { return 0x8000FFFFu; }
__attribute__((weak)) void pal_mdec_dma_in(const u32 *src, u32 words) { (void)src; (void)words; }
__attribute__((weak)) void pal_mdec_dma_out(u32 *dst, u32 words) { (void)dst; (void)words; }
__attribute__((weak)) int  pal_mdec_has_output(void) { return 0; }
__attribute__((weak)) int  pal_memcard_is_present(int port) { (void)port; return 0; }
__attribute__((weak)) int  pal_memcard_read_sector(int port, u32 sector, u8 *buf) { (void)port; (void)sector; (void)buf; return -1; }
__attribute__((weak)) int  pal_memcard_write_sector(int port, u32 sector, const u8 *buf) { (void)port; (void)sector; (void)buf; return -1; }
__attribute__((weak)) int  pal_memcard_flush(int port) { (void)port; return 0; }
#endif

typedef struct {
    u32 madr;
    u32 bcr;
    u32 chcr;
} Ps1DmaChan;

typedef struct {
    u32 counter;
    u32 mode;
    u32 target;
} Ps1Timer;

static struct {
    /* Interrupt controller */
    u32 i_stat;
    u32 i_mask;

    /* DMA */
    Ps1DmaChan dma[7];
    u32 dpcr;
    u32 dicr;

    /* Timers (0..2) */
    Ps1Timer timer[3];

    /* Joypad SIO0 */
    u16 sio_mode;
    u16 sio_ctrl;
    u16 sio_baud;
    u8  sio_rx_byte;
    u8  sio_rx_ready;
    u8  sio_step;
    u8  sio_device; /* 0 = none, 1 = pad */
    u16 sio_pad_cache;

    /* CD-ROM */
    FILE *cd_fp;
    u8  cd_index;
    u8  cd_irq_flag;
    u8  cd_irq_enable;
    u8  cd_resp[16];
    u8  cd_resp_len;
    u8  cd_resp_pos;
    u8  cd_param[16];
    u8  cd_param_len;
    u8  cd_mode;
    u8  cd_reading;
    u32 cd_lba;
    u8  cd_sector[2352];
    u16 cd_data_pos;
    u16 cd_data_len;
    u8  cd_filter_file;
    u8  cd_filter_chan;
    u8  cd_xa_active;
    int cd_disc_num;
    u8  cd_pending_int2;
    u8  cd_pending_cmd;
    u8  gfx_frame_dirty;
} g_mmio;

u8 g_ps1_has_pending_ot = 0;
static u32 s_pending_ot_madr = 0;

int ps1_mmio_consume_gfx_dirty(void) {
    int d = g_mmio.gfx_frame_dirty;
    g_mmio.gfx_frame_dirty = 0;
    return d;
}

void ps1_mmio_flush_pending_ot(Ps1Cpu *cpu) {
    if (!g_ps1_has_pending_ot || !cpu || !cpu->ram) return;
    u32 madr = s_pending_ot_madr;
    g_ps1_has_pending_ot = 0;
    pal_gfx_draw_ot(madr, cpu->ram);
}

static u32 s_ot_count = 0;
static u8  s_cd_read_is_stream = 0;
static int s_str_sector_halves = 0;
static int s_boot_disc_num = 1;
static int s_cd_nop_after_stop = 0;
static int s_cd_shell_open_polls = 0;
int g_ps1_dma_irq_depth = 0;
extern int g_ps1_cd_irq_depth;

void ps1_cd_set_boot_disc(int disc_num) {
    if (disc_num >= 1 && disc_num <= 3) {
        s_boot_disc_num = disc_num;
    }
}

int ps1_cd_get_disc(void) {
    return (g_mmio.cd_disc_num >= 1 && g_mmio.cd_disc_num <= 3) ? g_mmio.cd_disc_num : s_boot_disc_num;
}

void ps1_mmio_init(Ps1Cpu *cpu) {
    (void)cpu;
    memset(&g_mmio, 0, sizeof(g_mmio));
    g_ps1_has_pending_ot = 0;
    s_pending_ot_madr = 0;
    s_cd_read_is_stream = 0;
    s_str_sector_halves = 0;
    s_cd_nop_after_stop = 0;
    s_cd_shell_open_polls = 0;
    g_ps1_dma_irq_depth = 0;
    g_mmio.dpcr = 0x07654321u;
    g_mmio.sio_pad_cache = 0xFFFFu;
    g_mmio.cd_disc_num = s_boot_disc_num;
}

static void dicr_recompute_master(int fire_istat) {
    u32 prev_b31 = g_mmio.dicr & 0x80000000u;
    int force_irq = (g_mmio.dicr & 0x00008000u) != 0u;
    int chan_irq  = ((g_mmio.dicr & 0x00800000u) != 0u) &&
                    ((((g_mmio.dicr >> 24) & (g_mmio.dicr >> 16) & 0x7Fu) != 0u));
    if (force_irq || chan_irq) {
        g_mmio.dicr |= 0x80000000u;
        if (fire_istat || !prev_b31) {
            g_mmio.i_stat |= (1u << 3); /* IRQ3: DMA */
        }
    } else {
        g_mmio.dicr &= ~0x80000000u;
    }
}

static void dma_complete_irq(int ch) {
    if (g_mmio.dicr & (1u << (16 + ch))) {
        g_mmio.dicr |= (1u << (24 + ch));
        if (g_mmio.dicr & (1u << 23)) {
            dicr_recompute_master(1);
        }
    }
}

void ps1_dma_irq_dispatch(Ps1Cpu *cpu) {
    extern u32 ps1_bios_get_crit(void);
    extern void ps1_bios_set_crit(u32 v);
    extern void ps1_bios_dispatch_irq_tcb(Ps1Cpu *cpu);
    if (!cpu || !cpu->ram) return;
    if (g_ps1_dma_irq_depth > 0 || g_ps1_cd_irq_depth > 0) return;
    if (ps1_bios_get_crit() > 0u || ((cpu->cop0[12] & 0x0401u) != 0x0401u)) return;

    int guard = 0;
    while ((g_mmio.i_stat & (1u << 3)) && (g_mmio.i_mask & (1u << 3)) && guard++ < 8) {
        g_mmio.i_stat &= ~(1u << 3);
        u32 dma_cb = ps1_r32(cpu, 0x800AA09Cu + 12u);
        if (dma_cb >= 0x80010000u && dma_cb < 0x80200000u) {
            u32 saved_r[32];
            memcpy(saved_r, cpu->r, sizeof(saved_r));
            u32 saved_hi = cpu->hi, saved_lo = cpu->lo;
            u32 saved_crit = ps1_bios_get_crit();
            u32 saved_sr = cpu->cop0[12];
            g_ps1_dma_irq_depth++;
            ps1_call_indirect(cpu, dma_cb);
            g_ps1_dma_irq_depth--;
            ps1_bios_set_crit(saved_crit);
            cpu->cop0[12] = saved_sr;
            memcpy(cpu->r, saved_r, sizeof(cpu->r));
            cpu->hi = saved_hi;
            cpu->lo = saved_lo;
            ps1_bios_dispatch_irq_tcb(cpu);
        }
        if (g_ps1_dma_irq_depth > 0 || g_ps1_cd_irq_depth > 0 ||
            ps1_bios_get_crit() > 0u || ((cpu->cop0[12] & 0x0401u) != 0x0401u)) {
            break;
        }
    }
}

static void dma_run_channel(Ps1Cpu *cpu, int ch) {
    Ps1DmaChan *d = &g_mmio.dma[ch];
    u32 chcr = d->chcr;
    u32 madr = d->madr & PS1_RAM_MASK;
    u32 sync = (chcr >> 9) & 3u;

    if (ch == 0) {
        /* MDECin: RAM -> MDEC */
        u32 bs = d->bcr & 0xFFFFu;
        u32 ba = (d->bcr >> 16) & 0xFFFFu;
        if (bs == 0) bs = 0x10000u;
        if (sync == 0 || ba == 0) ba = 1;
        u32 words = bs * ba;
        u32 max_words = (PS1_RAM_SIZE - madr) >> 2;
        if (words > max_words) {
            words = max_words;
        }
        if (chcr & 1u) {
            pal_mdec_dma_in((const u32 *)(cpu->ram + madr), words);
        }
    } else if (ch == 1) {
        /* MDECout: MDEC -> RAM */
        u32 bs = d->bcr & 0xFFFFu;
        u32 ba = (d->bcr >> 16) & 0xFFFFu;
        if (bs == 0) bs = 0x10000u;
        if (sync == 0 || ba == 0) ba = 1;
        u32 words = bs * ba;
        u32 max_words = (PS1_RAM_SIZE - madr) >> 2;
        if (words > max_words) {
            words = max_words;
        }
        if (!(chcr & 1u)) {
            pal_mdec_dma_out((u32 *)(cpu->ram + madr), words);
        }
    } else if (ch == 2) {
        /* GPU DMA */
        if (sync == 2u) {
            /* Linked-list mode (Ordering Table) */
            s_ot_count++;
            if (s_ot_count <= 5) {
                pal_3ds_log("[DMA2 OT #%u] madr=0x%08X\n", s_ot_count, madr);
            }
            if (g_ps1_has_pending_ot) {
                ps1_mmio_flush_pending_ot(cpu);
            }
            s_pending_ot_madr = madr;
            g_ps1_has_pending_ot = 1;
            g_mmio.gfx_frame_dirty = 1;
        } else {
            u32 bs = d->bcr & 0xFFFFu;
            u32 ba = (d->bcr >> 16) & 0xFFFFu;
            if (bs == 0) bs = 0x10000u;
            if (sync == 0) ba = 1;
            else if (ba == 0) ba = 1;

            u32 words = bs * ba;
            if (words > (PS1_RAM_SIZE >> 2)) {
                words = PS1_RAM_SIZE >> 2;
            }
            if (g_ps1_has_pending_ot) {
                ps1_mmio_flush_pending_ot(cpu);
            }
            if (chcr & 1u) {
                /* RAM -> GPU */
                if (madr + words * 4u <= PS1_RAM_SIZE) {
                    pal_gfx_dma2_ram_to_gpu((const u32 *)(cpu->ram + madr), words);
                } else {
                    for (u32 i = 0; i < words; i++) {
                        u32 addr = (madr + i * 4u) & PS1_RAM_MASK;
                        u32 w;
                        memcpy(&w, cpu->ram + addr, 4);
                        pal_gfx_gp0(w);
                    }
                }
            } else {
                /* GPU -> RAM */
                for (u32 i = 0; i < words; i++) {
                    u32 addr = (madr + i * 4u) & PS1_RAM_MASK;
                    u32 w = pal_gfx_gp0_read();
                    memcpy(cpu->ram + addr, &w, 4);
                }
            }
        }
    } else if (ch == 3) {
        /* CD-ROM DMA -> RAM */
        u32 bs = d->bcr & 0xFFFFu;
        u32 ba = (d->bcr >> 16) & 0xFFFFu;
        if (bs == 0) bs = 0x10000u;
        if (sync == 0 || ba == 0) ba = 1;
        u32 bytes = bs * ba * 4u;
        for (u32 i = 0; i < bytes; i++) {
            u8 b = (g_mmio.cd_data_pos < g_mmio.cd_data_len)
                 ? g_mmio.cd_sector[g_mmio.cd_data_pos++] : 0u;
            cpu->ram[(madr + i) & PS1_RAM_MASK] = b;
        }
    } else if (ch == 4) {
        /* SPU DMA */
        u32 bs = d->bcr & 0xFFFFu;
        u32 ba = (d->bcr >> 16) & 0xFFFFu;
        if (bs == 0) bs = 0x10000u;
        if (sync == 0 || ba == 0) ba = 1;
        u32 words = bs * ba;
        if (words > (PS1_RAM_SIZE >> 2)) {
            words = PS1_RAM_SIZE >> 2;
        }
        u32 bytes = words * 4u;
        if (madr + bytes > PS1_RAM_SIZE) {
            bytes = PS1_RAM_SIZE - madr;
        }
        if (chcr & 1u) {
            pal_audio_spu_dma_write(cpu->ram + madr, bytes);
        } else {
            pal_audio_spu_dma_read(cpu->ram + madr, bytes);
        }
    } else if (ch == 6) {
        /* OTC (Ordering Table Clear) */
        u32 count = d->bcr & 0xFFFFu;
        if (count == 0) count = 0x10000u;
        u32 addr = madr & 0x1FFFFCu;
        for (u32 i = 0; i < count; i++) {
            u32 val = (i == count - 1u) ? 0x00FFFFFFu : ((addr - 4u) & 0x1FFFFFu);
            memcpy(cpu->ram + addr, &val, 4);
            addr = (addr - 4u) & 0x1FFFFCu;
        }
    }

    /* Clear start/busy (bit 24) and manual trigger (bit 28) */
    d->chcr &= ~(0x11000000u);
    dma_complete_irq(ch);
    if (ch == 0 && (g_mmio.dma[1].chcr & 0x01000000u) && pal_mdec_has_output()) {
        dma_run_channel(cpu, 1);
        return;
    }
    ps1_dma_irq_dispatch(cpu);
}

static void sio0_tx(u8 data) {
    if (!(g_mmio.sio_ctrl & 0x0002u)) {
        g_mmio.sio_rx_byte = 0xFFu;
        g_mmio.sio_rx_ready = 1;
        return;
    }

    int port = (g_mmio.sio_ctrl & 0x2000u) ? 1 : 0;

    if (g_mmio.sio_step == 0) {
        if (data == 0x01u) {
            g_mmio.sio_device = 1;
            g_mmio.sio_step = 1;
            g_mmio.sio_pad_cache = pal_pad_read(port);
            g_mmio.sio_rx_byte = 0xFFu;
        } else {
            g_mmio.sio_device = 0;
            g_mmio.sio_rx_byte = 0xFFu;
        }
    } else if (g_mmio.sio_device == 1) {
        switch (g_mmio.sio_step) {
        case 1:
            if (data == 0x42u) {
                g_mmio.sio_rx_byte = 0x41u; /* Digital pad ID */
                g_mmio.sio_step = 2;
            } else {
                g_mmio.sio_device = 0;
                g_mmio.sio_step = 0;
                g_mmio.sio_rx_byte = 0xFFu;
            }
            break;
        case 2:
            g_mmio.sio_rx_byte = 0x5Au;
            g_mmio.sio_step = 3;
            break;
        case 3:
            g_mmio.sio_rx_byte = (u8)(g_mmio.sio_pad_cache & 0xFFu);
            g_mmio.sio_step = 4;
            break;
        case 4:
            g_mmio.sio_rx_byte = (u8)((g_mmio.sio_pad_cache >> 8) & 0xFFu);
            g_mmio.sio_step = 0;
            g_mmio.sio_device = 0;
            break;
        default:
            g_mmio.sio_rx_byte = 0xFFu;
            g_mmio.sio_step = 0;
            break;
        }
    } else {
        g_mmio.sio_rx_byte = 0xFFu;
    }

    g_mmio.sio_rx_ready = 1;
}

static inline u8 bcd_to_dec(u8 b) {
    return (u8)(((b >> 4) * 10u) + (b & 0xFu));
}

int g_ps1_cd_irq_depth = 0;

static void cd_fire_irq(Ps1Cpu *cpu, u8 irq_type) {
    g_mmio.cd_irq_flag = irq_type;
    g_mmio.i_stat |= (1u << 2); /* IRQ2: CD-ROM */
    u8 irq_bit = (irq_type >= 1u && irq_type <= 5u) ? (u8)(1u << (irq_type - 1u)) : 0x1Fu;
    if ((g_mmio.i_mask & (1u << 2)) && (g_mmio.cd_irq_enable & irq_bit)) {
        u32 cd_cb = ps1_r32(cpu, 0x800AA09Cu + 8u);
        if (cd_cb >= 0x80010000u && cd_cb < 0x80200000u) {
            if (g_ps1_cd_irq_depth < 4) {
                extern u32 ps1_bios_get_crit(void);
                extern void ps1_bios_set_crit(u32 v);
                u32 saved_r[32];
                memcpy(saved_r, cpu->r, sizeof(saved_r));
                u32 saved_hi = cpu->hi, saved_lo = cpu->lo;
                u32 saved_crit = ps1_bios_get_crit();
                u32 saved_sr = cpu->cop0[12];
                g_ps1_cd_irq_depth++;
                ps1_call_indirect(cpu, cd_cb);
                g_ps1_cd_irq_depth--;
                ps1_bios_set_crit(saved_crit);
                cpu->cop0[12] = saved_sr;
                memcpy(cpu->r, saved_r, sizeof(cpu->r));
                cpu->hi = saved_hi;
                cpu->lo = saved_lo;
                if (g_ps1_cd_irq_depth == 0) {
                    extern void ps1_bios_dispatch_irq_tcb(Ps1Cpu *cpu);
                    ps1_dma_irq_dispatch(cpu);
                    ps1_bios_dispatch_irq_tcb(cpu);
                }
            } else {
                static int s_nest_logs = 0;
                if (s_nest_logs < 10) {
                    s_nest_logs++;
                    pal_3ds_log("[CD DEPTH MAX] INT%u lba=%u\n", irq_type, g_mmio.cd_lba);
                }
            }
        }
    }
}

#define CD_CHUNK_SECTORS 32u
#define CD_CACHE_SLOTS   4

typedef struct {
    u32 base_lba;
    u32 count;
    u32 last_used;
    u8  valid;
    u8  data[CD_CHUNK_SECTORS * 2352u];
} CdChunkSlot;

static CdChunkSlot s_cd_chunks[CD_CACHE_SLOTS];
static u32 s_cd_lru_clock = 0;
static u32 s_cd_file_lba = 0xFFFFFFFFu;
static u32 s_cd_disc_gen = 1u;

#ifdef __3DS__
static LightLock  s_cd_io_lock;
static LightLock  s_cd_cache_lock;
static LightEvent s_cd_wake;
static Thread     s_cd_thread = NULL;
static int        s_cd_sync_inited = 0;
static volatile int s_cd_pref_quit = 0;
static volatile u32 s_cd_pref_target_lba = 0;
static u8 s_cd_pref_stage[CD_CHUNK_SECTORS * 2352u];
static u8 s_cd_sync_stage[CD_CHUNK_SECTORS * 2352u];

static void cd_chunk_store_locked(u32 base_lba, u32 count, const u8 *src) {
    int pick = -1;
    u32 oldest = 0xFFFFFFFFu;
    for (int i = 0; i < CD_CACHE_SLOTS; i++) {
        if (s_cd_chunks[i].valid && s_cd_chunks[i].base_lba == base_lba) {
            pick = i;
            break;
        }
        if (!s_cd_chunks[i].valid) {
            pick = i;
            break;
        }
        if (s_cd_chunks[i].last_used < oldest) {
            oldest = s_cd_chunks[i].last_used;
            pick = i;
        }
    }
    if (pick < 0) pick = 0;
    s_cd_chunks[pick].base_lba = base_lba;
    s_cd_chunks[pick].count = count;
    s_cd_chunks[pick].last_used = ++s_cd_lru_clock;
    s_cd_chunks[pick].valid = 1;
    memcpy(s_cd_chunks[pick].data, src, (size_t)count * 2352u);
}

static void cd_prefetch_thread(void *arg) {
    (void)arg;
    while (!s_cd_pref_quit) {
        LightEvent_Wait(&s_cd_wake);
        if (s_cd_pref_quit) break;
        for (;;) {
            if (s_cd_pref_quit) break;
            u32 target = s_cd_pref_target_lba;
            u32 want_lba = 0;
            u32 gen = 0;
            int need = 0;

            LightLock_Lock(&s_cd_cache_lock);
            gen = s_cd_disc_gen;
            for (u32 step = 0; step < 2u; step++) {
                u32 cand = target + step * CD_CHUNK_SECTORS;
                int found = 0;
                for (int i = 0; i < CD_CACHE_SLOTS; i++) {
                    if (s_cd_chunks[i].valid && s_cd_chunks[i].base_lba == cand) {
                        found = 1;
                        break;
                    }
                }
                if (!found) {
                    want_lba = cand;
                    need = 1;
                    break;
                }
            }
            LightLock_Unlock(&s_cd_cache_lock);

            if (!need) break;

            u32 sectors_read = 0;
            LightLock_Lock(&s_cd_io_lock);
            if (!g_mmio.cd_fp) {
                int disc = (g_mmio.cd_disc_num >= 1 && g_mmio.cd_disc_num <= 3) ? g_mmio.cd_disc_num : 1;
                char path[64];
                snprintf(path, sizeof(path), "sdmc:/mgs1/disc%d.bin", disc);
                g_mmio.cd_fp = fopen(path, "rb");
                s_cd_file_lba = 0xFFFFFFFFu;
            }
            if (g_mmio.cd_fp) {
                if (want_lba != s_cd_file_lba) {
                    long long off = (long long)want_lba * 2352LL;
                    fseek(g_mmio.cd_fp, (long)off, SEEK_SET);
                }
                size_t got = fread(s_cd_pref_stage, 2352, CD_CHUNK_SECTORS, g_mmio.cd_fp);
                sectors_read = (u32)got;
                if (sectors_read > 0u) {
                    s_cd_file_lba = want_lba + sectors_read;
                } else {
                    s_cd_file_lba = 0xFFFFFFFFu;
                }
            }
            LightLock_Unlock(&s_cd_io_lock);

            if (sectors_read == 0u) break;

            LightLock_Lock(&s_cd_cache_lock);
            if (s_cd_disc_gen == gen) {
                cd_chunk_store_locked(want_lba, sectors_read, s_cd_pref_stage);
            }
            LightLock_Unlock(&s_cd_cache_lock);

            if (sectors_read < CD_CHUNK_SECTORS) break;
        }
    }
}

static void cd_ensure_sync_init(void) {
    if (s_cd_sync_inited) return;
    s_cd_sync_inited = 1;
    LightLock_Init(&s_cd_io_lock);
    LightLock_Init(&s_cd_cache_lock);
    LightEvent_Init(&s_cd_wake, RESET_ONESHOT);
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    s32 pref_prio = prio + 1;
    if (pref_prio > 0x3F) pref_prio = 0x3F;
    if (pref_prio < 0x18) pref_prio = 0x30;
    s_cd_thread = threadCreate(cd_prefetch_thread, NULL, 16 * 1024, pref_prio, 1, false);
    if (!s_cd_thread) {
        s_cd_thread = threadCreate(cd_prefetch_thread, NULL, 16 * 1024, pref_prio, -1, false);
    }
}
#endif

void ps1_cd_set_disc(int disc_num) {
    if (disc_num < 1 || disc_num > 3) {
        return;
    }
#ifdef __3DS__
    cd_ensure_sync_init();
    LightLock_Lock(&s_cd_cache_lock);
    s_cd_disc_gen++;
    for (int i = 0; i < CD_CACHE_SLOTS; i++) {
        s_cd_chunks[i].valid = 0;
    }
    LightLock_Unlock(&s_cd_cache_lock);

    LightLock_Lock(&s_cd_io_lock);
    if (g_mmio.cd_fp) {
        fclose(g_mmio.cd_fp);
        g_mmio.cd_fp = NULL;
    }
    s_cd_file_lba = 0xFFFFFFFFu;
    if (g_mmio.cd_xa_active) {
        pal_audio_xa_stop();
        g_mmio.cd_xa_active = 0;
    }
    g_mmio.cd_disc_num = disc_num;
    char path[64];
    snprintf(path, sizeof(path), "sdmc:/mgs1/disc%d.bin", disc_num);
    g_mmio.cd_fp = fopen(path, "rb");
    int opened = (g_mmio.cd_fp != NULL);
    LightLock_Unlock(&s_cd_io_lock);
    pal_3ds_log("[CD] Switched to %s (%s)\n", path, opened ? "ok" : "missing");
#else
    if (g_mmio.cd_fp) {
        fclose(g_mmio.cd_fp);
        g_mmio.cd_fp = NULL;
    }
    s_cd_file_lba = 0xFFFFFFFFu;
    if (g_mmio.cd_xa_active) {
        pal_audio_xa_stop();
        g_mmio.cd_xa_active = 0;
    }
    g_mmio.cd_disc_num = disc_num;
    char path[64];
    snprintf(path, sizeof(path), "sdmc:/mgs1/disc%d.bin", disc_num);
    g_mmio.cd_fp = fopen(path, "rb");
    if (g_mmio.cd_fp) {
        static char s_cd_stdio_buf[256 * 1024];
        setvbuf(g_mmio.cd_fp, s_cd_stdio_buf, _IOFBF, sizeof(s_cd_stdio_buf));
    }
    pal_3ds_log("[CD] Switched to %s (%s)\n", path, g_mmio.cd_fp ? "ok" : "missing");
#endif
}

static int cd_disc_file_exists(int disc_num) {
    if (disc_num < 1 || disc_num > 3) return 0;
    char path[64];
    snprintf(path, sizeof(path), "sdmc:/mgs1/disc%d.bin", disc_num);
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
        return 1;
    }
    return 0;
}

void ps1_cd_trigger_lid_swap(int disc_num) {
    if (disc_num < 1 || disc_num > 3) return;
    ps1_cd_set_disc(disc_num);
    s_cd_nop_after_stop = 0;
    s_cd_shell_open_polls = 4; /* CdControlB retries 4 times on CdlStatShellOpen */
    pal_bottom_draw_disc_button(disc_num);
}

void ps1_cd_cycle_disc(void) {
    int cur = ps1_cd_get_disc();
    for (int step = 1; step <= 3; step++) {
        int cand = ((cur - 1 + step) % 3) + 1;
        if (cand != cur && cd_disc_file_exists(cand)) {
            ps1_cd_trigger_lid_swap(cand);
            return;
        }
    }
}

static int cd_read_next_sector(Ps1Cpu *cpu) {
    u32 cur_lba = g_mmio.cd_lba;
#ifdef __3DS__
    cd_ensure_sync_init();
    int hit_slot = -1;
    u32 gen = 0;
    int wake = 0;

    LightLock_Lock(&s_cd_cache_lock);
    gen = s_cd_disc_gen;
    for (int i = 0; i < CD_CACHE_SLOTS; i++) {
        if (s_cd_chunks[i].valid &&
            cur_lba >= s_cd_chunks[i].base_lba &&
            cur_lba < s_cd_chunks[i].base_lba + s_cd_chunks[i].count) {
            hit_slot = i;
            break;
        }
    }
    if (hit_slot >= 0) {
        s_cd_chunks[hit_slot].last_used = ++s_cd_lru_clock;
        memcpy(g_mmio.cd_sector,
               s_cd_chunks[hit_slot].data + (size_t)(cur_lba - s_cd_chunks[hit_slot].base_lba) * 2352u,
               2352u);
        u32 next_chunk = ((cur_lba / CD_CHUNK_SECTORS) + 1u) * CD_CHUNK_SECTORS;
        s_cd_pref_target_lba = next_chunk;
        for (u32 step = 0; step < 2u; step++) {
            u32 cand = next_chunk + step * CD_CHUNK_SECTORS;
            int found = 0;
            for (int i = 0; i < CD_CACHE_SLOTS; i++) {
                if (s_cd_chunks[i].valid && s_cd_chunks[i].base_lba == cand) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                wake = 1;
                break;
            }
        }
    }
    LightLock_Unlock(&s_cd_cache_lock);

    if (hit_slot >= 0) {
        if (wake) {
            LightEvent_Signal(&s_cd_wake);
        }
    } else {
        u32 chunk_base = (cur_lba / CD_CHUNK_SECTORS) * CD_CHUNK_SECTORS;
        u32 got = 0;
        int open_failed = 0;
        char fail_path[64];

        LightLock_Lock(&s_cd_io_lock);
        if (!g_mmio.cd_fp) {
            int disc = (g_mmio.cd_disc_num >= 1 && g_mmio.cd_disc_num <= 3) ? g_mmio.cd_disc_num : 1;
            snprintf(fail_path, sizeof(fail_path), "sdmc:/mgs1/disc%d.bin", disc);
            g_mmio.cd_fp = fopen(fail_path, "rb");
            s_cd_file_lba = 0xFFFFFFFFu;
            if (!g_mmio.cd_fp) {
                open_failed = 1;
            }
        }
        if (g_mmio.cd_fp) {
            if (chunk_base != s_cd_file_lba) {
                long long off = (long long)chunk_base * 2352LL;
                fseek(g_mmio.cd_fp, (long)off, SEEK_SET);
            }
            got = (u32)fread(s_cd_sync_stage, 2352, CD_CHUNK_SECTORS, g_mmio.cd_fp);
            if (got > 0u) {
                s_cd_file_lba = chunk_base + got;
            } else {
                s_cd_file_lba = 0xFFFFFFFFu;
            }
        } else {
            s_cd_file_lba = 0xFFFFFFFFu;
        }
        LightLock_Unlock(&s_cd_io_lock);

        if (open_failed) {
            pal_3ds_log("[CD] Failed to open %s\n", fail_path);
        }

        u32 off = cur_lba - chunk_base;
        if (off < got) {
            memcpy(g_mmio.cd_sector, s_cd_sync_stage + (size_t)off * 2352u, 2352u);
        } else {
            memset(g_mmio.cd_sector, 0, 2352);
        }

        LightLock_Lock(&s_cd_cache_lock);
        if (got > 0u && s_cd_disc_gen == gen) {
            cd_chunk_store_locked(chunk_base, got, s_cd_sync_stage);
        }
        s_cd_pref_target_lba = chunk_base + CD_CHUNK_SECTORS;
        LightLock_Unlock(&s_cd_cache_lock);
        LightEvent_Signal(&s_cd_wake);
    }
#else
    if (!g_mmio.cd_fp) {
        int disc = (g_mmio.cd_disc_num >= 1 && g_mmio.cd_disc_num <= 3) ? g_mmio.cd_disc_num : 1;
        char path[64];
        snprintf(path, sizeof(path), "sdmc:/mgs1/disc%d.bin", disc);
        g_mmio.cd_fp = fopen(path, "rb");
        if (g_mmio.cd_fp) {
            static char s_cd_stdio_buf[256 * 1024];
            setvbuf(g_mmio.cd_fp, s_cd_stdio_buf, _IOFBF, sizeof(s_cd_stdio_buf));
        } else {
            pal_3ds_log("[CD] Failed to open %s\n", path);
        }
    }
    if (g_mmio.cd_fp) {
        if (cur_lba != s_cd_file_lba) {
            long long off = (long long)cur_lba * 2352LL;
            fseek(g_mmio.cd_fp, (long)off, SEEK_SET);
        }
        if (fread(g_mmio.cd_sector, 1, 2352, g_mmio.cd_fp) == 2352) {
            s_cd_file_lba = cur_lba + 1u;
        } else {
            s_cd_file_lba = 0xFFFFFFFFu;
            memset(g_mmio.cd_sector, 0, 2352);
        }
    } else {
        s_cd_file_lba = 0xFFFFFFFFu;
        memset(g_mmio.cd_sector, 0, 2352);
    }
#endif
    g_mmio.cd_lba++;

    /* CD-XA Mode 2 Form 2 Audio sector forwarding to SPU (only for CdlReadS stream reads) */
    if (s_cd_read_is_stream && (g_mmio.cd_mode & 0x40u) && (g_mmio.cd_sector[18] & 0x24u) == 0x24u) {
        if (!(g_mmio.cd_mode & 0x08u) ||
            (g_mmio.cd_sector[16] == g_mmio.cd_filter_file &&
             g_mmio.cd_sector[17] == g_mmio.cd_filter_chan)) {
            if (!g_mmio.cd_xa_active) {
                pal_audio_xa_start((int)cur_lba);
                g_mmio.cd_xa_active = 1;
            }
            pal_audio_xa_feed_sector(g_mmio.cd_sector, (int)cur_lba);
        }
        return 1; /* XA audio sector consumed without INT1 */
    }

    if (g_mmio.cd_mode & 0x20u) {
        g_mmio.cd_data_pos = 12;
        g_mmio.cd_data_len = 2352;
    } else {
        g_mmio.cd_data_pos = 24;
        g_mmio.cd_data_len = 24 + 2048;
    }
    g_mmio.cd_resp_pos = 0;
    g_mmio.cd_resp_len = 1;
    g_mmio.cd_resp[0] = 0x22u;
    cd_fire_irq(cpu, 0x01u); /* INT1: DataReady */
    return 0;
}

void ps1_cd_tick(Ps1Cpu *cpu) {
    if (g_mmio.cd_pending_int2 && (g_mmio.cd_irq_flag & 0x1Fu) == 0u) {
        g_mmio.cd_pending_int2 = 0;
        g_mmio.cd_resp_pos = 0;
        g_mmio.cd_resp_len = 1;
        g_mmio.cd_resp[0] = 0x02u;
        cd_fire_irq(cpu, 0x02u); /* INT2: complete */
        ps1_w8(cpu, 0x800A4144u, 2u); /* CdlComplete fail-safe */
    }

    if (s_cd_read_is_stream && !(g_mmio.cd_mode & 0x08u)) {
        /* Unfiltered 2x CD-ROM STR FMV stream (CdRead2(0x1C0)):
         * 150 sectors/sec at 60 Hz = 2.5 sectors/VBlank (5 halves per tick),
         * never stopping early just because an XA audio sector was fed. */
        s_str_sector_halves += (g_mmio.cd_mode & 0x80u) ? 5 : 3;
        if (s_str_sector_halves > 8) s_str_sector_halves = 8;
        while (s_str_sector_halves >= 2) {
            if (!g_mmio.cd_reading || (g_mmio.cd_irq_flag & 0x1Fu) != 0u ||
                (g_mmio.i_mask & (1u << 2)) == 0u || (g_mmio.cd_irq_enable & 0x1Fu) == 0u) {
                break;
            }
            int rc = cd_read_next_sector(cpu);
            if (rc < 0) {
                break;
            }
            s_str_sector_halves -= 2;
        }
    } else {
        int target_data = (g_mmio.cd_mode & 0x80u) ? 2 : 1;
        int data_sent = 0;
        int xa_sent = 0;
        int max_iters = (g_mmio.cd_mode & 0x40u) ? 6 : 2;
        for (int i = 0; i < max_iters; i++) {
            if (!g_mmio.cd_reading || (g_mmio.cd_irq_flag & 0x1Fu) != 0u ||
                (g_mmio.i_mask & (1u << 2)) == 0u || (g_mmio.cd_irq_enable & 0x1Fu) == 0u) {
                break;
            }
            int rc = cd_read_next_sector(cpu);
            if (rc == 0) {
                data_sent++;
                if (data_sent >= target_data) {
                    break;
                }
            } else if (rc == 1) {
                xa_sent++;
                if (pal_audio_xa_need_sectors() <= 0 || xa_sent >= 2) {
                    break;
                }
            }
        }
    }
}

void ps1_spu_tick(Ps1Cpu *cpu) {
    if (!(g_mmio.i_mask & (1u << 9))) {
        return;
    }
    if (!pal_audio_consume_spu_irq()) {
        return;
    }
    g_mmio.i_stat &= ~(1u << 9);
    u32 spu_cb = ps1_r32(cpu, 0x800AA09Cu + 36u);
    if (spu_cb >= 0x80010000u && spu_cb < 0x80200000u) {
        ps1_call_indirect(cpu, spu_cb);
    }
}

static void cd_exec_cmd(Ps1Cpu *cpu, u8 cmd) {
    static int s_cd_logs = 0;
    static u32 s_prev_lba = 0;
    s_cd_logs++;
    if (s_cd_logs <= 15) {
        pal_3ds_log("[CD #%d ot=%u] cmd=0x%02X lba=%u (prev=%u) irq_flag=0x%02X reading=%d\n",
                    s_cd_logs, s_ot_count, cmd, g_mmio.cd_lba, s_prev_lba, g_mmio.cd_irq_flag, g_mmio.cd_reading);
    }
    s_prev_lba = g_mmio.cd_lba;
    g_mmio.cd_pending_int2 = 0;
    g_mmio.cd_resp_pos = 0;
    g_mmio.cd_resp_len = 1;
    g_mmio.cd_resp[0] = 0x02u; /* Motor on, no error */

    if (cmd != 0x01u) {
        s_cd_nop_after_stop = 0;
    }

    switch (cmd) {
    case 0x01u: /* CdlNop */
        if (s_cd_shell_open_polls > 0) {
            s_cd_shell_open_polls--;
            g_mmio.cd_resp[0] = 0x10u; /* CdlStatShellOpen */
        } else {
            s_cd_nop_after_stop++;
            if (s_cd_nop_after_stop == 15) {
                int target = (g_mmio.cd_disc_num == 1) ? 2 : 1;
                if (cd_disc_file_exists(target)) {
                    ps1_cd_set_disc(target);
                    pal_bottom_draw_disc_button(target);
                    g_mmio.cd_resp[0] = 0x10u; /* CdlStatShellOpen (attempt 1 of 4) */
                    s_cd_shell_open_polls = 3; /* remaining 3 retries inside CdControlB */
                }
            }
        }
        break;
    case 0x02u: /* CdlSetloc */
        s_str_sector_halves = 0;
        if (g_mmio.cd_xa_active) {
            pal_audio_xa_stop();
            g_mmio.cd_xa_active = 0;
        }
        if (g_mmio.cd_param_len >= 3) {
            u32 m = bcd_to_dec(g_mmio.cd_param[0]);
            u32 s = bcd_to_dec(g_mmio.cd_param[1]);
            u32 f = bcd_to_dec(g_mmio.cd_param[2]);
            u32 abs_f = (m * 60u + s) * 75u + f;
            g_mmio.cd_lba = (abs_f >= 150u) ? (abs_f - 150u) : 0u;
        }
        break;
    case 0x06u: /* CdlReadN */
    case 0x1Bu: /* CdlReadS */
        s_cd_read_is_stream = (cmd == 0x1Bu) ? 1u : 0u;
        s_str_sector_halves = 0;
        g_mmio.cd_reading = 1;
        g_mmio.cd_resp[0] = 0x22u;
        g_mmio.cd_param_len = 0;
        cd_fire_irq(cpu, 0x03u);
        return;
    case 0x08u: /* CdlStop */
        s_cd_nop_after_stop = 1;
        g_mmio.cd_reading = 0;
        s_str_sector_halves = 0;
        if (g_mmio.cd_xa_active) {
            pal_audio_xa_stop();
            g_mmio.cd_xa_active = 0;
        }
        break;
    case 0x09u: /* CdlPause */
        g_mmio.cd_reading = 0;
        s_str_sector_halves = 0;
        if (g_mmio.cd_xa_active) {
            pal_audio_xa_stop();
            g_mmio.cd_xa_active = 0;
        }
        break;
    case 0x0Du: /* CdlSetfilter */
        if (g_mmio.cd_param_len >= 2) {
            g_mmio.cd_filter_file = g_mmio.cd_param[0];
            g_mmio.cd_filter_chan = g_mmio.cd_param[1];
        }
        break;
    case 0x0Eu: /* CdlSetmode */
        if (g_mmio.cd_param_len >= 1) {
            g_mmio.cd_mode = g_mmio.cd_param[0];
        }
        break;
    case 0x10u: /* CdlGetlocL */
        g_mmio.cd_resp_len = 8;
        memcpy(g_mmio.cd_resp, g_mmio.cd_sector + 12, 8);
        break;
    case 0x13u: /* CdlGetTN */
        g_mmio.cd_resp_len = 3;
        g_mmio.cd_resp[0] = 0x02u;
        g_mmio.cd_resp[1] = 0x01u;
        g_mmio.cd_resp[2] = 0x01u;
        break;
    case 0x14u: /* CdlGetTD */
        g_mmio.cd_resp_len = 4;
        g_mmio.cd_resp[0] = 0x02u;
        g_mmio.cd_resp[1] = 0x00u;
        g_mmio.cd_resp[2] = 0x02u;
        g_mmio.cd_resp[3] = 0x00u;
        break;
    case 0x19u: /* CdlTest */
        if (g_mmio.cd_param_len > 0 && g_mmio.cd_param[0] == 0x20u) {
            g_mmio.cd_resp_len = 4;
            g_mmio.cd_resp[0] = 0x98u;
            g_mmio.cd_resp[1] = 0x06u;
            g_mmio.cd_resp[2] = 0x10u;
            g_mmio.cd_resp[3] = 0xC3u;
        }
        break;
    default:
        break;
    }

    g_mmio.cd_param_len = 0;
    cd_fire_irq(cpu, 0x03u); /* INT3: ack */

    /* Commands that send a second INT2 completion response */
    if (cmd == 0x07u || cmd == 0x08u || cmd == 0x09u || cmd == 0x0Au ||
        cmd == 0x15u || cmd == 0x16u) {
        if (cmd == 0x08u || cmd == 0x09u) {
            g_mmio.cd_reading = 0;
            if (g_mmio.cd_xa_active) {
                pal_audio_xa_stop();
                g_mmio.cd_xa_active = 0;
            }
        }
        g_mmio.cd_pending_int2 = 1;
        g_mmio.cd_pending_cmd = cmd;
    }
}

u32 ps1_mmio_read(Ps1Cpu *cpu, u32 phys_addr, int size) {
    (void)cpu;
    (void)size;

    /* Joypad SIO0: 0x1F801040 .. 0x1F80104F */
    if (phys_addr >= 0x1F801040u && phys_addr < 0x1F801050u) {
        switch (phys_addr & 0xFu) {
        case 0x0:
            g_mmio.sio_rx_ready = 0;
            return g_mmio.sio_rx_byte;
        case 0x4:
            return 0x00000005u | (g_mmio.sio_rx_ready ? 0x00000002u : 0u);
        case 0x8:
            return g_mmio.sio_mode;
        case 0xA:
            return g_mmio.sio_ctrl;
        case 0xE:
            return g_mmio.sio_baud;
        default:
            return 0;
        }
    }

    /* Interrupts */
    if (phys_addr == 0x1F801070u) {
        return g_mmio.i_stat;
    }
    if (phys_addr == 0x1F801074u) {
        return g_mmio.i_mask;
    }

    /* DMA: 0x1F801080 .. 0x1F8010FF */
    if (phys_addr >= 0x1F801080u && phys_addr < 0x1F801100u) {
        if (phys_addr >= 0x1F8010F0u && phys_addr < 0x1F8010F4u) {
            return g_mmio.dpcr >> ((phys_addr & 3u) * 8u);
        }
        if (phys_addr >= 0x1F8010F4u && phys_addr < 0x1F8010F8u) {
            return g_mmio.dicr >> ((phys_addr & 3u) * 8u);
        }
        u32 ch = (phys_addr - 0x1F801080u) >> 4;
        if (ch < 7u) {
            u32 reg = phys_addr & 0xCu;
            if (reg == 0x0u) return g_mmio.dma[ch].madr;
            if (reg == 0x4u) return g_mmio.dma[ch].bcr;
            if (reg == 0x8u) return g_mmio.dma[ch].chcr;
        }
        return 0;
    }

    /* Timers: 0x1F801100 .. 0x1F80112F */
    if (phys_addr >= 0x1F801100u && phys_addr < 0x1F801130u) {
        u32 idx = (phys_addr - 0x1F801100u) >> 4;
        if (idx < 3u) {
            u32 reg = phys_addr & 0xCu;
            if (reg == 0x0u) {
                if (idx == 2u) {
                    /* Timer 2 is only used by libpad serial delay loops (delay <= 430, >>3);
                       advance by 4096 per read so wait loops complete in 1 iteration instead of 800 */
                    g_mmio.timer[2].counter = (g_mmio.timer[2].counter + 4096u) & 0xFFFFu;
                } else {
                    static u32 s_tmr_reads[2] = { 0, 0 };
                    if ((++s_tmr_reads[idx] & 3u) == 0u) {
                        g_mmio.timer[idx].counter = (g_mmio.timer[idx].counter + 16u) & 0xFFFFu;
                    }
                }
                return g_mmio.timer[idx].counter;
            }
            if (reg == 0x4u) return g_mmio.timer[idx].mode;
            if (reg == 0x8u) return g_mmio.timer[idx].target;
        }
        return 0;
    }

    /* CD-ROM: 0x1F801800 .. 0x1F801803 */
    if (phys_addr >= 0x1F801800u && phys_addr <= 0x1F801803u) {
        static int s_cd_rd_logs = 0;
        if (s_cd_rd_logs < 15) { s_cd_rd_logs++; pal_3ds_log("[CD RD] reg=%u idx=%u\n", phys_addr & 3u, g_mmio.cd_index); }
        u32 reg = phys_addr & 3u;
        if (reg == 0u) {
            u8 st = (u8)(g_mmio.cd_index & 3u);
            st |= 0x18u; /* param FIFO empty + ready to write (PRMEMPT | PRMWRDY) */
            if (g_mmio.cd_resp_pos < g_mmio.cd_resp_len) {
                st |= 0x20u; /* response FIFO not empty */
            }
            if (g_mmio.cd_data_pos < g_mmio.cd_data_len) {
                st |= 0x40u; /* DRQSTS: data FIFO not empty */
            }
            return st;
        }
        if (reg == 1u) {
            if (g_mmio.cd_resp_pos < g_mmio.cd_resp_len) {
                return g_mmio.cd_resp[g_mmio.cd_resp_pos++];
            }
            return 0;
        }
        if (reg == 2u) {
            u32 out = 0;
            int n = (size == 1) ? 1 : ((size == 2) ? 2 : 4);
            for (int i = 0; i < n; i++) {
                u8 b = (g_mmio.cd_data_pos < g_mmio.cd_data_len)
                     ? g_mmio.cd_sector[g_mmio.cd_data_pos++] : 0u;
                out |= ((u32)b << (i * 8));
            }
            return out;
        }
        if (reg == 3u) {
            if (g_mmio.cd_index == 0u) return g_mmio.cd_irq_enable;
            return g_mmio.cd_irq_flag | 0xE0u;
        }
        return 0;
    }

    /* GPU */
    if (phys_addr == 0x1F801810u) {
        return pal_gfx_gp0_read(); /* GPUREAD */
    }
    if (phys_addr == 0x1F801814u) {
        static u32 s_gpustat_field = 0;
        s_gpustat_field ^= 0x80000000u;
        return 0x1C000000u | s_gpustat_field; /* GPUSTAT: ready + alternating field */
    }

    /* MDEC: 0x1F801820 .. 0x1F801827 */
    if (phys_addr == 0x1F801820u) {
        return pal_mdec_read_data();
    }
    if (phys_addr == 0x1F801824u) {
        return pal_mdec_read_status();
    }

    /* SPU: 0x1F801C00 .. 0x1F801FFF */
    if (phys_addr >= 0x1F801C00u && phys_addr < 0x1F802000u) {
        u32 lo = pal_audio_spu_read_reg(phys_addr);
        if (size == 4) {
            u32 hi = pal_audio_spu_read_reg(phys_addr + 2u);
            return lo | (hi << 16);
        }
        return lo;
    }

    return 0;
}

void ps1_mmio_write(Ps1Cpu *cpu, u32 phys_addr, u32 val, int size) {
    (void)size;

    /* Joypad SIO0 */
    if (phys_addr >= 0x1F801040u && phys_addr < 0x1F801050u) {
        switch (phys_addr & 0xFu) {
        case 0x0:
            sio0_tx((u8)val);
            break;
        case 0x8:
            g_mmio.sio_mode = (u16)val;
            break;
        case 0xA:
            g_mmio.sio_ctrl = (u16)val;
            if (val & 0x0040u) {
                g_mmio.sio_step = 0;
                g_mmio.sio_device = 0;
                g_mmio.sio_rx_ready = 0;
            }
            if (!(val & 0x0002u)) {
                g_mmio.sio_step = 0;
                g_mmio.sio_device = 0;
            }
            break;
        case 0xE:
            g_mmio.sio_baud = (u16)val;
            break;
        default:
            break;
        }
        return;
    }

    /* Interrupts */
    if (phys_addr == 0x1F801070u) {
        g_mmio.i_stat &= val;
        return;
    }
    if (phys_addr == 0x1F801074u) {
        u32 old_imask = g_mmio.i_mask;
        g_mmio.i_mask = val & 0x7FFu;
        if (!(old_imask & (1u << 2)) && (g_mmio.i_mask & (1u << 2)) &&
            (g_mmio.i_stat & (1u << 2)) && (g_mmio.cd_irq_flag & 0x1Fu) &&
            (g_mmio.cd_irq_enable & 0x1Fu)) {
            cd_fire_irq(cpu, g_mmio.cd_irq_flag);
        }
        if ((g_mmio.i_mask & (1u << 3)) && (g_mmio.i_stat & (1u << 3))) {
            ps1_dma_irq_dispatch(cpu);
        }
        return;
    }

    /* DMA */
    if (phys_addr >= 0x1F801080u && phys_addr < 0x1F801100u) {
        if (phys_addr >= 0x1F8010F0u && phys_addr < 0x1F8010F4u) {
            u32 shift = (phys_addr & 3u) * 8u;
            u32 wmask = (size == 1) ? (0xFFu << shift) : ((size == 2) ? (0xFFFFu << shift) : 0xFFFFFFFFu);
            g_mmio.dpcr = (g_mmio.dpcr & ~wmask) | ((val << shift) & wmask);
            return;
        }
        if (phys_addr >= 0x1F8010F4u && phys_addr < 0x1F8010F8u) {
            u32 shift = (phys_addr & 3u) * 8u;
            u32 wmask = (size == 1) ? (0xFFu << shift) : ((size == 2) ? (0xFFFFu << shift) : 0xFFFFFFFFu);
            u32 sval  = (val << shift) & wmask;
            u32 rw_mask = wmask & 0x00FFFFFFu;
            u32 ack_mask = sval & 0x7F000000u;
            g_mmio.dicr = ((g_mmio.dicr & ~rw_mask) | (sval & rw_mask)) & ~ack_mask;
            dicr_recompute_master(0);
            ps1_dma_irq_dispatch(cpu);
            return;
        }
        u32 ch = (phys_addr - 0x1F801080u) >> 4;
        if (ch < 7u) {
            u32 reg = phys_addr & 0xCu;
            if (reg == 0x0u) {
                g_mmio.dma[ch].madr = val;
            } else if (reg == 0x4u) {
                g_mmio.dma[ch].bcr = val;
            } else if (reg == 0x8u) {
                g_mmio.dma[ch].chcr = val;
                u32 sync = (val >> 9) & 3u;
                int start = (val & 0x01000000u) != 0;
                int trig  = (sync != 0) || ((val & 0x10000000u) != 0);
                if (start && trig) {
                    if (ch == 1u && !(val & 1u) && sync == 1u && !pal_mdec_has_output()) {
                        /* DecDCTout armed before DecDCTin; leave bit 24 set until MDEC has output */
                    } else {
                        dma_run_channel(cpu, (int)ch);
                    }
                }
            }
        }
        return;
    }

    /* Timers */
    if (phys_addr >= 0x1F801100u && phys_addr < 0x1F801130u) {
        u32 idx = (phys_addr - 0x1F801100u) >> 4;
        if (idx < 3u) {
            u32 reg = phys_addr & 0xCu;
            if (reg == 0x0u) g_mmio.timer[idx].counter = val & 0xFFFFu;
            else if (reg == 0x4u) g_mmio.timer[idx].mode = val & 0xFFFFu;
            else if (reg == 0x8u) g_mmio.timer[idx].target = val & 0xFFFFu;
        }
        return;
    }

    /* CD-ROM */
    if (phys_addr >= 0x1F801800u && phys_addr <= 0x1F801803u) {
        static int s_cd_wr_logs = 0;
        if (s_cd_wr_logs < 15) { s_cd_wr_logs++; pal_3ds_log("[CD WR] reg=%u idx=%u val=0x%02X\n", phys_addr & 3u, g_mmio.cd_index, val & 0xFFu); }
        u32 reg = phys_addr & 3u;
        if (reg == 0u) {
            g_mmio.cd_index = (u8)(val & 3u);
        } else if (reg == 1u && g_mmio.cd_index == 0u) {
            cd_exec_cmd(cpu, (u8)val);
        } else if (reg == 2u) {
            if (g_mmio.cd_index == 0u) {
                if (g_mmio.cd_param_len < 16u) {
                    g_mmio.cd_param[g_mmio.cd_param_len++] = (u8)val;
                }
            } else if (g_mmio.cd_index == 1u) {
                g_mmio.cd_irq_enable = (u8)val;
            }
        } else if (reg == 3u) {
            if (g_mmio.cd_index == 0u) {
                /* HCHPCTL: bit 7 = BFRD (request data) */
            } else if (g_mmio.cd_index == 1u) {
                g_mmio.cd_irq_flag &= (u8)~(val & 0x1Fu);
                if (val & 0x40u) {
                    g_mmio.cd_param_len = 0;
                }
                if (g_mmio.cd_pending_int2 && (g_mmio.cd_irq_flag & 0x1Fu) == 0u) {
                    g_mmio.cd_pending_int2 = 0;
                    g_mmio.cd_resp_pos = 0;
                    g_mmio.cd_resp_len = 1;
                    g_mmio.cd_resp[0] = 0x02u;
                    cd_fire_irq(cpu, 0x02u); /* INT2: complete */
                    ps1_w8(cpu, 0x800A4144u, 2u); /* CdlComplete fail-safe */
                }
            }
        }
        return;
    }

    /* GPU */
    if (phys_addr == 0x1F801810u) {
        static int s_gp0_logs = 0;
        if (s_gp0_logs < 10) { s_gp0_logs++; pal_3ds_log("[GP0] 0x%08X\n", val); }
        if (g_ps1_has_pending_ot) {
            ps1_mmio_flush_pending_ot(cpu);
        }
        pal_gfx_gp0(val);
        return;
    }
    if (phys_addr == 0x1F801814u) {
        static int s_gp1_logs = 0;
        if (s_gp1_logs < 10) { s_gp1_logs++; pal_3ds_log("[GP1] 0x%08X\n", val); }
        if (((val >> 24) & 0xFFu) <= 0x01u) {
            g_ps1_has_pending_ot = 0;
        }
        pal_gfx_gp1(val);
        return;
    }

    /* MDEC: 0x1F801820 .. 0x1F801827 */
    if (phys_addr == 0x1F801820u) {
        pal_mdec_write_cmd(val);
        if ((g_mmio.dma[1].chcr & 0x01000000u) && pal_mdec_has_output()) {
            dma_run_channel(cpu, 1);
        }
        return;
    }
    if (phys_addr == 0x1F801824u) {
        pal_mdec_write_ctrl(val);
        return;
    }

    /* SPU */
    if (phys_addr >= 0x1F801C00u && phys_addr < 0x1F802000u) {
        pal_audio_spu_write_reg(phys_addr, (u16)(val & 0xFFFFu));
        if (size == 4) {
            pal_audio_spu_write_reg(phys_addr + 2u, (u16)((val >> 16) & 0xFFFFu));
        }
        return;
    }
}
