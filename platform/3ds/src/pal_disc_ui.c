#include <3ds.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pal_3ds.h"

/* =========================================================================
 * MGS1-Styled Bottom Screen Disc Selector (320x240)
 *
 * Loads MGS1's authentic 2bpp anti-aliased menu/save font (font.res, 0xca68)
 * and resident menu SFX (Wave 4 cursor, Wave 64 confirm from init's .wvx)
 * dynamically at runtime from whichever disc image is present on SDMC.
 * ========================================================================= */

#define FB_W 320
#define FB_H 240

static inline u16 rd_le16(const u8 *p)
{
    return (u16)p[0] | ((u16)p[1] << 8);
}

static inline u32 rd_le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline u32 rd_be24(const u8 *p)
{
    return ((u32)p[0] << 16) | ((u32)p[1] << 8) | (u32)p[2];
}

static inline u32 rd_be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

/* =========================================================================
 * Runtime Asset Loader (ISO9660 -> STAGE.DIR -> init -> font.res)
 * ========================================================================= */

typedef struct {
    u8 *font_data;
    u32 font_size;
    u32 font_glyph_base;
} DiscUiAssets;

static bool read_raw_sector(FILE *f, u32 lba, u8 out[2048])
{
    if (fseek(f, (long)((u64)lba * 2352ULL + 24ULL), SEEK_SET) != 0) {
        return false;
    }
    return fread(out, 1, 2048, f) == 2048;
}

static bool read_raw_bytes(FILE *f, u32 start_lba, u32 byte_offset, u8 *dst, u32 len)
{
    u8 sec[2048];
    u32 lba = start_lba + (byte_offset >> 11);
    u32 off = byte_offset & 2047u;
    u32 rem = len;
    while (rem > 0) {
        if (!read_raw_sector(f, lba, sec)) return false;
        u32 chunk = 2048u - off;
        if (chunk > rem) chunk = rem;
        memcpy(dst, sec + off, chunk);
        dst += chunk;
        rem -= chunk;
        lba++;
        off = 0;
    }
    return true;
}

static bool find_stage_dir_lba(FILE *f, u32 *out_lba)
{
    u8 sec[2048];
    if (!read_raw_sector(f, 16, sec)) return false;
    if (memcmp(sec + 1, "CD001", 5) != 0) return false;

    u32 root_lba  = rd_le32(sec + 158);
    u32 root_size = rd_le32(sec + 166);
    u32 root_secs = (root_size + 2047u) >> 11;
    if (root_secs > 16) root_secs = 16;

    for (u32 s = 0; s < root_secs; s++) {
        if (!read_raw_sector(f, root_lba + s, sec)) return false;
        u32 pos = 0;
        while (pos < 2048) {
            u8 rec_len = sec[pos];
            if (rec_len == 0) break;
            if (pos + rec_len > 2048) break;
            u8 name_len = sec[pos + 32];
            if (name_len >= 9 && pos + 33 + name_len <= 2048) {
                if (strncasecmp((const char *)(sec + pos + 33), "STAGE.DIR", 9) == 0) {
                    *out_lba = rd_le32(sec + pos + 2);
                    return true;
                }
            }
            pos += rec_len;
        }
    }
    return false;
}

static bool find_init_stage_lba(FILE *f, u32 stage_dir_lba, u32 *out_init_lba)
{
    u8 sec[2048];
    if (!read_raw_sector(f, stage_dir_lba, sec)) return false;
    u32 hdr_size = rd_le32(sec);
    if (hdr_size < 16 || hdr_size > 2048) hdr_size = 2048;

    for (u32 off = 4; off + 12 <= hdr_size; off += 12) {
        if (memcmp(sec + off, "init\0", 5) == 0) {
            u32 rel = rd_le32(sec + off + 8);
            *out_init_lba = stage_dir_lba + rel;
            return true;
        }
    }
    return false;
}

