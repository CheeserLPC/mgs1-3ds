#include "ps1_mem.h"
#include "ps1_overlay.h"
#include "ps1_pal_shim.h"
#include "mgs_addrs.h"
#include "recomp_funcs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_mgs_is_disc3 = 0;

/* Optional Disc 3 (VR-Disc) lifted dispatch lookup */
extern Ps1RecompFunc ps1_vr_recomp_lookup(uint32_t addr) __attribute__((weak));

Ps1RecompFunc ps1_active_recomp_lookup(uint32_t addr) {
    if (g_mgs_is_disc3 && ps1_vr_recomp_lookup) {
        return ps1_vr_recomp_lookup(addr);
    }
    return ps1_recomp_lookup(addr);
}

static Ps1DispatchFn g_dispatch_fn = NULL;

void ps1_set_dispatch_fn(Ps1DispatchFn fn) {
    g_dispatch_fn = fn;
}

void ps1_recomp_dispatch(Ps1Cpu *cpu, u32 addr) {
    if (g_dispatch_fn && g_dispatch_fn != ps1_recomp_dispatch) {
        g_dispatch_fn(cpu, addr);
        return;
    }
    Ps1RecompFunc fn = ps1_active_recomp_lookup(addr);
    if (fn) {
        fn(cpu);
        return;
    }
    pal_3ds_log("ps1_recomp_dispatch: unmapped indirect call 0x%08X (ra=0x%08X)\n",
                 addr, cpu->r[31]);
}

void ps1_recomp_entry(Ps1Cpu *cpu) {
    Ps1RecompFunc fn = ps1_active_recomp_lookup(cpu->pc);
    if (fn) {
        fn(cpu);
    } else {
        pal_3ds_log("ps1_recomp_entry: no lifted function at PC=0x%08X\n", cpu->pc);
    }
}

void ps1_call_indirect(Ps1Cpu *cpu, u32 addr) {
    if (__builtin_expect(g_ps1_has_pending_ot, 0) &&
        cpu->r[31] == MGS_ADDR_GV_EXEC_RA && cpu->r[18] <= 7u) {
        ps1_mmio_flush_pending_ot(cpu);
    }
    u32 phys = addr & 0x1FFFFFFFu;
    if (phys == 0x000000A0u) {
        ps1_bios_a0(cpu);
        return;
    }
    if (phys == 0x000000B0u) {
        ps1_bios_b0(cpu);
        return;
    }
    if (phys == 0x000000C0u) {
        ps1_bios_c0(cpu);
        return;
    }
    if (phys >= 0x0000C000u && phys < 0x0000C080u) {
        cpu->r[9] = (phys - 0x0000C000u) >> 2;
        ps1_bios_c0(cpu);
        return;
    }
    if (g_dispatch_fn) {
        g_dispatch_fn(cpu, addr);
        return;
    }
    ps1_recomp_dispatch(cpu, addr);
}

/* Optional embedded PS-X EXE symbols (bin2s) */
extern const u8 SLPM_862_47[] __attribute__((weak));
extern const u8 SLPM_862_47_end[] __attribute__((weak));
extern const u8 SLPM_862_49[] __attribute__((weak));
extern const u8 SLPM_862_49_end[] __attribute__((weak));

static int load_psx_exe_bytes(Ps1Cpu *cpu, const u8 *buf, size_t len) {
    if (len < 2048u || memcmp(buf, "PS-X EXE", 8) != 0) {
        return -1;
    }
    u32 init_pc, init_gp, dst_addr, text_size, sp_base, sp_off;
    memcpy(&init_pc,   buf + 0x10, 4);
    memcpy(&init_gp,   buf + 0x14, 4);
    memcpy(&dst_addr,  buf + 0x18, 4);
    memcpy(&text_size, buf + 0x1C, 4);
    memcpy(&sp_base,   buf + 0x30, 4);
    memcpy(&sp_off,    buf + 0x34, 4);

    u32 phys = dst_addr & PS1_RAM_MASK;
    size_t avail = len - 2048u;
    if (text_size > avail) text_size = (u32)avail;
    if (phys + text_size > PS1_RAM_SIZE) {
        text_size = PS1_RAM_SIZE - phys;
    }
    memcpy(cpu->ram + phys, buf + 2048u, text_size);

    cpu->pc = init_pc;
    cpu->r[28] = init_gp;
    u32 sp = sp_base + sp_off;
    if (sp == 0u) sp = 0x801FFF00u;
    cpu->r[29] = sp;
    cpu->r[30] = sp;
    cpu->r[31] = 0x80000000u;
    return 0;
}

