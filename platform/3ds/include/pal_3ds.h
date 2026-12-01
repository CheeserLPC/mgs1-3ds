#ifndef PAL_3DS_H
#define PAL_3DS_H

#ifdef __3DS__
#include <3ds/types.h>
#else
#include <stdint.h>
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
#endif

#ifdef __cplusplus
extern "C" {
#endif

void pal_3ds_log(const char *fmt, ...);

/* Graphics */
void pal_gfx_init(void);
void pal_gfx_begin_frame(void);
void pal_gfx_end_frame(void);
void pal_gfx_load_image(u16 x, u16 y, u16 w, u16 h, const u16 *src);
void pal_gfx_store_image(u16 x, u16 y, u16 w, u16 h, u16 *dst);
void pal_gfx_clear_image(u16 x, u16 y, u16 w, u16 h, u8 r, u8 g, u8 b);
void pal_gfx_move_image(u16 sx, u16 sy, u16 dx, u16 dy, u16 w, u16 h);
void pal_gfx_draw_ot(u32 ot_addr, const u8 *guest_ram);
u32  pal_gfx_get_ot_count(void);
void pal_gfx_gp0(u32 word);
u32  pal_gfx_gp0_read(void);
void pal_gfx_gp1(u32 word);
void pal_gfx_dma2_ram_to_gpu(const u32 *words, u32 count);
int  pal_gfx_has_dirty_dispbuf(void);

/* Input & VSync */
u16  pal_pad_read(int port);
void pal_pad_read_analog(int port, u8 *lx, u8 *ly, u8 *rx, u8 *ry);
int  pal_pad_get_active_port(void);
void pal_bottom_draw_port_button(int port);
void pal_vsync_wait(void);
void pal_apt_check(void);

/* Audio (24-voice ADPCM SPU + CD-XA streaming via ndsp) */
void pal_audio_init(void);
void pal_audio_pump(void);
int  pal_audio_consume_spu_irq(void);
void pal_audio_spu_write_reg(u32 addr, u16 val);
u16  pal_audio_spu_read_reg(u32 addr);
void pal_audio_spu_dma_write(const u8 *src, u32 bytes);
void pal_audio_spu_dma_read(u8 *dst, u32 bytes);
void pal_audio_xa_start(int start_lba);
void pal_audio_xa_stop(void);
void pal_audio_xa_feed_sector(const u8 *raw2352, int lba);
int  pal_audio_xa_need_sectors(void);
int  pal_audio_xa_get_lba(int fallback_lba);

/* MDEC (PS1 hardware macroblock decoder) */
void pal_mdec_reset(void);
void pal_mdec_write_cmd(u32 word);
void pal_mdec_write_ctrl(u32 word);
u32  pal_mdec_read_data(void);
u32  pal_mdec_read_status(void);
void pal_mdec_dma_in(const u32 *src, u32 words);
void pal_mdec_dma_out(u32 *dst, u32 words);
int  pal_mdec_has_output(void);

/* Memory Card (128 KB .mcr on SDMC) */
int  pal_memcard_is_present(int port);
int  pal_memcard_read_sector(int port, u32 sector, u8 *buf);
int  pal_memcard_write_sector(int port, u32 sector, const u8 *buf);
int  pal_memcard_flush(int port);

/* CD Disc Switching & Bottom-Screen Tactical UI */
int  pal_disc_selector_run(void);
void pal_bottom_ui_tick(void);
void pal_bottom_ui_on_frame(double fps, int show_fps, int fps_valid);
void pal_bottom_ui_set_fps_visible(int show_fps);
void pal_bottom_ui_shutdown(void);
void ps1_cd_set_boot_disc(int disc_num);
void ps1_cd_set_disc(int disc_num);
int  ps1_cd_get_disc(void);

#ifdef __cplusplus
}
#endif

#endif /* PAL_3DS_H */