static void load_disc_ui_assets(DiscUiAssets *a, const char *disc_path)
{
    memset(a, 0, sizeof(*a));
    if (!disc_path) return;

    FILE *f = fopen(disc_path, "rb");
    if (!f) return;

    u32 stage_dir_lba = 0, init_lba = 0;
    if (!find_stage_dir_lba(f, &stage_dir_lba) ||
        !find_init_stage_lba(f, stage_dir_lba, &init_lba)) {
        fclose(f);
        return;
    }

    u8 hdr[2048];
    if (!read_raw_sector(f, init_lba, hdr)) {
        fclose(f);
        return;
    }

    u32 cur_off = 2048u;
    bool prev_cache = false;
    u32 rd_off = 0, rd_sz = 0;

    for (u32 pos = 4; pos + 8 <= 2048; pos += 8) {
        u32 tag_word = rd_le32(hdr + pos);
        u32 sz       = rd_le32(hdr + pos + 4);
        if (tag_word == 0 && sz == 0) break;

        u8 c1 = (u8)((tag_word >> 16) & 0xFFu);
        u8 c2 = (u8)((tag_word >> 24) & 0xFFu);
        bool is_cache = (c1 == 'c');

        if (!is_cache || !prev_cache) {
            cur_off = (cur_off + 2047u) & ~2047u;
        }

        if (c1 == 'r' && c2 == 'd' && rd_sz == 0) {
            rd_off = cur_off;
            rd_sz  = sz;
            break;
        }

        cur_off += sz;
        prev_cache = is_cache;
    }

    /* Extract font.res (hash 0xca68, ext 'r') from resident .dar (rd) */
    if (rd_sz > 16 && rd_sz <= 512u * 1024u) {
        u8 *rd = (u8 *)malloc(rd_sz);
        if (rd) {
            if (read_raw_bytes(f, init_lba, rd_off, rd, rd_sz)) {
                u32 pos = 0;
                while (pos + 8u <= rd_sz) {
                    u16 hash = rd_le16(rd + pos);
                    u8  ext  = rd[pos + 2];
                    u32 esz  = rd_le32(rd + pos + 4);
                    if (hash == 0 && ext == 0 && esz == 0) break;
                    if (pos + 8u + esz > rd_sz) break;
                    if (hash == 0xca68u && ext == 'r' && esz >= 0x200u) {
                        u32 base = rd_be32(rd + pos + 8u);
                        if (base >= 0x188u && base < esz) {
                            a->font_data = (u8 *)malloc(esz);
                            if (a->font_data) {
                                memcpy(a->font_data, rd + pos + 8u, esz);
                                a->font_size = esz;
                                a->font_glyph_base = base;
                            }
                        }
                        break;
                    }
                    pos += 8u + esz;
                }
            }
            free(rd);
        }
    }

    fclose(f);
}

static void free_disc_ui_assets(DiscUiAssets *a)
{
    if (a->font_data) {
        free(a->font_data);
        a->font_data = NULL;
    }
    a->font_size = 0;
    a->font_glyph_base = 0;
}

/* =========================================================================
 * 320x240 Bottom-Screen Software Renderer (GSP_BGR8_OES, 90 deg CCW)
 * ========================================================================= */

static inline void put_px(u8 *fb, int x, int y, u8 r, u8 g, u8 b)
{
    if ((unsigned)x >= FB_W || (unsigned)y >= FB_H) return;
    u8 *p = fb + ((x * FB_H) + (FB_H - 1 - y)) * 3;
    p[0] = b;
    p[1] = g;
    p[2] = r;
}

static inline void blend_px(u8 *fb, int x, int y, u8 r, u8 g, u8 b, u8 alpha)
{
    if ((unsigned)x >= FB_W || (unsigned)y >= FB_H) return;
    u8 *p = fb + ((x * FB_H) + (FB_H - 1 - y)) * 3;
    u32 inv = 255u - (u32)alpha;
    p[0] = (u8)(((u32)p[0] * inv + (u32)b * alpha) >> 8);
    p[1] = (u8)(((u32)p[1] * inv + (u32)g * alpha) >> 8);
    p[2] = (u8)(((u32)p[2] * inv + (u32)r * alpha) >> 8);
}

static void fill_rect(u8 *fb, int x, int y, int w, int h, u8 r, u8 g, u8 b)
{
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > FB_W ? FB_W : (x + w);
    int y1 = (y + h) > FB_H ? FB_H : (y + h);
    for (int cx = x0; cx < x1; cx++) {
        u8 *col = fb + (cx * FB_H) * 3;
        for (int cy = y0; cy < y1; cy++) {
            u8 *p = col + (FB_H - 1 - cy) * 3;
            p[0] = b;
            p[1] = g;
            p[2] = r;
        }
    }
}

static void fill_rect_scanline(u8 *fb, int x, int y, int w, int h,
                               u8 r0, u8 g0, u8 b0, u8 r1, u8 g1, u8 b1)
{
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > FB_W ? FB_W : (x + w);
    int y1 = (y + h) > FB_H ? FB_H : (y + h);
    for (int cx = x0; cx < x1; cx++) {
        u8 *col = fb + (cx * FB_H) * 3;
        for (int cy = y0; cy < y1; cy++) {
            u8 *p = col + (FB_H - 1 - cy) * 3;
            if (cy & 1) {
                p[0] = b1; p[1] = g1; p[2] = r1;
            } else {
                p[0] = b0; p[1] = g0; p[2] = r0;
            }
        }
    }
}

static void draw_rect_outline(u8 *fb, int x, int y, int w, int h, u8 r, u8 g, u8 b)
{
    fill_rect(fb, x, y, w, 1, r, g, b);
    fill_rect(fb, x, y + h - 1, w, 1, r, g, b);
    fill_rect(fb, x, y, 1, h, r, g, b);
    fill_rect(fb, x + w - 1, y, 1, h, r, g, b);
}

