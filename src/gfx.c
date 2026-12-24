/* psp5 – made by 08Weber */
/* Liten 2D-renderare direkt mot GU: rektanglar, gradienter, texturer,
 * rundade former via 9-slice och text via intraFont. */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <intraFont.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <pspiofilemgr.h>
#include "gfx.h"
#include "osd.h"
#include "system.h"
#include "testrun.h"

#define BUF_W 512
#define FB_SIZE (BUF_W * SCREEN_H * 4)
#define SHAPE_SIZE 64

typedef struct { float u, v; u32 color; float x, y, z; } TVert;
typedef struct { u32 color; float x, y, z; } CVert;

/* 512 KB: roterad (porträtt) text ritas som trianglar i stället för sprites, vilket
 * använder ~3× mer display list-minne. 128 KB räckte inte för en porträttsida och
 * skrev då förbi bufferten in i .bss (sönder slängde bl.a. s_meta och bakgrundsbilderna). */
static u32 __attribute__((aligned(64))) s_list[0x80000 / 4];
static Texture *s_disc; /* skarp cirkel (rundade hörn) */
static Texture *s_soft; /* mjuk radiell gradient (skugga/glöd) */
static Texture *s_ring; /* tunn cirkelring (markeringsram) */
static intraFont *s_font, *s_bold, *s_jpn;
static intraFont *s_serif, *s_serif_bold;
static int s_serif_loaded_id, s_use_serif;

/* Reader typefaces. 0 = stock Sans (ltn0/ltn4); 1..3 live in <data>/font/
 * (hinted FreeType-18 PGFs, regular + bold, Latin subset so they fit the
 * 512x512 pre-cache exactly like the stock fonts); 4 = stock Sony serif
 * (offered only when no card serif is installed, and used as load fallback). */
typedef struct { const char *name, *reg, *bold; } ReaderFontDef;
static const ReaderFontDef s_rfonts[] = {
    { "Sans",                  NULL,                      NULL },
    { "Literata",              "hearth-literata.pgf",     "hearth-literata-bold.pgf" },
    { "Atkinson Hyperlegible", "hearth-atkinson.pgf",     "hearth-atkinson-bold.pgf" },
    { "Libre Baskerville",     "hearth-baskerville.pgf",  "hearth-baskerville-bold.pgf" },
    { "Serif",                 "ltn1.pgf",                "ltn5.pgf" },
};
#define RFONT_N (int)(sizeof(s_rfonts) / sizeof(s_rfonts[0]))
#define RFONT_STOCK_SERIF 4
static int s_rfont_ids[RFONT_N];
static int s_rfont_count;
static void *s_draw; /* bufferten som ritas just nu (relativ VRAM) */
/* Senast bundna textur: många former i rad (rundade rutor, prickar) använder samma, och då
 * behöver GU inte ställas om och texturcachen tömmas igen. intraFont binder sina egna. */
static const Texture *s_bound;
/* Aktuell intraFont-textur (INTRAFONT_ACTIVE): slipp CLUT/texturladdning per ord */
static intraFont *s_active_font;

/* --- texturer --- */

