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

void pal_bottom_draw_disc_button(int disc_num)
{
    if (!sBottomConsole.consoleInitialised) {
        consoleInit(GFX_BOTTOM, &sBottomConsole);
    }
    if (disc_num < 1 || disc_num > 3) disc_num = 1;
    int saved_x = sBottomConsole.cursorX;
    int saved_y = sBottomConsole.cursorY;
    const char *bg = (disc_num == 1) ? "\x1b[46;30;1m"
                   : ((disc_num == 2) ? "\x1b[45;37;1m" : "\x1b[42;30;1m");
    printf("\x1b[25;26H%s       " CONSOLE_RESET, bg);
    printf("\x1b[26;26H%s       " CONSOLE_RESET, bg);
    printf("\x1b[27;26H%s  D%d   " CONSOLE_RESET, bg, disc_num);
    printf("\x1b[28;26H%s       " CONSOLE_RESET, bg);
    printf("\x1b[29;26H%s       " CONSOLE_RESET, bg);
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
    }
    pal_bottom_draw_port_button(pal_pad_get_active_port());
    pal_bottom_draw_disc_button(ps1_cd_get_disc());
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
    const char *color = (fps >= 23.0) ? CONSOLE_GREEN
                      : ((fps > 10.0) ? CONSOLE_YELLOW : CONSOLE_RED);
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

static int pal_select_boot_disc(void)
{
    static const char *const kLabels[3] = {
        "Disc 1 (Main Game Pt 1)",
        "Disc 2 (Main Game Pt 2)",
        "Disc 3 (VR / Integral) "
    };
    bool avail[3] = { false, false, false };
    int avail_count = 0;
    int first_avail = 1;
    for (int i = 0; i < 3; i++) {
        char path[64];
        snprintf(path, sizeof(path), "sdmc:/mgs1/disc%d.bin", i + 1);
        FILE *f = fopen(path, "rb");
        if (f) {
            fclose(f);
            avail[i] = true;
            if (avail_count == 0) first_avail = i + 1;
            avail_count++;
        }
    }

    int sel = first_avail;
    int auto_frames = (avail_count > 1) ? 300 : 120; /* 5s if multi-disc, 2s if single-disc */
    bool timer_active = true;

    consoleClear();
    /* Wait for A/Start held from Homebrew Launcher to be released before reading input */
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

        if (down & (KEY_A | KEY_START)) {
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
            int row = touch.py / 8;
            if (row >= 5 && row <= 7) {
                int picked = row - 4;
                if (avail[picked - 1] || avail_count == 0) {
                    if (sel == picked && !timer_active) {
                        break;
                    }
                    sel = picked;
                    timer_active = false;
                }
            } else if (row >= 10 && row <= 13) {
                break;
            }
        }

        if (timer_active && --auto_frames <= 0) {
            break;
        }

        printf("\x1b[1;1H" CONSOLE_CYAN "Metal Gear Solid - New 3DS Port" CONSOLE_RESET);
        printf("\x1b[3;1HSelect Disc (sdmc:/mgs1/discN.bin):");
        for (int i = 0; i < 3; i++) {
            int d = i + 1;
            const char *mark = (sel == d) ? ">" : " ";
            const char *col = (sel == d) ? CONSOLE_GREEN : (avail[i] ? CONSOLE_WHITE : "\x1b[30;1m");
            const char *st = avail[i] ? "[OK]     " : "[Missing]";
            printf("\x1b[%d;1H%s%s [%d] %s %s" CONSOLE_RESET, 6 + i, col, mark, d, kLabels[i], st);
        }
        printf("\x1b[10;1HD-Pad / Touch: Select   A/Start: Boot");
        if (timer_active) {
            int secs = (auto_frames + 59) / 60;
            printf("\x1b[12;1H" CONSOLE_YELLOW "Auto-booting Disc %d in %ds...          " CONSOLE_RESET, sel, secs);
        } else {
            printf("\x1b[12;1H" CONSOLE_GREEN "Ready: Disc %d (Press A/Start to boot) " CONSOLE_RESET, sel);
        }
        fflush(stdout);
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }

    consoleClear();
    return sel;
}

int __wrap_main(int argc, char **argv)
{
    gfxInitDefault();
    osSetSpeedupEnable(true);
    APT_SetAppCpuTimeLimit(30);
    consoleInit(GFX_BOTTOM, &sBottomConsole);
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    ndspInit();
    romfsInit();

    int boot_disc = pal_select_boot_disc();
    ps1_cd_set_boot_disc(boot_disc);

    printf("Metal Gear Solid - New 3DS Port\n");
    printf("CPU speedup enabled (804 MHz)\n");
    printf("Booting Disc %d...\n", boot_disc);
    pal_bottom_draw_port_button(pal_pad_get_active_port());
    pal_bottom_draw_disc_button(boot_disc);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();

    int ret = __real_main(argc, argv);

    pal_cleanup();
    return ret;
}
