/* Hearth – Pocket Desk Companion (Campfire Mode) */
#include <pspkernel.h>
#include <pspctrl.h>
#include <psprtc.h>
#include <psppower.h>
#include <psputility.h>
#include <math.h>
#include <stdio.h>
#include "campfire.h"
#include "config.h"
#include "gfx.h"
#include "art.h"
#include "music.h"
#include "sound.h"
#include "system.h"
#include "testrun.h"

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float smooth(float t) { t = clampf(t, 0, 1); return t * t * (3 - 2 * t); }

static int local_time(ScePspDateTime *now)
{
    if (sceRtcGetCurrentClockLocalTime(now) >= 0)
        return 1;
    int tz = 0, dst = 0;
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_TIMEZONE, &tz);
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_DAYLIGHTSAVINGS, &dst);
    if (sceRtcGetCurrentClock(now, tz + (dst ? 60 : 0)) >= 0)
        return 1;
    u64 tick;
    return sceRtcGetCurrentTick(&tick) >= 0 && sceRtcSetTick(now, &tick) >= 0;
}

static int day_of_week(int y, int m, int d)
{
    /* Sakamoto's algorithm: 0 = Sun .. 6 = Sat */
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 1 || m > 12)
        return 0;
    if (m < 3)
        y--;
    int wd = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
    return wd < 0 ? wd + 7 : wd;
}