static int pow2(int v)
{
    int p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

Texture *tex_create(int w, int h, int psm)
{
    Texture *t = calloc(1, sizeof(Texture));
    if (!t)
        return NULL;
    int bpp = psm == GU_PSM_8888 ? 4 : 2;
    t->w = w;
    t->h = h;
    t->tw = pow2(w);
    t->th = pow2(h);
    t->psm = psm;
    t->stride = (w + 7) & ~7; /* GU kräver 16-bytesjusterade rader */
    /* en extra rad så att bilinjär filtrering vid nederkanten läser giltigt minne */
    t->data = memalign(16, t->stride * (h + 1) * bpp);
    if (!t->data) {
        free(t);
        return NULL;
    }
    memset(t->data, 0, t->stride * (h + 1) * bpp);
    return t;
}

void tex_free(Texture *t)
{
    if (!t)
        return;
    if (t == s_bound)
        s_bound = NULL; /* en ny textur kan få samma adress */
    free(t->data);
    free(t);
}

void tex_flush(Texture *t)
{
    int bpp = t->psm == GU_PSM_8888 ? 4 : 2;
    sceKernelDcacheWritebackRange(t->data, t->stride * (t->h + 1) * bpp);
}

enum { SHAPE_DISC, SHAPE_SOFT, SHAPE_RING };

static Texture *make_shape(int kind)
{
    Texture *t = tex_create(SHAPE_SIZE, SHAPE_SIZE, GU_PSM_8888);
    if (!t)
        return NULL;
    u32 *px = t->data;
    float c = SHAPE_SIZE / 2.0f;
    for (int y = 0; y < SHAPE_SIZE; y++) {
        for (int x = 0; x < SHAPE_SIZE; x++) {
            float dx = x + 0.5f - c, dy = y + 0.5f - c;
            float d = sqrtf(dx * dx + dy * dy);
            float a;
            if (kind == SHAPE_SOFT) {
                float n = d / c;
                a = n >= 1.0f ? 0.0f : expf(-n * n * 4.0f) * (1.0f - n);
            } else if (kind == SHAPE_RING) {
                /* ring mellan radie c-6.5 och c-0.5, kantutjämnad på båda sidor */
                float outer = c - 0.5f - d, inner = d - (c - 6.5f);
                a = fminf(outer, inner);
                a = a < 0 ? 0 : a > 1 ? 1 : a;
            } else {
                a = c - 0.5f - d;
                a = a < 0 ? 0 : a > 1 ? 1 : a;
            }
            px[y * t->stride + x] = RGBA(255, 255, 255, (int)(a * 255.0f + 0.5f));
        }
    }
    tex_flush(t);
    return t;
}

/* --- grundläggande GU --- */

void gfx_init(void)
{
    s_bound = NULL;
    s_active_font = NULL;
    sceGuInit();
    sceGuStart(GU_DIRECT, s_list);
    s_draw = (void *)0;
    sceGuDrawBuffer(GU_PSM_8888, s_draw, BUF_W);
    sceGuDispBuffer(SCREEN_W, SCREEN_H, (void *)FB_SIZE, BUF_W);
    sceGuOffset(2048 - SCREEN_W / 2, 2048 - SCREEN_H / 2);
    sceGuViewport(2048, 2048, SCREEN_W, SCREEN_H);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuShadeModel(GU_SMOOTH);
    sceGuFinish();
    sceGuSync(0, 0);
    /* båda bildbuffertarna svarta innan skärmen slås på – annars syns förra lägets sista
     * bild en kort stund (blinkade vid byte till USB-läge och filhanteraren) */
    for (int i = 0; i < 2; i++) {
        gfx_begin(RGBA(0, 0, 0, 255));
        gfx_end();
    }
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);

    s_disc = make_shape(SHAPE_DISC);
    s_soft = make_shape(SHAPE_SOFT);
    s_ring = make_shape(SHAPE_RING);
}

void gfx_term(void)
{
    tex_free(s_disc);
    tex_free(s_soft);
    tex_free(s_ring);
    s_disc = s_soft = s_ring = NULL;
    s_bound = NULL;
    s_active_font = NULL;
    sceGuDisplay(GU_FALSE);
    sceGuTerm();
}

void gfx_begin(u32 clear_color)
{
    sceGuStart(GU_DIRECT, s_list);
    s_bound = NULL;
    s_active_font = NULL;
    sceGuClearColor(clear_color);
    sceGuClear(GU_COLOR_BUFFER_BIT);
}

void gfx_end(void)
{
    gfx_end_with(NULL);
}

void gfx_end_with(void (*after_draw)(void))
{
    sceGuFinish();
    sceGuSync(0, 0);
    if (after_draw)
        after_draw();
    osd_capture((const u32 *)(0x44000000 + (u32)s_draw), BUF_W);
    testrun_frame((const void *)(0x44000000 + (u32)s_draw)); /* bara i testbyggen */
    sceDisplayWaitVblankStart();
    s_draw = sceGuSwapBuffers();
}

static void bind(const Texture *t)
{
    s_active_font = NULL;
    sceGuEnable(GU_TEXTURE_2D);
    if (t == s_bound)
        return;
    s_bound = t;
    sceGuTexMode(t->psm, 0, 0, 0);
    sceGuTexImage(0, t->tw, t->th, t->stride, t->data);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFlush();
}

#define TVERT_FMT (GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D)
#define CVERT_FMT (GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D)

