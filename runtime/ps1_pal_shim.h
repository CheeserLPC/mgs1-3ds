#ifndef PS1_PAL_SHIM_H
#define PS1_PAL_SHIM_H

#include "ps1_cpu.h"

#if defined(__has_include)
#if __has_include("pal_3ds.h")
#include "pal_3ds.h"
#define PS1_HAVE_PAL_3DS 1
#endif
#endif

#ifndef PS1_HAVE_PAL_3DS

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Fallback declarations matching platform/3ds/include/pal_3ds.h.
 * Weak default stubs are provided in ps1_mmio.c so runtime C files can
 * compile standalone before the platform layer is linked.
 */
void pal_3ds_log(const char *fmt, ...);

void pal_gfx_init(void);
void pal_gfx_begin_frame(void);
void pal_gfx_end_frame(void);
void pal_gfx_load_image(u16 x, u16 y, u16 w, u16 h, const u16 *src);
void pal_gfx_store_image(u16 x, u16 y, u16 w, u16 h, u16 *dst);
void pal_gfx_clear_image(u16 x, u16 y, u16 w, u16 h, u8 r, u8 g, u8 b);
void pal_gfx_move_image(u16 sx, u16 sy, u16 dx, u16 dy, u16 w, u16 h);
void pal_gfx_draw_ot(u32 ot_addr, const u8 *guest_ram);
void pal_gfx_gp0(u32 word);
void pal_gfx_gp1(u32 word);
void pal_gfx_dma2_ram_to_gpu(const u32 *words, u32 count);
int  pal_gfx_has_dirty_dispbuf(void);
int  pal_mdec_has_output(void);

u16  pal_pad_read(int port);
int  pal_pad_get_active_port(void);
void pal_bottom_draw_disc_button(int disc_num);
void pal_vsync_wait(void);

#ifdef __cplusplus
}
#endif

#endif /* PS1_HAVE_PAL_3DS */

#endif /* PS1_PAL_SHIM_H */
