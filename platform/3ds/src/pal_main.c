#include <3ds.h>
#include <citro3d.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pal_3ds.h"

extern int __real_main(int argc, char **argv);

static bool sShowFps = false;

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

void pal_fps_toggle(void)
{
    sShowFps = !sShowFps;
    pal_bottom_ui_set_fps_visible(sShowFps ? 1 : 0);
}

void pal_fps_update(void)
{
    static u64 sLastTick = 0;
    static u32 sFrames = 0;
    u64 now = svcGetSystemTick();
    if (sLastTick == 0) {
        sLastTick = now;
        pal_bottom_ui_on_frame(0.0, sShowFps ? 1 : 0, 0);
        return;
    }
    sFrames++;
    u64 dt = now - sLastTick;
    if (dt < ((u64)SYSCLOCK_ARM11 / 4ULL)) {
        pal_bottom_ui_on_frame(0.0, sShowFps ? 1 : 0, 0);
        return;
    }
    double fps = (double)sFrames * (double)SYSCLOCK_ARM11 / (double)dt;
    pal_bottom_ui_on_frame(fps, sShowFps ? 1 : 0, 1);
    sFrames = 0;
    sLastTick = now;
}

static void pal_cleanup(void)
{
    pal_bottom_ui_shutdown();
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
    pal_bottom_ui_tick();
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
    osSetSpeedupEnable(true);
    APT_SetAppCpuTimeLimit(30);
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    ndspInit();
    romfsInit();

    int boot_disc = pal_disc_selector_run();
    ps1_cd_set_boot_disc(boot_disc);

    int ret = __real_main(argc, argv);

    pal_cleanup();
    return ret;
}
