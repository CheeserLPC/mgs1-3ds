#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pal_3ds.h"

extern const u8 vshader_shbin[];
extern const u32 vshader_shbin_size;
extern void pal_fps_update(void);

/* -------------------------------------------------------------------------
 * PS1 Virtual VRAM (1024 x 512 x 16-bit)
 * ------------------------------------------------------------------------- */
static u16 sVram[1024 * 512] __attribute__((aligned(4)));
static u16 sVramBlockNz[64];
static u32 sVramGen = 1;

static inline u16 vram_get(int x, int y)
{
    return sVram[((y & 511) << 10) | (x & 1023)];
}

static inline void vram_set(int x, int y, u16 val)
{
    sVram[((y & 511) << 10) | (x & 1023)] = val;
}

static inline void mark_vram_blocks_nz(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (x >= 0 && y >= 0 && x + w <= 1024 && y + h <= 512) {
        int c0 = x >> 6;
        int c1 = (x + w - 1) >> 6;
        int r0 = y >> 3;
        int r1 = (y + h - 1) >> 3;
        u16 mask = (u16)(((2U << c1) - 1U) & ~((1U << c0) - 1U));
        for (int r = r0; r <= r1; r++) {
            sVramBlockNz[r] |= mask;
        }
    } else if (y >= 0 && y + h <= 512) {
        int r0 = y >> 3;
        int r1 = (y + h - 1) >> 3;
        for (int r = r0; r <= r1; r++) {
            sVramBlockNz[r] = 0xFFFFU;
        }
    } else {
        memset(sVramBlockNz, 0xFF, sizeof(sVramBlockNz));
    }
}

/* -------------------------------------------------------------------------
 * PS1 GPU Register State
 * ------------------------------------------------------------------------- */
static u16  sDrawTpage  = 0;
static s16  sDrawOffX   = 0;
static s16  sDrawOffY   = 0;
static s16  sDrawAreaX0 = 0;
static s16  sDrawAreaY0 = 0;
static s16  sDrawAreaX1 = 320;
static s16  sDrawAreaY1 = 240;
static u16  sDispX      = 0;
static u16  sDispY      = 0;
static bool sDispEnabled = true;
static u32  sTexWin     = 0;
static u32  sMaskBit    = 0;
static u32  sDmaDir     = 0;
static u32  sDispMode   = 0;
static u32  sHorizRange = 0;
static u32  sVertRange  = 0;
static u16  sDispW      = 320;
static u16  sDispH      = 240;
static u16  sDispVisH   = 240;
static bool sDispBufDirty[2]   = { false, false };
static u16  sDispDirtyY0[2]    = { 240, 240 };
static u16  sDispDirtyY1[2]    = { 0, 0 };
static u16  sDispBufBaseX[2]   = { 0, 320 };
static u16  sDispBufBaseY[2]   = { 0, 0 };
static bool sBufHadVramBlit[2] = { false, false };
static bool sGfxExtraDirty     = false;
static bool sDispFlipDirty     = false;

/* GP0 multi-word command state machine (direct 0x1F801810 & DMA2 block mode) */
typedef enum {
    GP0_IDLE = 0,
    GP0_LOAD_XY,
    GP0_LOAD_WH,
    GP0_LOAD_DATA,
    GP0_FILL_XY,
    GP0_FILL_WH,
    GP0_MOVE_SRC,
    GP0_MOVE_DST,
    GP0_MOVE_WH,
    GP0_STORE_XY,
    GP0_STORE_WH
} Gp0State;

static Gp0State sGp0State      = GP0_IDLE;
static u32      sGp0FillColor  = 0;
static u16      sGp0SrcX       = 0;
static u16      sGp0SrcY       = 0;
static u16      sGp0X          = 0;
static u16      sGp0Y          = 0;
static u16      sGp0W          = 0;
static u16      sGp0H          = 0;
static u16      sGp0CurX       = 0;
static u16      sGp0CurY       = 0;
static u32      sGp0PixelsLeft = 0;
static u16      sGp0StoreX     = 0;
static u16      sGp0StoreY     = 0;
static u16      sGp0StoreW     = 0;
static u16      sGp0StoreH     = 0;
static u16      sGp0StoreCurX  = 0;
static u16      sGp0StoreCurY  = 0;
static u32      sGp0StorePixelsLeft = 0;

static inline s16 sign_ext11(u32 v)
{
    v &= 0x7FFU;
    if (v & 0x400U) v |= 0xFFFFF800U;
    return (s16)(int32_t)v;
}

/* -------------------------------------------------------------------------
 * Pica200 / citro3d State & Texture Cache
 * ------------------------------------------------------------------------- */
typedef struct {
    float x, y;
    u8    r, g, b, a;
    float u, v;
} GfxVtx;

#define VBO_MAX_VERTS       16384
#define VBO_SCENE_MAX_VERTS (VBO_MAX_VERTS - 64)

#define FB_TEX_SENTINEL_CUR  ((C3D_Tex *)(uintptr_t)1U)
#define FB_TEX_SENTINEL_PREV ((C3D_Tex *)(uintptr_t)2U)

static bool sC3dReady = false;
static bool sInFrame  = false;
static C3D_RenderTarget *sTopTarget = NULL;
static C3D_Tex sPoolTex[3];
static C3D_RenderTarget *sPoolTarget[3] = { NULL, NULL, NULL };
static bool sPoolReady = false;
static int sFbSlot[2] = { 0, 1 };
static int sScratchSlot = 2;
static u8 sClearPoolMask = 0x07U;
static int sFrameFbBuf = 0;
static bool sFrameFbBufSet = false;
static bool sFrameUsedVramBlit = false;
static DVLB_s *sVshaderDvlb = NULL;
static shaderProgram_s sShaderProg;
static int sProjLoc = -1;
static C3D_Mtx sOrthoProj;
static C3D_TexEnv sTevColorOnly;
static C3D_TexEnv sTevTextured;
static C3D_TexEnv sTevFbTextured;
static C3D_TexEnv sTevPassthrough;
static GfxVtx *sVboBufs[2] = { NULL, NULL };
static C3D_BufInfo sVboBufInfo[2];
static int sVboIdx = 0;

typedef struct {
    int      start;
    int      count;
    u8       blend;
    u8       tev;
    bool     sc_on;
    u16      sc_l;
    u16      sc_t;
    u16      sc_r;
    u16      sc_b;
    C3D_Tex *tex;
} DrawBatch;

#define MAX_DRAW_BATCHES 8192
static DrawBatch sDrawBatches[MAX_DRAW_BATCHES];
static int sVtxCount   = 0;
static int sBatchCount = 0;
static int sCurBlend   = 0;
static int sCurTev     = 0;
static C3D_Tex *sCurTex = NULL;
static bool sCurScOn   = false;
static u16  sCurScL = 0, sCurScT = 0, sCurScR = 0, sCurScB = 0;
static float sProjLeft = -40.0f, sProjRight = 360.0f, sProjTop = 0.0f, sProjBottom = 240.0f;
static u32 s_ot_draw_count = 0;
static int sStatPkt = 0;
static int sStatPoly = 0;
static int sStatLine = 0;
static int sStatRect = 0;
static int sStatFill = 0;
static int sStatEnv = 0;
static int sStatTexDrop = 0;
static int sStatVboDrop = 0;
static char sFirstPolyInfo[160] = "";

static u16 sPsxTo5551[65536];
static bool sPsxLutReady = false;

static void init_psx5551_lut(void)
{
    if (sPsxLutReady) return;
    sPsxLutReady = true;
    sPsxTo5551[0] = 0;
    for (u32 c = 1; c < 65536U; c++) {
        sPsxTo5551[c] = (u16)(((c & 0x001FU) << 11) | ((c & 0x03E0U) << 1) | ((c & 0x7C00U) >> 9) | 1U);
    }
}

static inline u16 psx16_to_5551(u16 c)
{
    return sPsxTo5551[c];
}

static inline u32 psx32_to_5551(u32 p)
{
    return (u32)sPsxTo5551[p & 0xFFFFU] | ((u32)sPsxTo5551[p >> 16] << 16);
}

static const u8 kMorton8x8[8][8] = {
    {  0,  1,  4,  5, 16, 17, 20, 21 },
    {  2,  3,  6,  7, 18, 19, 22, 23 },
    {  8,  9, 12, 13, 24, 25, 28, 29 },
    { 10, 11, 14, 15, 26, 27, 30, 31 },
    { 32, 33, 36, 37, 48, 49, 52, 53 },
    { 34, 35, 38, 39, 50, 51, 54, 55 },
    { 40, 41, 44, 45, 56, 57, 60, 61 },
    { 42, 43, 46, 47, 58, 59, 62, 63 }
};

static const u8 kRowBase32[8] = { 0, 1, 4, 5, 16, 17, 20, 21 };

#define TEX_CACHE_SIZE 1024
#define TEX_HASH_SIZE  2048

typedef struct {
    bool    used;
    bool    dirty;
    bool    all_zero;
    bool    zero_tiles_valid;
    u16     tpage;
    u64     pal_hash;
    u8      u0, v0;
    u16     w, h;
    u16     tex_w, tex_h;
    u16     px0, py0, px1, py1;
    s16     hash_next;
    u32     entry_gen;
    u32     vram_gen;
    u32     last_used;
    float   inv_tw, inv_th;
    u32     zero_tiles[32];
    C3D_Tex tex;
} TexCacheEntry;

static TexCacheEntry sTexCache[TEX_CACHE_SIZE];
static u16 sActiveSlots[TEX_CACHE_SIZE];
static bool sInActiveList[TEX_CACHE_SIZE];
static int sActiveSlotCount = 0;
static s16 sTexHash[TEX_HASH_SIZE];
static bool sTexHashInit = false;
static u32 sFrameCounter = 1;

#define FAST_TEX_CAP  256
#define FAST_TEX_MASK (FAST_TEX_CAP - 1)
typedef struct {
    u32      vram_gen;
    u32      entry_gen;
    u16      tpage, clut, w, h;
    u8       u0, v0;
    u8       tex_u0, tex_v0;
    s16      slot;
    C3D_Tex *tex;
    float    inv_tw, inv_th;
} FastTexEntry;
static FastTexEntry sFastTex[FAST_TEX_CAP];

#define OT_UV_CAP  256
#define OT_UV_MASK (OT_UV_CAP - 1)
typedef struct {
    u32 gen;
    u16 tpage;
    u16 clut;
    u8  min_u, min_v, max_u, max_v;
} OtUvBound;
static OtUvBound sOtUvBounds[OT_UV_CAP];
static u32       sOtUvGen = 0;

static void prescan_ot_uv_bounds(u32 ot_addr, const u8 *guest_ram)
{
    sOtUvGen++;
    if (sOtUvGen == 0U) {
        memset(sOtUvBounds, 0, sizeof(sOtUvBounds));
        sOtUvGen = 1U;
    }
    u32 addr = ot_addr & 0x00FFFFFFU;
    int safety = 0;
    while (addr != 0x00FFFFFFU && safety < 65536) {
        safety++;
        u32 ram_off = addr & 0x001FFFFCU;
        if (ram_off >= 0x00200000U - 4U) break;
        u32 tag = *(const u32 *)(guest_ram + ram_off);
        u32 next_addr = tag & 0x00FFFFFFU;
        int len = (int)(tag >> 24);
        if (len >= 7 && len <= 12 && (ram_off + 4U + (u32)len * 4U) <= 0x00200000U) {
            const u32 *pkt = (const u32 *)(guest_ram + ram_off + 4U);
            u8 cmd = (u8)(pkt[0] >> 24);
            if (cmd >= 0x20U && cmd <= 0x3FU && (cmd & 0x04U)) {
                bool is_gouraud = (cmd & 0x10U) != 0;
                bool is_quad    = (cmd & 0x08U) != 0;
                int stride = is_gouraud ? 3 : 2;
                int need = is_quad ? (is_gouraud ? 12 : 9) : (is_gouraud ? 9 : 7);
                if (len >= need) {
                    u32 uv0 = pkt[2];
                    u32 uv1 = pkt[2 + stride];
                    u16 clut = (u16)(uv0 >> 16);
                    u16 tpage = (u16)(uv1 >> 16) & 0x019FU;
                    int tp = (tpage >> 7) & 3;
                    if (tp >= 2) clut = 0;
                    u8 umin = (u8)uv0, umax = umin;
                    u8 vmin = (u8)(uv0 >> 8), vmax = vmin;
                    u8 u1 = (u8)uv1, v1 = (u8)(uv1 >> 8);
                    if (u1 < umin) umin = u1; else if (u1 > umax) umax = u1;
                    if (v1 < vmin) vmin = v1; else if (v1 > vmax) vmax = v1;
                    u32 uv2 = pkt[2 + stride * 2];
                    u8 u2 = (u8)uv2, v2 = (u8)(uv2 >> 8);
                    if (u2 < umin) umin = u2; else if (u2 > umax) umax = u2;
                    if (v2 < vmin) vmin = v2; else if (v2 > vmax) vmax = v2;
                    if (is_quad) {
                        u32 uv3 = pkt[2 + stride * 3];
                        u8 u3 = (u8)uv3, v3 = (u8)(uv3 >> 8);
                        if (u3 < umin) umin = u3; else if (u3 > umax) umax = u3;
                        if (v3 < vmin) vmin = v3; else if (v3 > vmax) vmax = v3;
                    }
                    u32 idx = ((u32)tpage << 8) ^ ((u32)clut * 2654435761U);
                    idx = (idx ^ (idx >> 10) ^ (idx >> 20)) & OT_UV_MASK;
                    for (int p = 0; p < 8; p++) {
                        OtUvBound *b = &sOtUvBounds[(idx + (u32)p) & OT_UV_MASK];
                        if (b->gen != sOtUvGen) {
                            b->gen = sOtUvGen;
                            b->tpage = tpage;
                            b->clut = clut;
                            b->min_u = umin; b->max_u = umax;
                            b->min_v = vmin; b->max_v = vmax;
                            break;
                        }
                        if (b->tpage == tpage && b->clut == clut) {
                            if (umin < b->min_u) b->min_u = umin;
                            if (umax > b->max_u) b->max_u = umax;
                            if (vmin < b->min_v) b->min_v = vmin;
                            if (vmax > b->max_v) b->max_v = vmax;
                            break;
                        }
                    }
                }
            }
        }
        if (next_addr == addr) break;
        addr = next_addr;
    }
}

static inline const OtUvBound *lookup_ot_uv_bound(u16 tpage, u16 clut)
{
    u32 idx = ((u32)tpage << 8) ^ ((u32)clut * 2654435761U);
    idx = (idx ^ (idx >> 10) ^ (idx >> 20)) & OT_UV_MASK;
    for (int p = 0; p < 8; p++) {
        const OtUvBound *b = &sOtUvBounds[(idx + (u32)p) & OT_UV_MASK];
        if (b->gen != sOtUvGen) return NULL;
        if (b->tpage == tpage && b->clut == clut) return b;
    }
    return NULL;
}

static inline u32 fast_tex_idx(u16 tpage, u16 clut, u8 u0, u8 v0, u16 w, u16 h)
{
    u32 k = ((u32)tpage << 16) ^ ((u32)clut * 2654435761U) ^ ((u32)u0 << 8) ^ (u32)v0 ^ ((u32)w << 4) ^ (u32)h;
    return (k ^ (k >> 10) ^ (k >> 20)) & FAST_TEX_MASK;
}

static bool sScissorDirty = true;
static bool sCachedScOn = false;
static u16  sCachedScL = 0, sCachedScT = 0, sCachedScR = 0, sCachedScB = 0;

static void ensure_tex_hash(void)
{
    if (sTexHashInit) return;
    sTexHashInit = true;
    for (int i = 0; i < TEX_HASH_SIZE; i++) {
        sTexHash[i] = -1;
    }
    for (int i = 0; i < TEX_CACHE_SIZE; i++) {
        sTexCache[i].hash_next = -1;
        sTexCache[i].entry_gen = 1;
    }
}