static void draw_corner_brackets(u8 *fb, int x, int y, int w, int h, int len, u8 r, u8 g, u8 b)
{
    /* Top-left */
    fill_rect(fb, x, y, len, 1, r, g, b);
    fill_rect(fb, x, y, 1, len, r, g, b);
    /* Top-right */
    fill_rect(fb, x + w - len, y, len, 1, r, g, b);
    fill_rect(fb, x + w - 1, y, 1, len, r, g, b);
    /* Bottom-left */
    fill_rect(fb, x, y + h - 1, len, 1, r, g, b);
    fill_rect(fb, x, y + h - len, 1, len, r, g, b);
    /* Bottom-right */
    fill_rect(fb, x + w - len, y + h - 1, len, 1, r, g, b);
    fill_rect(fb, x + w - 1, y + h - len, 1, len, r, g, b);
}

static void draw_cursor_tri(u8 *fb, int x, int y, u8 r, u8 g, u8 b)
{
    /* Crisp 5x9 right-pointing MGS1 tactical cursor triangle */
    for (int dy = -4; dy <= 4; dy++) {
        int span = 5 - (dy < 0 ? -dy : dy);
        for (int dx = 0; dx < span; dx++) {
            put_px(fb, x + dx, y + dy, r, g, b);
        }
    }
}

/* =========================================================================
 * MGS1 font.res 2bpp Anti-Aliased Font Renderer (+ 5x7 Fallback)
 * ========================================================================= */

static int measure_char_mgs(const DiscUiAssets *a, char ch)
{
    if (!a->font_data) return 6;
    int idx = (unsigned char)ch - 32;
    if (idx < 0 || idx >= 95) idx = 0;
    u32 off      = rd_be24(a->font_data + 8 + idx * 4 + 1);
    u32 next_off = rd_be24(a->font_data + 8 + (idx + 1) * 4 + 1);
    if (next_off <= off || a->font_glyph_base + next_off > a->font_size) return 4;
    int bw = (int)((next_off - off) / 3u);
    return bw + 1;
}

static int measure_text_mgs(const DiscUiAssets *a, const char *s)
{
    int w = 0;
    while (*s) {
        w += measure_char_mgs(a, *s++);
    }
    return w;
}