static int load_slpm_exe(Ps1Cpu *cpu) {
    const u8 *emb_start = g_mgs_is_disc3 ? &SLPM_862_49[0] : &SLPM_862_47[0];
    const u8 *emb_end   = g_mgs_is_disc3 ? &SLPM_862_49_end[0] : &SLPM_862_47_end[0];
    const char *exe_name = g_mgs_is_disc3 ? "SLPM_862.49" : "SLPM_862.47";
    if (emb_start && emb_end && emb_end > emb_start) {
        size_t sz = (size_t)(emb_end - emb_start);
        if (load_psx_exe_bytes(cpu, emb_start, sz) == 0) {
            pal_3ds_log("Loaded embedded %s (%u bytes)\n", exe_name, (unsigned)sz);
            return 0;
        }
    }

    static const char *const paths_d12[] = {
        "romfs:/SLPM_862.47",
        "sdmc:/mgs1/SLPM_862.47",
        "sdmc:/SLPM_862.47",
        "SLPM_862.47",
    };
    static const char *const paths_d3[] = {
        "romfs:/SLPM_862.49",
        "sdmc:/mgs1/SLPM_862.49",
        "sdmc:/SLPM_862.49",
        "SLPM_862.49",
    };
    const char *const *paths = g_mgs_is_disc3 ? paths_d3 : paths_d12;
    size_t npaths = 4u;
    for (size_t i = 0; i < npaths; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long fsz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (fsz > 2048 && fsz <= (long)(PS1_RAM_SIZE + 4096u)) {
            u8 *tmp = (u8 *)malloc((size_t)fsz);
            if (tmp) {
                size_t rd = fread(tmp, 1, (size_t)fsz, f);
                int rc = load_psx_exe_bytes(cpu, tmp, rd);
                free(tmp);
                if (rc == 0) {
                    fclose(f);
                    pal_3ds_log("Loaded %s (%ld bytes)\n", paths[i], fsz);
                    return 0;
                }
            }
        }
        fclose(f);
    }
    return -1;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    Ps1Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));

    cpu.ram = (u8 *)calloc(1, PS1_RAM_SIZE);
    cpu.scratch = (u8 *)calloc(1, PS1_SCRATCH_SIZE);
    if (!cpu.ram || !cpu.scratch) {
        pal_3ds_log("Failed to allocate PS1 RAM/scratchpad\n");
        free(cpu.ram);
        free(cpu.scratch);
        return -1;
    }

    g_mgs_is_disc3 = (ps1_cd_get_disc() == 3 && ps1_vr_recomp_lookup != NULL) ? 1 : 0;

    ps1_mmio_init(&cpu);
    ps1_bios_init(&cpu);
    pal_gfx_init();
    pal_audio_init();
    ps1_overlay_init(&cpu);

    if (load_slpm_exe(&cpu) != 0) {
        pal_3ds_log("Warning: SLPM_862.47 not found; using default entry state\n");
        cpu.pc = 0x80010000u;
        cpu.r[29] = 0x801FFF00u;
        cpu.r[30] = 0x801FFF00u;
        cpu.r[31] = 0x80000000u;
    }

    pal_3ds_log("Starting recompiled MGS1 at PC=0x%08X GP=0x%08X SP=0x%08X\n",
                 cpu.pc, cpu.r[28], cpu.r[29]);

    /* Seed CD_status = CdlComplete (2) so initial CdControlF doesn't spin before first command */
    ps1_w8(&cpu, MGS_ADDR_CD_STATUS, 2u);

    ps1_recomp_entry(&cpu);

    free(cpu.ram);
    free(cpu.scratch);
    return 0;
}