void gfx_rect(float x, float y, float w, float h, u32 color)
{
    gfx_gradient_v(x, y, w, h, color, color);
}

void gfx_gradient_v(float x, float y, float w, float h, u32 top, u32 bottom)
{
    CVert *v = sceGuGetMemory(4 * sizeof(CVert));
    v[0] = (CVert){ top, x, y, 0 };
    v[1] = (CVert){ top, x + w, y, 0 };
    v[2] = (CVert){ bottom, x, y + h, 0 };
    v[3] = (CVert){ bottom, x + w, y + h, 0 };
    s_active_font = NULL;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_TRIANGLE_STRIP, CVERT_FMT, 4, 0, v);
}

void gfx_gradient_h(float x, float y, float w, float h, u32 left, u32 right)
{
    CVert *v = sceGuGetMemory(4 * sizeof(CVert));
    v[0] = (CVert){ left, x, y, 0 };
    v[1] = (CVert){ right, x + w, y, 0 };
    v[2] = (CVert){ left, x, y + h, 0 };
    v[3] = (CVert){ right, x + w, y + h, 0 };
    s_active_font = NULL;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_TRIANGLE_STRIP, CVERT_FMT, 4, 0, v);
}

void gfx_line(float x0, float y0, float x1, float y1, u32 color)
{
    CVert *v = sceGuGetMemory(2 * sizeof(CVert));
    v[0] = (CVert){ color, x0, y0, 0 };
    v[1] = (CVert){ color, x1, y1, 0 };
    s_active_font = NULL;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_LINES, CVERT_FMT, 2, 0, v);
}

void gfx_tex(const Texture *t, float x, float y, float w, float h, u32 tint)
{
    if (!t || t->w < 2)
        return;
    /* Lodräta remsor om 64 texlar: en enda stor sprite (t.ex. bakgrunden över hela skärmen)
     * räcker inte texturcachen till och sänker bildfrekvensen (issue #9).
     * En halv texel in så att filtreringen aldrig läser utanför bilden. */
    int n = (t->w + 63) / 64;
    float scale = w / (t->w - 1); /* skärmpixlar per texel */
    TVert *v = sceGuGetMemory(2 * n * sizeof(TVert));
    for (int k = 0; k < n; k++) {
        float u0 = k ? k * 64 : 0.5f, u1 = k < n - 1 ? (k + 1) * 64 : t->w - 0.5f;
        v[k * 2] = (TVert){ u0, 0.5f, tint, x + (u0 - 0.5f) * scale, y, 0 };
        v[k * 2 + 1] = (TVert){ u1, t->h - 0.5f, tint, x + (u1 - 0.5f) * scale, y + h, 0 };
    }
    bind(t);
    sceGuDrawArray(GU_SPRITES, TVERT_FMT, 2 * n, 0, v);
}

void gfx_tex_rot(const Texture *t, float x, float y, float w, float h, int rot, u32 tint)
{
    if (!t || t->w < 2)
        return;
    if (rot == 0) {
        gfx_tex(t, x, y, w, h, tint);
        return;
    }
    float u0 = 0.5f, v0 = 0.5f, u1 = t->w - 0.5f, v1 = t->h - 0.5f;
    TVert *v = sceGuGetMemory(4 * sizeof(TVert));
    if (rot == 1) {
        /* Portrait CW: virtual (vx, vy) -> physical (vy, SCREEN_H - vx) */
        v[0] = (TVert){ u0, v0, tint, y,     (float)SCREEN_H - x,       0 };
        v[1] = (TVert){ u1, v0, tint, y,     (float)SCREEN_H - (x + w), 0 };
        v[2] = (TVert){ u0, v1, tint, y + h, (float)SCREEN_H - x,       0 };
        v[3] = (TVert){ u1, v1, tint, y + h, (float)SCREEN_H - (x + w), 0 };
    } else {
        /* Portrait CCW: virtual (vx, vy) -> physical (SCREEN_W - vy, vx) */
        v[0] = (TVert){ u0, v0, tint, (float)SCREEN_W - y,       x,     0 };
        v[1] = (TVert){ u1, v0, tint, (float)SCREEN_W - y,       x + w, 0 };
        v[2] = (TVert){ u0, v1, tint, (float)SCREEN_W - (y + h), x,     0 };
        v[3] = (TVert){ u1, v1, tint, (float)SCREEN_W - (y + h), x + w, 0 };
    }
    bind(t);
    sceGuDrawArray(GU_TRIANGLE_STRIP, TVERT_FMT, 4, 0, v);
}