static void draw_frame(float t, float alpha, int dim_lv)
{
    static const u8 dim_alpha[4] = { 48, 96, 146, 198 };
    static const char *const wdays[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const months[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    gfx_begin(RGBA(6, 9, 12, 255));
    Texture *wall = art_campfire_wallpaper();
    if (wall) {
        /* very slow breathing zoom (1.00 .. 1.04) */
        float z = 1.02f + 0.02f * sinf(t * 0.22f);
        float w = SCREEN_W * z, h = SCREEN_H * z;
        gfx_tex(wall, (SCREEN_W - w) / 2, (SCREEN_H - h) / 2, w, h, RGBA(255, 255, 255, 255));
    } else {
        gfx_gradient_v(0, 0, SCREEN_W, SCREEN_H, RGBA(18, 28, 36, 255), RGBA(6, 9, 12, 255));
    }

    /* soft dark scrim for desk legibility */
    gfx_rect(0, 0, SCREEN_W, SCREEN_H, RGBA(6, 8, 12, dim_alpha[dim_lv & 3]));
    gfx_gradient_v(0, 0, SCREEN_W, 56, RGBA(6, 8, 12, 110), RGBA(6, 8, 12, 0));
    gfx_gradient_v(0, 178, SCREEN_W, SCREEN_H - 178, RGBA(6, 8, 12, 0), RGBA(6, 8, 12, 165));

    /* subtle pulsing warm ember glow behind the clock */
    float pulse = 0.75f + 0.25f * sinf(t * 1.15f);
    gfx_blend_add(1);
    gfx_glow(SCREEN_W / 2 - 120, 78, 240, 62, 34, RGBA(255, 138, 56, (int)(26 * pulse)));
    gfx_blend_add(0);

    /* clock & date */
    ScePspDateTime now;
    if (local_time(&now)) {
        char hm[16], date[40];
        snprintf(hm, sizeof(hm), "%02d:%02d", now.hour, now.minute);
        int wd = day_of_week(now.year, now.month, now.day);
        const char *mon = (now.month >= 1 && now.month <= 12) ? months[now.month - 1] : "";
        snprintf(date, sizeof(date), "%s, %s %d", wdays[wd], mon, now.day);
        text_draw(SCREEN_W / 2, 130, 2.35f, 1, RGBA(250, 242, 228, 246), ALIGN_CENTER, hm);
        text_draw(SCREEN_W / 2, 158, 0.72f, 0, RGBA(228, 214, 196, 215), ALIGN_CENTER, date);
    }

    /* battery % top-right */
    int pct = scePowerGetBatteryLifePercent();
    if (pct >= 0 && pct <= 100) {
        int chg = scePowerIsBatteryCharging() > 0;
        char bat[32];
        if (chg)
            snprintf(bat, sizeof(bat), "%d%% Charging", pct);
        else
            snprintf(bat, sizeof(bat), "%d%%", pct);
        text_draw(SCREEN_W - 22, 26, 0.54f, 0, RGBA(238, 228, 214, 195), ALIGN_RIGHT, bat);
    }

    /* current music track above bottom hint */
    int mstate = music_state();
    int mcur = music_current();
    if (mcur >= 0 && mstate != MUSIC_STOPPED) {
        const Track *tr = music_track(mcur);
        if (tr && tr->title[0]) {
            char line[128], fit[128];
            const char *prefix = mstate == MUSIC_PAUSED ? "Paused  ·  " : "";
            if (tr->artist[0])
                snprintf(line, sizeof(line), "%s%s — %s", prefix, tr->title, tr->artist);
            else
                snprintf(line, sizeof(line), "%s%s", prefix, tr->title);
            text_ellipsis(fit, sizeof(fit), line, 0.54f, SCREEN_W - 60);
            text_draw(SCREEN_W / 2, 232, 0.54f, 0, RGBA(242, 226, 204, 215), ALIGN_CENTER, fit);
        }
    }

    /* subtle bottom control hint */
    text_draw(SCREEN_W / 2, 255, 0.48f, 0, RGBA(224, 216, 204, 150), ALIGN_CENTER,
              "X Music   L/R Skip   Up/Down Dim   O Exit");

    if (alpha < 1)
        gfx_rect(0, 0, SCREEN_W, SCREEN_H, RGBA(0, 0, 0, (int)(255 * (1 - alpha))));
    gfx_end();
}

void campfire_run(volatile int *running)
{
    art_campfire_wallpaper(); /* decode once before animation starts */
    u64 start = sceKernelGetSystemTimeWide();
    int dim_lv = 2; /* default: cozy */
    int last_tick = -1;
    int started_on_power = (scePowerIsPowerOnline() > 0 || scePowerIsBatteryCharging() > 0);
    float leave_at = -1;
    u32 old = ~0u; /* ignore button that opened Campfire */

    while (*running) {
        if (sys_power_sleeping() || sys_power_resumed()) {
            sys_wait_resume(running);
            old = ~0u;
            continue;
        }
        float t = (sceKernelGetSystemTimeWide() - start) / 1000000.0f;
        if ((int)t != last_tick) {
            last_tick = (int)t;
            int on_power = (scePowerIsPowerOnline() > 0 || scePowerIsBatteryCharging() > 0);
            if (on_power) {
                scePowerTick(PSP_POWER_TICK_ALL);
            } else if (started_on_power && leave_at < 0) {
                /* Unplugged from charger: return cleanly to Hearth instead of draining battery. */
                leave_at = t;
            } else {
                if (music_state() == MUSIC_PLAYING)
                    scePowerTick(PSP_POWER_TICK_SUSPEND);
                if (scePowerIsLowBattery() > 0 && leave_at < 0)
                    leave_at = t;
            }
        }
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(&pad, 1);
        u32 home_btn = g_control_center ? sys_home_buttons() : (sys_home_release(), 0u);
        u32 b = testrun_buttons((pad.Buttons & ~PSP_CTRL_HOME) | home_btn);
        u32 pressed = (b & ~old) & ~PSP_CTRL_HOLD;
        old = b;

        if (leave_at < 0) {
            if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_HOME | PSP_CTRL_SELECT)) {
                sound_play(SND_BACK);
                leave_at = t;
            } else if (pressed & PSP_CTRL_UP) {
                if (dim_lv > 0) {
                    dim_lv--;
                    sound_play(SND_MOVE);
                }
            } else if (pressed & PSP_CTRL_DOWN) {
                if (dim_lv < 3) {
                    dim_lv++;
                    sound_play(SND_MOVE);
                }
            } else if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
                if (music_current() >= 0 && music_state() != MUSIC_STOPPED)
                    music_toggle_pause();
                else if (music_count() > 0)
                    music_play(0);
                sound_play(SND_TOGGLE);
            } else if (pressed & PSP_CTRL_LTRIGGER) {
                if (music_count() > 0) {
                    music_prev();
                    sound_play(SND_MOVE);
                }
            } else if (pressed & PSP_CTRL_RTRIGGER) {
                if (music_count() > 0) {
                    music_next();
                    sound_play(SND_MOVE);
                }
            }
        }

        float in = smooth(t / 0.35f);
        float out = leave_at >= 0 ? 1 - smooth((t - leave_at) / 0.25f) : 1;
        if (leave_at >= 0 && t - leave_at >= 0.25f)
            break;
        draw_frame(t, in * out, dim_lv);
    }
}