static inline u32 tex_hash_key(u16 tpage, u64 pal_hash)
{
    u32 ph = (u32)(pal_hash ^ (pal_hash >> 32));
    u32 k = ((u32)tpage << 16) ^ ph;
    k *= 0x9E3779B1U;
    return (k >> 21) & (TEX_HASH_SIZE - 1);
}

static void tex_hash_remove(int slot)
{
    TexCacheEntry *e = &sTexCache[slot];
    u32 hkey = tex_hash_key(e->tpage, e->pal_hash);
    s16 *pp = &sTexHash[hkey];
    while (*pp >= 0) {
        if (*pp == slot) {
            *pp = e->hash_next;
            e->hash_next = -1;
            return;
        }
        pp = &sTexCache[*pp].hash_next;
    }
}

static void invalidate_vram_rect_ex(int x, int y, int w, int h, bool is_zero_clear)
{
    if (w <= 0 || h <= 0) return;
    /* Pure 4-bit/8-bit CLUT palette uploads (16x1 or 256x1) are tracked via pal_hash,
     * so they must not falsely dirty overlapping 256x256 texture pages. */
    if (h == 1 && (w == 16 || w == 256)) return;
    int rx0 = x;
    int ry0 = y;
    int rx1 = x + w - 1;
    int ry1 = y + h - 1;
    bool wraps = (rx0 < 0 || ry0 < 0 || rx1 >= 1024 || ry1 >= 512);

    for (int idx = 0; idx < sActiveSlotCount; idx++) {
        TexCacheEntry *e = &sTexCache[sActiveSlots[idx]];
        if (!e->used || e->dirty) continue;
        if (is_zero_clear && e->all_zero && e->pal_hash == 0ULL) continue;
        if (wraps || e->px1 >= 1024 || e->py1 >= 512) {
            e->dirty = true;
            continue;
        }
        if (rx0 <= e->px1 && rx1 >= e->px0 && ry0 <= e->py1 && ry1 >= e->py0) {
            e->dirty = true;
        }
    }
}

static inline void invalidate_vram_rect(int x, int y, int w, int h)
{
    invalidate_vram_rect_ex(x, y, w, h, false);
}

static void apply_disp_projection(u16 w, u16 h, u16 vis_h)
{
    float left   = (w == 320) ? -40.0f : 0.0f;
    float right  = (w == 320) ? 360.0f : (float)w;
    float pad_y  = ((float)h - (float)vis_h) * 0.5f;
    float top    = -pad_y;
    float bottom = (float)vis_h + pad_y;
    sProjLeft   = left;
    sProjRight  = right;
    sProjTop    = top;
    sProjBottom = bottom;
    sScissorDirty = true;
    sClearPoolMask = 0x07U;
    Mtx_OrthoTilt(&sOrthoProj, left, right, bottom, top, -1.0f, 1.0f, true);
}

static void ensure_c3d_init(void)
{
    if (sC3dReady) return;
    sC3dReady = true;

    ensure_tex_hash();
    init_psx5551_lut();

    sTopTarget = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1);
    C3D_RenderTargetSetOutput(sTopTarget, GFX_TOP, GFX_LEFT,
        GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
        GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));

    sVshaderDvlb = DVLB_ParseFile((u32 *)vshader_shbin, vshader_shbin_size);
    shaderProgramInit(&sShaderProg);
    shaderProgramSetVsh(&sShaderProg, &sVshaderDvlb->DVLE[0]);
    sProjLoc = shaderInstanceGetUniformLocation(sShaderProg.vertexShader, "projection");

    apply_disp_projection(sDispW, sDispH, sDispVisH);

    C3D_TexEnvInit(&sTevColorOnly);
    C3D_TexEnvSrc(&sTevColorOnly, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(&sTevColorOnly, C3D_Both, GPU_REPLACE);

    C3D_TexEnvInit(&sTevTextured);
    C3D_TexEnvSrc(&sTevTextured, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
    C3D_TexEnvFunc(&sTevTextured, C3D_Both, GPU_MODULATE);
    C3D_TexEnvScale(&sTevTextured, C3D_RGB, GPU_TEVSCALE_2);

    C3D_TexEnvInit(&sTevFbTextured);
    C3D_TexEnvSrc(&sTevFbTextured, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
    C3D_TexEnvFunc(&sTevFbTextured, C3D_RGB, GPU_MODULATE);
    C3D_TexEnvScale(&sTevFbTextured, C3D_RGB, GPU_TEVSCALE_2);
    C3D_TexEnvSrc(&sTevFbTextured, C3D_Alpha, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(&sTevFbTextured, C3D_Alpha, GPU_REPLACE);

    C3D_TexEnvInit(&sTevPassthrough);
    C3D_TexEnvSrc(&sTevPassthrough, C3D_Both, GPU_TEXTURE0, 0, 0);
    C3D_TexEnvFunc(&sTevPassthrough, C3D_Both, GPU_REPLACE);

    bool pool_ok = true;
    for (int i = 0; i < 3; i++) {
        if (!C3D_TexInitVRAM(&sPoolTex[i], 256, 512, GPU_RGB565)) {
            pool_ok = false;
            break;
        }
        C3D_TexSetFilter(&sPoolTex[i], GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&sPoolTex[i], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        sPoolTarget[i] = C3D_RenderTargetCreateFromTex(&sPoolTex[i], GPU_TEXFACE_2D, 0, -1);
        if (!sPoolTarget[i]) {
            pool_ok = false;
            break;
        }
    }
    if (!pool_ok) {
        pal_3ds_log("[GFX] sPoolTex/sPoolTarget init failed; framebuffer post-FX disabled\n");
    }
    sPoolReady = pool_ok;

    for (int i = 0; i < 2; i++) {
        sVboBufs[i] = (GfxVtx *)linearAlloc(VBO_MAX_VERTS * sizeof(GfxVtx));
        BufInfo_Init(&sVboBufInfo[i]);
        BufInfo_Add(&sVboBufInfo[i], sVboBufs[i], sizeof(GfxVtx), 3, 0x210);
    }
}

static u16 next_pow2(u16 v)
{
    u16 p = 8;
    while (p < v && p < 512) p <<= 1;
    return p;
}

static inline bool get_zero_tile_bit(const TexCacheEntry *e, u32 tile_idx)
{
    return ((e->zero_tiles[tile_idx >> 5] >> (tile_idx & 31)) & 1U) != 0;
}

static inline void set_zero_tile_bit(u32 *zero_tiles, u32 tile_idx, bool is_zero)
{
    if (is_zero) {
        zero_tiles[tile_idx >> 5] |= (1U << (tile_idx & 31));
    } else {
        zero_tiles[tile_idx >> 5] &= ~(1U << (tile_idx & 31));
    }
}

static C3D_Tex *get_psx_texture(u16 tpage, u16 clut, u8 u0, u8 v0, u16 w, u16 h,
                                u8 *out_u0, u8 *out_v0, float *out_inv_tw, float *out_inv_th)
{
    if (!sTexHashInit) ensure_tex_hash();

    if (w == 0) w = 1;
    if (h == 0) h = 1;
    if (w > 256) w = 256;
    if (h > 256) h = 256;
    tpage &= 0x019FU; /* Ignore ABR blend mode bits so shared textures reuse one cache slot */

    int tp = (tpage >> 7) & 3;
    u16 effective_clut = (tp >= 2) ? 0 : clut;

    u32 fidx = fast_tex_idx(tpage, effective_clut, u0, v0, w, h);
    FastTexEntry *fe = &sFastTex[fidx];
    if (fe->tex != NULL && fe->vram_gen == sVramGen &&
        sTexCache[fe->slot].entry_gen == fe->entry_gen &&
        fe->tpage == tpage && fe->clut == effective_clut &&
        fe->u0 == u0 && fe->v0 == v0 && fe->w == w && fe->h == h) {
        sTexCache[fe->slot].last_used = sFrameCounter;
        *out_u0     = fe->tex_u0;
        *out_v0     = fe->tex_v0;
        *out_inv_tw = fe->inv_tw;
        *out_inv_th = fe->inv_th;
        return fe->tex;
    }

    int tpage_x = (tpage & 0x0F) << 6;
    int tpage_y = ((tpage >> 4) & 1) << 8;
    int clut_x = (effective_clut & 0x3F) << 4;
    int clut_y = (effective_clut >> 6) & 0x1FF;

    u16 pal[256];
    u64 pal_hash = 0ULL;
    if (tp == 0) {
        const u16 *cptr = &sVram[((size_t)clut_y << 10) + clut_x];
        u32 h1 = 0x811C9DC5U;
        u32 h2 = 0x9E3779B9U;
        for (int i = 0; i < 16; i += 2) {
            u16 c0 = psx16_to_5551(cptr[i]);
            u16 c1 = psx16_to_5551(cptr[i + 1]);
            pal[i]     = c0;
            pal[i + 1] = c1;
            u32 p = (u32)c0 | ((u32)c1 << 16);
            h1 = (h1 ^ p) * 0x01000193U;
            h2 = (h2 + p) * 0x85EBCA6BU;
            h2 ^= h2 >> 13;
        }
        pal_hash = ((u64)h1 << 32) | (u64)h2;
        if (pal_hash == 0ULL) pal_hash = 1ULL;
    } else if (tp == 1) {
        u32 h1 = 0x811C9DC5U;
        u32 h2 = 0x9E3779B9U;
        if (clut_x + 256 <= 1024) {
            const u16 *cptr = &sVram[((size_t)clut_y << 10) + clut_x];
            for (int i = 0; i < 256; i += 2) {
                u16 c0 = psx16_to_5551(cptr[i]);
                u16 c1 = psx16_to_5551(cptr[i + 1]);
                pal[i]     = c0;
                pal[i + 1] = c1;
                u32 p = (u32)c0 | ((u32)c1 << 16);
                h1 = (h1 ^ p) * 0x01000193U;
                h2 = (h2 + p) * 0x85EBCA6BU;
                h2 ^= h2 >> 13;
            }
        } else {
            for (int i = 0; i < 256; i += 2) {
                u16 c0 = psx16_to_5551(vram_get(clut_x + i, clut_y));
                u16 c1 = psx16_to_5551(vram_get(clut_x + i + 1, clut_y));
                pal[i]     = c0;
                pal[i + 1] = c1;
                u32 p = (u32)c0 | ((u32)c1 << 16);
                h1 = (h1 ^ p) * 0x01000193U;
                h2 = (h2 + p) * 0x85EBCA6BU;
                h2 ^= h2 >> 13;
            }
        }
        pal_hash = ((u64)h1 << 32) | (u64)h2;
        if (pal_hash == 0ULL) pal_hash = 1ULL;
    }

    u32 hkey = tex_hash_key(tpage, pal_hash);

    int match_slot = -1;
    for (s16 idx = sTexHash[hkey]; idx >= 0; idx = sTexCache[idx].hash_next) {
        TexCacheEntry *e = &sTexCache[idx];
        if (e->used && e->tpage == tpage && e->pal_hash == pal_hash) {
            if (!e->dirty &&
                e->u0 <= u0 && e->v0 <= v0 &&
                (u32)e->u0 + (u32)e->w >= (u32)u0 + (u32)w &&
                (u32)e->v0 + (u32)e->h >= (u32)v0 + (u32)h) {
                e->last_used  = sFrameCounter;
                fe->vram_gen  = sVramGen;
                fe->entry_gen = e->entry_gen;
                fe->tpage     = tpage;
                fe->clut      = effective_clut;
                fe->u0        = u0;
                fe->v0        = v0;
                fe->w         = w;
                fe->h         = h;
                fe->tex_u0    = e->u0;
                fe->tex_v0    = e->v0;
                fe->slot      = idx;
                fe->tex       = &e->tex;
                fe->inv_tw    = e->inv_tw;
                fe->inv_th    = e->inv_th;
                *out_u0       = e->u0;
                *out_v0       = e->v0;
                *out_inv_tw   = e->inv_tw;
                *out_inv_th   = e->inv_th;
                return &e->tex;
            }
            if (e->dirty && e->u0 == u0 && e->v0 == v0 && e->w == w && e->h == h) {
                if (e->last_used == sFrameCounter || (sFrameCounter - e->last_used) <= 1U) {
                    /* Referenced by an active/in-flight frame; unlink so a fresh slot is used */
                    tex_hash_remove(idx);
                    break;
                }
                match_slot = idx;
                break;
            }
        }
    }

    int slot = match_slot;
    if (slot < 0) {
        /* Evict oldest unused slots if linear RAM is getting low (< 3 MB free) */
        while (linearSpaceFree() < (3U * 1024U * 1024U)) {
            int evict = -1;
            u32 oldest = 0xFFFFFFFFU;
            for (int i = 0; i < TEX_CACHE_SIZE; i++) {
                if (sTexCache[i].used &&
                    (sFrameCounter - sTexCache[i].last_used) > 1U &&
                    sTexCache[i].last_used < oldest) {
                    oldest = sTexCache[i].last_used;
                    evict = i;
                }
            }
            if (evict < 0) break;
            sTexCache[evict].entry_gen++;
            tex_hash_remove(evict);
            C3D_TexDelete(&sTexCache[evict].tex);
            sTexCache[evict].used = false;
            sTexCache[evict].tex_w = 0;
            sTexCache[evict].tex_h = 0;
        }
        slot = -1;
        u32 oldest = 0xFFFFFFFFU;
        for (int i = 0; i < TEX_CACHE_SIZE; i++) {
            if (!sTexCache[i].used) {
                slot = i;
                break;
            }
            /* Never evict a texture already referenced by a batch in the current/in-flight frame */
            if ((sFrameCounter - sTexCache[i].last_used) > 1U && sTexCache[i].last_used < oldest) {
                oldest = sTexCache[i].last_used;
                slot = i;
            }
        }
        if (slot < 0) {
            return NULL;
        }
        if (sTexCache[slot].used) {
            sTexCache[slot].entry_gen++;
            tex_hash_remove(slot);
        }
    }

    TexCacheEntry *e = &sTexCache[slot];
    u16 tw = next_pow2(w);
    u16 th = next_pow2(h);
    bool same_entry = (match_slot >= 0) && e->used && (e->tex_w == tw) && (e->tex_h == th);
    if (!same_entry) {
        e->zero_tiles_valid = false;
    }
    if (!e->used || e->tex_w != tw || e->tex_h != th) {
        e->entry_gen++;
        if (e->used) {
            C3D_TexDelete(&e->tex);
            e->used = false;
        }
        while (!C3D_TexInit(&e->tex, tw, th, GPU_RGBA5551)) {
            /* Linear RAM may be fragmented; evict oldest unused slots and retry */
            int freed = 0;
            for (int k = 0; k < 8; k++) {
                int evict = -1;
                u32 oldest = 0xFFFFFFFFU;
                for (int i = 0; i < TEX_CACHE_SIZE; i++) {
                    if (i != slot && sTexCache[i].used &&
                        (sFrameCounter - sTexCache[i].last_used) > 1U &&
                        sTexCache[i].last_used < oldest) {
                        oldest = sTexCache[i].last_used;
                        evict = i;
                    }
                }
                if (evict < 0) break;
                sTexCache[evict].entry_gen++;
                tex_hash_remove(evict);
                C3D_TexDelete(&sTexCache[evict].tex);
                sTexCache[evict].used = false;
                sTexCache[evict].tex_w = 0;
                sTexCache[evict].tex_h = 0;
                freed++;
            }
            if (freed == 0) {
                static int s_oom_logs = 0;
                if (s_oom_logs++ < 10) {
                    pal_3ds_log("[GFX] C3D_TexInit(%ux%u) FAILED! linFree=%u active=%d\n",
                                tw, th, linearSpaceFree(), sActiveSlotCount);
                }
                if (match_slot >= 0) {
                    tex_hash_remove(slot);
                }
                return NULL;
            }
        }
        C3D_TexSetFilter(&e->tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&e->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        e->inv_tw = 1.0f / (float)tw;
        e->inv_th = 1.0f / (float)th;
    }

    u16 *dst = (u16 *)e->tex.data;
    u32 tiles_x = tw >> 3;
    u32 tiles_y = th >> 3;
    u32 nz32 = 0;
    u16 nz16 = 0;

    u32 pal4_pair[256];
    if (tp == 0) {
        for (int hi = 0; hi < 16; hi++) {
            u32 hi_px = (u32)pal[hi] << 16;
            u32 *row = &pal4_pair[hi << 4];
            for (int lo = 0; lo < 16; lo++) {
                row[lo] = (u32)pal[lo] | hi_px;
            }
        }
    }

    for (u32 ty = 0; ty < tiles_y; ty++) {
        u16 base_py = (u16)(ty << 3);
        if (base_py >= h) {
            if (!e->zero_tiles_valid) {
                memset(dst + (ty * tiles_x << 6), 0, (size_t)tiles_x * 128U);
                for (u32 tx = 0; tx < tiles_x; tx++) {
                    set_zero_tile_bit(e->zero_tiles, ty * tiles_x + tx, true);
                }
            }
            continue;
        }
        bool full_y = ((u32)base_py + 8U <= h);
        for (u32 tx = 0; tx < tiles_x; tx++) {
            u32 tile_idx = ty * tiles_x + tx;
            u16 *tile = dst + (tile_idx << 6);
            u16 base_px = (u16)(tx << 3);
            if (base_px >= w) {
                if (!e->zero_tiles_valid) {
                    memset(tile, 0, 128);
                    set_zero_tile_bit(e->zero_tiles, tile_idx, true);
                }
                continue;
            }
            bool full_tile = full_y && ((u32)base_px + 8U <= w);
            if (full_tile) {
                u32 *tile32 = (u32 *)tile;
                if (tp == 0 && (tpage_x + ((u0 + base_px + 7) >> 2) < 1024)) {
                    int vx_base = tpage_x + ((u0 + base_px) >> 2);
                    int shift = (u0 & 3) * 4;
                    u32 tile_nz = 0;
                    if (shift == 0) {
                        int y0 = (tpage_y + v0 + base_py) & 511;
                        if (y0 <= 504) {
                            const u16 *vrow = &sVram[((size_t)y0 << 10) + vx_base];
                            #define SWIZ4_ROW(RB) do { \
                                u32 rw = (u32)vrow[0] | ((u32)vrow[1] << 16); \
                                u32 p01 = pal4_pair[rw & 0xFFU]; \
                                u32 p23 = pal4_pair[(rw >> 8) & 0xFFU]; \
                                u32 p45 = pal4_pair[(rw >> 16) & 0xFFU]; \
                                u32 p67 = pal4_pair[rw >> 24]; \
                                tile32[(RB) + 0] = p01; \
                                tile32[(RB) + 2] = p23; \
                                tile32[(RB) + 8] = p45; \
                                tile32[(RB) + 10] = p67; \
                                tile_nz |= p01 | p23 | p45 | p67; \
                                vrow += 1024; \
                            } while (0)
                            SWIZ4_ROW(0);
                            SWIZ4_ROW(1);
                            SWIZ4_ROW(4);
                            SWIZ4_ROW(5);
                            SWIZ4_ROW(16);
                            SWIZ4_ROW(17);
                            SWIZ4_ROW(20);
                            SWIZ4_ROW(21);
                            #undef SWIZ4_ROW
                        } else {
                            for (int ly = 0; ly < 8; ly++) {
                                const u16 *vrow = &sVram[((size_t)((y0 + ly) & 511) << 10) + vx_base];
                                u32 rw = (u32)vrow[0] | ((u32)vrow[1] << 16);
                                u32 p01 = pal4_pair[rw & 0xFFU];
                                u32 p23 = pal4_pair[(rw >> 8) & 0xFFU];
                                u32 p45 = pal4_pair[(rw >> 16) & 0xFFU];
                                u32 p67 = pal4_pair[rw >> 24];
                                int rb = kRowBase32[ly];
                                tile32[rb + 0] = p01;
                                tile32[rb + 2] = p23;
                                tile32[rb + 8] = p45;
                                tile32[rb + 10] = p67;
                                tile_nz |= p01 | p23 | p45 | p67;
                            }
                        }
                    } else {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 b0 = ((u32)wp[0] | ((u32)wp[1] << 16)) >> shift;
                            u32 b1 = ((u32)wp[1] | ((u32)wp[2] << 16)) >> shift;
                            u32 p01 = (u32)pal[b0 & 0xFU] | ((u32)pal[(b0 >> 4) & 0xFU] << 16);
                            u32 p23 = (u32)pal[(b0 >> 8) & 0xFU] | ((u32)pal[(b0 >> 12) & 0xFU] << 16);
                            u32 p45 = (u32)pal[b1 & 0xFU] | ((u32)pal[(b1 >> 4) & 0xFU] << 16);
                            u32 p67 = (u32)pal[(b1 >> 8) & 0xFU] | ((u32)pal[(b1 >> 12) & 0xFU] << 16);
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    }
                    nz32 |= tile_nz;
                    set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz == 0);
                    continue;
                } else if (tp == 1 && (tpage_x + ((u0 + base_px + 7) >> 1) < 1024)) {
                    int vx_base = tpage_x + ((u0 + base_px) >> 1);
                    u32 tile_nz = 0;
                    if ((u0 & 1) == 0) {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u16 w0 = wp[0], w1 = wp[1], w2 = wp[2], w3 = wp[3];
                            u32 p01 = (u32)pal[w0 & 0xFFU] | ((u32)pal[w0 >> 8] << 16);
                            u32 p23 = (u32)pal[w1 & 0xFFU] | ((u32)pal[w1 >> 8] << 16);
                            u32 p45 = (u32)pal[w2 & 0xFFU] | ((u32)pal[w2 >> 8] << 16);
                            u32 p67 = (u32)pal[w3 & 0xFFU] | ((u32)pal[w3 >> 8] << 16);
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    } else {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 p01 = (u32)pal[wp[0] >> 8] | ((u32)pal[wp[1] & 0xFFU] << 16);
                            u32 p23 = (u32)pal[wp[1] >> 8] | ((u32)pal[wp[2] & 0xFFU] << 16);
                            u32 p45 = (u32)pal[wp[2] >> 8] | ((u32)pal[wp[3] & 0xFFU] << 16);
                            u32 p67 = (u32)pal[wp[3] >> 8] | ((u32)pal[wp[4] & 0xFFU] << 16);
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    }
                    nz32 |= tile_nz;
                    set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz == 0);
                    continue;
                } else if (tp >= 2 && (tpage_x + u0 + base_px + 7 < 1024)) {
                    int vx_base = tpage_x + u0 + base_px;
                    bool was_zero = e->zero_tiles_valid && get_zero_tile_bit(e, tile_idx);
                    u32 tile_nz = 0;
                    if ((vx_base & 1) == 0) {
                        if (was_zero) {
                            int vy0 = (tpage_y + v0 + base_py) & 511;
                            u16 col_mask = (u16)(((vx_base & 63) <= 56)
                                                 ? (1U << (vx_base >> 6))
                                                 : (3U << (vx_base >> 6)));
                            u16 blk_nz = sVramBlockNz[vy0 >> 3] & col_mask;
                            if (vy0 & 7) {
                                blk_nz |= sVramBlockNz[((vy0 + 7) & 511) >> 3] & col_mask;
                            }
                            if (blk_nz == 0) {
                                continue;
                            }
                            u32 any_nz = 0;
                            for (int ly = 0; ly < 8; ly++) {
                                const u32 *row32 = (const u32 *)&sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                                any_nz |= row32[0] | row32[1] | row32[2] | row32[3];
                            }
                            if (any_nz == 0) {
                                continue;
                            }
                        }
                        for (int ly = 0; ly < 8; ly++) {
                            const u32 *row32 = (const u32 *)&sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 r0 = row32[0], r1 = row32[1], r2 = row32[2], r3 = row32[3];
                            u32 rnz = r0 | r1 | r2 | r3;
                            int rb = kRowBase32[ly];
                            if (rnz == 0) {
                                tile32[rb + 0] = 0;
                                tile32[rb + 2] = 0;
                                tile32[rb + 8] = 0;
                                tile32[rb + 10] = 0;
                            } else {
                                tile_nz |= rnz;
                                tile32[rb + 0] = psx32_to_5551(r0);
                                tile32[rb + 2] = psx32_to_5551(r1);
                                tile32[rb + 8] = psx32_to_5551(r2);
                                tile32[rb + 10] = psx32_to_5551(r3);
                            }
                        }
                    } else {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 p01 = psx32_to_5551((u32)wp[0] | ((u32)wp[1] << 16));
                            u32 p23 = psx32_to_5551((u32)wp[2] | ((u32)wp[3] << 16));
                            u32 p45 = psx32_to_5551((u32)wp[4] | ((u32)wp[5] << 16));
                            u32 p67 = psx32_to_5551((u32)wp[6] | ((u32)wp[7] << 16));
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    }
                    nz32 |= tile_nz;
                    set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz == 0);
                    continue;
                }
            } else {
                memset(tile, 0, 128);
            }

            /* Partial or wrapping 8x8 tile fallback */
            u16 tile_w = (u16)(w - base_px); if (tile_w > 8) tile_w = 8;
            u16 tile_h = (u16)(h - base_py); if (tile_h > 8) tile_h = 8;
            u16 tile_nz16 = 0;
            for (u16 ly = 0; ly < tile_h; ly++) {
                int vy = (tpage_y + v0 + base_py + ly) & 511;
                for (u16 lx = 0; lx < tile_w; lx++) {
                    u32 px_u = (u32)u0 + base_px + lx;
                    u16 out_val;
                    if (tp == 0) {
                        u16 word = vram_get(tpage_x + (int)(px_u >> 2), vy);
                        int idx = (word >> ((px_u & 3U) * 4U)) & 0xF;
                        out_val = pal[idx];
                    } else if (tp == 1) {
                        u16 word = vram_get(tpage_x + (int)(px_u >> 1), vy);
                        int idx = (word >> ((px_u & 1U) * 8U)) & 0xFF;
                        out_val = pal[idx];
                    } else {
                        out_val = psx16_to_5551(vram_get(tpage_x + (int)px_u, vy));
                    }
                    tile[kMorton8x8[ly][lx]] = out_val;
                    tile_nz16 |= out_val;
                }
            }
            nz16 |= tile_nz16;
            set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz16 == 0);
        }
    }
    GSPGPU_FlushDataCache(dst, (u32)tw * th * 2U);

    if (!e->used) {
        e->used = true;
        if (!sInActiveList[slot]) {
            sInActiveList[slot] = true;
            sActiveSlots[sActiveSlotCount++] = (u16)slot;
        }
    }
    e->dirty = false;
    e->all_zero = ((nz32 | nz16) == 0);
    e->zero_tiles_valid = true;
    e->tpage = tpage;
    e->pal_hash = pal_hash;
    e->u0 = u0;
    e->v0 = v0;
    e->w = w;
    e->h = h;
    e->tex_w = tw;
    e->tex_h = th;
    if (tp == 0) {
        e->px0 = (u16)(tpage_x + (u0 >> 2));
        e->px1 = (u16)(tpage_x + ((u0 + w - 1) >> 2));
    } else if (tp == 1) {
        e->px0 = (u16)(tpage_x + (u0 >> 1));
        e->px1 = (u16)(tpage_x + ((u0 + w - 1) >> 1));
    } else {
        e->px0 = (u16)(tpage_x + u0);
        e->px1 = (u16)(tpage_x + u0 + w - 1);
    }
    e->py0 = (u16)(tpage_y + v0);
    e->py1 = (u16)(tpage_y + v0 + h - 1);
    e->vram_gen = sVramGen;
    e->last_used = sFrameCounter;
    if (match_slot < 0) {
        e->hash_next = sTexHash[hkey];
        sTexHash[hkey] = (s16)slot;
    }
    fe->vram_gen  = sVramGen;
    fe->entry_gen = e->entry_gen;
    fe->tpage     = tpage;
    fe->clut      = effective_clut;
    fe->u0        = u0;
    fe->v0        = v0;
    fe->w         = w;
    fe->h         = h;
    fe->tex_u0    = e->u0;
    fe->tex_v0    = e->v0;
    fe->slot      = (s16)slot;
    fe->tex       = &e->tex;
    fe->inv_tw    = e->inv_tw;
    fe->inv_th    = e->inv_th;
    *out_u0       = e->u0;
    *out_v0       = e->v0;
    *out_inv_tw   = e->inv_tw;
    *out_inv_th   = e->inv_th;
    return &e->tex;
}