/* Bilden pixel för pixel (1:1, närmaste texel) – förrenderade ikoner och loggan blir skarpa */
void gfx_tex_1to1(const Texture *t, float x, float y, u32 tint)
{
    if (!t)
        return;
    x = floorf(x);
    y = floorf(y);
    TVert *v = sceGuGetMemory(2 * sizeof(TVert));
    v[0] = (TVert){ 0, 0, tint, x, y, 0 };
    v[1] = (TVert){ t->w, t->h, tint, x + t->w, y + t->h, 0 };
    bind(t);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuDrawArray(GU_SPRITES, TVERT_FMT, 2, 0, v);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
}

/* 9-slice av en form-textur: hörnen får radien r, mitten sträcks ut. */
static void nine_slice(const Texture *t, float x, float y, float w, float h, float r, u32 color)
{
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    const float S = SHAPE_SIZE, H = SHAPE_SIZE / 2.0f;
    /* källa (u) och mål (x) för tre kolumner/rader: kant, mitt, kant */
    float su[4] = { 0, H - 0.5f, H + 0.5f, S };
    float dx[4] = { x, x + r, x + w - r, x + w };
    float dy[4] = { y, y + r, y + h - r, y + h };

    TVert *v = sceGuGetMemory(18 * sizeof(TVert));
    int n = 0;
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            v[n++] = (TVert){ su[col], su[row], color, dx[col], dy[row], 0 };
            v[n++] = (TVert){ su[col + 1], su[row + 1], color, dx[col + 1], dy[row + 1], 0 };
        }
    }
    bind(t);
    sceGuDrawArray(GU_SPRITES, TVERT_FMT, n, 0, v);
}

void gfx_round_rect(float x, float y, float w, float h, float r, u32 color)
{
    nine_slice(s_disc, x, y, w, h, r, color);
}

void gfx_glow(float x, float y, float w, float h, float spread, u32 color)
{
    /* den mjuka texturen faller av över halva radien – därför 2×spread */
    nine_slice(s_soft, x - spread, y - spread, w + spread * 2, h + spread * 2, spread * 2, color);
}

void gfx_circle(float cx, float cy, float r, u32 color)
{
    nine_slice(s_disc, cx - r, cy - r, r * 2, r * 2, r, color);
}

void gfx_ring(float x, float y, float w, float h, float r, u32 color)
{
    nine_slice(s_ring, x, y, w, h, r, color);
}

void gfx_frame(float x, float y, float w, float h, float t, u32 color)
{
    gfx_rect(x, y, w, t, color);
    gfx_rect(x, y + h - t, w, t, color);
    gfx_rect(x, y + t, t, h - t * 2, color);
    gfx_rect(x + w - t, y + t, t, h - t * 2, color);
}

void gfx_fan(float cx, float cy, const float *xy, int n, u32 color)
{
    CVert *v = sceGuGetMemory((n + 2) * sizeof(CVert));
    v[0] = (CVert){ color, cx, cy, 0 };
    for (int i = 0; i <= n; i++)
        v[i + 1] = (CVert){ color, xy[(i % n) * 2], xy[(i % n) * 2 + 1], 0 };
    s_active_font = NULL;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_TRIANGLE_FAN, CVERT_FMT, n + 2, 0, v);
}

void gfx_button(float cx, float cy, float r, int kind, u32 plate, u32 mark)
{
    gfx_circle(cx, cy, r, plate);
    float s = r * 0.45f;
    switch (kind) {
    case BTN_CIRCLE:
        gfx_circle(cx, cy, r * 0.56f, mark);
        gfx_circle(cx, cy, r * 0.34f, plate);
        break;
    case BTN_CROSS:
        for (float o = -0.5f; o <= 0.5f; o += 0.5f) {
            gfx_line(cx - s + o, cy - s, cx + s + o, cy + s, mark);
            gfx_line(cx + s + o, cy - s, cx - s + o, cy + s, mark);
        }
        break;
    case BTN_TRIANGLE:
        for (float o = -0.4f; o <= 0.4f; o += 0.4f) {
            gfx_line(cx + o, cy - s - 0.5f, cx - s - 0.5f + o, cy + s * 0.8f, mark);
            gfx_line(cx - s - 0.5f + o, cy + s * 0.8f + o, cx + s + 0.5f, cy + s * 0.8f + o, mark);
            gfx_line(cx + s + 0.5f + o, cy + s * 0.8f, cx + o, cy - s - 0.5f, mark);
        }
        break;
    case BTN_SQUARE:
        gfx_frame(cx - s, cy - s, s * 2, s * 2, 1.2f, mark);
        break;
    }
}

