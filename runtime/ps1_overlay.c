#include "ps1_overlay.h"
#include "ps1_mem.h"
#include "ps1_pal_shim.h"
#include "overlay_registry.h"
#include <string.h>

static const Ps1OverlayEntry *g_active_overlay = NULL;
static u32 g_cached_head[4] = { 0u, 0u, 0u, 0u };
static u32 g_crc32_table[256];
static int g_crc32_init = 0;

#define ICACHE_SIZE 512u
typedef struct {
    u32 addr;
    Ps1RecompFunc fn;
} IcacheEntry;
static IcacheEntry s_icache[ICACHE_SIZE];

static void init_crc32_table(void) {
    if (g_crc32_init) {
        return;
    }
    for (u32 i = 0; i < 256u; i++) {
        u32 c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        g_crc32_table[i] = c;
    }
    g_crc32_init = 1;
}

static u32 calc_crc32(const u8 *data, u32 len) {
    init_crc32_table();
    u32 c = 0xFFFFFFFFu;
    for (u32 i = 0; i < len; i++) {
        c = g_crc32_table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

static Ps1RecompFunc overlay_table_lookup(const Ps1OverlayEntry *ovl, u32 norm_addr) {
    u32 lo = 0;
    u32 hi = ovl->count;
    while (lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        u32 maddr = ovl->table[mid].addr;
        if (maddr == norm_addr) {
            return ovl->table[mid].func;
        }
        if (maddr < norm_addr) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return (Ps1RecompFunc)0;
}

static void read_ram_head(Ps1Cpu *cpu, u32 phys, u32 out_head[4]) {
    memcpy(out_head, cpu->ram + phys, 16u);
}

int ps1_overlay_detect(Ps1Cpu *cpu) {
    memset(s_icache, 0, sizeof(s_icache));
    if (!cpu || !cpu->ram) {
        g_active_overlay = NULL;
        return 0;
    }
    u32 phys = PS1_OVERLAY_LOAD_ADDR & PS1_RAM_MASK;
    if (phys + 16u > PS1_RAM_SIZE) {
        return 0;
    }

    u32 head[4];
    read_ram_head(cpu, phys, head);
    memcpy(g_cached_head, head, sizeof(head));

    /* { 0, 0 } at start of CHARA table means stage chara table was reset/unloaded */
    if (head[0] == 0u && head[1] == 0u) {
        g_active_overlay = NULL;
        return 0;
    }

    for (u32 i = 0; i < ps1_overlay_registry_count; i++) {
        const Ps1OverlayEntry *e = &ps1_overlay_registry[i];
        if (memcmp(head, e->head_words, 16u) != 0) {
            continue;
        }
        if (phys + e->size > PS1_RAM_SIZE) {
            continue;
        }
        u32 crc = calc_crc32(cpu->ram + phys, e->size);
        if (crc == e->crc32) {
            g_active_overlay = e;
            pal_3ds_log("ps1_overlay: activated '%s' (%u funcs, crc32=0x%08X)\n",
                         e->name, e->count, e->crc32);
            return 1;
        }
        pal_3ds_log("ps1_overlay: head matched '%s' but crc32=0x%08X != 0x%08X (size=%u)\n",
                     e->name, crc, e->crc32, e->size);
    }

    pal_3ds_log("ps1_overlay: unknown overlay at 0x%08X head=%08X %08X %08X %08X\n",
                 PS1_OVERLAY_LOAD_ADDR, head[0], head[1], head[2], head[3]);
    g_active_overlay = NULL;
    return 0;
}

int ps1_overlay_activate_by_name(const char *name) {
    if (!name) {
        return 0;
    }
    memset(s_icache, 0, sizeof(s_icache));
    for (u32 i = 0; i < ps1_overlay_registry_count; i++) {
        const Ps1OverlayEntry *e = &ps1_overlay_registry[i];
        if (strcmp(e->name, name) == 0) {
            g_active_overlay = e;
            memcpy(g_cached_head, e->head_words, sizeof(g_cached_head));
            pal_3ds_log("ps1_overlay: activated '%s' by name (%u funcs)\n",
                         e->name, e->count);
            return 1;
        }
    }
    return 0;
}

const char *ps1_overlay_active_name(void) {
    return g_active_overlay ? g_active_overlay->name : NULL;
}

void ps1_overlay_init(Ps1Cpu *cpu) {
    (void)cpu;
    g_active_overlay = NULL;
    memset(g_cached_head, 0, sizeof(g_cached_head));
    memset(s_icache, 0, sizeof(s_icache));
    init_crc32_table();
    ps1_set_dispatch_fn(ps1_overlay_dispatch);
}

void ps1_overlay_dispatch(Ps1Cpu *cpu, u32 addr) {
    u32 norm = (addr & 0x1FFFFFFFu) | 0x80000000u;

    if (cpu && cpu->ram) {
        const u32 *h = (const u32 *)(cpu->ram + (PS1_OVERLAY_LOAD_ADDR & PS1_RAM_MASK));
        if (h[0] != g_cached_head[0] || h[1] != g_cached_head[1] ||
            h[2] != g_cached_head[2] || h[3] != g_cached_head[3] ||
            (norm >= PS1_OVERLAY_LOAD_ADDR && !g_active_overlay && (h[0] != 0u || h[1] != 0u))) {
            ps1_overlay_detect(cpu);
        }
    }

    IcacheEntry *ice = &s_icache[(norm >> 2) & (ICACHE_SIZE - 1u)];
    if (__builtin_expect(ice->addr == norm && ice->fn != NULL, 1)) {
        ice->fn(cpu);
        return;
    }

    if (norm >= PS1_OVERLAY_LOAD_ADDR && g_active_overlay) {
        Ps1RecompFunc ovl_fn = overlay_table_lookup(g_active_overlay, norm);
        if (ovl_fn) {
            ice->addr = norm;
            ice->fn = ovl_fn;
            ovl_fn(cpu);
            return;
        }
    }

    Ps1RecompFunc main_fn = ps1_recomp_lookup(addr);
    if (main_fn) {
        ice->addr = norm;
        ice->fn = main_fn;
        main_fn(cpu);
        return;
    }

    pal_3ds_log("ps1_overlay_dispatch: unmapped indirect call 0x%08X (overlay=%s, ra=0x%08X)\n",
                 addr, g_active_overlay ? g_active_overlay->name : "<none>",
                 cpu ? cpu->r[31] : 0u);
}