/* -------------------------------------------------------------------------
 * VBO Emission & Batching
 * ------------------------------------------------------------------------- */
static inline u32 pack_rgba(u8 r, u8 g, u8 b, u8 a)
{
    return (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24);
}

static inline u32 psx_bgr_to_rgba(u32 bgr, u8 a)
{
    u8 r = (u8)(bgr & 0xFFU);
    u8 g = (u8)((bgr >> 8) & 0xFFU);
    u8 b = (u8)((bgr >> 16) & 0xFFU);
    return pack_rgba(r, g, b, a);
}

static inline void emit_vbo_vtx_rgba(GfxVtx *dst, float x, float y, u32 rgba, float u, float v)
{
    dst->x = x;
    dst->y = y;
    memcpy(&dst->r, &rgba, 4);
    dst->u = u;
    dst->v = v;
}

static inline void emit_vbo_vtx(GfxVtx *dst, float x, float y, u8 r, u8 g, u8 b, u8 a, float u, float v)
{
    emit_vbo_vtx_rgba(dst, x, y, pack_rgba(r, g, b, a), u, v);
}

static inline int cur_fb_x(void)
{
    return (sDrawAreaX0 >= 320) ? 320 : 0;
}

static inline int cur_fb_y(void)
{
    return (sDrawAreaY0 >= 240) ? 240 : 0;
}

static void mark_disp_vram_dirty(int ix, int iy, int iw, int ih)
{
    bool is_24bit = (sDispMode & 0x10U) != 0;
    int buf_w = is_24bit ? 480 : 320;

    if (ix < buf_w && ix + iw > 0 && iy < 240 && iy + ih > 0) {
        int y0 = (iy < 0) ? 0 : iy;
        int y1 = ((iy + ih) > 240) ? 240 : (iy + ih);
        if (y0 < y1) {
            if ((u16)y0 < sDispDirtyY0[0]) sDispDirtyY0[0] = (u16)y0;
            if ((u16)y1 > sDispDirtyY1[0]) sDispDirtyY1[0] = (u16)y1;
            sDispBufBaseX[0] = 0;
            sDispBufBaseY[0] = 0;
            sDispBufDirty[0] = true;
            sGfxExtraDirty = true;
        }
    }

    bool vert_split = (sDispY >= 240 || cur_fb_y() >= 240);
    if (!vert_split) {
        int bx1 = is_24bit ? 480 : 320;
        if (ix < bx1 + buf_w && ix + iw > bx1 && iy < 240 && iy + ih > 0) {
            int y0 = (iy < 0) ? 0 : iy;
            int y1 = ((iy + ih) > 240) ? 240 : (iy + ih);
            if (y0 < y1) {
                if ((u16)y0 < sDispDirtyY0[1]) sDispDirtyY0[1] = (u16)y0;
                if ((u16)y1 > sDispDirtyY1[1]) sDispDirtyY1[1] = (u16)y1;
                sDispBufBaseX[1] = (u16)bx1;
                sDispBufBaseY[1] = 0;
                sDispBufDirty[1] = true;
                sGfxExtraDirty = true;
            }
        }
    }
    if (vert_split || is_24bit) {
        int by1 = (iy >= 256 || sDispY >= 256) ? 256 : 240;
        if (ix < buf_w && ix + iw > 0 && iy < by1 + 240 && iy + ih > by1) {
            int y0 = (iy < by1) ? 0 : (iy - by1);
            int y1 = ((iy + ih) > by1 + 240) ? 240 : ((iy + ih) - by1);
            if (y0 < y1) {
                if ((u16)y0 < sDispDirtyY0[1]) sDispDirtyY0[1] = (u16)y0;
                if ((u16)y1 > sDispDirtyY1[1]) sDispDirtyY1[1] = (u16)y1;
                sDispBufBaseX[1] = 0;
                sDispBufBaseY[1] = (u16)by1;
                sDispBufDirty[1] = true;
                sGfxExtraDirty = true;
            }
        }
    }
}

