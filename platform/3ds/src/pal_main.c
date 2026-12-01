#include <3ds.h>
#include <citro3d.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pal_3ds.h"

extern int __real_main(int argc, char **argv);

static PrintConsole sBottomConsole;
static bool sShowFps = true;

void pal_3ds_log(const char *fmt, ...)
{
    if (!fmt) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    svcOutputDebugString(buf, (s32)n);
}

void pal_bottom_draw_port_button(int port)
{
    if (!sBottomConsole.consoleInitialised) {
        consoleInit(GFX_BOTTOM, &sBottomConsole);
    }
    int saved_x = sBottomConsole.cursorX;
    int saved_y = sBottomConsole.cursorY;
    const char *bg = (port == 0) ? "\x1b[44;37;1m" : "\x1b[41;37;1m";
    const char *lbl = (port == 0) ? "P1" : "P2";
    printf("\x1b[25;34H%s      " CONSOLE_RESET, bg);
    printf("\x1b[26;34H%s      " CONSOLE_RESET, bg);
    printf("\x1b[27;34H%s  %s  " CONSOLE_RESET, bg, lbl);
    printf("\x1b[28;34H%s      " CONSOLE_RESET, bg);
    printf("\x1b[29;34H%s      " CONSOLE_RESET, bg);
    fflush(stdout);
    sBottomConsole.cursorX = saved_x;
    sBottomConsole.cursorY = saved_y;
}

void pal_fps_toggle(void)
{
    sShowFps = !sShowFps;
    if (sShowFps) {
        if (!sBottomConsole.consoleInitialised) {
            consoleInit(GFX_BOTTOM, &sBottomConsole);
        }
    } else if (sBottomConsole.consoleInitialised) {
        consoleClear();
        pal_bottom_draw_port_button(pal_pad_get_active_port());
    }
}

void pal_fps_update(void)
{
    static u64 sLastTick = 0;
    static u32 sFrames = 0;
    if (!sShowFps || !sBottomConsole.consoleInitialised) {
        sLastTick = 0;
        sFrames = 0;
        return;
    }
    u64 now = svcGetSystemTick();
    if (sLastTick == 0) {
        sLastTick = now;
        return;
    }
    sFrames++;
    u64 dt = now - sLastTick;
    if (dt < ((u64)SYSCLOCK_ARM11 / 4ULL)) {
        return;
    }
    double fps = (double)sFrames * (double)SYSCLOCK_ARM11 / (double)dt;
    const char *color = (fps >= 50.0) ? CONSOLE_GREEN
                      : ((fps >= 30.0) ? CONSOLE_YELLOW : CONSOLE_RED);
    int saved_x = sBottomConsole.cursorX;
    int saved_y = sBottomConsole.cursorY;
    printf("\x1b[1;31H%s%5.1f FPS" CONSOLE_RESET, color, fps);
    fflush(stdout);
    sBottomConsole.cursorX = saved_x;
    sBottomConsole.cursorY = saved_y;
    sFrames = 0;
    sLastTick = now;
}

static void pal_cleanup(void)
{
    romfsExit();
    ndspExit();
    C3D_Fini();
    gfxExit();
}

void pal_apt_check(void)
{
    if (!aptMainLoop()) {
        pal_cleanup();
        exit(0);
    }
}

void pal_vsync_wait(void)
{
    pal_apt_check();
    static u64 sNextVblTick = 0;
    const u64 kVblPeriod = (u64)SYSCLOCK_ARM11 / 60ULL;
    u64 now = svcGetSystemTick();
    if (sNextVblTick == 0) {
        gspWaitForVBlank();
        sNextVblTick = svcGetSystemTick() + kVblPeriod;
        return;
    }
    while (now < sNextVblTick) {
        u64 rem = sNextVblTick - now;
        if (rem > (kVblPeriod / 4ULL)) {
            gspWaitForVBlank();
        } else {
            svcSleepThread((s64)(rem * 1000000000ULL / (u64)SYSCLOCK_ARM11));
        }
        now = svcGetSystemTick();
    }
    sNextVblTick += kVblPeriod;
    if (now > sNextVblTick + kVblPeriod) {
        sNextVblTick = now;
    }
}

int __wrap_main(int argc, char **argv)
{
    gfxInitDefault();
    pal_bottom_draw_port_button(pal_pad_get_active_port());
    osSetSpeedupEnable(true);
    APT_SetAppCpuTimeLimit(30);
    consoleInit(GFX_BOTTOM, &sBottomConsole);
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    ndspInit();
    romfsInit();

    printf("Metal Gear Solid - New 3DS Port\n");
    printf("CPU speedup enabled (804 MHz)\n");
    printf("Entering runtime main()...\n");
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();

    int ret = __real_main(argc, argv);

    pal_cleanup();
    return ret;
}