/* --- text --- */

/* intrafont från flash0; i PPSSPP finns bara filerna under ms0:/PSP5/font/ */
static intraFont *load_font(const char *name, int flags)
{
    char path[64];
    snprintf(path, sizeof(path), "flash0:/font/%s", name);
    intraFont *f = intraFontLoad(path, flags);
    if (!f) {
        snprintf(path, sizeof(path), "ms0:/PSP5/font/%s", name);
        f = intraFontLoad(path, flags);
    }
    return f;
}

static int font_file_exists(const char *name)
{
    if (!name)
        return 0;
    char path[64];
    snprintf(path, sizeof(path), "%s/font/%s", g_data_dir, name);
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return 0;
    sceIoClose(fd);
    return 1;
}

static void scan_reader_fonts(void)
{
    s_rfont_count = 0;
    s_rfont_ids[s_rfont_count++] = 0;
    for (int i = 1; i < RFONT_STOCK_SERIF; i++) {
        if (font_file_exists(s_rfonts[i].reg) && font_file_exists(s_rfonts[i].bold))
            s_rfont_ids[s_rfont_count++] = i;
    }
    if (s_rfont_count == 1) /* no card serifs: keep the old stock Serif option */
        s_rfont_ids[s_rfont_count++] = RFONT_STOCK_SERIF;
}

int font_reader_count(void)
{
    return s_rfont_count;
}

int font_reader_id(int slot)
{
    if (slot < 0 || slot >= s_rfont_count)
        return 0;
    return s_rfont_ids[slot];
}

int font_reader_slot(int id)
{
    for (int i = 0; i < s_rfont_count; i++)
        if (s_rfont_ids[i] == id)
            return i;
    return -1;
}

int font_reader_resolve(int id)
{
    return font_reader_slot(id) >= 0 ? id : 0;
}

const char *font_reader_name(int id)
{
    if (id < 0 || id >= RFONT_N)
        return "";
    return s_rfonts[id].name;
}

void font_init(int need_jpn)
{
    intraFontInit();
    s_font = load_font("ltn0.pgf", INTRAFONT_CACHE_LARGE | INTRAFONT_CACHE_ALL);
    s_bold = load_font("ltn4.pgf", INTRAFONT_CACHE_LARGE | INTRAFONT_CACHE_ALL);
    if (!s_bold)
        s_bold = s_font;
    if (need_jpn)
        s_jpn = load_font("jpn0.pgf", INTRAFONT_STRING_UTF8);

    intraFont *fonts[] = { s_font, s_bold };
    for (int i = 0; i < 2; i++) {
        if (!fonts[i])
            continue;
        intraFontSetEncoding(fonts[i], INTRAFONT_STRING_UTF8);
        if (s_jpn)
            intraFontSetAltFont(fonts[i], s_jpn);
    }
    scan_reader_fonts();
    s_active_font = NULL;
}

static intraFont *load_card_font(const char *name, int flags)
{
    if (!name)
        return NULL;
    char path[64];
    snprintf(path, sizeof(path), "%s/font/%s", g_data_dir, name);
    return intraFontLoad(path, flags);
}

static void unload_reader_pair(void)
{
    if (s_serif_bold && s_serif_bold != s_serif)
        intraFontUnload(s_serif_bold);
    if (s_serif)
        intraFontUnload(s_serif);
    s_serif = s_serif_bold = NULL;
    s_serif_loaded_id = 0;
}

/* Load and activate the reading typeface `id`; Sans (0) leaves any loaded
 * serif pair in memory so switching back and forth needs no card I/O.
 * Card fonts are Latin-subset so they pre-cache and swizzle in the 512x512
 * texture exactly like the stock fonts (the lazy texture path crashed real
 * PSP hardware on the first drawn line). */
