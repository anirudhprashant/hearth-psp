/* Hearth – based on psp5 by 08Weber */
/* Hearth:s startskärm:
 *   1. temats bakgrundsbild (Ember: Ghost of Tsushima; Boreal: skogsvägen ur
 *      remote-canadas 8-rainforest-road.jpg) tonar in från svart med en långsam inzoomning
 *   2. Welcome greeting fades in centered on screen (reads PSP System Nickname if set)
 *   3. Fades out to dark and hands over to the launcher. Any button skips.
 * Kort tidslinje (~2,7 s) så att PSP:n startar snabbt. */
#include <pspkernel.h>
#include <pspctrl.h>
#include <psputility.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include "boot.h"
#include "gfx.h"
#include "art.h"
#include "sound.h"
#include "lang.h"
#include "theme.h"
#include "testrun.h"
#include "logo.h"

/* tidslinje (sekunder) – kort så att launchern blir snabb att starta, men hälsningen hinner läsas */
#define T_WELCOME    0.20f /* "Välkommen hem" tonar in */
#define T_FADE       2.15f /* launchern tonar in */
#define T_END        2.65f

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float smooth(float t) { t = clampf(t, 0, 1); return t * t * (3 - 2 * t); }

/* --- Hearth-loggan (logo.h från tools/make_logo.py): används i skanningsrutan --- */

Texture *logo_texture(void)
{
    static Texture *t;
    if (t)
        return t;
    t = tex_create(LOGO_W, LOGO_H, GU_PSM_8888);
    if (!t)
        return NULL;
    u32 *px = t->data;
    for (int y = 0; y < LOGO_H; y++)
        memcpy(px + y * t->stride, LOGO_PX + y * LOGO_W, LOGO_W * 4);
    tex_flush(t);
    return t;
}

void logo_draw(float cx, float cy, u32 color)
{
    Texture *t = logo_texture();
    gfx_tex_1to1(t, cx - LOGO_W / 2.0f, cy - LOGO_H / 2.0f, color);
}

/* Boreal-temat använder skogsvägen och tid-på-dygnet-bilder */
static int boot_boreal(void) { return theme_cur()->deco == DECO_BOREAL; }

/* --- "Välkommen hem" mitt på skärmen --- */

static void draw_welcome(float t, float out)
{
    float in = smooth((t - T_WELCOME) / 0.85f);
    float a = in * out;
    if (a <= 0.01f)
        return;
    float rise = (1 - in) * 6;
    static const char *const greetings[4] = {
        "Good morning",
        "Welcome home",
        "Good evening",
        "Late night",
    };
    char nick[64] = "";
    char msg[128];
    const char *base = boot_boreal() ? greetings[art_boreal_period() & 3] : L(S_WELCOME);
    const char *s = base;
    if (sceUtilityGetSystemParamString(PSP_SYSTEMPARAM_ID_STRING_NICKNAME, nick, sizeof(nick)) >= 0 &&
        nick[0] && strcmp(nick, "PPSSPP") != 0 && strcmp(nick, "PSP") != 0) {
        snprintf(msg, sizeof(msg), "%s, %s", base, nick);
        s = msg;
    }
    float size = text_fit(0.95f, 0.5f, 0, SCREEN_W - 56, s);
    float y = SCREEN_H / 2 + 6.5f + rise; /* baslinjen: texten sitter mitt på skärmen */

    /* Soft glow matching the active dynamic accent */
    gfx_blend_add(1);
    gfx_glow(SCREEN_W / 2 - 140, y - 24, 280, 34, 26, COLOR_ALPHA(theme_accent_cur(), (int)(22 * a)));
    gfx_blend_add(0);
    text_draw(SCREEN_W / 2, y, size, 0, RGBA(244, 246, 250, (int)(246 * a)), ALIGN_CENTER, s);
}