static void compute_cur_scissor(bool *out_on, u16 *out_l, u16 *out_t, u16 *out_r, u16 *out_b)
{
    if (!sScissorDirty) {
        *out_on = sCachedScOn;
        *out_l = sCachedScL;
        *out_t = sCachedScT;
        *out_r = sCachedScR;
        *out_b = sCachedScB;
        return;
    }

    bool sc_on = false;
    u16 sc_l = 0, sc_t = 0, sc_r = 0, sc_b = 0;
    int fbx = cur_fb_x();
    int fby = cur_fb_y();
    int gx0 = (int)sDrawAreaX0 - fbx;
    int gy0 = (int)sDrawAreaY0 - fby;
    int gx1 = (int)sDrawAreaX1 - fbx + 1;
    int gy1 = (int)sDrawAreaY1 - fby + 1;
    int aw = gx1 - gx0;
    int ah = gy1 - gy0;
    if (aw <= 0 || ah <= 0) {
        goto done;
    }
    if (sDispW == 320 && gx0 <= 1 && gx1 >= 319) {
        if (gy0 <= 1 && (gy1 >= 223 || gy1 >= (int)sDispVisH - 1)) {
            goto done;
        }
        gx0 = -40;
        gx1 = 360;
    } else if (aw >= (int)sDispW - 2 && ah >= (int)sDispVisH - 2) {
        goto done;
    }
    float span_x = sProjRight - sProjLeft;
    float span_y = sProjBottom - sProjTop;
    int l = (int)floorf((sProjBottom - (float)gy1) * 240.0f / span_y + 0.5f);
    int r = (int)ceilf((sProjBottom - (float)gy0) * 240.0f / span_y - 0.5f);
    int t = (int)floorf((sProjRight - (float)gx1) * 400.0f / span_x + 0.5f);
    int b = (int)ceilf((sProjRight - (float)gx0) * 400.0f / span_x - 0.5f);
    if (l < 0) l = 0;
    if (r > 240) r = 240;
    if (t < 0) t = 0;
    if (b > 400) b = 400;
    if (r <= l || b <= t) {
        goto done;
    }
    sc_on = true;
    sc_l = (u16)l;
    sc_t = (u16)t;
    sc_r = (u16)r;
    sc_b = (u16)b;

done:
    sCachedScOn = sc_on;
    sCachedScL = sc_l;
    sCachedScT = sc_t;
    sCachedScR = sc_r;
    sCachedScB = sc_b;
    sScissorDirty = false;
    *out_on = sc_on;
    *out_l = sc_l;
    *out_t = sc_t;
    *out_r = sc_r;
    *out_b = sc_b;
}

static inline bool is_psx_fb_tpage(u16 tpage, int min_u)
{
    int tp = (tpage >> 7) & 3;
    int tpage_x = (tpage & 0x0F) << 6;
    int tpage_y = ((tpage >> 4) & 1) << 8;
    return sPoolReady && tp == 2 && tpage_y == 0 &&
           (tpage_x + min_u) < 640 && sDispW == 320 && sDispH <= 240;
}

static inline void fb_screen_to_uv(float sx, float sy, float *out_u, float *out_v)
{
    float span_x = sProjRight - sProjLeft;
    float span_y = sProjBottom - sProjTop;
    float px = (sProjBottom - sy) * (240.0f / span_y);
    float py = (sProjRight  - sx) * (400.0f / span_x);
    *out_u = px * (1.0f / 256.0f);
    *out_v = py * (1.0f / 512.0f);
}

static void record_batch_ex(int start, int nverts, int target_blend, int target_tev, C3D_Tex *target_tex, bool use_scissor)
{
    bool sc_on = false;
    u16 sc_l = 0, sc_t = 0, sc_r = 0, sc_b = 0;
    if (use_scissor) {
        compute_cur_scissor(&sc_on, &sc_l, &sc_t, &sc_r, &sc_b);
    }

    bool state_changed = (sBatchCount == 0) ||
                         (target_blend != sCurBlend) ||
                         (target_tev != sCurTev) ||
                         (target_tev >= 2 && target_tex != sCurTex) ||
                         (sc_on != sCurScOn) ||
                         (sc_on && (sc_l != sCurScL || sc_t != sCurScT || sc_r != sCurScR || sc_b != sCurScB));
    if (state_changed) {
        if (sBatchCount < MAX_DRAW_BATCHES) {
            DrawBatch *b = &sDrawBatches[sBatchCount++];
            b->start = start;
            b->count = nverts;
            b->blend = (u8)target_blend;
            b->tev   = (u8)target_tev;
            b->sc_on = sc_on;
            b->sc_l  = sc_l;
            b->sc_t  = sc_t;
            b->sc_r  = sc_r;
            b->sc_b  = sc_b;
            b->tex   = target_tex;
            sCurBlend = target_blend;
            sCurTev   = target_tev;
            if (target_tev >= 2) sCurTex = target_tex;
            sCurScOn  = sc_on;
            sCurScL   = sc_l;
            sCurScT   = sc_t;
            sCurScR   = sc_r;
            sCurScB   = sc_b;
        }
    } else {
        sDrawBatches[sBatchCount - 1].count += nverts;
    }
    sVtxCount += nverts;
}

static void record_batch(int start, int nverts, int target_blend, int target_tev, C3D_Tex *target_tex)
{
    record_batch_ex(start, nverts, target_blend, target_tev, target_tex, true);
}

/* -------------------------------------------------------------------------
 * Direct VRAM Display Buffer Blit (for MDEC / CPU-rendered framebuffers)
 * ------------------------------------------------------------------------- */
static C3D_Tex sDispSliceTex[2];
static bool sDispSliceTexInit[2] = { false, false };

static inline u32 rgb24_pair_to_5551(const u8 *p)
{
    u32 p0 = (((u32)p[0] >> 3) << 11) | (((u32)p[1] >> 3) << 6) | (((u32)p[2] >> 3) << 1) | 1U;
    u32 p1 = (((u32)p[3] >> 3) << 11) | (((u32)p[4] >> 3) << 6) | (((u32)p[5] >> 3) << 1) | 1U;
    return p0 | (p1 << 16);
}

static void draw_vram_dispbuf_vbo(int buf)
{
    bool is_24bit = (sDispMode & 0x10U) != 0;
    int base_x = (int)sDispBufBaseX[buf];
    int base_y = (int)sDispBufBaseY[buf];
    int vis_limit = (sDispVisH > 0 && sDispVisH <= 240) ? (int)sDispVisH : 240;
    int y0 = (int)sDispDirtyY0[buf];
    int y1 = (int)sDispDirtyY1[buf];
    if (y0 >= y1) {
        y0 = 0;
        y1 = vis_limit;
    }
    if (y0 < 0) y0 = 0;
    if (y1 > vis_limit) y1 = vis_limit;
    if (y0 >= y1) return;

    u32 ty0 = (u32)(y0 >> 3);
    u32 ty1 = (u32)((y1 + 7) >> 3);
    if (ty1 > 30U) ty1 = 30U;

    GfxVtx *vbo = sVboBufs[sVboIdx];
    static const struct { short x; u16 tp_x; u16 w; } slices[2] = {
        { 0, 0, 256 },
        { 256, 256, 64 }
    };
    for (int s = 0; s < 2; s++) {
        u16 w = slices[s].w;
        if (!sDispSliceTexInit[s]) {
            if (!C3D_TexInit(&sDispSliceTex[s], w, 256, GPU_RGBA5551)) continue;
            C3D_TexSetFilter(&sDispSliceTex[s], GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetWrap(&sDispSliceTex[s], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
            sDispSliceTexInit[s] = true;
        }
        u16 *dst = (u16 *)sDispSliceTex[s].data;
        u32 tiles_x = w >> 3;
        for (u32 ty = ty0; ty < ty1; ty++) {
            int row_y = base_y + (int)(ty << 3);
            for (u32 tx = 0; tx < tiles_x; tx++) {
                u32 *tile32 = (u32 *)(dst + ((ty * tiles_x + tx) << 6));
                int px_x = (int)slices[s].tp_x + (int)(tx << 3);
                if (is_24bit) {
                    int byte_x = px_x * 3;
                    for (int ly = 0; ly < 8; ly++) {
                        const u8 *src24 = (const u8 *)&sVram[((size_t)(row_y + ly) << 10) + base_x] + byte_x;
                        int rb = kRowBase32[ly];
                        tile32[rb + 0]  = rgb24_pair_to_5551(src24 + 0);
                        tile32[rb + 2]  = rgb24_pair_to_5551(src24 + 6);
                        tile32[rb + 8]  = rgb24_pair_to_5551(src24 + 12);
                        tile32[rb + 10] = rgb24_pair_to_5551(src24 + 18);
                    }
                } else {
                    int vx = base_x + px_x;
                    for (int ly = 0; ly < 8; ly++) {
                        const u32 *row32 = (const u32 *)&sVram[((size_t)(row_y + ly) << 10) + vx];
                        int rb = kRowBase32[ly];
                        tile32[rb + 0] = psx32_to_5551(row32[0]);
                        tile32[rb + 2] = psx32_to_5551(row32[1]);
                        tile32[rb + 8] = psx32_to_5551(row32[2]);
                        tile32[rb + 10] = psx32_to_5551(row32[3]);
                    }
                }
            }
        }
        GSPGPU_FlushDataCache(sDispSliceTex[s].data, (size_t)w * 256U * 2U);

        if (sVtxCount + 6 > VBO_SCENE_MAX_VERTS) break;
        float fy0 = (float)y0;
        float fy1 = (float)y1;
        float v_top = 1.0f - (fy0 / 256.0f);
        float v_bot = 1.0f - (fy1 / 256.0f);
        float x0 = (float)slices[s].x;
        float x1 = x0 + (float)w;
        int start = sVtxCount;
        GfxVtx *v = vbo + start;
        emit_vbo_vtx(&v[0], x0, fy0, 128, 128, 128, 255, 0.0f, v_top);
        emit_vbo_vtx(&v[1], x1, fy0, 128, 128, 128, 255, 1.0f, v_top);
        emit_vbo_vtx(&v[2], x1, fy1, 128, 128, 128, 255, 1.0f, v_bot);
        emit_vbo_vtx(&v[3], x0, fy0, 128, 128, 128, 255, 0.0f, v_top);
        emit_vbo_vtx(&v[4], x1, fy1, 128, 128, 128, 255, 1.0f, v_bot);
        emit_vbo_vtx(&v[5], x0, fy1, 128, 128, 128, 255, 0.0f, v_bot);
        record_batch_ex(start, 6, 0, 2, &sDispSliceTex[s], false);
    }
}

static void flush_vram_dispbuf_to_vbo(int buf)
{
    if (buf < 0 || buf > 1) return;
    if (sDispEnabled && sDispBufDirty[buf]) {
        sFrameUsedVramBlit = true;
        draw_vram_dispbuf_vbo(buf);
        sDispBufDirty[buf] = false;
        sDispDirtyY0[buf] = 240;
        sDispDirtyY1[buf] = 0;
    }
}

/* -------------------------------------------------------------------------
 * Public PAL GFX API
 * ------------------------------------------------------------------------- */
void pal_gfx_init(void)
{
    ensure_c3d_init();
}

void pal_gfx_begin_frame(void)
{
    pal_apt_check();
    ensure_c3d_init();
    if (sInFrame) return;
    sInFrame = true;
    sFrameCounter++;
    sFrameFbBuf = (sDispX >= 320 || sDispY >= 240) ? 1 : 0;
    sFrameFbBufSet = false;
    sFrameUsedVramBlit = false;

    sVboIdx ^= 1;
    sVtxCount   = 0;
    sBatchCount = 0;
    sCurBlend   = 0;
    sCurTev     = 0;
    sCurTex     = NULL;
    sCurScOn    = false;
}

static void apply_c3d_blend(int mode)
{
    switch (mode) {
        case 1: /* ABR 1: B + F */
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
            break;
        case 2: /* ABR 2: B - F */
            C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
            break;
        case 3: /* ABR 3: B + 0.25*F */
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE);
            break;
        default: /* ABR 0 / opaque: 0.5*B + 0.5*F or SRC_ALPHA */
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
            break;
    }
}

void pal_gfx_end_frame(void)
{
    int disp_buf = (sDispX >= 320 || sDispY >= 240) ? 1 : 0;
    int target_buf = (sInFrame && sFrameFbBufSet) ? sFrameFbBuf
                   : (sDispBufDirty[disp_buf] ? disp_buf
                   : (sDispBufDirty[1 - disp_buf] ? (1 - disp_buf) : disp_buf));
    if (!sInFrame && sDispEnabled && (sDispBufDirty[target_buf] || sDispFlipDirty)) {
        pal_gfx_begin_frame();
        sFrameFbBuf = target_buf;
        sFrameFbBufSet = true;
    }
    if (!sInFrame) return;
    if (!sFrameFbBufSet && sDispBufDirty[target_buf]) {
        sFrameFbBuf = target_buf;
        sFrameFbBufSet = true;
    }
    flush_vram_dispbuf_to_vbo(sFrameFbBuf);
    sInFrame = false;
    if (sBatchCount == 0) {
        if (sDispFlipDirty && sPoolReady) {
            if (!C3D_FrameBegin(C3D_FRAME_NONBLOCK)) {
                return;
            }
            sDispFlipDirty = false;
            GfxVtx *vbo = sVboBufs[sVboIdx];
            float u00, v00, u10, v10, u11, v11, u01, v01;
            fb_screen_to_uv(sProjLeft,  sProjTop,    &u00, &v00);
            fb_screen_to_uv(sProjRight, sProjTop,    &u10, &v10);
            fb_screen_to_uv(sProjRight, sProjBottom, &u11, &v11);
            fb_screen_to_uv(sProjLeft,  sProjBottom, &u01, &v01);
            emit_vbo_vtx_rgba(&vbo[0], sProjLeft,  sProjTop,    0xFFFFFFFFU, u00, v00);
            emit_vbo_vtx_rgba(&vbo[1], sProjRight, sProjTop,    0xFFFFFFFFU, u10, v10);
            emit_vbo_vtx_rgba(&vbo[2], sProjRight, sProjBottom, 0xFFFFFFFFU, u11, v11);
            emit_vbo_vtx_rgba(&vbo[3], sProjLeft,  sProjTop,    0xFFFFFFFFU, u00, v00);
            emit_vbo_vtx_rgba(&vbo[4], sProjRight, sProjBottom, 0xFFFFFFFFU, u11, v11);
            emit_vbo_vtx_rgba(&vbo[5], sProjLeft,  sProjBottom, 0xFFFFFFFFU, u01, v01);
            GSPGPU_FlushDataCache(vbo, 6U * (u32)sizeof(GfxVtx));

            C3D_BindProgram(&sShaderProg);
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, sProjLoc, &sOrthoProj);
            C3D_AttrInfo *attr = C3D_GetAttrInfo();
            AttrInfo_Init(attr);
            AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 2);
            AttrInfo_AddLoader(attr, 1, GPU_UNSIGNED_BYTE, 4);
            AttrInfo_AddLoader(attr, 2, GPU_FLOAT, 2);
            C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
            C3D_CullFace(GPU_CULL_NONE);
            C3D_SetBufInfo(&sVboBufInfo[sVboIdx]);

            C3D_FrameDrawOn(sTopTarget);
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
            C3D_TexBind(0, &sPoolTex[sFbSlot[disp_buf]]);
            C3D_SetTexEnv(0, &sTevPassthrough);
            C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
            C3D_FrameEnd(0);
            pal_fps_update();
        }
        return;
    }
    if (!C3D_FrameBegin(C3D_FRAME_NONBLOCK)) {
        return;
    }
    sDispFlipDirty = false;

    GfxVtx *vbo = sVboBufs[sVboIdx];
    int copy_vtx_start = sVtxCount;
    int flush_verts = sVtxCount;
    if (sPoolReady) {
        float u00, v00, u10, v10, u11, v11, u01, v01;
        fb_screen_to_uv(sProjLeft,  sProjTop,    &u00, &v00);
        fb_screen_to_uv(sProjRight, sProjTop,    &u10, &v10);
        fb_screen_to_uv(sProjRight, sProjBottom, &u11, &v11);
        fb_screen_to_uv(sProjLeft,  sProjBottom, &u01, &v01);
        GfxVtx *cv = vbo + copy_vtx_start;
        emit_vbo_vtx_rgba(&cv[0], sProjLeft,  sProjTop,    0xFFFFFFFFU, u00, v00);
        emit_vbo_vtx_rgba(&cv[1], sProjRight, sProjTop,    0xFFFFFFFFU, u10, v10);
        emit_vbo_vtx_rgba(&cv[2], sProjRight, sProjBottom, 0xFFFFFFFFU, u11, v11);
        emit_vbo_vtx_rgba(&cv[3], sProjLeft,  sProjTop,    0xFFFFFFFFU, u00, v00);
        emit_vbo_vtx_rgba(&cv[4], sProjRight, sProjBottom, 0xFFFFFFFFU, u11, v11);
        emit_vbo_vtx_rgba(&cv[5], sProjLeft,  sProjBottom, 0xFFFFFFFFU, u01, v01);
        flush_verts += 6;
    }
    if (flush_verts > 0) {
        GSPGPU_FlushDataCache(vbo, (u32)flush_verts * (u32)sizeof(GfxVtx));
    }

    C3D_BindProgram(&sShaderProg);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, sProjLoc, &sOrthoProj);

    C3D_AttrInfo *attr = C3D_GetAttrInfo();
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 2);
    AttrInfo_AddLoader(attr, 1, GPU_UNSIGNED_BYTE, 4);
    AttrInfo_AddLoader(attr, 2, GPU_FLOAT, 2);

    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_SetBufInfo(&sVboBufInfo[sVboIdx]);

    if (sPoolReady) {
        int cur_buf = sFrameFbBuf;
        int prev_buf = 1 - cur_buf;
        int active_slot = sFbSlot[cur_buf];
        int prev_slot = sFbSlot[prev_buf];
        int snap_slot = -1;
        bool non_self_dirty = false;
        int mid_snaps = 0;

        C3D_FrameDrawOn(sPoolTarget[active_slot]);
        C3D_SetViewport(0, 0, 240, 400);
        if ((sClearPoolMask & (1U << active_slot)) || sFrameUsedVramBlit) {
            C3D_RenderTargetClear(sPoolTarget[active_slot], C3D_CLEAR_COLOR, 0x000000FFU, 0);
            sClearPoolMask &= (u8)~(1U << active_slot);
        }

        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);

        int sub_blend = 0;
        int sub_tev = 0;
        C3D_Tex *sub_tex = NULL;
        bool sub_sc_on = false;
        u16 sub_sc_l = 0, sub_sc_t = 0, sub_sc_r = 0, sub_sc_b = 0;

        int max_mid_snaps = (sStatPoly > 64) ? 2 : 32;
        for (int bi = 0; bi < sBatchCount; bi++) {
            const DrawBatch *b = &sDrawBatches[bi];
            C3D_Tex *real_tex = b->tex;
            int real_tev = (int)b->tev;

            if (b->tex == FB_TEX_SENTINEL_PREV) {
                real_tex = &sPoolTex[prev_slot];
            } else if (b->tex == FB_TEX_SENTINEL_CUR) {
                if (snap_slot < 0 || (non_self_dirty && mid_snaps < max_mid_snaps)) {
                    int dst_slot = sScratchSlot;
                    C3D_FrameDrawOn(sPoolTarget[dst_slot]);
                    C3D_SetViewport(0, 0, 240, 400);
                    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
                    C3D_TexBind(0, &sPoolTex[active_slot]);
                    C3D_SetTexEnv(0, &sTevPassthrough);
                    C3D_DrawArrays(GPU_TRIANGLES, copy_vtx_start, 6);

                    snap_slot = active_slot;
                    sScratchSlot = active_slot;
                    active_slot = dst_slot;
                    sFbSlot[cur_buf] = active_slot;
                    non_self_dirty = false;
                    mid_snaps++;

                    sub_sc_on = false;
                    sub_blend = -1;
                    sub_tev = -1;
                    sub_tex = NULL;
                }
                real_tex = &sPoolTex[snap_slot];
            }

            if (b->sc_on != sub_sc_on ||
                (b->sc_on && (b->sc_l != sub_sc_l || b->sc_t != sub_sc_t || b->sc_r != sub_sc_r || b->sc_b != sub_sc_b))) {
                sub_sc_on = b->sc_on;
                if (sub_sc_on) {
                    sub_sc_l = b->sc_l; sub_sc_t = b->sc_t; sub_sc_r = b->sc_r; sub_sc_b = b->sc_b;
                    C3D_SetScissor(GPU_SCISSOR_NORMAL, sub_sc_l, sub_sc_t, sub_sc_r, sub_sc_b);
                } else {
                    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                }
            }
            if ((int)b->blend != sub_blend) {
                sub_blend = (int)b->blend;
                apply_c3d_blend(sub_blend);
            }
            if (real_tev >= 2 && real_tex != sub_tex) {
                C3D_TexBind(0, real_tex);
                sub_tex = real_tex;
            }
            if (real_tev != sub_tev) {
                sub_tev = real_tev;
                C3D_SetTexEnv(0, (sub_tev == 3) ? &sTevFbTextured
                               : ((sub_tev == 2) ? &sTevTextured : &sTevColorOnly));
            }
            C3D_DrawArrays(GPU_TRIANGLES, b->start, b->count);
            if (b->tex != FB_TEX_SENTINEL_CUR) {
                non_self_dirty = true;
            }
        }

        if (sFrameUsedVramBlit) {
            sBufHadVramBlit[cur_buf] = true;
        } else if (sStatPoly > 0 || sStatFill > 0) {
            sBufHadVramBlit[cur_buf] = false;
        }

        int present_slot = (sBufHadVramBlit[0] || sBufHadVramBlit[1]) ? sFbSlot[disp_buf] : active_slot;
        C3D_FrameDrawOn(sTopTarget);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        C3D_TexBind(0, &sPoolTex[present_slot]);
        C3D_SetTexEnv(0, &sTevPassthrough);
        C3D_DrawArrays(GPU_TRIANGLES, copy_vtx_start, 6);
    } else {
        C3D_RenderTargetClear(sTopTarget, C3D_CLEAR_COLOR, 0x000000FFU, 0);
        C3D_FrameDrawOn(sTopTarget);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);

        int sub_blend = 0;
        int sub_tev = 0;
        C3D_Tex *sub_tex = NULL;
        bool sub_sc_on = false;
        u16 sub_sc_l = 0, sub_sc_t = 0, sub_sc_r = 0, sub_sc_b = 0;
        for (int bi = 0; bi < sBatchCount; bi++) {
            const DrawBatch *b = &sDrawBatches[bi];
            if (b->sc_on != sub_sc_on ||
                (b->sc_on && (b->sc_l != sub_sc_l || b->sc_t != sub_sc_t || b->sc_r != sub_sc_r || b->sc_b != sub_sc_b))) {
                sub_sc_on = b->sc_on;
                if (sub_sc_on) {
                    sub_sc_l = b->sc_l; sub_sc_t = b->sc_t; sub_sc_r = b->sc_r; sub_sc_b = b->sc_b;
                    C3D_SetScissor(GPU_SCISSOR_NORMAL, sub_sc_l, sub_sc_t, sub_sc_r, sub_sc_b);
                } else {
                    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                }
            }
            if ((int)b->blend != sub_blend) {
                sub_blend = (int)b->blend;
                apply_c3d_blend(sub_blend);
            }
            if (b->tev == 2 && b->tex != sub_tex) {
                C3D_TexBind(0, b->tex);
                sub_tex = b->tex;
            }
            if ((int)b->tev != sub_tev) {
                sub_tev = (int)b->tev;
                C3D_SetTexEnv(0, (sub_tev == 2) ? &sTevTextured : &sTevColorOnly);
            }
            C3D_DrawArrays(GPU_TRIANGLES, b->start, b->count);
        }
    }

    C3D_FrameEnd(0);
    pal_fps_update();
}