void font_set_reader(int id)
{
    if (id <= 0 || id >= RFONT_N) {
        s_use_serif = 0;
        return;
    }
    if (id != s_serif_loaded_id) {
        const int flags = INTRAFONT_CACHE_LARGE | INTRAFONT_CACHE_ALL;
        s_active_font = NULL;
        unload_reader_pair();
        const ReaderFontDef *d = &s_rfonts[id];
        int loaded_id = id;
        if (id == RFONT_STOCK_SERIF) {
            s_serif = load_font(d->reg, flags);
            s_serif_bold = load_font(d->bold, flags);
        } else {
            s_serif = load_card_font(d->reg, flags);
            s_serif_bold = load_card_font(d->bold, flags);
        }
        if (!s_serif && id != RFONT_STOCK_SERIF) { /* corrupt/missing: stock Serif */
            const ReaderFontDef *f = &s_rfonts[RFONT_STOCK_SERIF];
            s_serif = load_font(f->reg, flags);
            s_serif_bold = load_font(f->bold, flags);
            loaded_id = RFONT_STOCK_SERIF;
        }
        if (s_serif) {
            if (!s_serif_bold)
                s_serif_bold = s_serif;
            s_serif_loaded_id = loaded_id;
            intraFontSetEncoding(s_serif, INTRAFONT_STRING_UTF8);
            if (s_jpn)
                intraFontSetAltFont(s_serif, s_jpn);
            if (s_serif_bold != s_serif) {
                intraFontSetEncoding(s_serif_bold, INTRAFONT_STRING_UTF8);
                if (s_jpn)
                    intraFontSetAltFont(s_serif_bold, s_jpn);
            }
        }
    }
    s_use_serif = (s_serif != NULL);
}

void font_set_serif(int on)
{
    s_use_serif = (on && s_serif != NULL);
}

int font_has_serif(void)
{
    return s_serif != NULL;
}

void font_term(void)
{
    s_active_font = NULL;
    unload_reader_pair();
    s_use_serif = 0;
    s_rfont_count = 0;
    if (s_bold && s_bold != s_font)
        intraFontUnload(s_bold);
    if (s_font)
        intraFontUnload(s_font);
    if (s_jpn)
        intraFontUnload(s_jpn);
    s_font = s_bold = s_jpn = NULL;
    intraFontShutdown();
}

void font_ensure_cjk(void)
{
    if (s_jpn || !s_font)
        return;
    s_jpn = load_font("jpn0.pgf", INTRAFONT_STRING_UTF8);
    if (!s_jpn)
        return;
    intraFontSetAltFont(s_font, s_jpn);
    if (s_bold != s_font)
        intraFontSetAltFont(s_bold, s_jpn);
    if (s_serif)
        intraFontSetAltFont(s_serif, s_jpn);
    if (s_serif_bold && s_serif_bold != s_serif)
        intraFontSetAltFont(s_serif_bold, s_jpn);
}

static intraFont *pick(int bold)
{
    if (s_use_serif && s_serif)
        return bold ? s_serif_bold : s_serif;
    return bold ? s_bold : s_font;
}

float text_width(float size, int bold, const char *s)
{
    intraFont *f = pick(bold);
    if (!f)
        return 0;
    intraFontSetStyle(f, size, 0xFFFFFFFF, 0, 0.0f, 0);
    if (s_jpn)
        intraFontSetStyle(s_jpn, size, 0xFFFFFFFF, 0, 0.0f, 0);
    return intraFontMeasureText(f, s);
}

float text_fit(float size, float min_size, int bold, float max_w, const char *s)
{
    while (size > min_size && text_width(size, bold, s) > max_w)
        size -= 0.02f;
    return size;
}

void text_ellipsis(char *out, int out_size, const char *s, float size, float max_w)
{
    snprintf(out, out_size, "%s", s);
    if (text_width(size, 0, out) <= max_w)
        return;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", s);
    int n = strlen(buf);
    do {
        while (n > 0 && ((u8)buf[--n] & 0xC0) == 0x80) /* ett helt UTF-8-tecken */
            ;
        buf[n] = 0;
        snprintf(out, out_size, "%s...", buf);
    } while (n > 0 && text_width(size, 0, out) > max_w);
}