/* mörka kanter och mörkt bakom hälsningen i mitten; resten av motivet får stå orört */
static void draw_scrims(void)
{
    int boreal = boot_boreal();
    int g = boreal ? 17 : 8, b = boreal ? 19 : 7;
    gfx_gradient_v(0, 0, SCREEN_W, 58, RGBA(10, g, b, 96), RGBA(10, g, b, 0));
    gfx_gradient_v(0, 160, SCREEN_W, SCREEN_H - 160, RGBA(10, g, b, 0), RGBA(10, g, b, 150));
    gfx_gradient_v(0, 84, SCREEN_W, 52, RGBA(10, g, b, 0), RGBA(10, g, b, 96));
    gfx_gradient_v(0, 136, SCREEN_W, 52, RGBA(10, g, b, 96), RGBA(10, g, b, 0));
}

static void draw_frame(float t, float out)
{
    int boreal = boot_boreal();
    int r = 10, g = boreal ? 17 : 8, b = boreal ? 19 : 7;
    float intro = smooth(t / 0.55f);
    gfx_begin(RGBA(r, g, b, 255));
    Texture *wall = boreal ? art_boreal_wallpaper() : art_hearth_wallpaper();
    if (wall) {
        /* långsam inzoomning från 1,025 till 1,06 */
        float z = 1.025f + 0.035f * clampf(t / T_END, 0, 1);
        float w = SCREEN_W * z, h = SCREEN_H * z;
        gfx_tex(wall, (SCREEN_W - w) / 2, (SCREEN_H - h) / 2, w, h, RGBA(255, 255, 255, 255));
    } else if (boreal) {
        gfx_gradient_v(0, 0, SCREEN_W, SCREEN_H, RGBA(27, 47, 44, 255), RGBA(10, 17, 19, 255));
    } else {
        gfx_gradient_v(0, 0, SCREEN_W, SCREEN_H, RGBA(40, 31, 26, 255), RGBA(10, 8, 7, 255));
    }
    draw_scrims();
    draw_welcome(t, out);
    if (intro < 1)
        gfx_rect(0, 0, SCREEN_W, SCREEN_H, RGBA(r, g, b, (int)(255 * (1 - intro))));
    if (out < 1)
        gfx_rect(0, 0, SCREEN_W, SCREEN_H, RGBA(r, g, b, (int)(255 * (1 - out))));
    gfx_end();
}

void boot_run(volatile int *running)
{
    /* avkoda bakgrundsbilden innan tidslinjen börjar så att första bildrutan inte hackar */
    if (boot_boreal())
        art_boreal_wallpaper();
    else
        art_hearth_wallpaper();

    u64 start = sceKernelGetSystemTimeWide();
    int sound_started = 0;
    float skip_at = -1; /* tid då en knapp trycktes */
    u32 old = ~0u;      /* knappar som hålls vid start räknas inte */
    while (*running) {
        float t = (sceKernelGetSystemTimeWide() - start) / 1000000.0f;
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(&pad, 1);
        u32 b = testrun_buttons(pad.Buttons);
        if (((b & ~old) & ~PSP_CTRL_HOLD) && skip_at < 0 && t > 0.3f) {
            skip_at = t;
            if (sound_started)
                sound_fade_out();
        }
        old = b;
        /* ljudet börjar med hälsningen */
        if (!sound_started && t >= T_WELCOME && skip_at < 0 && sound_ready()) {
            sound_play(SND_BOOT);
            sound_started = 1;
        }

        float out = 1 - smooth((t - T_FADE) / (T_END - T_FADE));
        if (skip_at >= 0)
            out *= 1 - smooth((t - skip_at) / 0.3f);
        if (t >= T_END || (skip_at >= 0 && t - skip_at >= 0.3f))
            break;
        draw_frame(t, out);
    }
    gfx_begin(boot_boreal() ? RGBA(10, 17, 19, 255) : RGBA(10, 8, 7, 255));
    gfx_end();
    sound_wait(400);
#ifndef PSP5_TEST /* testbygget sparar ljudet som WAV efteråt (sound_dump) */
    sound_release(SND_BOOT); /* ~215 KB tillbaka (viktigt på PSP-1000) */
#endif
}