void pal_gfx_load_image(u16 x, u16 y, u16 w, u16 h, const u16 *src)
{
    if (!src || w == 0 || h == 0) return;
    int ix = (int)(x & 1023U);
    int iy = (int)(y & 511U);
    int iw = (int)w;
    int ih = (int)h;

    int dirty_y0 = iy;
    int dirty_h  = ih;

    if (ix + iw <= 1024 && iy + ih <= 512) {
        size_t row_bytes = (size_t)iw * sizeof(u16);
        u16 *dst = &sVram[((size_t)iy << 10) + ix];
        int r_first = 0;
        int r_last = ih - 1;
        if ((iw * ih) <= 4096) {
            r_first = -1;
            const u16 *cd = dst;
            const u16 *cs = src;
            for (int j = 0; j < ih; j++) {
                if (memcmp(cd, cs, row_bytes) != 0) {
                    if (r_first < 0) r_first = j;
                    r_last = j;
                }
                cd += 1024;
                cs += iw;
            }
            if (r_first < 0) return;
            dirty_y0 = iy + r_first;
            dirty_h  = r_last - r_first + 1;
        }
        if (iw == 16 && ((((uintptr_t)src | (uintptr_t)dst) & 3U) == 0)) {
            const u32 *s32 = (const u32 *)src + (size_t)r_first * 8U;
            u32 *d32 = (u32 *)dst + (size_t)r_first * 512U;
            for (int j = r_first; j <= r_last; j++) {
                d32[0] = s32[0]; d32[1] = s32[1]; d32[2] = s32[2]; d32[3] = s32[3];
                d32[4] = s32[4]; d32[5] = s32[5]; d32[6] = s32[6]; d32[7] = s32[7];
                d32 += 512;
                s32 += 8;
            }
        } else {
            u16 *cd = dst + (size_t)r_first * 1024U;
            const u16 *cs = src + (size_t)r_first * (size_t)iw;
            for (int j = r_first; j <= r_last; j++) {
                memcpy(cd, cs, row_bytes);
                cd += 1024;
                cs += iw;
            }
        }
    } else {
        for (int j = 0; j < ih; j++) {
            for (int i = 0; i < iw; i++) {
                vram_set(ix + i, iy + j, src[j * iw + i]);
            }
        }
    }
    mark_vram_blocks_nz(ix, dirty_y0, iw, dirty_h);
    invalidate_vram_rect(ix, dirty_y0, iw, dirty_h);
    if (iw >= 16 && ih >= 120) {
        mark_disp_vram_dirty(ix, iy, iw, ih);
    }
    sVramGen++;
}

void pal_gfx_store_image(u16 x, u16 y, u16 w, u16 h, u16 *dst)
{
    if (!dst || w == 0 || h == 0) return;
    int ix = (int)(x & 1023U);
    int iy = (int)(y & 511U);
    int iw = (int)w;
    int ih = (int)h;

    if (ix + iw <= 1024 && iy + ih <= 512) {
        size_t row_bytes = (size_t)iw * sizeof(u16);
        const u16 *src = &sVram[((size_t)iy << 10) + ix];
        for (int j = 0; j < ih; j++) {
            memcpy(dst, src, row_bytes);
            src += 1024;
            dst += iw;
        }
    } else {
        for (int j = 0; j < ih; j++) {
            for (int i = 0; i < iw; i++) {
                dst[j * iw + i] = vram_get(ix + i, iy + j);
            }
        }
    }
}

void pal_gfx_clear_image(u16 x, u16 y, u16 w, u16 h, u8 r, u8 g, u8 b)
{
    if (w == 0 || h == 0) return;
    int ix = (int)(x & 1023U);
    int iy = (int)(y & 511U);
    int iw = (int)w;
    int ih = (int)h;
    u16 c = (u16)(((r >> 3) & 0x1F) | (((g >> 3) & 0x1F) << 5) | (((b >> 3) & 0x1F) << 10));
    bool clear_zero = (r == 0 && g == 0 && b == 0);

    if (ix + iw <= 1024 && iy + ih <= 512) {
        if (c == 0) {
            size_t row_bytes = (size_t)iw * sizeof(u16);
            u16 *dst = &sVram[((size_t)iy << 10) + ix];
            for (int j = 0; j < ih; j++) {
                memset(dst, 0, row_bytes);
                dst += 1024;
            }
        } else {
            u32 c32 = ((u32)c << 16) | (u32)c;
            for (int j = 0; j < ih; j++) {
                u16 *row = &sVram[((size_t)(iy + j) << 10) + ix];
                int i = 0;
                if (((uintptr_t)row & 2U) && i < iw) {
                    row[i++] = c;
                }
                u32 *row32 = (u32 *)(row + i);
                int pairs = (iw - i) >> 1;
                for (int p = 0; p < pairs; p++) {
                    row32[p] = c32;
                }
                i += pairs << 1;
                if (i < iw) {
                    row[i] = c;
                }
            }
        }
        if (clear_zero) {
            int c0 = (ix + 63) >> 6;
            int c1 = (ix + iw) >> 6;
            int r0 = (iy + 7) >> 3;
            int r1 = (iy + ih) >> 3;
            if (c0 < c1 && r0 < r1) {
                u16 clr_mask = (u16)(((1U << c1) - 1U) & ~((1U << c0) - 1U));
                for (int row_blk = r0; row_blk < r1; row_blk++) {
                    sVramBlockNz[row_blk] &= (u16)~clr_mask;
                }
            }
        } else {
            mark_vram_blocks_nz(ix, iy, iw, ih);
        }
    } else {
        for (int j = 0; j < ih; j++) {
            for (int i = 0; i < iw; i++) {
                vram_set(ix + i, iy + j, c);
            }
        }
        if (!clear_zero) {
            mark_vram_blocks_nz(ix, iy, iw, ih);
        }
    }
    invalidate_vram_rect_ex(ix, iy, iw, ih, clear_zero);
    if (clear_zero) {
        if (ix <= 0 && ix + iw >= 320 && iy <= 0 && iy + ih >= 224) {
            sDispBufDirty[0] = false;
            sDispDirtyY0[0] = 240;
            sDispDirtyY1[0] = 0;
        }
        if (((ix <= 320 && ix + iw >= 640 && iy <= 0 && iy + ih >= 224)) ||
            ((sDispY >= 240 || cur_fb_y() >= 240) && ix <= 0 && ix + iw >= 320 && iy <= 240 && iy + ih >= 464)) {
            sDispBufDirty[1] = false;
            sDispDirtyY0[1] = 240;
            sDispDirtyY1[1] = 0;
        }
    }
    sVramGen++;
}

