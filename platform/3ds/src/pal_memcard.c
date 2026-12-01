#include "pal_3ds.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define MC_SECTOR_SIZE   128u
#define MC_SECTOR_COUNT  1024u
#define MC_FILE_SIZE     (MC_SECTOR_SIZE * MC_SECTOR_COUNT) /* 128 KB */
#define MC_NUM_PORTS     2

static const char *const sMcPaths[MC_NUM_PORTS] = {
    "sdmc:/mgs1/mgs1_mc1.mcr",
    "sdmc:/mgs1/mgs1_mc2.mcr",
};

static u8  sMcImage[MC_NUM_PORTS][MC_FILE_SIZE];
static int sMcLoaded[MC_NUM_PORTS] = { 0, 0 };
static int sMcDirty[MC_NUM_PORTS]  = { 0, 0 };

static void format_mcr_in_ram(u8 *img)
{
    memset(img, 0, MC_FILE_SIZE);

    /* Sector 0: Header frame ("MC" + 0x0E checksum) */
    img[0] = 'M';
    img[1] = 'C';
    img[127] = 0x0E;

    /* Sectors 1..15: Directory frames (free block marker 0xA0) */
    for (u32 s = 1; s < 16u; s++) {
        u8 *sec = img + s * MC_SECTOR_SIZE;
        sec[0] = 0xA0;
        sec[8] = 0xFF;
        sec[9] = 0xFF;
        u8 x = 0;
        for (u32 i = 0; i < 127u; i++) {
            x ^= sec[i];
        }
        sec[127] = x;
    }

    /* Sectors 16..35: Broken sector list (none: 0xFFFFFFFF) */
    for (u32 s = 16; s < 36u; s++) {
        u8 *sec = img + s * MC_SECTOR_SIZE;
        sec[0] = 0xFF;
        sec[1] = 0xFF;
        sec[2] = 0xFF;
        sec[3] = 0xFF;
        sec[8] = 0xFF;
        sec[9] = 0xFF;
        sec[127] = 0x00;
    }
}

int pal_memcard_flush(int port)
{
    if (port < 0 || port >= MC_NUM_PORTS || !sMcLoaded[port]) {
        return -1;
    }
    if (!sMcDirty[port]) {
        return 0;
    }

    mkdir("sdmc:/mgs1", 0777);
    const char *path = sMcPaths[port];
    FILE *f = fopen(path, "wb");
    if (!f) {
        pal_3ds_log("[MC] Failed to flush %s\n", path);
        return -1;
    }
    size_t written = fwrite(sMcImage[port], 1, MC_FILE_SIZE, f);
    fflush(f);
    fclose(f);
    if (written != MC_FILE_SIZE) {
        pal_3ds_log("[MC] Short write flushing %s (%u/%u)\n", path, (unsigned)written, (unsigned)MC_FILE_SIZE);
        return -1;
    }
    sMcDirty[port] = 0;
    return 0;
}

static int ensure_mc_loaded(int port)
{
    if (port < 0 || port >= MC_NUM_PORTS) {
        return -1;
    }
    if (sMcLoaded[port]) {
        return 0;
    }

    mkdir("sdmc:/mgs1", 0777);

    const char *path = sMcPaths[port];
    FILE *f = fopen(path, "rb");
    if (f) {
        size_t rd = fread(sMcImage[port], 1, MC_FILE_SIZE, f);
        fclose(f);
        if (rd == MC_FILE_SIZE && sMcImage[port][0] == 'M' && sMcImage[port][1] == 'C') {
            sMcLoaded[port] = 1;
            sMcDirty[port] = 0;
            return 0;
        }
    }

    format_mcr_in_ram(sMcImage[port]);
    sMcLoaded[port] = 1;
    sMcDirty[port] = 1;
    if (pal_memcard_flush(port) != 0) {
        sMcLoaded[port] = 0;
        return -1;
    }
    pal_3ds_log("[MC] Created formatted 128KB card: %s\n", path);
    return 0;
}

int pal_memcard_is_present(int port)
{
    return (ensure_mc_loaded(port) == 0) ? 1 : 0;
}

int pal_memcard_read_sector(int port, u32 sector, u8 *buf)
{
    if (!buf || sector >= MC_SECTOR_COUNT) {
        return -1;
    }
    if (ensure_mc_loaded(port) != 0) {
        return -1;
    }
    memcpy(buf, sMcImage[port] + sector * MC_SECTOR_SIZE, MC_SECTOR_SIZE);
    return 0;
}

int pal_memcard_write_sector(int port, u32 sector, const u8 *buf)
{
    if (!buf || sector >= MC_SECTOR_COUNT) {
        return -1;
    }
    if (ensure_mc_loaded(port) != 0) {
        return -1;
    }
    memcpy(sMcImage[port] + sector * MC_SECTOR_SIZE, buf, MC_SECTOR_SIZE);
    sMcDirty[port] = 1;
    return 0;
}