/* Minimal 5x7 fallback for when no disc is present on SD card */
static void draw_char_fallback(u8 *fb, int x, int y, char ch, u8 r, u8 g, u8 b)
{
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    /* Simple block/bar fallback for digits & uppercase */
    static const u8 kGlyphs[37][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
        {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, /* 2 */
        {0x0E,0x11,0x01,0x06,0x01,0x11,0x0E}, /* 3 */
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
        {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
        {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, /* D */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* G */
        {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
        {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
        {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* J */
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
        {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
        {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* N */
        {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
        {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
        {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* Q */
        {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
        {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
        {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
        {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* W */
        {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
        {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
        {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Z */
        {0x00,0x00,0x00,0x0E,0x00,0x00,0x00}, /* - */
    };
    int gi = -1;
    if (ch >= '0' && ch <= '9') gi = ch - '0';
    else if (ch >= 'A' && ch <= 'Z') gi = 10 + (ch - 'A');
    else if (ch == '-') gi = 36;
    if (gi < 0) return;
    for (int gy = 0; gy < 7; gy++) {
        u8 row = kGlyphs[gi][gy];
        for (int gx = 0; gx < 5; gx++) {
            if (row & (0x10 >> gx)) {
                put_px(fb, x + gx, y + 2 + gy, r, g, b);
            }
        }
    }
}

static void draw_text_mgs(u8 *fb, const DiscUiAssets *a, int x, int y,
                          const char *s, u8 r, u8 g, u8 b, bool shadow)
{
    static const u8 kAlpha[4] = { 0, 88, 176, 255 };

    if (!a->font_data) {
        while (*s) {
            if (shadow) draw_char_fallback(fb, x + 1, y + 1, *s, 0, 8, 8);
            draw_char_fallback(fb, x, y, *s, r, g, b);
            x += 6;
            s++;
        }
        return;
    }

    while (*s) {
        int idx = (unsigned char)(*s++) - 32;
        if (idx < 0 || idx >= 95) idx = 0;
        u8  w_raw    = a->font_data[8 + idx * 4];
        int y_off    = (w_raw >> 4) & 0x0F;
        u32 off      = rd_be24(a->font_data + 8 + idx * 4 + 1);
        u32 next_off = rd_be24(a->font_data + 8 + (idx + 1) * 4 + 1);
        if (next_off <= off || a->font_glyph_base + next_off > a->font_size) {
            x += 4;
            continue;
        }
        int bw = (int)((next_off - off) / 3u);
        const u8 *bits = a->font_data + a->font_glyph_base + off;

        int bitpos = 0;
        for (int gy = 0; gy < 12; gy++) {
            for (int gx = 0; gx < bw; gx++) {
                u8 px = (bits[bitpos >> 3] >> (6 - (bitpos & 7))) & 3u;
                bitpos += 2;
                if (px != 0) {
                    u8 al = kAlpha[px];
                    if (shadow) {
                        blend_px(fb, x + gx + 1, y + y_off + gy + 1, 0, 6, 6, (u8)((al * 190u) >> 8));
                    }
                    blend_px(fb, x + gx, y + y_off + gy, r, g, b, al);
                }
            }
        }
        x += bw + 1;
    }
}

/* =========================================================================
 * Render Frame & Main Disc Selector Loop
 * ========================================================================= */

static void render_disc_ui(u8 *fb, const DiscUiAssets *a,
                           int sel, const bool avail[3],
                           bool timer_active, int auto_frames, int max_frames,
                           u32 frame_cnt, bool confirming)
{
    static const char *const kTitles[3] = {
        "DISC 1",
        "DISC 2",
        "DISC 3"
    };
    static const char *const kSubtitles[3] = {
        "MAIN GAME - PART 1",
        "MAIN GAME - PART 2",
        "VR MISSIONS / INTEGRAL"
    };
    static const char *const kSlotNum[3] = { "01", "02", "03" };

    /* 1. Deep MGS1 tactical dark-teal background with subtle scanlines */
    fill_rect_scanline(fb, 0, 0, FB_W, FB_H, 4, 14, 14, 6, 20, 19);

    /* Outer tactical frame + corner brackets */
    draw_rect_outline(fb, 6, 6, FB_W - 12, FB_H - 12, 22, 74, 66);
    draw_corner_brackets(fb, 4, 4, FB_W - 8, FB_H - 8, 10, 74, 205, 170);

    /* 2. Top Header Bar (MGS1 Save/Load style) */
    fill_rect_scanline(fb, 12, 12, FB_W - 24, 22, 10, 38, 34, 13, 46, 41);
    draw_rect_outline(fb, 12, 12, FB_W - 24, 22, 42, 140, 118);
    fill_rect(fb, 18, 19, 6, 8, 95, 235, 195);
    draw_text_mgs(fb, a, 30, 17, "DISC SELECT", 215, 255, 240, true);
    const char *hdr_r = "MGS INTEGRAL";
    int hdr_rw = measure_text_mgs(a, hdr_r);
    draw_text_mgs(fb, a, FB_W - 18 - hdr_rw, 17, hdr_r, 95, 185, 160, true);

    /* Subtle pulse for selected highlight */
    int phase = (int)(frame_cnt & 63u);
    int tri = (phase < 32) ? phase : (63 - phase); /* 0..31 */
    u8 pulse_g = confirming ? 255 : (u8)(205 + (tri * 50) / 31);
    u8 pulse_b = confirming ? 240 : (u8)(165 + (tri * 50) / 31);

    /* 3. Three Save-Slot-style Disc Cards */
    for (int i = 0; i < 3; i++) {
        int d = i + 1;
        bool is_sel = (sel == d);
        bool ok = avail[i];
        int cy = 44 + i * 50;
        int cx = 14;
        int cw = FB_W - 28;
        int ch = 42;

        if (is_sel) {
            if (confirming && ((frame_cnt & 2u) != 0)) {
                fill_rect_scanline(fb, cx, cy, cw, ch, 32, 108, 92, 38, 122, 104);
            } else {
                fill_rect_scanline(fb, cx, cy, cw, ch, 15, 58, 50, 19, 68, 59);
            }
            draw_rect_outline(fb, cx, cy, cw, ch, 90, pulse_g, pulse_b);
            draw_rect_outline(fb, cx + 1, cy + 1, cw - 2, ch - 2, 46, 155, 132);
            /* Glowing left selection bar */
            fill_rect(fb, cx + 2, cy + 2, 4, ch - 4, 110, pulse_g, pulse_b);
            /* Cursor triangle */
            draw_cursor_tri(fb, cx + 12, cy + ch / 2, 130, 255, 220);
        } else if (ok) {
            fill_rect_scanline(fb, cx, cy, cw, ch, 7, 25, 24, 9, 31, 29);
            draw_rect_outline(fb, cx, cy, cw, ch, 26, 86, 76);
        } else {
            fill_rect_scanline(fb, cx, cy, cw, ch, 5, 16, 16, 7, 20, 20);
            draw_rect_outline(fb, cx, cy, cw, ch, 18, 44, 42);
        }

        /* Slot number badge box ("01" / "02" / "03") */
        int bx = cx + 24;
        int by = cy + 9;
        if (is_sel) {
            fill_rect(fb, bx, by, 26, 24, 24, 88, 76);
            draw_rect_outline(fb, bx, by, 26, 24, 95, 230, 195);
            int nw = measure_text_mgs(a, kSlotNum[i]);
            draw_text_mgs(fb, a, bx + (26 - nw) / 2, by + 6, kSlotNum[i], 235, 255, 248, true);
        } else if (ok) {
            fill_rect(fb, bx, by, 26, 24, 12, 42, 38);
            draw_rect_outline(fb, bx, by, 26, 24, 34, 108, 94);
            int nw = measure_text_mgs(a, kSlotNum[i]);
            draw_text_mgs(fb, a, bx + (26 - nw) / 2, by + 6, kSlotNum[i], 130, 205, 185, true);
        } else {
            fill_rect(fb, bx, by, 26, 24, 8, 22, 22);
            draw_rect_outline(fb, bx, by, 26, 24, 24, 52, 50);
            int nw = measure_text_mgs(a, kSlotNum[i]);
            draw_text_mgs(fb, a, bx + (26 - nw) / 2, by + 6, kSlotNum[i], 60, 88, 84, false);
        }

        /* Disc title & subtitle */
        int tx = cx + 60;
        if (is_sel) {
            draw_text_mgs(fb, a, tx, cy + 7,  kTitles[i],    235, 255, 248, true);
            draw_text_mgs(fb, a, tx, cy + 23, kSubtitles[i], 140, 230, 205, true);
        } else if (ok) {
            draw_text_mgs(fb, a, tx, cy + 7,  kTitles[i],    165, 225, 205, true);
            draw_text_mgs(fb, a, tx, cy + 23, kSubtitles[i], 88,  155, 140, true);
        } else {
            draw_text_mgs(fb, a, tx, cy + 7,  kTitles[i],    68,  98,  94,  false);
            draw_text_mgs(fb, a, tx, cy + 23, kSubtitles[i], 48,  72,  70,  false);
        }

        /* Right status badge ("READY" / "NO DATA") */
        const char *st = ok ? "READY" : "NO DATA";
        int sw_px = measure_text_mgs(a, st);
        int sx = cx + cw - 12 - sw_px;
        if (ok) {
            if (is_sel) {
                draw_text_mgs(fb, a, sx, cy + 15, st, 125, 255, 195, true);
            } else {
                draw_text_mgs(fb, a, sx, cy + 15, st, 72, 185, 142, true);
            }
        } else {
            draw_text_mgs(fb, a, sx, cy + 15, st, 115, 76, 76, false);
        }
    }

    /* 4. Bottom Status & Countdown Footer */
    fill_rect(fb, 14, 196, FB_W - 28, 1, 34, 110, 96);

    bool any_avail = avail[0] || avail[1] || avail[2];
    char status_buf[64];
    if (!any_avail) {
        const char *msg = "NO DISCS FOUND - PUT disc1.bin IN /mgs1/";
        int mw = measure_text_mgs(a, msg);
        draw_text_mgs(fb, a, (FB_W - mw) / 2, 202, msg, 250, 125, 105, true);

        const char *hint = "OR /3ds/mgs1/    PRESS HOME TO EXIT";
        int hw = measure_text_mgs(a, hint);
        draw_text_mgs(fb, a, (FB_W - hw) / 2, 221, hint, 195, 145, 130, false);
        return;
    }

    if (confirming) {
        snprintf(status_buf, sizeof(status_buf), "BOOTING DISC %d...", sel);
        int sw_px = measure_text_mgs(a, status_buf);
        draw_text_mgs(fb, a, (FB_W - sw_px) / 2, 202, status_buf, 140, 255, 215, true);
    } else if (timer_active) {
        int secs = (auto_frames + 59) / 60;
        snprintf(status_buf, sizeof(status_buf), "AUTO-BOOTING DISC %d IN %dS", sel, secs);
        int sw_px = measure_text_mgs(a, status_buf);
        draw_text_mgs(fb, a, (FB_W - sw_px) / 2, 201, status_buf, 225, 235, 130, true);

        /* Smooth draining progress bar */
        int bar_x = 24;
        int bar_w = FB_W - 48;
        int bar_y = 215;
        fill_rect(fb, bar_x, bar_y, bar_w, 4, 12, 38, 34);
        draw_rect_outline(fb, bar_x, bar_y, bar_w, 4, 32, 98, 86);
        int fill_w = (max_frames > 0) ? ((bar_w - 2) * auto_frames) / max_frames : 0;
        if (fill_w > 0) {
            fill_rect(fb, bar_x + 1, bar_y + 1, fill_w, 2, 95, 235, 185);
        }
    } else {
        snprintf(status_buf, sizeof(status_buf), "DISC %d SELECTED - PRESS A OR TAP TO BOOT", sel);
        int sw_px = measure_text_mgs(a, status_buf);
        draw_text_mgs(fb, a, (FB_W - sw_px) / 2, 202, status_buf, 125, 250, 195, true);
    }

    const char *hint = "D-PAD / TOUCH: SELECT    A / START: BOOT";
    int hw = measure_text_mgs(a, hint);
    draw_text_mgs(fb, a, (FB_W - hw) / 2, 221, hint, 90, 165, 148, false);
}

/* =========================================================================
 * Persistent In-Game Bottom-Screen Tactical UI State
 * ========================================================================= */

typedef enum {
    BOTTOM_MODE_BOOTING = 0,
    BOTTOM_MODE_DISC    = 1,
    BOTTOM_MODE_LOADING = 2
} BottomUiMode;

static DiscUiAssets sUiAssets;
static bool         sUiActive = false;
static int          sUiBootDisc = 1;
static BottomUiMode sUiMode = BOTTOM_MODE_BOOTING;
static int          sUiLastDisc = 1;
static int          sUiLoadDots = 0;
static bool         sUiShowFps = false;
static bool         sUiFpsValid = false;
static double       sUiLastFps = 0.0;
static int          sUiPort = 0;
static u64          sUiLastFrameTick = 0;
static u64          sUiLastTickCheck = 0;

static void draw_ingame_header(u8 *fb)
{
    fill_rect_scanline(fb, 12, 12, FB_W - 24, 22, 10, 38, 34, 13, 46, 41);
    draw_rect_outline(fb, 12, 12, FB_W - 24, 22, 42, 140, 118);

    char left_buf[32];
    u8 sq_r = 95, sq_g = 235, sq_b = 195;
    u8 tx_r = 215, tx_g = 255, tx_b = 240;

    if (sUiMode == BOTTOM_MODE_BOOTING) {
        snprintf(left_buf, sizeof(left_buf), "BOOTING DISC %d", sUiBootDisc);
    } else if (sUiMode == BOTTOM_MODE_LOADING) {
        static const char *const kDots[4] = { "", ".", "..", "..." };
        snprintf(left_buf, sizeof(left_buf), "LOADING%s", kDots[sUiLoadDots & 3]);
        sq_r = 225; sq_g = 235; sq_b = 125;
        tx_r = 235; tx_g = 245; tx_b = 150;
    } else {
        int d = ps1_cd_get_disc();
        if (d < 1 || d > 3) d = sUiBootDisc;
        sUiLastDisc = d;
        snprintf(left_buf, sizeof(left_buf), "DISC %d", d);
    }

    fill_rect(fb, 18, 19, 6, 8, sq_r, sq_g, sq_b);
    draw_text_mgs(fb, &sUiAssets, 30, 17, left_buf, tx_r, tx_g, tx_b, true);

    if (sUiShowFps && sUiFpsValid) {
        char fps_buf[24];
        snprintf(fps_buf, sizeof(fps_buf), "%4.1f FPS", sUiLastFps);
        u8 fr = 120, fg = 250, fb_c = 170;
        if (sUiLastFps < 10.0) {
            fr = 245; fg = 105; fb_c = 95;
        } else if (sUiLastFps < 23.0) {
            fr = 240; fg = 225; fb_c = 110;
        }
        int fw = measure_text_mgs(&sUiAssets, fps_buf);
        draw_text_mgs(fb, &sUiAssets, FB_W - 18 - fw, 17, fps_buf, fr, fg, fb_c, true);
    } else {
        const char *hdr_r = "MGS INTEGRAL";
        int hdr_rw = measure_text_mgs(&sUiAssets, hdr_r);
        draw_text_mgs(fb, &sUiAssets, FB_W - 18 - hdr_rw, 17, hdr_r, 95, 185, 160, true);
    }
}

static void draw_ingame_port_button(u8 *fb, int port)
{
    /* Bottom-right tactical toggle card inside the main box (x=224..308, y=184..226) */
    const int bx = 224;
    const int by = 184;
    const int bw = 84;
    const int bh = 42;

    if (port == 0) {
        fill_rect_scanline(fb, bx, by, bw, bh, 12, 46, 40, 15, 55, 48);
        draw_rect_outline(fb, bx, by, bw, bh, 64, 195, 165);
        draw_rect_outline(fb, bx + 1, by + 1, bw - 2, bh - 2, 32, 110, 95);
        fill_rect(fb, bx + 2, by + 2, 3, bh - 4, 95, 240, 200);
        fill_rect(fb, bx + 8, by + 18, bw - 14, 1, 42, 132, 112);

        const char *lbl = "CTRL PORT";
        int lw = measure_text_mgs(&sUiAssets, lbl);
        draw_text_mgs(fb, &sUiAssets, bx + 4 + (bw - 4 - lw) / 2, by + 4, lbl, 125, 210, 188, true);

        const char *val = "P1";
        int vw = measure_text_mgs(&sUiAssets, val);
        draw_text_mgs(fb, &sUiAssets, bx + 4 + (bw - 4 - vw) / 2, by + 23, val, 235, 255, 248, true);
    } else {
        fill_rect_scanline(fb, bx, by, bw, bh, 52, 18, 16, 62, 22, 19);
        draw_rect_outline(fb, bx, by, bw, bh, 230, 100, 82);
        draw_rect_outline(fb, bx + 1, by + 1, bw - 2, bh - 2, 130, 48, 40);
        fill_rect(fb, bx + 2, by + 2, 3, bh - 4, 250, 120, 95);
        fill_rect(fb, bx + 8, by + 18, bw - 14, 1, 145, 58, 48);

        const char *lbl = "CTRL PORT";
        int lw = measure_text_mgs(&sUiAssets, lbl);
        draw_text_mgs(fb, &sUiAssets, bx + 4 + (bw - 4 - lw) / 2, by + 4, lbl, 235, 165, 150, true);

        const char *val = "P2";
        int vw = measure_text_mgs(&sUiAssets, val);
        draw_text_mgs(fb, &sUiAssets, bx + 4 + (bw - 4 - vw) / 2, by + 23, val, 255, 238, 228, true);
    }
}

static void draw_ingame_full_ui(void)
{
    u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    if (!fb) return;

    /* Deep MGS1 tactical dark-teal background with subtle scanlines */
    fill_rect_scanline(fb, 0, 0, FB_W, FB_H, 4, 14, 14, 6, 20, 19);
    draw_rect_outline(fb, 6, 6, FB_W - 12, FB_H - 12, 22, 74, 66);
    draw_corner_brackets(fb, 4, 4, FB_W - 8, FB_H - 8, 10, 74, 205, 170);

    draw_ingame_header(fb);
    draw_ingame_port_button(fb, sUiPort);
    GSPGPU_FlushDataCache(fb, FB_W * FB_H * 3);
}

void pal_bottom_draw_port_button(int port)
{
    sUiPort = port ? 1 : 0;
    if (!sUiActive) return;
    u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    if (!fb) return;
    draw_ingame_port_button(fb, sUiPort);
    GSPGPU_FlushDataCache(fb, FB_W * FB_H * 3);
}

void pal_bottom_ui_set_fps_visible(int show_fps)
{
    sUiShowFps = (show_fps != 0);
    if (!sUiActive) return;
    u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    if (!fb) return;
    draw_ingame_header(fb);
    GSPGPU_FlushDataCache(fb, FB_W * FB_H * 3);
}

void pal_bottom_ui_on_frame(double fps, int show_fps, int fps_valid)
{
    if (!sUiActive) return;
    sUiLastFrameTick = svcGetSystemTick();
    sUiShowFps = (show_fps != 0);

    int cur_disc = ps1_cd_get_disc();
    if (cur_disc < 1 || cur_disc > 3) cur_disc = sUiBootDisc;

    bool need_redraw = false;
    if (sUiMode != BOTTOM_MODE_DISC) {
        sUiMode = BOTTOM_MODE_DISC;
        sUiLoadDots = 0;
        need_redraw = true;
    }
    if (cur_disc != sUiLastDisc) {
        sUiLastDisc = cur_disc;
        need_redraw = true;
    }
    if (fps_valid) {
        sUiLastFps = fps;
        sUiFpsValid = true;
        if (sUiShowFps) {
            need_redraw = true;
        }
    }

    if (need_redraw) {
        u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
        if (fb) {
            draw_ingame_header(fb);
            GSPGPU_FlushDataCache(fb, FB_W * FB_H * 3);
        }
    }
}

void pal_bottom_ui_tick(void)
{
    if (!sUiActive || sUiMode == BOTTOM_MODE_BOOTING || sUiLastFrameTick == 0) {
        return;
    }
    u64 now = svcGetSystemTick();
    /* Throttle checks to ~12 Hz (~80ms) for near-zero overhead */
    const u64 kCheckStep = (u64)SYSCLOCK_ARM11 / 12ULL;
    if (now - sUiLastTickCheck < kCheckStep) {
        return;
    }
    sUiLastTickCheck = now;

    u64 elapsed_ms = ((now - sUiLastFrameTick) * 1000ULL) / (u64)SYSCLOCK_ARM11;
    if (elapsed_ms < 350ULL) {
        return;
    }

    int dots = (int)(((elapsed_ms - 350ULL) / 280ULL) & 3ULL);
    if (sUiMode != BOTTOM_MODE_LOADING || dots != sUiLoadDots) {
        sUiMode = BOTTOM_MODE_LOADING;
        sUiLoadDots = dots;
        u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
        if (fb) {
            draw_ingame_header(fb);
            GSPGPU_FlushDataCache(fb, FB_W * FB_H * 3);
        }
    }
}

void pal_bottom_ui_shutdown(void)
{
    sUiActive = false;
    free_disc_ui_assets(&sUiAssets);
}

int pal_disc_selector_run(void)
{
#ifdef MGS1_DISC3
    load_disc_ui_assets(&sUiAssets, "sdmc:/mgs1/disc3.bin");

    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    sUiBootDisc = 3;
    sUiLastDisc = 3;
    sUiMode = BOTTOM_MODE_BOOTING;
    sUiLoadDots = 0;
    sUiShowFps = false;
    sUiFpsValid = false;
    sUiPort = pal_pad_get_active_port();
    sUiLastFrameTick = 0;
    sUiLastTickCheck = 0;
    sUiActive = true;

    draw_ingame_full_ui();
    gspWaitForVBlank();
    return 3;
#else
    bool avail[3] = { false, false, false };
    int avail_count = 0;
    int first_avail = 1;
    char first_path[64] = { 0 };

    for (int i = 0; i < 3; i++) {
        static const char *const kDiscFmt[2] = {
            "sdmc:/mgs1/disc%d.bin",
            "sdmc:/3ds/mgs1/disc%d.bin",
        };
        for (int p = 0; p < 2; p++) {
            char path[64];
            snprintf(path, sizeof(path), kDiscFmt[p], i + 1);
            FILE *f = fopen(path, "rb");
            if (f) {
                fclose(f);
                avail[i] = true;
                if (avail_count == 0) {
                    first_avail = i + 1;
                    snprintf(first_path, sizeof(first_path), "%s", path);
                }
                avail_count++;
                break;
            }
        }
    }

    load_disc_ui_assets(&sUiAssets, (avail_count > 0) ? first_path : NULL);

    int sel = first_avail;
    int max_frames  = (avail_count > 1) ? 300 : 120; /* 5s if multi-disc, 2s if single-disc */
    int auto_frames = max_frames;
    bool timer_active = (avail_count > 0);
    bool confirmed = false;
    u32 frame_cnt = 0;

    /* Drain any A/Start/B still held from Homebrew Launcher */
    for (int wait = 0; wait < 45 && aptMainLoop(); wait++) {
        hidScanInput();
        if (!(hidKeysHeld() & (KEY_A | KEY_START | KEY_B))) {
            break;
        }
        gspWaitForVBlank();
    }
    hidScanInput();

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();

        if (avail_count > 0 && (down & (KEY_A | KEY_START))) {
            confirmed = true;
            break;
        }
        if (down & (KEY_DUP | KEY_DLEFT | KEY_L)) {
            timer_active = false;
            if (avail_count > 1) {
                for (int step = 0; step < 3; step++) {
                    sel = ((sel + 1) % 3) + 1;
                    if (avail[sel - 1]) break;
                }
            } else {
                sel = ((sel + 1) % 3) + 1;
            }
        }
        if (down & (KEY_DDOWN | KEY_DRIGHT | KEY_R)) {
            timer_active = false;
            if (avail_count > 1) {
                for (int step = 0; step < 3; step++) {
                    sel = (sel % 3) + 1;
                    if (avail[sel - 1]) break;
                }
            } else {
                sel = (sel % 3) + 1;
            }
        }
        if (down & KEY_TOUCH) {
            touchPosition touch;
            hidTouchRead(&touch);
            int ty = touch.py;
            if (ty >= 44 && ty < 194) {
                int idx = (ty - 44) / 50;
                int local_y = (ty - 44) % 50;
                if (idx >= 0 && idx < 3 && local_y < 42) {
                    int picked = idx + 1;
                    if (avail[picked - 1]) {
                        if (sel == picked && !timer_active) {
                            confirmed = true;
                            break;
                        }
                        sel = picked;
                        timer_active = false;
                    }
                }
            } else if (avail_count > 0 && ty >= 196) {
                confirmed = true;
                break;
            }
        }

        if (timer_active && --auto_frames <= 0) {
            break;
        }

        u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
        if (fb) {
            render_disc_ui(fb, &sUiAssets, sel, avail, timer_active, auto_frames, max_frames, frame_cnt, false);
        }
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
        frame_cnt++;
    }

    /* Brief confirmation flash (~120ms) */
    if (confirmed) {
        for (int f = 0; f < 7 && aptMainLoop(); f++) {
            u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
            if (fb) {
                render_disc_ui(fb, &sUiAssets, sel, avail, false, 0, max_frames, (u32)f, true);
            }
            gfxFlushBuffers();
            gfxSwapBuffers();
            gspWaitForVBlank();
        }
    }

    /* Switch bottom screen to single-buffered mode (no interference with C3D top screen)
     * and transition immediately to "BOOTING DISC X" + touch-only CTRL PORT toggle. */
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    sUiBootDisc = sel;
    sUiLastDisc = sel;
    sUiMode = BOTTOM_MODE_BOOTING;
    sUiLoadDots = 0;
    sUiShowFps = false;
    sUiFpsValid = false;
    sUiPort = pal_pad_get_active_port();
    sUiLastFrameTick = 0;
    sUiLastTickCheck = 0;
    sUiActive = true;

    draw_ingame_full_ui();
    gspWaitForVBlank();

    return sel;
#endif
}