void text_draw_rot(float x, float y, float size, int bold, u32 color, int align, float angle, const char *s)
{
    intraFont *f = pick(bold);
    if (!f)
        return;
    /* Med INTRAFONT_ACTIVE hoppar intraFont över CLUT- och texturuppsättning
     * för varje ritad ord/sträng. Vi aktiverar själva bara när texturbytet sker.
     * (Med ett japanskt reservtypsnitt kan dess textur aktiveras mitt i en
     * sträng, så då används den vanliga vägen.) */
    int use_active = (s_jpn == NULL);
    if (use_active && s_active_font != f) {
        intraFontActivate(f);
        s_active_font = f;
        s_bound = NULL;
    }
    intraFontSetStyle(f, size, color, 0, angle, use_active ? INTRAFONT_ACTIVE : 0);
    if (s_jpn) /* reservtypsnittet ärver inte stilen av sig självt */
        intraFontSetStyle(s_jpn, size, color, 0, angle, 0);
    if (align != ALIGN_LEFT) {
        float w = intraFontMeasureText(f, s);
        float shift = align == ALIGN_CENTER ? w * 0.5f : w;
        if (angle == 0.0f) {
            x -= shift;
        } else {
            /* intraFont rotates CW in screen space (+y down: +90° draws downward along +y) */
            float rad = angle * 0.0174532925f;
            x -= shift * cosf(rad);
            y -= shift * sinf(rad);
        }
    }
    intraFontPrint(f, x, y, s);
    s_bound = NULL; /* intraFont har bundit sin egen textur */
    /* intraFont slår på djuptestet efter sig – vi har ingen djupbuffert */
    sceGuDisable(GU_DEPTH_TEST);
}

void text_draw(float x, float y, float size, int bold, u32 color, int align, const char *s)
{
    text_draw_rot(x, y, size, bold, color, align, 0.0f, s);
}

void gfx_blend_add(int on)
{
    if (on)
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xFFFFFFFF);
    else
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
}

void gfx_stroke(const float *xy, const u32 *colors, int n, float width)
{
    if (n < 2)
        return;
    CVert *v = sceGuGetMemory(n * 2 * sizeof(CVert));
    float h = width / 2;
    for (int i = 0; i < n; i++) {
        /* riktning från grannpunkterna – ger jämna fogar i kurvor */
        int a = i > 0 ? i - 1 : i, b = i < n - 1 ? i + 1 : i;
        float dx = xy[b * 2] - xy[a * 2], dy = xy[b * 2 + 1] - xy[a * 2 + 1];
        float len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-4f)
            len = 1;
        float nx = -dy / len * h, ny = dx / len * h;
        v[i * 2] = (CVert){ colors[i], xy[i * 2] + nx, xy[i * 2 + 1] + ny, 0 };
        v[i * 2 + 1] = (CVert){ colors[i], xy[i * 2] - nx, xy[i * 2 + 1] - ny, 0 };
    }
    s_active_font = NULL;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_TRIANGLE_STRIP, CVERT_FMT, n * 2, 0, v);
}

void gfx_dot(float cx, float cy, float r, u32 color, int soft)
{
    TVert *v = sceGuGetMemory(2 * sizeof(TVert));
    v[0] = (TVert){ 0, 0, color, cx - r, cy - r, 0 };
    v[1] = (TVert){ SHAPE_SIZE, SHAPE_SIZE, color, cx + r, cy + r, 0 };
    bind(soft ? s_soft : s_disc);
    sceGuDrawArray(GU_SPRITES, TVERT_FMT, 2, 0, v);
}

void gfx_clip(float x, float y, float w, float h)
{
    sceGuScissor((int)x, (int)y, (int)w, (int)h);
}

void gfx_clip_reset(void)
{
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
}

void gfx_quad(const float *xy, const u32 *colors)
{
    CVert *v = sceGuGetMemory(4 * sizeof(CVert));
    for (int i = 0; i < 4; i++)
        v[i] = (CVert){ colors[i], xy[i * 2], xy[i * 2 + 1], 0 };
    s_active_font = NULL;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_TRIANGLE_STRIP, CVERT_FMT, 4, 0, v);
}
