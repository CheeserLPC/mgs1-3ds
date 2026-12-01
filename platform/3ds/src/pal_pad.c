#include <3ds.h>
#include <string.h>
#include "pal_3ds.h"

/* PS1 digital pad button bit positions (active-low, MGS1 libgv.h format) */
#define PSX_PAD_L2     (1U << 0)
#define PSX_PAD_R2     (1U << 1)
#define PSX_PAD_L1     (1U << 2)
#define PSX_PAD_R1     (1U << 3)
#define PSX_PAD_TRI    (1U << 4)
#define PSX_PAD_CIR    (1U << 5)
#define PSX_PAD_CRS    (1U << 6)
#define PSX_PAD_SQR    (1U << 7)
#define PSX_PAD_SELECT (1U << 8)
#define PSX_PAD_L3     (1U << 9)
#define PSX_PAD_R3     (1U << 10)
#define PSX_PAD_START  (1U << 11)
#define PSX_PAD_UP     (1U << 12)
#define PSX_PAD_RIGHT  (1U << 13)
#define PSX_PAD_DOWN   (1U << 14)
#define PSX_PAD_LEFT   (1U << 15)

extern void pal_fps_toggle(void);

static int sActivePort = 0; /* 0 = P1, 1 = P2 */

int pal_pad_get_active_port(void)
{
    return sActivePort;
}

static void pad_poll_ui_toggles(u32 held)
{
    /* L+R toggles FPS display */
    {
        static bool sPrevLR = false;
        bool cur_lr = ((held & (KEY_L | KEY_R)) == (KEY_L | KEY_R));
        if (cur_lr && !sPrevLR) {
            pal_fps_toggle();
        }
        sPrevLR = cur_lr;
    }

    /* Bottom-right touch buttons: P1/P2 port (x >= 264) & Disc 1/2/3 swap (x in 200..263) */
    {
        static bool sPrevTouch = false;
        bool cur_touch = (held & KEY_TOUCH) != 0;
        if (cur_touch && !sPrevTouch) {
            touchPosition touch;
            hidTouchRead(&touch);
            if (touch.py >= 192) {
                if (touch.px >= 264) {
                    sActivePort ^= 1;
                    pal_bottom_draw_port_button(sActivePort);
                } else if (touch.px >= 200) {
                    ps1_cd_cycle_disc();
                }
            }
        }
        sPrevTouch = cur_touch;
    }
}

u16 pal_pad_read(int port)
{
    hidScanInput();
    u32 held = hidKeysHeld();
    pad_poll_ui_toggles(held);

    if (port != sActivePort) {
        return 0xFFFFU;
    }

    /* PS1 pad buttons are active-low (0 = pressed, 1 = released) */
    u16 mask = 0xFFFFU;

    if (held & KEY_DUP)     mask &= (u16)~PSX_PAD_UP;
    if (held & KEY_DDOWN)   mask &= (u16)~PSX_PAD_DOWN;
    if (held & KEY_DLEFT)   mask &= (u16)~PSX_PAD_LEFT;
    if (held & KEY_DRIGHT)  mask &= (u16)~PSX_PAD_RIGHT;

    if (held & KEY_A)       mask &= (u16)~PSX_PAD_CIR;
    if (held & KEY_B)       mask &= (u16)~PSX_PAD_CRS;
    if (held & KEY_X)       mask &= (u16)~PSX_PAD_TRI;
    if (held & KEY_Y)       mask &= (u16)~PSX_PAD_SQR;

    if (held & KEY_L)       mask &= (u16)~PSX_PAD_L1;
    if (held & KEY_R)       mask &= (u16)~PSX_PAD_R1;
    if (held & KEY_ZL)      mask &= (u16)~PSX_PAD_L2;
    if (held & KEY_ZR)      mask &= (u16)~PSX_PAD_R2;

    if (held & KEY_START)   mask &= (u16)~PSX_PAD_START;
    if (held & KEY_SELECT)  mask &= (u16)~PSX_PAD_SELECT;

    return mask;
}

static u8 scale_axis(s16 val, bool invert)
{
    if (val > -8 && val < 8) return 128;
    int scaled = (int)val * 127 / 156;
    if (invert) scaled = -scaled;
    int out = 128 + scaled;
    if (out < 0) out = 0;
    if (out > 255) out = 255;
    return (u8)out;
}

void pal_pad_read_analog(int port, u8 *lx, u8 *ly, u8 *rx, u8 *ry)
{
    if (port != sActivePort) {
        if (lx) *lx = 128;
        if (ly) *ly = 128;
        if (rx) *rx = 128;
        if (ry) *ry = 128;
        return;
    }

    circlePosition cpad, cstick;
    hidCircleRead(&cpad);
    hidCstickRead(&cstick);

    if (lx) *lx = scale_axis(cpad.dx, false);
    if (ly) *ly = scale_axis(cpad.dy, true);
    if (rx) *rx = scale_axis(cstick.dx, false);
    if (ry) *ry = scale_axis(cstick.dy, true);
}