void pal_gfx_move_image(u16 sx, u16 sy, u16 dx, u16 dy, u16 w, u16 h)
{
    if (w == 0 || h == 0) return;
    int isx = (int)(sx & 1023U);
    int isy = (int)(sy & 511U);
    int idx = (int)(dx & 1023U);
    int idy = (int)(dy & 511U);
    int iw = (int)w;
    int ih = (int)h;

    if (isx + iw <= 1024 && isy + ih <= 512 &&
        idx + iw <= 1024 && idy + ih <= 512) {
        size_t row_bytes = (size_t)iw * sizeof(u16);
        if ((iw * ih) <= 1024) {
            bool same = true;
            if (isx != idx || isy != idy) {
                const u16 *cs = &sVram[((size_t)isy << 10) + isx];
                const u16 *cd = &sVram[((size_t)idy << 10) + idx];
                for (int j = 0; j < ih; j++) {
                    if (memcmp(cd, cs, row_bytes) != 0) {
                        same = false;
                        break;
                    }
                    cs += 1024;
                    cd += 1024;
                }
            }
            if (same) return;
        }
        if (idy > isy && idy < isy + ih) {
            for (int j = ih - 1; j >= 0; j--) {
                memmove(&sVram[((size_t)(idy + j) << 10) + idx],
                        &sVram[((size_t)(isy + j) << 10) + isx],
                        row_bytes);
            }
        } else {
            for (int j = 0; j < ih; j++) {
                memmove(&sVram[((size_t)(idy + j) << 10) + idx],
                        &sVram[((size_t)(isy + j) << 10) + isx],
                        row_bytes);
            }
        }
    } else {
        for (int j = 0; j < ih; j++) {
            for (int i = 0; i < iw; i++) {
                vram_set(idx + i, idy + j, vram_get(isx + i, isy + j));
            }
        }
    }
    mark_vram_blocks_nz(idx, idy, iw, ih);
    invalidate_vram_rect(idx, idy, iw, ih);
    if (iw >= 240 && ih >= 120) {
        mark_disp_vram_dirty(idx, idy, iw, ih);
    }
    sVramGen++;
}

static void update_disp_projection(void)
{
    u16 w = 320;
    if (sDispMode & 0x40U) {
        w = 368;
    } else {
        switch (sDispMode & 3U) {
            case 0: w = 256; break;
            case 1: w = 320; break;
            case 2: w = 512; break;
            case 3: w = 640; break;
        }
    }
    u16 h = ((sDispMode & 0x24U) == 0x24U) ? 480 : 240;
    u32 vr_y1 = sVertRange & 0x3FFU;
    u32 vr_y2 = (sVertRange >> 10) & 0x3FFU;
    u32 vr_h  = (vr_y2 > vr_y1) ? (vr_y2 - vr_y1) : 0U;
    u16 vis_h = h;
    if (vr_h >= 200U && vr_h <= 240U) {
        vis_h = (h == 480U) ? (u16)(vr_h * 2U) : (u16)vr_h;
    }
    if (w != sDispW || h != sDispH || vis_h != sDispVisH) {
        sDispW = w;
        sDispH = h;
        sDispVisH = vis_h;
        if (sC3dReady) {
            apply_disp_projection(w, h, vis_h);
        }
    }
}

void pal_gfx_gp0(u32 word)
{
    switch (sGp0State) {
        case GP0_LOAD_XY:
            sGp0X = (u16)(word & 0x3FFU);
            sGp0Y = (u16)((word >> 16) & 0x1FFU);
            sGp0State = GP0_LOAD_WH;
            return;

        case GP0_LOAD_WH: {
            u32 w = ((word & 0xFFFFU) - 1U) & 0x3FFU;
            u32 h = (((word >> 16) & 0xFFFFU) - 1U) & 0x1FFU;
            sGp0W = (u16)(w + 1U);
            sGp0H = (u16)(h + 1U);
            sGp0CurX = 0;
            sGp0CurY = 0;
            sGp0PixelsLeft = (u32)sGp0W * (u32)sGp0H;
            sGp0State = (sGp0PixelsLeft > 0) ? GP0_LOAD_DATA : GP0_IDLE;
            return;
        }

        case GP0_LOAD_DATA: {
            u16 p0 = (u16)(word & 0xFFFFU);
            vram_set((int)sGp0X + (int)sGp0CurX, (int)sGp0Y + (int)sGp0CurY, p0);
            if (++sGp0CurX >= sGp0W) {
                sGp0CurX = 0;
                sGp0CurY++;
            }
            sGp0PixelsLeft--;

            if (sGp0PixelsLeft > 0) {
                u16 p1 = (u16)(word >> 16);
                vram_set((int)sGp0X + (int)sGp0CurX, (int)sGp0Y + (int)sGp0CurY, p1);
                if (++sGp0CurX >= sGp0W) {
                    sGp0CurX = 0;
                    sGp0CurY++;
                }
                sGp0PixelsLeft--;
            }

            if (sGp0PixelsLeft == 0) {
                mark_vram_blocks_nz(sGp0X, sGp0Y, sGp0W, sGp0H);
                invalidate_vram_rect(sGp0X, sGp0Y, sGp0W, sGp0H);
                if (sGp0W >= 16 && sGp0H >= 120) {
                    mark_disp_vram_dirty(sGp0X, sGp0Y, sGp0W, sGp0H);
                }
                sVramGen++;
                sGp0State = GP0_IDLE;
            }
            return;
        }

        case GP0_FILL_XY:
            sGp0X = (u16)(word & 0x3FFU);
            sGp0Y = (u16)((word >> 16) & 0x1FFU);
            sGp0State = GP0_FILL_WH;
            return;

        case GP0_FILL_WH: {
            u16 w = (u16)(((word - 1U) & 0x3FFU) + 1U);
            u16 h = (u16)((((word >> 16) - 1U) & 0x1FFU) + 1U);
            pal_gfx_clear_image(sGp0X, sGp0Y, w, h,
                (u8)(sGp0FillColor & 0xFFU),
                (u8)((sGp0FillColor >> 8) & 0xFFU),
                (u8)((sGp0FillColor >> 16) & 0xFFU));
            sGp0State = GP0_IDLE;
            return;
        }

        case GP0_MOVE_SRC:
            sGp0SrcX = (u16)(word & 0x3FFU);
            sGp0SrcY = (u16)((word >> 16) & 0x1FFU);
            sGp0State = GP0_MOVE_DST;
            return;

        case GP0_MOVE_DST:
            sGp0X = (u16)(word & 0x3FFU);
            sGp0Y = (u16)((word >> 16) & 0x1FFU);
            sGp0State = GP0_MOVE_WH;
            return;

        case GP0_MOVE_WH: {
            u16 w = (u16)(((word - 1U) & 0x3FFU) + 1U);
            u16 h = (u16)((((word >> 16) - 1U) & 0x1FFU) + 1U);
            pal_gfx_move_image(sGp0SrcX, sGp0SrcY, sGp0X, sGp0Y, w, h);
            sGp0State = GP0_IDLE;
            return;
        }

        case GP0_STORE_XY:
            sGp0StoreX = (u16)(word & 0x3FFU);
            sGp0StoreY = (u16)((word >> 16) & 0x1FFU);
            sGp0State = GP0_STORE_WH;
            return;

        case GP0_STORE_WH: {
            u32 w = ((word & 0xFFFFU) - 1U) & 0x3FFU;
            u32 h = (((word >> 16) & 0xFFFFU) - 1U) & 0x1FFU;
            sGp0StoreW = (u16)(w + 1U);
            sGp0StoreH = (u16)(h + 1U);
            sGp0StoreCurX = 0;
            sGp0StoreCurY = 0;
            sGp0StorePixelsLeft = (u32)sGp0StoreW * (u32)sGp0StoreH;
            sGp0State = GP0_IDLE;
            return;
        }

        case GP0_IDLE:
        default:
            break;
    }

    u8 cmd = (u8)(word >> 24);
    switch (cmd) {
        case 0x02:
            sGp0FillColor = word;
            sGp0State = GP0_FILL_XY;
            break;
        case 0x80:
            sGp0State = GP0_MOVE_SRC;
            break;
        case 0xA0:
            sGp0State = GP0_LOAD_XY;
            break;
        case 0xC0:
            sGp0State = GP0_STORE_XY;
            break;
        case 0xE1:
            sDrawTpage = (u16)(word & 0x3FFFU);
            break;
        case 0xE2:
            sTexWin = word & 0xFFFFFU;
            break;
        case 0xE3:
            sDrawAreaX0 = (s16)(word & 0x3FFU);
            sDrawAreaY0 = (s16)((word >> 10) & 0x1FFU);
            sScissorDirty = true;
            break;
        case 0xE4:
            sDrawAreaX1 = (s16)(word & 0x3FFU);
            sDrawAreaY1 = (s16)((word >> 10) & 0x1FFU);
            sScissorDirty = true;
            break;
        case 0xE5:
            sDrawOffX = sign_ext11(word & 0x7FFU);
            sDrawOffY = sign_ext11((word >> 11) & 0x7FFU);
            break;
        case 0xE6:
            sMaskBit = word & 3U;
            break;
        default:
            break;
    }
}

u32 pal_gfx_gp0_read(void)
{
    if (sGp0StorePixelsLeft == 0) {
        return 0;
    }
    u16 p0 = vram_get((int)sGp0StoreX + (int)sGp0StoreCurX, (int)sGp0StoreY + (int)sGp0StoreCurY);
    if (++sGp0StoreCurX >= sGp0StoreW) {
        sGp0StoreCurX = 0;
        sGp0StoreCurY++;
    }
    sGp0StorePixelsLeft--;

    u16 p1 = 0;
    if (sGp0StorePixelsLeft > 0) {
        p1 = vram_get((int)sGp0StoreX + (int)sGp0StoreCurX, (int)sGp0StoreY + (int)sGp0StoreCurY);
        if (++sGp0StoreCurX >= sGp0StoreW) {
            sGp0StoreCurX = 0;
            sGp0StoreCurY++;
        }
        sGp0StorePixelsLeft--;
    }
    return (u32)p0 | ((u32)p1 << 16);
}

void pal_gfx_gp1(u32 word)
{
    u8 cmd = (u8)(word >> 24);
    switch (cmd) {
        case 0x00: /* Reset GPU */
            sDrawTpage   = 0;
            sDrawOffX    = 0;
            sDrawOffY    = 0;
            sDrawAreaX0  = 0;
            sDrawAreaY0  = 0;
            sDrawAreaX1  = 320;
            sDrawAreaY1  = 240;
            sDispX       = 0;
            sDispY       = 0;
            sDispEnabled = true;
            sTexWin      = 0;
            sMaskBit     = 0;
            sDmaDir      = 0;
            sDispMode    = 0;
            sHorizRange  = 0;
            sVertRange   = 0;
            sGp0State    = GP0_IDLE;
            sScissorDirty = true;
            sDispBufDirty[0]   = sDispBufDirty[1]   = false;
            sDispDirtyY0[0]    = sDispDirtyY0[1]    = 240;
            sDispDirtyY1[0]    = sDispDirtyY1[1]    = 0;
            sBufHadVramBlit[0] = sBufHadVramBlit[1] = false;
            sGfxExtraDirty     = false;
            sDispFlipDirty     = false;
            update_disp_projection();
            break;
        case 0x01: /* Reset command buffer */
            sGp0State = GP0_IDLE;
            break;
        case 0x03: /* Display enable */
            sDispEnabled = (word & 1U) == 0;
            break;
        case 0x04: /* DMA direction */
            sDmaDir = word & 3U;
            break;
        case 0x05: { /* Display VRAM start */
            int old_buf = (sDispX >= 320 || sDispY >= 240) ? 1 : 0;
            sDispX = (u16)(word & 0x3FFU);
            sDispY = (u16)((word >> 10) & 0x1FFU);
            int new_buf = (sDispX >= 320 || sDispY >= 240) ? 1 : 0;
            if (new_buf != old_buf &&
                (sBufHadVramBlit[0] || sBufHadVramBlit[1] || sDispBufDirty[0] || sDispBufDirty[1])) {
                sDispFlipDirty = true;
                sGfxExtraDirty = true;
            }
            break;
        }
        case 0x06: /* Horizontal display range */
            sHorizRange = word & 0xFFFFFFU;
            break;
        case 0x07: /* Vertical display range */
            sVertRange = word & 0xFFFFFU;
            update_disp_projection();
            break;
        case 0x08: /* Display mode */
            sDispMode = word & 0xFFU;
            update_disp_projection();
            break;
        default:
            break;
    }
}

/* -------------------------------------------------------------------------
 * PS1 Ordering Table & Primitive Packet Renderer
 * ------------------------------------------------------------------------- */
static inline u32 read_ram32(const u8 *ram, u32 addr)
{
    u32 v;
    memcpy(&v, ram + (addr & 0x001FFFFCU), sizeof(u32));
    return v;
}

static void vram_mirror_rect(int vx, int vy, int rw, int rh, bool is_tex, bool is_raw,
                             u32 w0, u16 tpage, u16 clut, u8 u0, u8 v0)
{
    int x0 = (vx < sDrawAreaX0) ? sDrawAreaX0 : vx;
    int y0 = (vy < sDrawAreaY0) ? sDrawAreaY0 : vy;
    int x1 = (vx + rw - 1 > sDrawAreaX1) ? (sDrawAreaX1 + 1) : (vx + rw);
    int y1 = (vy + rh - 1 > sDrawAreaY1) ? (sDrawAreaY1 + 1) : (vy + rh);
    if (x0 >= x1 || y0 >= y1) return;

    if (!is_tex) {
        u16 col = 0;
        if (w0 & 0xFFFFFFU) {
            u32 r = (w0 >> 3) & 0x1FU;
            u32 g = (w0 >> 11) & 0x1FU;
            u32 b = (w0 >> 19) & 0x1FU;
            col = (u16)(r | (g << 5) | (b << 10) | 0x8000U);
        }
        for (int y = y0; y < y1; y++) {
            u16 *row = &sVram[((size_t)(y & 511) << 10)];
            for (int x = x0; x < x1; x++) {
                row[x & 1023] = col;
            }
        }
    } else {
        int tp = (tpage >> 7) & 3;
        int tpage_x = (tpage & 0x0F) << 6;
        int tpage_y = ((tpage >> 4) & 1) << 8;
        int clut_x = (clut & 0x3F) << 4;
        int clut_y = (clut >> 6) & 0x1FF;
        const u16 *cptr = (tp < 2) ? &sVram[((size_t)clut_y << 10) + clut_x] : NULL;
        u32 mr = w0 & 0xFFU;
        u32 mg = (w0 >> 8) & 0xFFU;
        u32 mb = (w0 >> 16) & 0xFFU;

        for (int y = y0; y < y1; y++) {
            int py = y - vy;
            int sy = (tpage_y + ((v0 + py) & 255)) & 511;
            u16 *drow = &sVram[((size_t)(y & 511) << 10)];
            for (int x = x0; x < x1; x++) {
                int px = x - vx;
                int su = (u0 + px) & 255;
                u16 texel = 0;
                if (tp == 0) {
                    u16 w = sVram[((size_t)sy << 10) + ((tpage_x + (su >> 2)) & 1023)];
                    texel = cptr[(w >> ((su & 3) * 4)) & 0x0F];
                } else if (tp == 1) {
                    u16 w = sVram[((size_t)sy << 10) + ((tpage_x + (su >> 1)) & 1023)];
                    texel = cptr[(su & 1) ? (w >> 8) : (w & 0xFF)];
                } else {
                    texel = sVram[((size_t)sy << 10) + ((tpage_x + su) & 1023)];
                }
                if (texel == 0) continue;
                if (!is_raw) {
                    u32 r = (((texel & 0x1FU) * mr) >> 7); if (r > 31U) r = 31U;
                    u32 g = ((((texel >> 5) & 0x1FU) * mg) >> 7); if (g > 31U) g = 31U;
                    u32 b = ((((texel >> 10) & 0x1FU) * mb) >> 7); if (b > 31U) b = 31U;
                    texel = (u16)(r | (g << 5) | (b << 10) | (texel & 0x8000U));
                }
                drow[x & 1023] = texel;
            }
        }
    }
}

static int render_ot_packet_one(const u32 *pkt, int len)
{
    if (len <= 0) return len;

    u32 w0 = pkt[0];
    u8 cmd = (u8)(w0 >> 24);
    GfxVtx *vbo = sVboBufs[sVboIdx];

    /* NOP / ClearCache / prefix padding */
    if (cmd == 0x00U || cmd == 0x01U) {
        return 1;
    }

    /* Environment / attribute commands (0xE0..0xE6) */
    if (cmd >= 0xE0U && cmd <= 0xE6U) {
        sStatEnv++;
        pal_gfx_gp0(w0);
        return 1;
    }

    /* 0x80: MoveImage (VRAM to VRAM copy, DR_MOVE) */
    if (cmd == 0x80U) {
        if (len < 4) return len;
        u32 src_xy = pkt[1];
        u32 dst_xy = pkt[2];
        u32 wh     = pkt[3];
        u16 sx = (u16)(src_xy & 0x3FFU);
        u16 sy = (u16)((src_xy >> 16) & 0x1FFU);
        u16 dx = (u16)(dst_xy & 0x3FFU);
        u16 dy = (u16)((dst_xy >> 16) & 0x1FFU);
        u16 w  = (u16)(((wh - 1U) & 0x3FFU) + 1U);
        u16 h  = (u16)((((wh >> 16) - 1U) & 0x1FFU) + 1U);
        pal_gfx_move_image(sx, sy, dx, dy, w, h);
        return 4;
    }

    if (!sFrameFbBufSet && (cmd == 0x02U || (cmd >= 0x20U && cmd <= 0x7FU))) {
        sFrameFbBuf = (cur_fb_x() >= 320) ? 1 : 0;
        sFrameFbBufSet = true;
    }

    /* 0x02: Fill Rect (Clear) */
    if (cmd == 0x02U) {
        sStatFill++;
        if (len < 3) return len;
        if (sVtxCount + 6 > VBO_SCENE_MAX_VERTS) {
            sStatVboDrop++;
            return 3;
        }
        u32 xy = pkt[1];
        u32 wh = pkt[2];
        int fx = (int)(xy & 0x3FFU);
        int fy = (int)((xy >> 16) & 0x1FFU);
        int fw = (int)(wh & 0x7FFU);
        int fh = (int)((wh >> 16) & 0x3FFU);
        if (fw <= 0 || fh <= 0) return 3;
        if (fx + fw <= sDrawAreaX0 || fx > sDrawAreaX1 ||
            fy + fh <= sDrawAreaY0 || fy > sDrawAreaY1) {
            return 3;
        }
        int fbx = cur_fb_x();
        int fby = cur_fb_y();
        float x0 = (float)(fx - fbx);
        float y0 = (float)(fy - fby);
        float x1 = x0 + (float)fw;
        float y1 = y0 + (float)fh;
        if (sDispW == 320 && x0 <= 4.0f && x1 >= 316.0f) {
            x0 = fminf(x0, -40.0f);
            x1 = fmaxf(x1, 360.0f);
            if (y0 <= 4.0f) y0 = sProjTop;
            if (y1 >= 222.0f) y1 = sProjBottom;
        }
        u32 rgba = psx_bgr_to_rgba(w0, 255);
        int start = sVtxCount;
        GfxVtx *v = vbo + start;
        emit_vbo_vtx_rgba(&v[0], x0, y0, rgba, 0.0f, 0.0f);
        emit_vbo_vtx_rgba(&v[1], x1, y0, rgba, 0.0f, 0.0f);
        emit_vbo_vtx_rgba(&v[2], x1, y1, rgba, 0.0f, 0.0f);
        emit_vbo_vtx_rgba(&v[3], x0, y0, rgba, 0.0f, 0.0f);
        emit_vbo_vtx_rgba(&v[4], x1, y1, rgba, 0.0f, 0.0f);
        emit_vbo_vtx_rgba(&v[5], x0, y1, rgba, 0.0f, 0.0f);
        record_batch(start, 6, 0, 1, NULL);
        return 3;
    }

    float off_x = (float)(sDrawOffX - cur_fb_x());
    float off_y = (float)(sDrawOffY - cur_fb_y());

    /* 0x20..0x3F: Polygons (tri/quad, flat/gouraud, untex/tex) */
    if (cmd >= 0x20U && cmd <= 0x3FU) {
        sStatPoly++;
        bool is_gouraud = (cmd & 0x10U) != 0;
        bool is_quad    = (cmd & 0x08U) != 0;
        bool is_tex     = (cmd & 0x04U) != 0;
        bool is_semi    = (cmd & 0x02U) != 0;
        bool is_raw     = (cmd & 0x01U) != 0;
        int nverts = is_quad ? 4 : 3;
        int out_verts = is_quad ? 6 : 3;
        if (sVtxCount + out_verts > VBO_SCENE_MAX_VERTS) {
            sStatVboDrop++;
            return len;
        }

        float px[4], py[4];
        u32 rgba[4];
        u8 pu[4] = { 0, 0, 0, 0 }, pv[4] = { 0, 0, 0, 0 };
        u16 clut = 0;
        u16 tpage = sDrawTpage;
        u8 alpha = is_semi ? 128 : 255;

        int idx = 0;
        for (int k = 0; k < nverts; k++) {
            if (idx >= len) return len;
            u32 cw = (k == 0 || is_gouraud) ? pkt[idx++] : w0;
            if (is_tex && is_raw) {
                rgba[k] = pack_rgba(128, 128, 128, alpha);
            } else {
                rgba[k] = psx_bgr_to_rgba(cw, alpha);
            }
            if (idx >= len) return len;
            u32 xy = pkt[idx++];
            px[k] = (float)sign_ext11(xy & 0xFFFFU) + off_x;
            py[k] = (float)sign_ext11(xy >> 16) + off_y;
            if (is_tex) {
                if (idx >= len) return len;
                u32 uv = pkt[idx++];
                pu[k] = (u8)(uv & 0xFFU);
                pv[k] = (u8)((uv >> 8) & 0xFFU);
                if (k == 0) clut = (u16)(uv >> 16);
                else if (k == 1) {
                    tpage = (u16)(uv >> 16);
                    sDrawTpage = tpage;
                }
            }
        }

        /* PS1 GPU discards polygons whose bounding box is >= 1024px wide or >= 512px tall */
        float min_x = px[0], max_x = px[0], min_y = py[0], max_y = py[0];
        for (int k = 1; k < nverts; k++) {
            if (px[k] < min_x) min_x = px[k];
            if (px[k] > max_x) max_x = px[k];
            if (py[k] < min_y) min_y = py[k];
            if (py[k] > max_y) max_y = py[k];
        }
        if ((max_x - min_x) >= 1024.0f || (max_y - min_y) >= 512.0f) {
            return idx;
        }

        if (sFirstPolyInfo[0] == '\0') {
            snprintf(sFirstPolyInfo, sizeof(sFirstPolyInfo),
                     "cmd=0x%02X p0=(%.1f,%.1f) p1=(%.1f,%.1f) p2=(%.1f,%.1f) off=(%.1f,%.1f) area=[%d,%d,%d,%d] tex=%d",
                     cmd, px[0], py[0], px[1], py[1], px[2], py[2], off_x, off_y,
                     sDrawAreaX0, sDrawAreaY0, sDrawAreaX1, sDrawAreaY1, is_tex ? 1 : 0);
        }

        int abr = (tpage >> 5) & 3;
        int blend_mode = is_semi ? abr : 0;
        if (is_semi) {
            u8 semi_a = (abr == 0) ? 128 : ((abr == 3) ? 64 : 255);
            for (int k = 0; k < nverts; k++) {
                rgba[k] = (rgba[k] & 0x00FFFFFFU) | ((u32)semi_a << 24);
            }
        }
        C3D_Tex *tex = NULL;
        int target_tev = 1;
        float fu[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        float fv[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

        if (is_tex) {
            int min_pu = pu[0];
            for (int k = 1; k < nverts; k++) {
                if ((int)pu[k] < min_pu) min_pu = (int)pu[k];
            }
            if (is_psx_fb_tpage(tpage, min_pu)) {
                int tpage_x = (tpage & 0x0F) << 6;
                int tex_buf = (tpage_x >= 320) ? 1 : 0;
                int cur_buf = (cur_fb_x() >= 320) ? 1 : 0;
                int buf_base_x = tex_buf ? 320 : 0;
                tex = (tex_buf == cur_buf) ? FB_TEX_SENTINEL_CUR : FB_TEX_SENTINEL_PREV;
                target_tev = 3;

                float sx[4], sy[4];
                for (int k = 0; k < nverts; k++) {
                    sx[k] = (float)(tpage_x - buf_base_x + (int)pu[k]);
                    sy[k] = (float)pv[k];
                }
                if (is_quad && !is_gouraud && is_semi && tex == FB_TEX_SENTINEL_PREV &&
                    (max_x - min_x) >= 136.0f) {
                    /* Soften cutscene DoF/focus feedback blur (blur.c) so it isn't overly strong on 3DS LCD */
                    u8 soft_a = (abr == 0) ? 72 : ((abr == 3) ? 36 : 255);
                    for (int k = 0; k < nverts; k++) {
                        rgba[k] = (rgba[k] & 0x00FFFFFFU) | ((u32)soft_a << 24);
                    }
                    float dx01 = px[1] - px[0];
                    float du01 = (fabsf(dx01) > 1.0f) ? ((sx[1] - sx[0]) / dx01) : 1.0f;
                    if (min_x <= 12.0f && max_x >= 144.0f && max_x <= 176.0f) {
                        for (int k = 0; k < nverts; k++) {
                            if (px[k] <= 12.0f) {
                                px[k] -= 40.0f;
                                sx[k] -= 40.0f * du01;
                            }
                        }
                    } else if (min_x >= 144.0f && min_x <= 176.0f && max_x >= 308.0f) {
                        for (int k = 0; k < nverts; k++) {
                            if (px[k] >= 308.0f) {
                                px[k] += 40.0f;
                                sx[k] += 40.0f * du01;
                            }
                        }
                    }
                }
                for (int k = 0; k < nverts; k++) {
                    fb_screen_to_uv(sx[k], sy[k], &fu[k], &fv[k]);
                }
            } else {
                u8 req_u0 = 0, req_v0 = 0;
                u16 req_w = 256, req_h = 256;
                u16 eff_tpage = tpage & 0x019FU;
                u16 eff_clut = (((eff_tpage >> 7) & 3) >= 2) ? 0 : clut;
                const OtUvBound *ub = lookup_ot_uv_bound(eff_tpage, eff_clut);
                if (ub) {
                    u8 bu0 = ub->min_u & ~7U;
                    u8 bv0 = ub->min_v & ~7U;
                    u16 bu1 = (u16)(((u32)ub->max_u + 8U) & ~7U);
                    u16 bv1 = (u16)(((u32)ub->max_v + 8U) & ~7U);
                    if (bu1 > 256U) bu1 = 256U;
                    if (bv1 > 256U) bv1 = 256U;
                    bool ok = true;
                    for (int k = 0; k < nverts; k++) {
                        if (pu[k] < bu0 || (u16)pu[k] >= bu1 || pv[k] < bv0 || (u16)pv[k] >= bv1) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok) {
                        req_u0 = bu0;
                        req_v0 = bv0;
                        req_w  = bu1 - bu0;
                        req_h  = bv1 - bv0;
                    }
                }
                u8 tex_u0 = 0, tex_v0 = 0;
                float inv_tw = 1.0f, inv_th = 1.0f;
                tex = get_psx_texture(tpage, clut, req_u0, req_v0, req_w, req_h,
                                      &tex_u0, &tex_v0, &inv_tw, &inv_th);
                if (!tex) {
                    sStatTexDrop++;
                    return idx;
                }
                target_tev = 2;
                for (int k = 0; k < nverts; k++) {
                    fu[k] = (float)((int)pu[k] - (int)tex_u0) * inv_tw;
                    fv[k] = 1.0f - ((float)((int)pv[k] - (int)tex_v0) * inv_th);
                }
            }
        }

        if (!is_tex && is_quad && sDispW == 320 && min_x <= 4.0f && max_x >= 316.0f) {
            for (int k = 0; k < nverts; k++) {
                if (px[k] <= 4.0f) px[k] = fminf(px[k], -40.0f);
                else if (px[k] >= 316.0f) px[k] = fmaxf(px[k], 360.0f);
                if (py[k] <= 4.0f) py[k] = sProjTop;
                else if (py[k] >= 222.0f) py[k] = sProjBottom;
            }
        } else if (!is_tex && is_quad && is_gouraud && is_semi && sDispW == 320 &&
                   rgba[0] == rgba[1] && rgba[2] == rgba[3] &&
                   fabsf(off_x - 160.0f) <= 2.0f && fabsf(off_y - 112.0f) <= 12.0f) {
            /* Expand 4:3 radial vignette wedges (e.g. gas_efct.c) to 5:3 widescreen */
            float dx0 = px[0] - off_x, dy0 = py[0] - off_y;
            float dx1 = px[1] - off_x, dy1 = py[1] - off_y;
            float dx2 = px[2] - off_x, dy2 = py[2] - off_y;
            float dx3 = px[3] - off_x, dy3 = py[3] - off_y;
            float r2_0 = dx0 * dx0 + dy0 * dy0;
            float r2_1 = dx1 * dx1 + dy1 * dy1;
            float r2_2 = dx2 * dx2 + dy2 * dy2;
            float r2_3 = dx3 * dx3 + dy3 * dy3;
            if (r2_2 >= 30000.0f && r2_2 <= 58000.0f &&
                r2_3 >= 30000.0f && r2_3 <= 58000.0f &&
                r2_0 < r2_2 && r2_1 < r2_3 &&
                fabsf(px[2] - px[3]) < 120.0f && fabsf(py[2] - py[3]) < 120.0f) {
                for (int k = 0; k < nverts; k++) {
                    px[k] = off_x + (px[k] - off_x) * 1.30f;
                    py[k] = off_y + (py[k] - off_y) * 1.10f;
                }
            }
        } else if (!is_tex && !is_gouraud && !is_semi && (rgba[0] & 0x00FFFFFFU) == 0U &&
                   sDispW == 320 && off_x == 0.0f && off_y == 0.0f &&
                   min_x >= -8.5f && max_x <= 328.5f) {
            /* Expand 2D pure-black scope mask polygons (e.g. PSG1 sight) to 5:3 edges */
            if (min_x <= 8.5f && max_x > 8.5f) {
                for (int k = 0; k < nverts; k++) {
                    if (px[k] <= 8.5f) px[k] = fminf(px[k], -40.0f);
                }
            }
            if (max_x >= 311.5f && min_x < 311.5f) {
                for (int k = 0; k < nverts; k++) {
                    if (px[k] >= 311.5f) px[k] = fmaxf(px[k], 360.0f);
                }
            }
            if (min_y <= 16.5f && max_y >= 40.0f) {
                for (int k = 0; k < nverts; k++) {
                    if (py[k] <= 16.5f) py[k] = sProjTop;
                }
            }
            if (max_y >= 216.0f && min_y <= 200.0f) {
                for (int k = 0; k < nverts; k++) {
                    if (py[k] >= 216.0f) py[k] = sProjBottom;
                }
            }
        }

        int start = sVtxCount;
        GfxVtx *v = vbo + start;
        emit_vbo_vtx_rgba(&v[0], px[0], py[0], rgba[0], fu[0], fv[0]);
        emit_vbo_vtx_rgba(&v[1], px[1], py[1], rgba[1], fu[1], fv[1]);
        emit_vbo_vtx_rgba(&v[2], px[2], py[2], rgba[2], fu[2], fv[2]);
        if (is_quad) {
            emit_vbo_vtx_rgba(&v[3], px[1], py[1], rgba[1], fu[1], fv[1]);
            emit_vbo_vtx_rgba(&v[4], px[3], py[3], rgba[3], fu[3], fv[3]);
            emit_vbo_vtx_rgba(&v[5], px[2], py[2], rgba[2], fu[2], fv[2]);
        }
        record_batch(start, out_verts, blend_mode, target_tev, tex);
        return idx;
    }

    /* 0x40..0x5F: Lines (2-point or poly-line, flat/gouraud) */
    if (cmd >= 0x40U && cmd <= 0x5FU) {
        sStatLine++;
        bool is_gouraud = (cmd & 0x10U) != 0;
        bool is_poly    = (cmd & 0x08U) != 0;
        bool is_semi    = (cmd & 0x02U) != 0;
        int abr = (sDrawTpage >> 5) & 3;
        u8 alpha = is_semi ? ((abr == 0) ? 128 : ((abr == 3) ? 64 : 255)) : 255;
        int blend_mode = is_semi ? abr : 0;

        if (len < 3) return len;
        u32 prev_rgba = psx_bgr_to_rgba(w0, alpha);
        u32 xy0 = pkt[1];
        float x0 = (float)sign_ext11(xy0 & 0xFFFFU) + off_x;
        float y0 = (float)sign_ext11(xy0 >> 16) + off_y;

        int idx = 2;
        while (idx < len) {
            u32 next_rgba = prev_rgba;
            if (is_gouraud) {
                if ((pkt[idx] & 0xF000F000U) == 0x50005000U) { idx++; break; }
                next_rgba = psx_bgr_to_rgba(pkt[idx++], alpha);
                if (idx >= len) break;
            }
            u32 xy1 = pkt[idx++];
            if (is_poly && (xy1 & 0xF000F000U) == 0x50005000U) break;
            float x1 = (float)sign_ext11(xy1 & 0xFFFFU) + off_x;
            float y1 = (float)sign_ext11(xy1 >> 16) + off_y;

            if (sVtxCount + 6 > VBO_SCENE_MAX_VERTS) break;
            float dx = x1 - x0;
            float dy = y1 - y0;
            float dlen = sqrtf(dx * dx + dy * dy);
            float nx = (dlen > 0.01f) ? (-dy / dlen) * 0.6f : 0.0f;
            float ny = (dlen > 0.01f) ? (dx / dlen) * 0.6f : 0.6f;

            int start = sVtxCount;
            GfxVtx *v = vbo + start;
            emit_vbo_vtx_rgba(&v[0], x0 - nx, y0 - ny, prev_rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[1], x0 + nx, y0 + ny, prev_rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[2], x1 + nx, y1 + ny, next_rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[3], x0 - nx, y0 - ny, prev_rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[4], x1 + nx, y1 + ny, next_rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[5], x1 - nx, y1 - ny, next_rgba, 0.0f, 0.0f);
            record_batch(start, 6, blend_mode, 1, NULL);

            if (!is_poly) break;
            x0 = x1;
            y0 = y1;
            prev_rgba = next_rgba;
        }
        return idx;
    }

    /* 0x60..0x7F: Rectangles / Sprites */
    if (cmd >= 0x60U && cmd <= 0x7FU) {
        sStatRect++;
        if (len < 2 || sVtxCount + 6 > VBO_SCENE_MAX_VERTS) return len;
        int sz_code = (cmd >> 3) & 3;
        bool is_tex  = (cmd & 0x04U) != 0;
        bool is_semi = (cmd & 0x02U) != 0;
        bool is_raw  = (cmd & 0x01U) != 0;
        int abr = (sDrawTpage >> 5) & 3;
        u8 alpha = is_semi ? ((abr == 0) ? 128 : ((abr == 3) ? 64 : 255)) : 255;
        u32 rgba = (is_tex && is_raw) ? pack_rgba(128, 128, 128, alpha) : psx_bgr_to_rgba(w0, alpha);

        int idx = 1;
        u32 xy = pkt[idx++];
        float x0 = (float)sign_ext11(xy & 0xFFFFU) + off_x;
        float y0 = (float)sign_ext11(xy >> 16) + off_y;

        u8 u0 = 0, v0 = 0;
        u16 clut = 0;
        if (is_tex) {
            if (idx >= len) return len;
            u32 uv = pkt[idx++];
            u0 = (u8)(uv & 0xFFU);
            v0 = (u8)((uv >> 8) & 0xFFU);
            clut = (u16)(uv >> 16);
        }

        u16 rw = 0, rh = 0;
        if (sz_code == 0) {
            if (idx >= len) return len;
            u32 wh = pkt[idx++];
            rw = (u16)(wh & 0x3FFU);
            rh = (u16)((wh >> 16) & 0x1FFU);
        } else if (sz_code == 1) {
            rw = 1; rh = 1;
        } else if (sz_code == 2) {
            rw = 8; rh = 8;
        } else {
            rw = 16; rh = 16;
        }

        float x1 = x0 + (float)rw;
        float y1 = y0 + (float)rh;
        int blend_mode = is_semi ? abr : 0;

        if ((sDrawOffX == 0 || sDrawOffX == 320) && sDrawOffY == 0) {
            int vx = sDrawOffX + sign_ext11(xy & 0xFFFFU);
            int vy = sDrawOffY + sign_ext11(xy >> 16);
            if (vy >= 196) {
                vram_mirror_rect(vx, vy, (int)rw, (int)rh, is_tex, is_raw, w0, sDrawTpage, clut, u0, v0);
            }
        }

        if (is_tex) {
            if (is_psx_fb_tpage(sDrawTpage, (int)u0)) {
                int tpage_x = (sDrawTpage & 0x0F) << 6;
                int tex_buf = (tpage_x >= 320) ? 1 : 0;
                int cur_buf = (cur_fb_x() >= 320) ? 1 : 0;
                int buf_base_x = tex_buf ? 320 : 0;
                C3D_Tex *tex = (tex_buf == cur_buf) ? FB_TEX_SENTINEL_CUR : FB_TEX_SENTINEL_PREV;

                float sx0 = (float)(tpage_x - buf_base_x + (int)u0);
                float sx1 = sx0 + (float)rw;
                float sy0 = (float)v0;
                float sy1 = sy0 + (float)rh;
                if (rw == 160U) {
                    if (sx0 == 0.0f && fabsf(x0 - 0.0f) <= 8.0f) {
                        x0 -= 40.0f;
                        sx0 -= 40.0f;
                    } else if (sx0 == 160.0f && fabsf(x0 - 160.0f) <= 8.0f) {
                        x1 += 40.0f;
                        sx1 += 40.0f;
                    }
                }
                float u00, v00, u10, v10, u11, v11, u01, v01;
                fb_screen_to_uv(sx0, sy0, &u00, &v00);
                fb_screen_to_uv(sx1, sy0, &u10, &v10);
                fb_screen_to_uv(sx1, sy1, &u11, &v11);
                fb_screen_to_uv(sx0, sy1, &u01, &v01);

                int start = sVtxCount;
                GfxVtx *v = vbo + start;
                emit_vbo_vtx_rgba(&v[0], x0, y0, rgba, u00, v00);
                emit_vbo_vtx_rgba(&v[1], x1, y0, rgba, u10, v10);
                emit_vbo_vtx_rgba(&v[2], x1, y1, rgba, u11, v11);
                emit_vbo_vtx_rgba(&v[3], x0, y0, rgba, u00, v00);
                emit_vbo_vtx_rgba(&v[4], x1, y1, rgba, u11, v11);
                emit_vbo_vtx_rgba(&v[5], x0, y1, rgba, u01, v01);
                record_batch(start, 6, blend_mode, 3, tex);
            } else {
                u8 tex_u0 = 0, tex_v0 = 0;
                float inv_tw = 1.0f, inv_th = 1.0f;
                C3D_Tex *tex = get_psx_texture(sDrawTpage, clut, u0, v0, rw, rh,
                                               &tex_u0, &tex_v0, &inv_tw, &inv_th);
                if (!tex) return idx;
                float u_left  = (float)((int)u0 - (int)tex_u0) * inv_tw;
                float u_right = (float)((int)u0 + (int)rw - (int)tex_u0) * inv_tw;
                float v_top   = 1.0f - ((float)((int)v0 - (int)tex_v0) * inv_th);
                float v_bot   = 1.0f - ((float)((int)v0 + (int)rh - (int)tex_v0) * inv_th);
                int start = sVtxCount;
                GfxVtx *v = vbo + start;
                emit_vbo_vtx_rgba(&v[0], x0, y0, rgba, u_left,  v_top);
                emit_vbo_vtx_rgba(&v[1], x1, y0, rgba, u_right, v_top);
                emit_vbo_vtx_rgba(&v[2], x1, y1, rgba, u_right, v_bot);
                emit_vbo_vtx_rgba(&v[3], x0, y0, rgba, u_left,  v_top);
                emit_vbo_vtx_rgba(&v[4], x1, y1, rgba, u_right, v_bot);
                emit_vbo_vtx_rgba(&v[5], x0, y1, rgba, u_left,  v_bot);
                record_batch(start, 6, blend_mode, 2, tex);
            }
        } else {
            bool is_scanline = (sDispW == 320 && x0 <= 4.0f && x1 >= 316.0f && (y1 - y0) <= 1.5f);
            if (sDispW == 320 && x0 <= 4.0f && x1 >= 316.0f) {
                x0 = fminf(x0, -40.0f);
                x1 = fmaxf(x1, 360.0f);
                if ((y1 - y0) > 4.0f) {
                    if (y0 <= 10.0f) y0 = sProjTop;
                    if (y1 >= 222.0f) y1 = sProjBottom;
                }
            }
            int start = sVtxCount;
            GfxVtx *v = vbo + start;
            emit_vbo_vtx_rgba(&v[0], x0, y0, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[1], x1, y0, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[2], x1, y1, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[3], x0, y0, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[4], x1, y1, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[5], x0, y1, rgba, 0.0f, 0.0f);
            record_batch(start, 6, blend_mode, 1, NULL);
            if (is_scanline) {
                float extra_ys[4];
                int n_extra = 0;
                if (y0 >= 7.5f && y0 <= 8.5f) {
                    for (float ey = y0 - 2.0f; ey >= sProjTop - 0.5f && n_extra < 4; ey -= 2.0f) {
                        extra_ys[n_extra++] = ey;
                    }
                } else if (y0 >= 229.5f && y0 <= 230.5f) {
                    for (float ey = y0 + 2.0f; ey < sProjBottom - 0.5f && n_extra < 4; ey += 2.0f) {
                        extra_ys[n_extra++] = ey;
                    }
                } else if (y0 >= -0.5f && y0 <= 0.5f && sProjTop < -1.0f) {
                    for (float ey = y0 - 2.0f; ey >= sProjTop - 0.5f && n_extra < 4; ey -= 2.0f) {
                        extra_ys[n_extra++] = ey;
                    }
                } else if (y0 >= 221.5f && y0 <= 222.5f && sProjBottom > 224.0f) {
                    for (float ey = y0 + 2.0f; ey < sProjBottom - 0.5f && n_extra < 4; ey += 2.0f) {
                        extra_ys[n_extra++] = ey;
                    }
                }
                for (int ei = 0; ei < n_extra && sVtxCount + 6 <= VBO_SCENE_MAX_VERTS; ei++) {
                    float ey0 = extra_ys[ei];
                    float ey1 = ey0 + (y1 - y0);
                    int estart = sVtxCount;
                    GfxVtx *ev = vbo + estart;
                    emit_vbo_vtx_rgba(&ev[0], x0, ey0, rgba, 0.0f, 0.0f);
                    emit_vbo_vtx_rgba(&ev[1], x1, ey0, rgba, 0.0f, 0.0f);
                    emit_vbo_vtx_rgba(&ev[2], x1, ey1, rgba, 0.0f, 0.0f);
                    emit_vbo_vtx_rgba(&ev[3], x0, ey0, rgba, 0.0f, 0.0f);
                    emit_vbo_vtx_rgba(&ev[4], x1, ey1, rgba, 0.0f, 0.0f);
                    emit_vbo_vtx_rgba(&ev[5], x0, ey1, rgba, 0.0f, 0.0f);
                    record_batch(estart, 6, blend_mode, 1, NULL);
                }
            }
        }
        return idx;
    }

    return len;
}

static void render_ot_packet(const u32 *pkt, int len)
{
    if (len <= 0) return;
    sStatPkt++;
    int off = 0;
    while (off < len) {
        int consumed = render_ot_packet_one(pkt + off, len - off);
        if (consumed <= 0) break;
        off += consumed;
    }
}

int pal_gfx_has_dirty_dispbuf(void)
{
    int d = sGfxExtraDirty ? 1 : 0;
    sGfxExtraDirty = false;
    if (sDispEnabled && (sDispBufDirty[0] || sDispBufDirty[1] || sDispFlipDirty)) {
        return 1;
    }
    return d;
}

void pal_gfx_dma2_ram_to_gpu(const u32 *words, u32 count)
{
    if (!words || count == 0U) return;
    u8 cmd = (u8)(words[0] >> 24);
    if (sGp0State == GP0_IDLE &&
        ((cmd >= 0x20U && cmd <= 0x7FU) || (cmd >= 0xE1U && cmd <= 0xE6U))) {
        if (!sInFrame) {
            pal_gfx_begin_frame();
        }
        int cur_buf = (cur_fb_x() >= 320 || cur_fb_y() >= 240) ? 1 : 0;
        if (!sFrameFbBufSet && cmd >= 0x20U && cmd <= 0x7FU) {
            sFrameFbBuf = cur_buf;
            sFrameFbBufSet = true;
        }
        if (cmd >= 0x20U && cmd <= 0x7FU) {
            flush_vram_dispbuf_to_vbo(sFrameFbBuf);
        }
        render_ot_packet(words, (int)count);
        sGfxExtraDirty = true;
        return;
    }
    for (u32 i = 0; i < count; i++) {
        pal_gfx_gp0(words[i]);
    }
}

u32 pal_gfx_get_ot_count(void)
{
    return s_ot_draw_count;
}

void pal_gfx_draw_ot(u32 ot_addr, const u8 *guest_ram)
{
    if (!guest_ram) return;

    s_ot_draw_count++;

    sStatPkt = 0;
    sStatPoly = 0;
    sStatLine = 0;
    sStatRect = 0;
    sStatFill = 0;
    sStatEnv = 0;
    sStatTexDrop = 0;
    sStatVboDrop = 0;
    sFirstPolyInfo[0] = '\0';

    if (!sInFrame) {
        pal_gfx_begin_frame();
    }

    prescan_ot_uv_bounds(ot_addr, guest_ram);

    u32 addr = ot_addr & 0x00FFFFFFU;
    u32 pkt_buf[64];
    int safety = 0;

    while (addr != 0x00FFFFFFU && safety < 65536) {
        safety++;
        u32 ram_off = addr & 0x001FFFFCU;
        if (ram_off >= 0x00200000U - 4U) break;

        u32 tag = read_ram32(guest_ram, ram_off);
        u32 next_addr = tag & 0x00FFFFFFU;
        int len = (int)(tag >> 24);

        if (len > 0) {
            if (len > 64) len = 64;
            if (ram_off + 4U + (u32)len * 4U <= 0x00200000U) {
                render_ot_packet((const u32 *)(guest_ram + ram_off + 4U), len);
            } else {
                for (int i = 0; i < len; i++) {
                    pkt_buf[i] = read_ram32(guest_ram, ram_off + 4U + (u32)(i * 4));
                }
                render_ot_packet(pkt_buf, len);
            }
        }

        if (next_addr == addr) break;
        addr = next_addr;
    }

    if (s_ot_draw_count <= 5 || sStatTexDrop > 0 || sStatVboDrop > 0) {
        pal_3ds_log("[OT #%u 0x%08X] pkts=%d (poly=%d line=%d rect=%d fill=%d env=%d) vtx=%d bch=%d texdrop=%d vbodrop=%d\n",
                    s_ot_draw_count, ot_addr, sStatPkt, sStatPoly, sStatLine, sStatRect, sStatFill, sStatEnv,
                    sVtxCount, sBatchCount, sStatTexDrop, sStatVboDrop);
        if (sFirstPolyInfo[0] != '\0') {
            pal_3ds_log("  -> first poly: %s\n", sFirstPolyInfo);
        }
    }
}
