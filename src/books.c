/* Hearth – Native zero-lag TXT book reader
 *
 * Designed for PSP Street E1004:
 * - Single-read RAM load (< 50 ms for book.txt)
 * - Visible-page-only word wrapping via intraFont (< 0.5 ms per page turn)
 * - Instant chapter jump (## headings)
 * - 4 themes (Night, Sepia, Boreal, Paper), Serif/Sans fonts, justified layout & 4 text sizes
 * - Kindle-class reader drawer (Chapters, dog-ear Bookmarks, live Display settings)
 * - Smooth page-turn glide, quiet running header, time-left-in-chapter footer
 * - Persistent reading position, bookmarks & prefs in <g_data_dir>/books.{pos,bmk}
 * - True battery saving: drops CPU to 66/33 MHz & respects g_screen_off when idle
 */
#include <pspkernel.h>
#include <pspctrl.h>
#include <psppower.h>
#include <psprtc.h>
#include <psputility.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "books.h"
#include "config.h"
#include "dict.h"
#include "gfx.h"
#include "image.h"
#include "osd.h"
#include "sound.h"
#include "system.h"
#include "testrun.h"
#include "theme.h"

#define MAX_BOOKS     64
#define MAX_CHAPTERS  512
#define MAX_LINES     40
#define LINE_BUF_SZ   192
#define HIST_MAX      8192
#define MAX_BMKS      24
#define SIZE_COUNT    4

typedef struct {
    char name[128];   /* filename e.g. "book.txt" */
    char title[128];  /* display title e.g. "My Book" */
    int  size;        /* file size in bytes */
    int  saved_off;   /* saved byte offset from books.pos */
} BookEntry;

typedef struct {
    char title[96];
    int  offset;
} Chapter;

typedef struct {
    char text[LINE_BUF_SZ];
    float y;
    float size;
    u8   bold;
    u8   is_heading;
    u8   justify;
} PageLine;

typedef struct {
    const char *name;
    u32 bg;
    u32 fg;
    u32 heading;
    u32 dim;
    u32 rule;
    u32 accent;
    u32 panel;
    u32 sel_bg;
} ReaderTheme;

#define THEME_COUNT 4

static const ReaderTheme s_themes[THEME_COUNT] = {
    /* Night: calm OLED-style charcoal with warm off-white text */
    {
        "Night",
        RGBA(13, 15, 18, 255),
        RGBA(228, 224, 214, 255),
        RGBA(248, 240, 224, 255),
        RGBA(138, 140, 146, 255),
        RGBA(44, 48, 56, 255),
        RGBA(232, 168, 92, 255),
        RGBA(20, 23, 28, 246),
        RGBA(42, 48, 58, 255),
    },
    /* Sepia: warm paper tone for low eye strain */
    {
        "Sepia",
        RGBA(28, 23, 17, 255),
        RGBA(236, 222, 198, 255),
        RGBA(252, 236, 200, 255),
        RGBA(162, 144, 118, 255),
        RGBA(64, 52, 38, 255),
        RGBA(224, 156, 78, 255),
        RGBA(36, 29, 21, 246),
        RGBA(62, 50, 36, 255),
    },
    /* Boreal: deep forest night matching Hearth's default theme */
    {
        "Boreal",
        RGBA(10, 17, 19, 255),
        RGBA(224, 232, 224, 255),
        RGBA(242, 232, 208, 255),
        RGBA(126, 148, 144, 255),
        RGBA(32, 50, 52, 255),
        RGBA(146, 202, 178, 255),
        RGBA(15, 25, 28, 246),
        RGBA(30, 48, 50, 255),
    },
    /* Paper: warm daylight book-paper theme with deep charcoal ink */
    {
        "Paper",
        RGBA(243, 237, 224, 255),
        RGBA(31, 30, 27, 255),
        RGBA(18, 17, 15, 255),
        RGBA(110, 102, 90, 255),
        RGBA(212, 203, 188, 255),
        RGBA(34, 110, 96, 255),
        RGBA(250, 246, 238, 248),
        RGBA(226, 218, 202, 255),
    },
};

static const float s_font_sizes[SIZE_COUNT] = { 0.48f, 0.55f, 0.62f, 0.72f };
static const float s_base_lh[SIZE_COUNT]    = { 13.8f, 15.8f, 18.0f, 21.0f };
static const char *const s_size_names[SIZE_COUNT] = { "XS", "S", "M", "L" };
static const float s_spacing_mult[3] = { 1.00f, 1.18f, 1.36f };
static const char *const s_spacing_names[3] = { "Tight", "Cozy", "Airy" };
static const char *const s_margin_names[3]  = { "Compact", "Book", "Wide" };
static const char *const s_chrome_names[3]  = { "Standard", "Minimal", "Focus" };

static int s_cached_count = -1;

/* Reader state (active only inside books_run) */
static char *s_text = NULL;
static int   s_text_len = 0;
static Chapter *s_chapters = NULL;
static int   s_nchapters = 0;

static PageLine s_lines[MAX_LINES];
static int   s_nlines = 0;
static PageLine s_prev_lines[MAX_LINES];
static int   s_prev_nlines = 0;
static float s_turn_anim = 0.0f;
static int   s_turn_dir = 1;
static u64   s_last_page_us = 0; /* measured draw time of a plain reader page */
static int   s_cur_off = 0;
static int   s_page_end = 0;

static int  *s_hist = NULL;
static int   s_nhist = 0;

/* Per-book dog-ear bookmarks */
static int   s_bmks[MAX_BMKS];
static int   s_nbmks = 0;

/* Persisted reader preferences */
static int   s_theme_idx = 0;
static int   s_size_idx = 2; /* default M (0.62f) */
static int   s_rot = 0;      /* 0 = Landscape 480x272, 1 = Portrait CW, 2 = Portrait CCW */
static int   s_font_id = 0;  /* 0 = crisp Sans (default); 1.. = card serifs / stock Serif */
static int   s_spacing = 1;  /* 0=Tight, 1=Cozy, 2=Airy */
static int   s_margin = 1;   /* 0=Compact, 1=Book, 2=Wide */
static int   s_justify = 1;  /* default ON: crisp justified body paragraphs */
static int   s_chrome = 0;   /* 0=Standard, 1=Minimal, 2=Focus */

static int   s_cpu_fast = 1;

/* Word lookup mode (Square): highlights words on the current page and
 * shows an offline WordNet definition card without leaving the page. */
#define MAX_PAGE_WORDS 1024
#define MAX_DEF_WRAP   16
#define DEF_WRAP_LEN   112
#define LOOKUP_BODY_SIZE 0.46f
#define LOOKUP_LINE_H    11.5f
#define LOOKUP_HEAD_SIZE 0.56f

typedef struct {
    short line;
    short start;
    short len;
    float x;
    float w;
} PageWord;

static int      s_lookup = 0;
static PageWord s_pwords[MAX_PAGE_WORDS];
static int      s_npwords = 0;
static int      s_word_sel = 0;
static int      s_def_state = 0; /* 1 found, 2 not found, 3 dictionary missing */
static char     s_def_head[64];
static char     s_def_base[64];
static char     s_def_text[600];
static char     s_def_wrapped[MAX_DEF_WRAP][DEF_WRAP_LEN];
static int      s_def_nlines = 0;
static int      s_def_trunc = 0;

static BookEntry s_books[MAX_BOOKS];
static Texture *s_covers[MAX_BOOKS];
static u32 s_cover_spine[MAX_BOOKS];
static char s_pos_buf[4096];
static char s_open_name[128]; /* book picked in Search: opened directly on next books_run */

static const char *const s_rot_names[3] = { "Landscape", "Portrait", "Portrait (Flip)" };

static void books_set_cpu_fast(int fast)
{
    if (fast && !s_cpu_fast) {
        scePowerSetClockFrequency(333, 333, 166);
        s_cpu_fast = 1;
    } else if (!fast && s_cpu_fast) {
        scePowerSetClockFrequency(66, 66, 33);
        s_cpu_fast = 0;
    }
}

/* Virtual viewport geometry for current orientation & display preferences */
static float v_w(void) { return s_rot == 0 ? (float)SCREEN_W : (float)SCREEN_H; }
static float v_h(void) { return s_rot == 0 ? (float)SCREEN_H : (float)SCREEN_W; }
static float pad_x(void)
{
    static const float L[3] = { 14.0f, 22.0f, 34.0f };
    static const float P[3] = { 10.0f, 15.0f, 22.0f };
    return s_rot == 0 ? L[s_margin] : P[s_margin];
}
static float pad_top(void)
{
    if (s_chrome == 0)
        return s_rot == 0 ? 25.0f : 26.0f;
    return 15.0f;
}
static float text_max_w(void) { return v_w() - pad_x() * 2.0f; }
static float text_bottom(void) { return s_chrome == 2 ? v_h() - 14.0f : v_h() - 32.0f; }
static float footer_y(void) { return v_h() - 24.0f; }
static float picker_bottom(void) { return v_h() - 36.0f; }
static float picker_footer_y(void) { return v_h() - 26.0f; }
static float picker_pad_x(void) { return s_rot == 0 ? 22.0f : 16.0f; }
static int   chap_vis(void) { return s_rot == 0 ? 7 : 15; }
static int picker_cols(void) { return s_rot == 0 ? 5 : 3; }
static float picker_row_h(void) { return s_rot == 0 ? 98.0f : 108.0f; }
static float picker_y0(void)    { return s_rot == 0 ? 49.0f : 54.0f; }
static int picker_rows(void)
{
    int r = (int)((picker_bottom() - picker_y0() + 10.0f) / picker_row_h());
    return r < 1 ? 1 : r;
}

static int is_light_theme(void) { return s_theme_idx == 3; }

static u32 reader_accent(void)
{
    if (s_theme_idx == 1 || s_theme_idx == 3)
        return s_themes[s_theme_idx].accent;
    return theme_accent_cur();
}

/* Virtual -> physical drawing helpers */
static void r_rect(float vx, float vy, float vw, float vh, u32 color)
{
    if (s_rot == 0)
        gfx_rect(vx, vy, vw, vh, color);
    else if (s_rot == 1)
        gfx_rect(vy, (float)SCREEN_H - (vx + vw), vh, vw, color);
    else
        gfx_rect((float)SCREEN_W - (vy + vh), vx, vh, vw, color);
}

static void r_round_rect(float vx, float vy, float vw, float vh, float rad, u32 color)
{
    if (s_rot == 0)
        gfx_round_rect(vx, vy, vw, vh, rad, color);
    else if (s_rot == 1)
        gfx_round_rect(vy, (float)SCREEN_H - (vx + vw), vh, vw, rad, color);
    else
        gfx_round_rect((float)SCREEN_W - (vy + vh), vx, vh, vw, rad, color);
}

static void r_ring(float vx, float vy, float vw, float vh, float rad, u32 color)
{
    if (s_rot == 0)
        gfx_ring(vx, vy, vw, vh, rad, color);
    else if (s_rot == 1)
        gfx_ring(vy, (float)SCREEN_H - (vx + vw), vh, vw, rad, color);
    else
        gfx_ring((float)SCREEN_W - (vy + vh), vx, vh, vw, rad, color);
}

static void r_glow(float vx, float vy, float vw, float vh, float spread, u32 color)
{
    if (s_rot == 0)
        gfx_glow(vx, vy, vw, vh, spread, color);
    else if (s_rot == 1)
        gfx_glow(vy, (float)SCREEN_H - (vx + vw), vh, vw, spread, color);
    else
        gfx_glow((float)SCREEN_W - (vy + vh), vx, vh, vw, spread, color);
}

static void r_text(float vx, float vy, float size, int bold, u32 color, int align, const char *s)
{
    if (s_rot == 0)
        text_draw_rot(vx, vy, size, bold, color, align, 0.0f, s);
    else if (s_rot == 1)
        text_draw_rot(vy, (float)SCREEN_H - vx, size, bold, color, align, -90.0f, s);
    else
        text_draw_rot((float)SCREEN_W - vy, vx, size, bold, color, align, 90.0f, s);
}

static void r_tex(const Texture *t, float vx, float vy, float vw, float vh, u32 tint)
{
    gfx_tex_rot(t, vx, vy, vw, vh, s_rot, tint);
}

static void r_grad_h(float vx, float vy, float vw, float vh, u32 left, u32 right)
{
    if (s_rot == 0)
        gfx_gradient_h(vx, vy, vw, vh, left, right);
    else if (s_rot == 1)
        gfx_gradient_v(vy, (float)SCREEN_H - (vx + vw), vh, vw, right, left);
    else
        gfx_gradient_v((float)SCREEN_W - (vy + vh), vx, vh, vw, left, right);
}

static void r_grad_v(float vx, float vy, float vw, float vh, u32 top, u32 bot)
{
    if (s_rot == 0)
        gfx_gradient_v(vx, vy, vw, vh, top, bot);
    else if (s_rot == 1)
        gfx_gradient_h(vy, (float)SCREEN_H - (vx + vw), vh, vw, top, bot);
    else
        gfx_gradient_h((float)SCREEN_W - (vy + vh), vx, vh, vw, bot, top);
}

static void r_pt(float vx, float vy, float *px, float *py)
{
    if (s_rot == 0) {
        *px = vx; *py = vy;
    } else if (s_rot == 1) {
        *px = vy; *py = (float)SCREEN_H - vx;
    } else {
        *px = (float)SCREEN_W - vy; *py = vx;
    }
}

static void r_quad(const float *vxy, const u32 *colors)
{
    float pxy[8];
    for (int i = 0; i < 4; i++)
        r_pt(vxy[i * 2], vxy[i * 2 + 1], &pxy[i * 2], &pxy[i * 2 + 1]);
    gfx_quad(pxy, colors);
}

static u32 remap_dpad(u32 pressed)
{
    if (s_rot == 0)
        return pressed;
    u32 out = pressed & ~(PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT);
    if (s_rot == 1) { /* CW: D-pad at top */
        if (pressed & PSP_CTRL_UP)    out |= PSP_CTRL_RIGHT;
        if (pressed & PSP_CTRL_DOWN)  out |= PSP_CTRL_LEFT;
        if (pressed & PSP_CTRL_LEFT)  out |= PSP_CTRL_UP;
        if (pressed & PSP_CTRL_RIGHT) out |= PSP_CTRL_DOWN;
    } else { /* CCW: D-pad at bottom */
        if (pressed & PSP_CTRL_UP)    out |= PSP_CTRL_LEFT;
        if (pressed & PSP_CTRL_DOWN)  out |= PSP_CTRL_RIGHT;
        if (pressed & PSP_CTRL_RIGHT) out |= PSP_CTRL_UP;
        if (pressed & PSP_CTRL_LEFT)  out |= PSP_CTRL_DOWN;
    }
    return out;
}

static void books_dir_path(char *out, int out_sz)
{
    snprintf(out, out_sz, "%s/BOOKS", g_root);
}

static void pos_file_path(char *out, int out_sz)
{
    snprintf(out, out_sz, "%s/books.pos", g_data_dir);
}

static int is_txt_name(const char *name)
{
    if (!name || name[0] == '.')
        return 0;
    const char *dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ".txt") == 0;
}

static void make_title(const char *fname, char *out, int out_sz)
{
    snprintf(out, out_sz, "%s", fname);
    char *dot = strrchr(out, '.');
    if (dot)
        *dot = 0;
    for (char *p = out; *p; p++) {
        if (*p == '_')
            *p = ' ';
    }
}

static int book_cmp(const void *a, const void *b)
{
    const BookEntry *ea = (const BookEntry *)a;
    const BookEntry *eb = (const BookEntry *)b;
    return strcasecmp(ea->title, eb->title);
}

static int scan_books(BookEntry *out, int max_n)
{
    char dir[64];
    books_dir_path(dir, sizeof(dir));
    SceUID dfd = sceIoDopen(dir);
    if (dfd < 0)
        return 0;

    int n = 0;
    SceIoDirent ent;
    while (n < max_n) {
        memset(&ent, 0, sizeof(ent));
        if (sceIoDread(dfd, &ent) <= 0)
            break;
        if (FIO_S_ISDIR(ent.d_stat.st_mode))
            continue;
        if (!is_txt_name(ent.d_name))
            continue;
        if (ent.d_stat.st_size <= 0)
            continue;
        if (out) {
            snprintf(out[n].name, sizeof(out[n].name), "%s", ent.d_name);
            make_title(ent.d_name, out[n].title, sizeof(out[n].title));
            out[n].size = (int)ent.d_stat.st_size;
            out[n].saved_off = 0;
        }
        n++;
    }
    sceIoDclose(dfd);

    if (out && n > 1)
        qsort(out, n, sizeof(BookEntry), book_cmp);
    return n;
}

void books_rescan(void)
{
    s_cached_count = scan_books(s_books, MAX_BOOKS);
}

int books_count(void)
{
    if (s_cached_count < 0)
        books_rescan();
    return s_cached_count;
}

const char *books_title(int i)
{
    if (s_cached_count < 0)
        books_rescan();
    return i >= 0 && i < s_cached_count ? s_books[i].title : "";
}

const char *books_name(int i)
{
    if (s_cached_count < 0)
        books_rescan();
    return i >= 0 && i < s_cached_count ? s_books[i].name : "";
}

void books_request_open(const char *name)
{
    snprintf(s_open_name, sizeof(s_open_name), "%s", name ? name : "");
}

/* --- Saved reading positions & prefs (<g_data_dir>/books.pos) --- */

static void load_prefs_and_positions(BookEntry *books, int nbooks)
{
    char path[96];
    pos_file_path(path, sizeof(path));
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return;
    int got = sceIoRead(fd, s_pos_buf, sizeof(s_pos_buf) - 1);
    sceIoClose(fd);
    if (got <= 0)
        return;
    s_pos_buf[got] = 0;

    char *p = s_pos_buf;
    while (*p) {
        char *eol = strchr(p, '\n');
        if (eol)
            *eol = 0;
        char *cr = strchr(p, '\r');
        if (cr)
            *cr = 0;
        char *eq = strrchr(p, '=');
        if (eq) {
            *eq = 0;
            int val = atoi(eq + 1);
            if (strcmp(p, "__theme") == 0) {
                if (val >= 0 && val < THEME_COUNT)
                    s_theme_idx = val;
            } else if (strcmp(p, "__size") == 0) {
                if (val >= 0 && val < SIZE_COUNT)
                    s_size_idx = val;
            } else if (strcmp(p, "__rot") == 0) {
                if (val >= 0 && val < 3)
                    s_rot = val;
            } else if (strcmp(p, "__font") == 0) {
                if (val >= 0 && val < 16)
                    s_font_id = val;
            } else if (strcmp(p, "__serif") == 0) { /* old prefs: Sans/Serif toggle */
                s_font_id = val ? 1 : 0;
            } else if (strcmp(p, "__spacing") == 0) {
                if (val >= 0 && val < 3)
                    s_spacing = val;
            } else if (strcmp(p, "__margin") == 0) {
                if (val >= 0 && val < 3)
                    s_margin = val;
            } else if (strcmp(p, "__justify") == 0) {
                s_justify = (val != 0);
            } else if (strcmp(p, "__chrome") == 0) {
                if (val >= 0 && val < 3)
                    s_chrome = val;
            } else {
                for (int i = 0; i < nbooks; i++) {
                    if (strcmp(p, books[i].name) == 0 && val >= 0 && val < books[i].size) {
                        books[i].saved_off = val;
                        break;
                    }
                }
            }
        }
        if (!eol)
            break;
        p = eol + 1;
    }
}

static void save_prefs_and_positions(const BookEntry *books, int nbooks)
{
    if (nbooks <= 0)
        return;
    char path[96];
    pos_file_path(path, sizeof(path));
    SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
    if (fd < 0)
        return;
    char line[256];
    int n = snprintf(line, sizeof(line),
                     "__theme=%d\n__size=%d\n__rot=%d\n__font=%d\n__spacing=%d\n__margin=%d\n__justify=%d\n__chrome=%d\n",
                     s_theme_idx, s_size_idx, s_rot, s_font_id, s_spacing, s_margin, s_justify, s_chrome);
    sceIoWrite(fd, line, n);
    for (int i = 0; i < nbooks; i++) {
        if (books[i].saved_off > 0) {
            n = snprintf(line, sizeof(line), "%s=%d\n", books[i].name, books[i].saved_off);
            if (n > 0 && n < (int)sizeof(line))
                sceIoWrite(fd, line, n);
        }
    }
    sceIoClose(fd);
}

/* --- Per-book dog-ear bookmarks (<g_data_dir>/books.bmk) --- */

static void bmk_file_path(char *out, int out_sz)
{
    snprintf(out, out_sz, "%s/books.bmk", g_data_dir);
}

static void load_bookmarks(const char *book_name)
{
    s_nbmks = 0;
    char path[96];
    bmk_file_path(path, sizeof(path));
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return;
    static char buf[4096];
    int got = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (got <= 0)
        return;
    buf[got] = 0;
    char *p = buf;
    while (*p) {
        char *eol = strchr(p, '\n');
        if (eol) *eol = 0;
        char *cr = strchr(p, '\r');
        if (cr) *cr = 0;
        char *eq = strrchr(p, '=');
        if (eq) {
            *eq = 0;
            if (strcmp(p, book_name) == 0) {
                char *q = eq + 1;
                while (*q && s_nbmks < MAX_BMKS) {
                    int off = atoi(q);
                    if (off >= 0 && off < s_text_len)
                        s_bmks[s_nbmks++] = off;
                    char *comma = strchr(q, ',');
                    if (!comma) break;
                    q = comma + 1;
                }
                break;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static void save_bookmarks(const char *book_name)
{
    char path[96];
    bmk_file_path(path, sizeof(path));
    static char old_buf[4096];
    int old_len = 0;
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd >= 0) {
        old_len = sceIoRead(fd, old_buf, sizeof(old_buf) - 1);
        sceIoClose(fd);
        if (old_len < 0) old_len = 0;
    }
    old_buf[old_len] = 0;

    fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
    if (fd < 0)
        return;
    char *p = old_buf;
    while (*p) {
        char *eol = strchr(p, '\n');
        if (eol) *eol = 0;
        char *cr = strchr(p, '\r');
        if (cr) *cr = 0;
        char *eq = strrchr(p, '=');
        if (eq) {
            *eq = 0;
            if (strcmp(p, book_name) != 0) {
                char out[256];
                int n = snprintf(out, sizeof(out), "%s=%s\n", p, eq + 1);
                if (n > 0 && n < (int)sizeof(out))
                    sceIoWrite(fd, out, n);
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (s_nbmks > 0) {
        char out[384];
        int n = snprintf(out, sizeof(out), "%s=", book_name);
        for (int i = 0; i < s_nbmks && n < (int)sizeof(out) - 14; i++)
            n += snprintf(out + n, sizeof(out) - n, "%s%d", i > 0 ? "," : "", s_bmks[i]);
        if (n < (int)sizeof(out) - 1) {
            out[n++] = '\n';
            sceIoWrite(fd, out, n);
        }
    }
    sceIoClose(fd);
}

static int page_bookmark_idx(void)
{
    for (int i = 0; i < s_nbmks; i++) {
        if (s_bmks[i] >= s_cur_off && s_bmks[i] < s_page_end)
            return i;
    }
    return -1;
}

static int toggle_bookmark(const char *book_name)
{
    int idx = page_bookmark_idx();
    if (idx >= 0) {
        for (int i = idx; i + 1 < s_nbmks; i++)
            s_bmks[i] = s_bmks[i + 1];
        s_nbmks--;
        save_bookmarks(book_name);
        return 0;
    }
    if (s_nbmks >= MAX_BMKS)
        return -1;
    int ins = 0;
    while (ins < s_nbmks && s_bmks[ins] < s_cur_off)
        ins++;
    for (int i = s_nbmks; i > ins; i--)
        s_bmks[i] = s_bmks[i - 1];
    s_bmks[ins] = s_cur_off;
    s_nbmks++;
    save_bookmarks(book_name);
    return 1;
}

static void bookmark_snippet(int off, char *out, int out_sz)
{
    int p = off;
    while (p < s_text_len && (s_text[p] == ' ' || s_text[p] == '\n' || s_text[p] == '\r' || s_text[p] == '\t' || s_text[p] == '#'))
        p++;
    int n = 0;
    while (p < s_text_len && n < out_sz - 1) {
        char c = s_text[p++];
        if (c == '\r') continue;
        if (c == '\n') c = ' ';
        if (c == ' ' && (n == 0 || out[n - 1] == ' ')) continue;
        out[n++] = c;
    }
    out[n] = 0;
}

/* --- Book loading & chapter index --- */

static void free_book(void)
{
    free(s_text);
    s_text = NULL;
    s_text_len = 0;
    free(s_chapters);
    s_chapters = NULL;
    s_nchapters = 0;
    free(s_hist);
    s_hist = NULL;
    s_nhist = 0;
    s_nlines = 0;
    s_cur_off = 0;
    s_page_end = 0;
}

static void index_chapters(void)
{
    s_nchapters = 0;
    if (!s_chapters || !s_text)
        return;
    int pos = 0;
    while (pos < s_text_len && s_nchapters < MAX_CHAPTERS) {
        if (pos + 3 < s_text_len && s_text[pos] == '#' && s_text[pos + 1] == '#' && s_text[pos + 2] == ' ') {
            int tstart = pos + 3;
            int tend = tstart;
            while (tend < s_text_len && s_text[tend] != '\n' && s_text[tend] != '\r')
                tend++;
            int len = tend - tstart;
            while (len > 0 && (s_text[tstart + len - 1] == ' ' || s_text[tstart + len - 1] == '\t'))
                len--;
            if (len > 0) {
                if (len >= (int)sizeof(s_chapters[0].title))
                    len = (int)sizeof(s_chapters[0].title) - 1;
                memcpy(s_chapters[s_nchapters].title, s_text + tstart, len);
                s_chapters[s_nchapters].title[len] = 0;
                s_chapters[s_nchapters].offset = pos;
                s_nchapters++;
            }
            pos = tend;
        }
        while (pos < s_text_len && s_text[pos] != '\n')
            pos++;
        if (pos < s_text_len)
            pos++;
    }
}

static int load_book(const BookEntry *b)
{
    free_book();
    char dir[64], path[220];
    books_dir_path(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/%s", dir, b->name);

    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return 0;

    SceOff sz = sceIoLseek(fd, 0, PSP_SEEK_END);
    sceIoLseek(fd, 0, PSP_SEEK_SET);
    if (sz <= 0 || sz > 6 * 1024 * 1024) { /* cap 6 MB so plenty of RAM stays free */
        sceIoClose(fd);
        return 0;
    }

    s_text = (char *)malloc((size_t)sz + 1);
    if (!s_text) {
        sceIoClose(fd);
        return 0;
    }

    int total = 0;
    while (total < (int)sz) {
        int chunk = (int)sz - total;
        if (chunk > 256 * 1024)
            chunk = 256 * 1024;
        int got = sceIoRead(fd, s_text + total, chunk);
        if (got <= 0)
            break;
        total += got;
    }
    sceIoClose(fd);
    if (total != (int)sz) {
        free_book();
        return 0;
    }
    s_text[total] = 0;
    s_text_len = total;

    /* Strip UTF-8 BOM if present */
    if (s_text_len >= 3 && (u8)s_text[0] == 0xEF && (u8)s_text[1] == 0xBB && (u8)s_text[2] == 0xBF) {
        memmove(s_text, s_text + 3, s_text_len - 2);
        s_text_len -= 3;
    }

    s_chapters = (Chapter *)malloc(sizeof(Chapter) * MAX_CHAPTERS);
    s_hist = (int *)malloc(sizeof(int) * HIST_MAX);
    index_chapters();

    s_cur_off = (b->saved_off >= 0 && b->saved_off < s_text_len) ? b->saved_off : 0;
    return 1;
}

static int current_chapter_idx(int off)
{
    int best = -1;
    for (int i = 0; i < s_nchapters; i++) {
        if (s_chapters[i].offset <= off)
            best = i;
        else
            break;
    }
    return best;
}

/* --- Visible-page-only word wrapper --- */

static void skip_spaces_and_blank_lines(int *pos)
{
    int p = *pos;
    while (p < s_text_len && (s_text[p] == ' ' || s_text[p] == '\t' || s_text[p] == '\r' || s_text[p] == '\n'))
        p++;
    *pos = p;
}

/* Fit a single wrapped line starting at `pos`. Returns number of bytes consumed
 * (not including leading spaces skipped after the break). */
static int wrap_one_line(int start, int line_end, float size, int bold, float max_w,
                         char *out, int out_sz, int *next_pos)
{
    int p = start;
    while (p < line_end && (s_text[p] == ' ' || s_text[p] == '\t'))
        p++;
    if (p >= line_end) {
        out[0] = 0;
        *next_pos = line_end;
        return 0;
    }

    int len = 0;
    int last_space_out = -1;
    int last_space_src = -1;
    int cur = p;

    while (cur < line_end && len < out_sz - 2) {
        char ch = s_text[cur];
        if (ch == '\r') {
            cur++;
            continue;
        }
        /* Read one UTF-8 character; fall back to 1 byte on invalid/truncated Latin-1 sequences
         * so word-wrapping never deadlocks on a blank page. */
        int clen = 1;
        u8 ub = (u8)ch;
        if ((ub & 0xE0) == 0xC0) clen = 2;
        else if ((ub & 0xF0) == 0xE0) clen = 3;
        else if ((ub & 0xF8) == 0xF0) clen = 4;
        if (clen > 1) {
            if (cur + clen > line_end) {
                clen = 1;
            } else {
                for (int k = 1; k < clen; k++) {
                    if (((u8)s_text[cur + k] & 0xC0) != 0x80) {
                        clen = 1;
                        break;
                    }
                }
            }
        }
        if (len + clen >= out_sz - 1)
            break;

        if (ch == ' ' || ch == '\t') {
            /* Collapse multiple spaces to one */
            if (len > 0 && out[len - 1] != ' ') {
                last_space_out = len;
                last_space_src = cur;
                out[len++] = ' ';
                out[len] = 0;
            }
            cur++;
            continue;
        }

        memcpy(out + len, s_text + cur, clen);
        len += clen;
        out[len] = 0;

        float w = text_width(size, bold, out);
        if (w > max_w) {
            if (last_space_out > 0) {
                out[last_space_out] = 0;
                int np = last_space_src + 1;
                while (np < line_end && (s_text[np] == ' ' || s_text[np] == '\t'))
                    np++;
                *next_pos = np;
                return last_space_out;
            } else {
                /* Single very long word: break at previous char */
                if (len > clen) {
                    len -= clen;
                    out[len] = 0;
                    *next_pos = cur;
                    return len;
                }
                cur += clen;
                *next_pos = cur;
                return len;
            }
        }
        cur += clen;
    }

    /* Trim trailing space */
    while (len > 0 && out[len - 1] == ' ')
        out[--len] = 0;
    *next_pos = cur;
    return len;
}

static void layout_page(int start_off)
{
    s_nlines = 0;
    if (!s_text || s_text_len <= 0) {
        s_page_end = 0;
        return;
    }
    if (start_off < 0) start_off = 0;
    if (start_off >= s_text_len) start_off = s_text_len - 1;

    float fsize = s_font_sizes[s_size_idx];
    float lh = s_base_lh[s_size_idx] * s_spacing_mult[s_spacing];
    float hsize = fsize + 0.14f;
    float hlh = lh + 4.5f;
    float max_w = text_max_w();
    float bot = text_bottom();

    /* Measure with the exact active reading font so line-wraps match rendered glyphs */
    font_set_serif(s_font_id != 0);

    int pos = start_off;
    skip_spaces_and_blank_lines(&pos);
    if (pos >= s_text_len) {
        s_page_end = s_text_len;
        return;
    }
    s_cur_off = pos;

    float y = pad_top() + lh * 0.85f;

    while (pos < s_text_len && s_nlines < MAX_LINES) {
        /* Find end of current hard line */
        int eol = pos;
        while (eol < s_text_len && s_text[eol] != '\n')
            eol++;

        int trimmed_end = eol;
        while (trimmed_end > pos && (s_text[trimmed_end - 1] == '\r' || s_text[trimmed_end - 1] == ' ' || s_text[trimmed_end - 1] == '\t'))
            trimmed_end--;

        /* Blank line = paragraph spacing */
        if (trimmed_end == pos) {
            if (s_nlines > 0)
                y += lh * 0.42f;
            pos = (eol < s_text_len) ? eol + 1 : s_text_len;
            if (y > bot)
                break;
            continue;
        }

        /* Heading line: "## Title" (indexed chapter) or "### Title" (subheading) */
        int hlevel = 0;
        if (trimmed_end - pos > 4 && s_text[pos] == '#' && s_text[pos + 1] == '#' &&
            s_text[pos + 2] == '#' && s_text[pos + 3] == ' ')
            hlevel = 3;
        else if (trimmed_end - pos > 3 && s_text[pos] == '#' && s_text[pos + 1] == '#' && s_text[pos + 2] == ' ')
            hlevel = 2;
        if (hlevel) {
            float hs = (hlevel == 2) ? hsize : (fsize + 0.04f);
            float hl = (hlevel == 2) ? hlh : (lh + 1.5f);
            if (s_nlines > 0) {
                /* If near the bottom of the page, start heading cleanly on next page */
                if (y + hl * 1.4f > bot)
                    break;
                y += lh * (hlevel == 2 ? 0.55f : 0.30f);
            }
            int hpos = pos + hlevel + 1;
            int first_hline = 1;
            while (hpos < trimmed_end && s_nlines < MAX_LINES) {
                if (y > bot)
                    break;
                int np = hpos;
                PageLine *pl = &s_lines[s_nlines];
                int n = wrap_one_line(hpos, trimmed_end, hs, 1, max_w, pl->text, sizeof(pl->text), &np);
                if (n <= 0)
                    break;
                pl->y = y;
                pl->size = hs;
                pl->bold = 1;
                pl->is_heading = (hlevel == 2) ? (first_hline ? 1 : 2) : (first_hline ? 3 : 4);
                pl->justify = 0;
                s_nlines++;
                first_hline = 0;
                y += hl;
                hpos = np;
            }
            if (hpos < trimmed_end) {
                pos = hpos;
                break;
            }
            y += lh * (hlevel == 2 ? 0.25f : 0.10f);
            pos = (eol < s_text_len) ? eol + 1 : s_text_len;
            continue;
        }

        /* Regular paragraph line */
        int ppos = pos;
        while (ppos < trimmed_end && s_nlines < MAX_LINES) {
            if (y > bot)
                break;
            int np = ppos;
            PageLine *pl = &s_lines[s_nlines];
            int n = wrap_one_line(ppos, trimmed_end, fsize, 0, max_w, pl->text, sizeof(pl->text), &np);
            if (n <= 0)
                break;
            pl->y = y;
            pl->size = fsize;
            pl->bold = 0;
            pl->is_heading = 0;
            pl->justify = (np < trimmed_end) ? 1 : 0;
            s_nlines++;
            y += lh;
            ppos = np;
        }
        if (ppos < trimmed_end) {
            pos = ppos;
            break;
        }
        pos = (eol < s_text_len) ? eol + 1 : s_text_len;
    }

    s_page_end = pos;
    skip_spaces_and_blank_lines(&s_page_end);
}

static int find_prev_fallback(int cur_off)
{
    if (cur_off <= 0)
        return 0;
    /* Approximate chars per page based on font size & spacing */
    static const int est_chars[SIZE_COUNT] = { 780, 640, 500, 360 };
    int target = cur_off - est_chars[s_size_idx];
    if (target <= 0)
        return 0;
    /* Snap backwards slightly to a word/newline boundary */
    int p = target;
    while (p > 0 && p > target - 60 && s_text[p] != '\n' && s_text[p] != ' ')
        p--;
    if (p > 0 && (s_text[p] == '\n' || s_text[p] == ' '))
        p++;
    /* Skip UTF-8 continuation bytes */
    while (p < s_text_len && ((u8)s_text[p] & 0xC0) == 0x80)
        p++;
    return p;
}

/* --- Drawing helpers --- */

static int local_hm(int *hh, int *mm)
{
    ScePspDateTime now;
    if (sceRtcGetCurrentClockLocalTime(&now) >= 0) {
        *hh = now.hour;
        *mm = now.minute;
        return 1;
    }
    int tz = 0, dst = 0;
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_TIMEZONE, &tz);
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_DAYLIGHTSAVINGS, &dst);
    if (sceRtcGetCurrentClock(&now, tz + (dst ? 60 : 0)) >= 0) {
        *hh = now.hour;
        *mm = now.minute;
        return 1;
    }
    return 0;
}

static void draw_justified_line(float x, float y, float size, int bold, u32 color, float max_w, const char *line)
{
    if (!s_justify) {
        r_text(x, y, size, bold, color, ALIGN_LEFT, line);
        return;
    }
    const char *ws[96];
    int wl[96];
    int nw = 0;
    const char *p = line;
    while (*p && nw < 96) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *st = p;
        while (*p && *p != ' ') p++;
        ws[nw] = st;
        wl[nw] = (int)(p - st);
        nw++;
    }
    if (nw < 3) {
        r_text(x, y, size, bold, color, ALIGN_LEFT, line);
        return;
    }
    float full_w = text_width(size, bold, line);
    float space_w = text_width(size, bold, " ");
    if (space_w < 1.5f) space_w = 2.5f;
    if (full_w < max_w * 0.72f || full_w >= max_w) {
        r_text(x, y, size, bold, color, ALIGN_LEFT, line);
        return;
    }
    float ww[96], words_sum = 0.0f;
    char wbuf[96];
    for (int i = 0; i < nw; i++) {
        int l = wl[i] < (int)sizeof(wbuf) - 1 ? wl[i] : (int)sizeof(wbuf) - 1;
        memcpy(wbuf, ws[i], l);
        wbuf[l] = 0;
        ww[i] = text_width(size, bold, wbuf);
        words_sum += ww[i];
    }
    float gap = (max_w - words_sum) / (float)(nw - 1);
    if (gap <= space_w * 0.85f || gap > space_w * 2.15f) {
        r_text(x, y, size, bold, color, ALIGN_LEFT, line);
        return;
    }
    float cx = x;
    for (int i = 0; i < nw; i++) {
        int l = wl[i] < (int)sizeof(wbuf) - 1 ? wl[i] : (int)sizeof(wbuf) - 1;
        memcpy(wbuf, ws[i], l);
        wbuf[l] = 0;
        r_text(cx, y, size, bold, color, ALIGN_LEFT, wbuf);
        cx += ww[i] + gap;
    }
}

static void draw_page_lines(const PageLine *lines, int nlines, float ox, u8 alpha,
                            const ReaderTheme *th, float px_m, float max_w)
{
    if (alpha == 0)
        return;
    font_set_serif(s_font_id != 0);
    u32 ac = COLOR_ALPHA(reader_accent(), alpha);
    for (int i = 0; i < nlines; i++) {
        const PageLine *pl = &lines[i];
        u32 col = COLOR_ALPHA(pl->is_heading ? th->heading : th->fg, alpha);
        if (pl->justify && !pl->is_heading)
            draw_justified_line(px_m + ox, pl->y, pl->size, pl->bold, col, max_w, pl->text);
        else
            r_text(px_m + ox, pl->y, pl->size, pl->bold, col, ALIGN_LEFT, pl->text);
        int this_h2 = (pl->is_heading == 1 || pl->is_heading == 2);
        int next_cont = (i + 1 < nlines && lines[i + 1].is_heading == 2);
        if (this_h2 && !next_cont)
            r_rect(px_m + ox, pl->y + 4.5f, 44.0f, 1.5f, ac);
    }
}

/* --- Dictionary / word lookup mode --- */

static int word_char_len(const char *s, int i, int n)
{
    u8 c = (u8)s[i];
    if (isalnum(c))
        return 1;
    if ((c == '\'' || c == '-') && i + 1 < n && isalnum((u8)s[i + 1]))
        return 1;
    /* UTF-8 curly apostrophe U+2019/U+2018 between letters */
    if (c == 0xE2 && i + 3 < n && (u8)s[i + 1] == 0x80 &&
        ((u8)s[i + 2] == 0x99 || (u8)s[i + 2] == 0x98) && isalnum((u8)s[i + 3]))
        return 3;
    return 0;
}

/* Rebuild word boxes for the visible page, mirroring draw_page_lines() so the
 * highlight sits exactly around each word (including justified spacing). */
static void build_page_words(void)
{
    s_npwords = 0;
    if (!s_text)
        return;
    font_set_serif(s_font_id != 0);
    float px = pad_x();
    float max_w = text_max_w();

    for (int li = 0; li < s_nlines; li++) {
        const PageLine *pl = &s_lines[li];
        int sp[96], sl[96], nw = 0;
        int m = (int)strlen(pl->text);
        int p = 0;
        while (p < m && nw < 96) {
            while (p < m && !isalnum((u8)pl->text[p]))
                p++;
            if (p >= m)
                break;
            int st = p;
            while (p < m) {
                int cl = word_char_len(pl->text, p, m);
                if (!cl)
                    break;
                p += cl;
            }
            sp[nw] = st;
            sl[nw] = p - st;
            nw++;
        }
        if (nw <= 0)
            continue;
        if (s_npwords + nw > MAX_PAGE_WORDS)
            nw = MAX_PAGE_WORDS - s_npwords;
        if (nw <= 0)
            break;

        float ww[96];
        int justified = 0;
        float gap = 0.0f;
        if (pl->justify && !pl->is_heading && s_justify && nw >= 3) {
            float full_w = text_width(pl->size, pl->bold, pl->text);
            float space_w = text_width(pl->size, pl->bold, " ");
            if (space_w < 1.5f)
                space_w = 2.5f;
            if (!(full_w < max_w * 0.72f || full_w >= max_w)) {
                float sum = 0.0f;
                char wb[LINE_BUF_SZ];
                for (int i = 0; i < nw; i++) {
                    int l = sl[i] < (int)sizeof(wb) - 1 ? sl[i] : (int)sizeof(wb) - 1;
                    memcpy(wb, pl->text + sp[i], (size_t)l);
                    wb[l] = 0;
                    ww[i] = text_width(pl->size, pl->bold, wb);
                    sum += ww[i];
                }
                gap = (max_w - sum) / (float)(nw - 1);
                if (!(gap <= space_w * 0.85f || gap > space_w * 2.15f))
                    justified = 1;
            }
        }

        if (justified) {
            float cx = px;
            for (int i = 0; i < nw; i++) {
                PageWord *pw = &s_pwords[s_npwords++];
                pw->line = (short)li;
                pw->start = (short)sp[i];
                pw->len = (short)sl[i];
                pw->x = cx;
                pw->w = ww[i];
                cx += ww[i] + gap;
            }
        } else {
            char prefix[LINE_BUF_SZ];
            for (int i = 0; i < nw; i++) {
                int l = sl[i] < 64 ? sl[i] : 64;
                char wb[72];
                memcpy(wb, pl->text + sp[i], (size_t)l);
                wb[l] = 0;
                memcpy(prefix, pl->text, (size_t)sp[i]);
                prefix[sp[i]] = 0;
                float wx = px + (sp[i] > 0 ? text_width(pl->size, pl->bold, prefix) : 0.0f);
                PageWord *pw = &s_pwords[s_npwords++];
                pw->line = (short)li;
                pw->start = (short)sp[i];
                pw->len = (short)sl[i];
                pw->x = wx;
                pw->w = text_width(pl->size, pl->bold, wb);
            }
        }
    }
}

/* Wrap the definition into panel-width lines (senses separated by '\n'). */
static void def_wrap(const char *body)
{
    s_def_nlines = 0;
    s_def_trunc = 0;
    float max_w = v_w() - 20.0f - 20.0f;
    float size = LOOKUP_BODY_SIZE;
    const char *p = body;
    while (*p) {
        const char *e = strchr(p, '\n');
        int plen = e ? (int)(e - p) : (int)strlen(p);
        char line[DEF_WRAP_LEN];
        line[0] = 0;
        int ll = 0;
        int i = 0;
        while (i < plen) {
            while (i < plen && (p[i] == ' ' || p[i] == '\t'))
                i++;
            if (i >= plen)
                break;
            int ws = i;
            while (i < plen && p[i] != ' ' && p[i] != '\t')
                i++;
            int wl = i - ws;
            if (wl > DEF_WRAP_LEN - 1)
                wl = DEF_WRAP_LEN - 1;
            char word[DEF_WRAP_LEN];
            char cand[DEF_WRAP_LEN];
            memcpy(word, p + ws, (size_t)wl);
            word[wl] = 0;
            if (ll > 0)
                snprintf(cand, sizeof(cand), "%s %s", line, word);
            else
                snprintf(cand, sizeof(cand), "%s", word);
            if (text_width(size, 0, cand) <= max_w) {
                snprintf(line, sizeof(line), "%s", cand);
                ll = (int)strlen(line);
                continue;
            }
            if (ll > 0) {
                if (s_def_nlines >= MAX_DEF_WRAP) {
                    s_def_trunc = 1;
                    break;
                }
                snprintf(s_def_wrapped[s_def_nlines++], DEF_WRAP_LEN, "%s", line);
                line[0] = 0;
                ll = 0;
            }
            int wl2 = (int)strlen(word);
            while (wl2 > 1 && text_width(size, 0, word) > max_w)
                word[--wl2] = 0;
            snprintf(line, sizeof(line), "%s", word);
            ll = wl2;
        }
        if (ll > 0) {
            if (s_def_nlines >= MAX_DEF_WRAP) {
                s_def_trunc = 1;
                break;
            }
            snprintf(s_def_wrapped[s_def_nlines++], DEF_WRAP_LEN, "%s", line);
        }
        if (s_def_trunc || !e)
            break;
        p = e + 1;
    }
    if (s_def_trunc && s_def_nlines > 0) {
        char *last = s_def_wrapped[s_def_nlines - 1];
        int len = (int)strlen(last);
        while (len > 0) {
            char tmp[DEF_WRAP_LEN];
            snprintf(tmp, sizeof(tmp), "%.*s...", len, last);
            if (text_width(size, 0, tmp) <= max_w) {
                snprintf(last, DEF_WRAP_LEN, "%s", tmp);
                break;
            }
            len--;
        }
    }
}

static void lookup_refresh(void)
{
    s_def_state = 0;
    s_def_nlines = 0;
    s_def_trunc = 0;
    s_def_text[0] = 0;
    s_def_base[0] = 0;
    s_def_head[0] = 0;
    if (!s_lookup || s_word_sel < 0 || s_word_sel >= s_npwords)
        return;
    const PageWord *pw = &s_pwords[s_word_sel];
    const PageLine *pl = &s_lines[pw->line];
    int l = pw->len;
    if (l > (int)sizeof(s_def_head) - 1)
        l = (int)sizeof(s_def_head) - 1;
    memcpy(s_def_head, pl->text + pw->start, (size_t)l);
    s_def_head[l] = 0;

    int r = dict_lookup(s_def_head, s_def_text, sizeof(s_def_text), s_def_base, sizeof(s_def_base));
    if (r > 0) {
        s_def_state = 1;
        def_wrap(s_def_text);
    } else if (r < 0) {
        s_def_state = 3;
        def_wrap("Dictionary not found.\nPut dictionary.dat in PSP5/.");
    } else {
        s_def_state = 2;
        def_wrap("No definition found.");
    }
}

static void lookup_exit(void)
{
    s_lookup = 0;
    s_npwords = 0;
    s_word_sel = 0;
    s_def_nlines = 0;
    s_def_state = 0;
}

static int lookup_enter(void)
{
    if (!dict_ready())
        return 0;
    s_lookup = 1;
    s_turn_anim = 0.0f;
    s_prev_nlines = 0;
    s_word_sel = 0;
    build_page_words();
    if (s_npwords <= 0) {
        lookup_exit();
        return 0;
    }
    lookup_refresh();
    return 1;
}

static int lookup_move_word(int dir)
{
    int ns = s_word_sel + dir;
    if (ns < 0 || ns >= s_npwords)
        return 0;
    s_word_sel = ns;
    lookup_refresh();
    return 1;
}

static int lookup_move_line(int dir)
{
    if (s_npwords <= 0 || s_word_sel < 0 || s_word_sel >= s_npwords)
        return 0;
    const PageWord *cur = &s_pwords[s_word_sel];
    int target_line = cur->line + dir;
    int found_any = 0;
    while (target_line >= 0 && target_line < s_nlines) {
        for (int i = 0; i < s_npwords; i++) {
            if (s_pwords[i].line == target_line) {
                found_any = 1;
                break;
            }
        }
        if (found_any)
            break;
        target_line += dir;
    }
    if (!found_any)
        return 0;
    float cx = cur->x + cur->w * 0.5f;
    int best = -1;
    float bestd = 1e9f;
    for (int i = 0; i < s_npwords; i++) {
        if (s_pwords[i].line != target_line)
            continue;
        float mx = s_pwords[i].x + s_pwords[i].w * 0.5f;
        float d = mx > cx ? mx - cx : cx - mx;
        if (d < bestd) {
            bestd = d;
            best = i;
        }
    }
    if (best < 0 || best == s_word_sel)
        return 0;
    s_word_sel = best;
    lookup_refresh();
    return 1;
}

static int lookup_turn_page(int dir)
{
    if (dir > 0) {
        if (s_page_end >= s_text_len)
            return 0;
        if (s_hist && s_nhist < HIST_MAX)
            s_hist[s_nhist++] = s_cur_off;
        s_prev_nlines = 0;
        s_turn_anim = 0.0f;
        layout_page(s_page_end);
        build_page_words();
        s_word_sel = 0;
    } else {
        int prev = -1;
        if (s_nhist > 0 && s_hist)
            prev = s_hist[--s_nhist];
        else if (s_cur_off > 0)
            prev = find_prev_fallback(s_cur_off);
        if (prev < 0)
            return 0;
        s_prev_nlines = 0;
        s_turn_anim = 0.0f;
        layout_page(prev);
        build_page_words();
        s_word_sel = s_npwords > 0 ? s_npwords - 1 : 0;
    }
    if (s_npwords <= 0) {
        lookup_refresh();
        return 0;
    }
    lookup_refresh();
    return 1;
}

static void draw_lookup_highlight(const ReaderTheme *th)
{
    if (!s_lookup || s_word_sel < 0 || s_word_sel >= s_npwords)
        return;
    const PageWord *pw = &s_pwords[s_word_sel];
    const PageLine *pl = &s_lines[pw->line];
    font_set_serif(s_font_id != 0);
    float top = pl->y - pl->size * 12.6f - 1.0f;
    float bot = pl->y + pl->size * 3.4f + 1.0f;
    u32 fill = COLOR_ALPHA(reader_accent(), is_light_theme() ? 84 : 92);
    r_round_rect(pw->x - 2.0f, top, pw->w + 4.0f, bot - top, 3.0f, fill);
    r_rect(pw->x - 1.0f, bot - 1.5f, pw->w + 2.0f, 1.5f, COLOR_ALPHA(reader_accent(), 230));
    char wb[LINE_BUF_SZ];
    int l = pw->len;
    if (l > (int)sizeof(wb) - 1)
        l = (int)sizeof(wb) - 1;
    memcpy(wb, pl->text + pw->start, (size_t)l);
    wb[l] = 0;
    r_text(pw->x, pl->y, pl->size, pl->bold, th->heading, ALIGN_LEFT, wb);
}

static void draw_lookup_panel(const ReaderTheme *th)
{
    if (!s_lookup || s_word_sel < 0 || s_word_sel >= s_npwords)
        return;
    const PageWord *pw = &s_pwords[s_word_sel];
    const PageLine *pl = &s_lines[pw->line];
    float vw = v_w(), vh = v_h();
    const float ps = LOOKUP_BODY_SIZE, lh = LOOKUP_LINE_H, hs = LOOKUP_HEAD_SIZE;
    const float pad_x = 10.0f, pad_top = 8.0f, pad_bot = 7.0f;
    const float head_h = 17.0f;
    float pw_box = vw - 20.0f;
    float px = 10.0f;
    float inner_w = pw_box - pad_x * 2.0f;

    float wy_top = pl->y - pl->size * 12.6f;
    float wy_bot = pl->y + pl->size * 3.4f;
    float top_limit = 4.0f;
    float bot_limit = vh - 23.0f;
    float avail_above = wy_top - 6.0f - top_limit;
    float avail_below = bot_limit - 6.0f - wy_bot;
    int place_above = (wy_top > vh * 0.5f);
    float avail = place_above ? avail_above : avail_below;
    int n = s_def_nlines;
    float natural_h = pad_top + head_h + n * lh + pad_bot;
    if (natural_h > avail) {
        float other = place_above ? avail_below : avail_above;
        if (other > avail) {
            place_above = !place_above;
            avail = other;
        }
    }
    int max_lines = (int)((avail - pad_top - head_h - pad_bot) / lh);
    if (max_lines < 1)
        max_lines = 1;
    if (max_lines > n)
        max_lines = n;
    if (max_lines > MAX_DEF_WRAP)
        max_lines = MAX_DEF_WRAP;
    float ph = pad_top + head_h + max_lines * lh + pad_bot;
    float py = place_above ? (wy_top - 6.0f - ph) : (wy_bot + 6.0f);
    if (py < 2.0f)
        py = 2.0f;
    if (py + ph > vh - 2.0f)
        py = vh - 2.0f - ph;

    r_round_rect(px, py, pw_box, ph, 8.0f, COLOR_ALPHA(th->panel, 255));
    r_ring(px, py, pw_box, ph, 8.0f, th->rule);

    /* Heading: highlighted word (original case) + base headword when inflected */
    char head[96];
    char base_txt[72] = "";
    int base_diff = (s_def_base[0] && strcasecmp(s_def_base, s_def_head) != 0);
    if (base_diff)
        snprintf(base_txt, sizeof(base_txt), "  from %s", s_def_base);
    float hx = px + pad_x;
    float hy = py + pad_top + 8.5f;
    float base_w = base_diff ? text_width(0.43f, 0, base_txt) : 0.0f;
    float head_avail = inner_w - base_w;
    if (head_avail < 40.0f) {
        base_w = 0.0f;
        base_txt[0] = 0;
        head_avail = inner_w;
    }
    text_ellipsis(head, sizeof(head), s_def_head, hs, head_avail);
    r_text(hx, hy, hs, 1, th->heading, ALIGN_LEFT, head);
    if (base_txt[0]) {
        float hw = text_width(hs, 1, head);
        r_text(hx + hw, hy, 0.43f, 0, th->dim, ALIGN_LEFT, base_txt);
    }
    r_rect(hx, py + pad_top + head_h - 5.0f, 26.0f, 1.5f, reader_accent());

    /* Definition lines */
    float by = py + pad_top + head_h + 8.5f;
    for (int i = 0; i < max_lines && i < s_def_nlines; i++) {
        char line[DEF_WRAP_LEN + 8];
        int more = (i == max_lines - 1) && ((max_lines < s_def_nlines) || s_def_trunc);
        if (more) {
            snprintf(line, sizeof(line), "%s ...", s_def_wrapped[i]);
            if (text_width(ps, 0, line) > inner_w)
                text_ellipsis(line, sizeof(line), s_def_wrapped[i], ps, inner_w);
        } else {
            snprintf(line, sizeof(line), "%s", s_def_wrapped[i]);
        }
        u32 col = (s_def_state == 1) ? th->fg : th->dim;
        r_text(px + pad_x, by + i * lh, ps, 0, col, ALIGN_LEFT, line);
    }

    /* Controls hint pill */
    const char *hint = "D-Pad Move  ·  L/R Page  ·  O Done";
    float hint_sz = text_fit(0.40f, 0.32f, 0, vw - 24.0f, hint);
    float hw2 = text_width(hint_sz, 0, hint) + 18.0f;
    float hy2 = vh - 20.0f;
    r_round_rect((vw - hw2) * 0.5f, hy2, hw2, 17.0f, 8.5f, th->panel);
    r_ring((vw - hw2) * 0.5f, hy2, hw2, 17.0f, 8.5f, th->rule);
    r_text(vw * 0.5f, hy2 + 12.0f, hint_sz, 0, th->dim, ALIGN_CENTER, hint);
}

static void draw_dogear(const ReaderTheme *th, float vw)
{
    const float s = 22.0f;
    u32 under = is_light_theme() ? RGBA(206, 196, 178, 255)
              : (s_theme_idx == 1) ? RGBA(18, 14, 10, 255)
              : RGBA(6, 8, 10, 255);
    u32 flap  = is_light_theme() ? RGBA(252, 249, 242, 255)
              : (s_theme_idx == 1) ? RGBA(56, 46, 34, 255)
              : RGBA(48, 52, 60, 255);
    u32 shd   = RGBA(0, 0, 0, is_light_theme() ? 38 : 65);

    /* Outer corner behind fold */
    float tri_out[8] = { vw - s, 0, vw, 0, vw, s, vw, s };
    u32 c_out[4] = { under, under, under, under };
    r_quad(tri_out, c_out);

    /* Subtle cast shadow beneath the folded flap */
    float tri_shd[8] = { vw - s - 2.0f, 0, vw - s - 2.0f, s + 2.0f, vw, s + 2.0f, vw, s + 2.0f };
    u32 c_shd[4] = { shd, shd, shd, shd };
    r_quad(tri_shd, c_shd);

    /* Folded paper triangle flap */
    float tri_flp[8] = { vw - s, 0, vw - s, s, vw, s, vw, s };
    u32 c_flp[4] = { flap, flap, flap, flap };
    r_quad(tri_flp, c_flp);

    /* Delicate bookmark ribbon notch along fold edge */
    r_rect(vw - s, 0, 2.0f, s, reader_accent());
    r_rect(vw - s, s - 1.5f, s, 1.5f, COLOR_ALPHA(th->rule, 200));
}

static void draw_reader_frame(const BookEntry *book, int menu_open, int menu_tab,
                              int chap_sel, int chap_scroll, int bmk_sel, int opt_sel,
                              const char *toast)
{
    const ReaderTheme *th = &s_themes[s_theme_idx];
    float vw = v_w(), vh = v_h();
    float px_m = pad_x(), max_w = text_max_w(), bot = text_bottom(), fy = footer_y();

    gfx_begin(th->bg);

    /* Subtle physical spine & page-edge depth on warm paper/sepia themes */
    if (is_light_theme() || s_theme_idx == 1) {
        u8 a_sp = is_light_theme() ? 16 : 22;
        r_grad_h(0, 0, 14.0f, vh, RGBA(32, 24, 14, a_sp), RGBA(32, 24, 14, 0));
        r_grad_h(vw - 5.0f, 0, 5.0f, vh, RGBA(32, 24, 14, 0), RGBA(32, 24, 14, 9));
    }

    /* Smooth ~120ms page-turn slide & crossfade */
    if (s_turn_anim > 0.001f && s_prev_nlines > 0) {
        float ease = s_turn_anim * s_turn_anim;
        float out_ox = -(float)s_turn_dir * 16.0f * (1.0f - ease);
        float in_ox  =  (float)s_turn_dir * 16.0f * ease;
        u8 a_out = (u8)(255.0f * ease);
        u8 a_in  = (u8)(255.0f * (1.0f - ease));
        draw_page_lines(s_prev_lines, s_prev_nlines, out_ox, a_out, th, px_m, max_w);
        draw_page_lines(s_lines, s_nlines, in_ox, a_in, th, px_m, max_w);
    } else {
        draw_page_lines(s_lines, s_nlines, 0.0f, 255, th, px_m, max_w);
    }

    if (s_lookup && !menu_open && s_turn_anim <= 0.001f)
        draw_lookup_highlight(th);

    /* Crisp dog-ear fold when this page is bookmarked */
    if (page_bookmark_idx() >= 0)
        draw_dogear(th, vw);

    /* Switch back to crisp Sans for UI chrome */
    font_set_serif(0);

    int cidx = current_chapter_idx(s_cur_off);
    const char *chap_lbl = (cidx >= 0) ? s_chapters[cidx].title : book->title;
    int starts_with_heading = (s_nlines > 0 && s_lines[0].is_heading);

    /* Standard chrome: quiet running header (hidden on chapter-opening pages) */
    if (s_chrome == 0 && !starts_with_heading) {
        u32 hcol = COLOR_ALPHA(th->dim, 175);
        if (s_rot == 0) {
            char hfit[64], cfit[64];
            float hr_x = page_bookmark_idx() >= 0 ? vw - px_m - 12.0f : vw - px_m;
            text_ellipsis(hfit, sizeof(hfit), book->title, 0.40f, max_w * 0.44f);
            text_ellipsis(cfit, sizeof(cfit), chap_lbl, 0.40f, max_w * 0.46f);
            r_text(px_m, 14.0f, 0.40f, 0, hcol, ALIGN_LEFT, hfit);
            r_text(hr_x, 14.0f, 0.40f, 0, hcol, ALIGN_RIGHT, cfit);
        } else {
            char cfit[64];
            text_ellipsis(cfit, sizeof(cfit), chap_lbl, 0.40f, max_w - 28.0f);
            r_text(vw / 2.0f, 14.0f, 0.40f, 0, hcol, ALIGN_CENTER, cfit);
        }
    }

    /* Standard & Minimal chrome: progress bar + Kindle "time left in chapter" footer */
    if (s_chrome != 2) {
        float pct = (s_text_len > 0) ? (float)s_page_end / (float)s_text_len : 0.0f;
        if (pct > 1.0f) pct = 1.0f;
        if (pct < 0.0f) pct = 0.0f;
        r_rect(0, vh - 2, vw, 2, th->rule);
        r_rect(0, vh - 2, vw * pct, 2, reader_accent());

        r_rect(px_m, bot + 5.0f, max_w, 1.0f, th->rule);

        int has_next_ch = (cidx >= 0 && cidx + 1 < s_nchapters);
        int ch_end = has_next_ch ? s_chapters[cidx + 1].offset : s_text_len;
        int rem_chars = ch_end - s_page_end;
        if (rem_chars < 0) rem_chars = 0;
        int mins_left = (rem_chars + 1349) / 1350; /* ~225 wpm */
        char time_lbl[32];
        if (rem_chars <= 0)
            snprintf(time_lbl, sizeof(time_lbl), has_next_ch ? "End of ch" : "Done");
        else if (mins_left <= 1)
            snprintf(time_lbl, sizeof(time_lbl), "< 1m left");
        else if (mins_left >= 60)
            snprintf(time_lbl, sizeof(time_lbl), "%dh %dm left", mins_left / 60, mins_left % 60);
        else
            snprintf(time_lbl, sizeof(time_lbl), has_next_ch ? "%dm left in ch" : "%dm left", mins_left);

        int hh = 0, mm = 0;
        int bat = scePowerGetBatteryLifePercent();
        int ipct = (int)(pct * 100.0f + 0.5f);
        if (ipct > 100) ipct = 100;
        char right_lbl[56];
        if (local_hm(&hh, &mm)) {
            if (s_rot == 0 && bat >= 0 && bat <= 100)
                snprintf(right_lbl, sizeof(right_lbl), "%d%%  ·  %d%% bat  ·  %02d:%02d", ipct, bat, hh, mm);
            else
                snprintf(right_lbl, sizeof(right_lbl), "%d%%  ·  %02d:%02d", ipct, hh, mm);
        } else {
            snprintf(right_lbl, sizeof(right_lbl), "%d%%", ipct);
        }
        float rw = text_width(0.45f, 0, right_lbl);
        char left_fit[48];
        text_ellipsis(left_fit, sizeof(left_fit), time_lbl, 0.45f, max_w - rw - 12.0f);
        r_text(px_m, fy + 11.0f, 0.45f, 0, th->dim, ALIGN_LEFT, left_fit);
        r_text(vw - px_m, fy + 11.0f, 0.45f, 0, th->dim, ALIGN_RIGHT, right_lbl);
    }

    /* Transient toast anchored at top-center (never obscures reading lines) */
    if (!menu_open && toast && toast[0]) {
        float tsz = text_fit(0.46f, 0.32f, 0, vw - 44.0f, toast);
        float tw = text_width(tsz, 0, toast) + 22.0f;
        if (tw > vw - 20.0f) tw = vw - 20.0f;
        float tx = (vw - tw) / 2.0f;
        float ty = 6.0f;
        r_round_rect(tx, ty, tw, 19.0f, 9.5f, th->panel);
        r_ring(tx, ty, tw, 19.0f, 9.5f, th->rule);
        r_text(vw / 2.0f, ty + 13.0f, tsz, 0, th->heading, ALIGN_CENTER, toast);
    }

    /* Tabbed Reader Drawer (Triangle): Chapters | Bookmarks | Display */
    if (menu_open) {
        r_rect(0, 0, vw, vh, is_light_theme() ? RGBA(28, 24, 18, 92) : RGBA(0, 0, 0, 145));
        float px = s_rot == 0 ? 34.0f : 14.0f;
        float py = s_rot == 0 ? 20.0f : 32.0f;
        float pw = vw - px * 2.0f;
        float ph = vh - py * 2.0f;
        r_round_rect(px, py, pw, ph, 10.0f, th->panel);
        r_ring(px, py, pw, ph, 10.0f, th->rule);

        static const char *const tab_names[3] = { "Chapters", "Bookmarks", "Display" };
        float tw = (pw - 24.0f) / 3.0f;
        for (int t = 0; t < 3; t++) {
            float tcx = px + 12.0f + tw * t + tw * 0.5f;
            int active = (t == menu_tab);
            r_text(tcx, py + 23.0f, 0.54f, active, active ? th->heading : th->dim, ALIGN_CENTER, tab_names[t]);
            if (active)
                r_rect(tcx - tw * 0.30f, py + 28.5f, tw * 0.60f, 2.0f, reader_accent());
        }
        r_rect(px + 12.0f, py + 31.0f, pw - 24.0f, 1.0f, th->rule);

        if (menu_tab == 0) {
            if (s_nchapters <= 0) {
                r_text(vw / 2.0f, py + ph / 2.0f + 4.0f, 0.54f, 0, th->dim, ALIGN_CENTER,
                       "No chapter headings found");
            } else {
                const int vis = chap_vis();
                const float rh = s_rot == 0 ? 21.0f : 22.0f;
                const float y0 = py + 38.0f;
                for (int i = 0; i < vis && chap_scroll + i < s_nchapters; i++) {
                    int idx = chap_scroll + i;
                    float ry = y0 + i * rh;
                    if (idx == chap_sel)
                        r_round_rect(px + 10.0f, ry, pw - 20.0f, rh - 1.5f, 5.0f, th->sel_bg);
                    int cpct = (s_text_len > 0) ? (int)((float)s_chapters[idx].offset / (float)s_text_len * 100.0f) : 0;
                    char cp[12];
                    snprintf(cp, sizeof(cp), "%d%%", cpct);
                    float cpw = text_width(0.45f, 0, cp);
                    char fit[96];
                    text_ellipsis(fit, sizeof(fit), s_chapters[idx].title, 0.50f, pw - 48.0f - cpw);
                    r_text(px + 18.0f, ry + rh * 0.68f, 0.50f, idx == chap_sel, idx == chap_sel ? th->heading : th->fg,
                           ALIGN_LEFT, fit);
                    r_text(px + pw - 18.0f, ry + rh * 0.68f, 0.45f, 0,
                           idx == chap_sel ? reader_accent() : th->dim, ALIGN_RIGHT, cp);
                }
            }
            r_text(vw / 2.0f, py + ph - 10.0f, 0.43f, 0, th->dim, ALIGN_CENTER,
                   s_rot == 0 ? "L/R Tab  ·  Up/Dn Select  ·  X Jump  ·  O Close" : "L/R Tab  ·  X Jump  ·  O Close");
        } else if (menu_tab == 1) {
            if (s_nbmks <= 0) {
                r_text(vw / 2.0f, py + ph * 0.46f, 0.54f, 0, th->heading, ALIGN_CENTER, "No bookmarks yet");
                r_text(vw / 2.0f, py + ph * 0.46f + 18.0f, 0.46f, 0, th->dim, ALIGN_CENTER,
                       "Press SELECT while reading to dog-ear a page");
            } else {
                const int vis = chap_vis();
                const float rh = s_rot == 0 ? 22.0f : 23.0f;
                const float y0 = py + 38.0f;
                int bscroll = bmk_sel >= vis ? bmk_sel - vis + 1 : 0;
                for (int i = 0; i < vis && bscroll + i < s_nbmks; i++) {
                    int idx = bscroll + i;
                    int off = s_bmks[idx];
                    float ry = y0 + i * rh;
                    if (idx == bmk_sel)
                        r_round_rect(px + 10.0f, ry, pw - 20.0f, rh - 1.5f, 5.0f, th->sel_bg);
                    int bpct = (s_text_len > 0) ? (int)((float)off / (float)s_text_len * 100.0f) : 0;
                    char cp[12], snip[64], fit[96];
                    snprintf(cp, sizeof(cp), "%d%%", bpct);
                    bookmark_snippet(off, snip, sizeof(snip));
                    float cpw = text_width(0.45f, 0, cp);
                    text_ellipsis(fit, sizeof(fit), snip, 0.48f, pw - 48.0f - cpw);
                    r_text(px + 18.0f, ry + rh * 0.68f, 0.48f, idx == bmk_sel, idx == bmk_sel ? th->heading : th->fg,
                           ALIGN_LEFT, fit);
                    r_text(px + pw - 18.0f, ry + rh * 0.68f, 0.45f, 0,
                           idx == bmk_sel ? reader_accent() : th->dim, ALIGN_RIGHT, cp);
                }
            }
            r_text(vw / 2.0f, py + ph - 10.0f, 0.43f, 0, th->dim, ALIGN_CENTER,
                   s_rot == 0 ? "L/R Tab  ·  X Jump  ·  [] Delete  ·  O Close" : "L/R Tab  ·  X Jump  ·  [] Del");
        } else {
            static const char *const labels[8] = {
                "Font", "Theme", "Text Size", "Line Spacing",
                "Margins", "Alignment", "Layout Chrome", "Brightness"
            };
            int cur_br = sys_brightness();
            char vals[8][24];
            snprintf(vals[0], sizeof(vals[0]), "%s", font_reader_name(s_font_id));
            snprintf(vals[1], sizeof(vals[1]), "%s", s_themes[s_theme_idx].name);
            snprintf(vals[2], sizeof(vals[2]), "%s", s_size_names[s_size_idx]);
            snprintf(vals[3], sizeof(vals[3]), "%s", s_spacing_names[s_spacing]);
            snprintf(vals[4], sizeof(vals[4]), "%s", s_margin_names[s_margin]);
            snprintf(vals[5], sizeof(vals[5]), "%s", s_justify ? "Justified" : "Left");
            snprintf(vals[6], sizeof(vals[6]), "%s", s_chrome_names[s_chrome]);
            if (cur_br >= 1 && cur_br <= 4)
                snprintf(vals[7], sizeof(vals[7]), "Level %d / 4", cur_br);
            else
                snprintf(vals[7], sizeof(vals[7]), "System");

            const float rh = s_rot == 0 ? 20.5f : 23.0f;
            const float y0 = py + 36.0f;
            for (int i = 0; i < 8; i++) {
                float ry = y0 + i * rh;
                if (i == opt_sel)
                    r_round_rect(px + 10.0f, ry, pw - 20.0f, rh - 1.5f, 5.0f, th->sel_bg);
                r_text(px + 18.0f, ry + rh * 0.68f, 0.50f, i == opt_sel,
                       i == opt_sel ? th->heading : th->fg, ALIGN_LEFT, labels[i]);
                char vtxt[32];
                if (i == opt_sel)
                    snprintf(vtxt, sizeof(vtxt), "<  %s  >", vals[i]);
                else
                    snprintf(vtxt, sizeof(vtxt), "%s", vals[i]);
                r_text(px + pw - 18.0f, ry + rh * 0.68f, 0.48f, i == opt_sel,
                       i == opt_sel ? reader_accent() : th->dim, ALIGN_RIGHT, vtxt);
            }
            r_text(vw / 2.0f, py + ph - 10.0f, 0.43f, 0, th->dim, ALIGN_CENTER,
                   s_rot == 0 ? "L/R Tab  ·  Up/Dn Select  ·  X / <> Change  ·  O Close" : "L/R Tab  ·  X Change  ·  O Close");
        }
    }

    if (s_lookup && !menu_open)
        draw_lookup_panel(th);
    osd_draw();
    gfx_end();
}

/* Generated cover colours for the book grid (one colour per title hash). */
static const u32 s_cover_cols[] = {
    RGBA(176, 84, 66, 255),  RGBA(62, 108, 138, 255), RGBA(86, 124, 96, 255),
    RGBA(156, 112, 60, 255), RGBA(118, 86, 140, 255), RGBA(62, 126, 122, 255),
    RGBA(162, 74, 98, 255),  RGBA(92, 102, 166, 255), RGBA(138, 118, 72, 255),
    RGBA(72, 112, 84, 255),  RGBA(146, 90, 60, 255),  RGBA(88, 98, 118, 255),
};

static u32 book_hash(const char *s)
{
    u32 h = 2166136261u;
    while (*s) {
        h ^= (u8)*s++;
        h *= 16777619u;
    }
    return h;
}

static u32 cover_darken(u32 c, float f)
{
    u32 r = (u32)((c & 0xFF) * f);
    u32 g = (u32)(((c >> 8) & 0xFF) * f);
    u32 b = (u32)(((c >> 16) & 0xFF) * f);
    return RGBA(r, g, b, (c >> 24) & 0xFF);
}

static char book_initial(const char *t)
{
    while (*t) {
        unsigned char c = (unsigned char)*t;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            return (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
        t++;
    }
    return '?';
}

static void free_book_covers(void)
{
    for (int i = 0; i < MAX_BOOKS; i++) {
        if (s_covers[i]) {
            tex_free(s_covers[i]);
            s_covers[i] = NULL;
        }
        s_cover_spine[i] = 0;
    }
}

static Texture *try_load_cover_file(const char *path, u32 *avg_out)
{
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return NULL;
    SceOff sz = sceIoLseek(fd, 0, PSP_SEEK_END);
    sceIoLseek(fd, 0, PSP_SEEK_SET);
    if (sz <= 0 || sz > 512 * 1024) {
        sceIoClose(fd);
        return NULL;
    }
    void *buf = malloc((size_t)sz);
    if (!buf) {
        sceIoClose(fd);
        return NULL;
    }
    int got = sceIoRead(fd, buf, (SceSize)sz);
    sceIoClose(fd);
    if (got != (int)sz) {
        free(buf);
        return NULL;
    }
    Image img;
    if (!img_decode_cover(buf, (u32)sz, &img, 160)) {
        free(buf);
        return NULL;
    }
    free(buf);
    Image scaled;
    Texture *t = NULL;
    if (img_resize(&img, 112, 156, &scaled)) {
        if (avg_out)
            *avg_out = img_average(&scaled);
        t = img_to_texture(&scaled, GU_PSM_8888);
        img_free(&scaled);
    } else {
        if (avg_out)
            *avg_out = img_average(&img);
        t = img_to_texture(&img, GU_PSM_8888);
    }
    img_free(&img);
    return t;
}

static void load_book_covers(const BookEntry *books, int nbooks)
{
    free_book_covers();
    char dir[64];
    books_dir_path(dir, sizeof(dir));
    for (int i = 0; i < nbooks; i++) {
        char stem[128];
        snprintf(stem, sizeof(stem), "%s", books[i].name);
        char *dot = strrchr(stem, '.');
        if (dot)
            *dot = 0;

        char path[220];
        static const char *const exts[] = { "jpg", "jpeg", "png" };
        Texture *t = NULL;
        u32 avg = 0;
        for (int k = 0; k < 3 && !t; k++) {
            snprintf(path, sizeof(path), "%s/%s.%s", dir, stem, exts[k]);
            t = try_load_cover_file(path, &avg);
        }
        for (int k = 0; k < 3 && !t; k++) {
            if (k == 1) continue;
            snprintf(path, sizeof(path), "%s/covers/%s.%s", g_data_dir, stem, exts[k]);
            t = try_load_cover_file(path, &avg);
        }
        if (t) {
            s_covers[i] = t;
            s_cover_spine[i] = avg;
        }
    }
}

/* Draw one book cover tile with a physical 3D hardcover volume (lift + glow when selected). */
static void draw_cover(const BookEntry *b, int idx, float x, float y, float w, float h, const ReaderTheme *th, int selected)
{
    u32 base = s_cover_cols[book_hash(b->title) % (sizeof(s_cover_cols) / sizeof(s_cover_cols[0]))];
    const Texture *cov = (idx >= 0 && idx < MAX_BOOKS) ? s_covers[idx] : NULL;
    u32 edge_col = cov ? cover_darken(s_cover_spine[idx], 0.56f) : cover_darken(base, 0.56f);
    u32 ac = reader_accent();
    float y_orig = y;
    float lift = selected ? 3.0f : 0.0f;
    float by = y - lift;
    float fx = x, fy = by, fw = w - 4.5f, fh = h - 1.5f;

    /* Grounded contact shadow on shelf (deeper/softer when lifted) */
    if (is_light_theme()) {
        if (selected) {
            r_round_rect(x + 2.0f, y_orig + h - 4.0f, w + 4.0f, 8.0f, 3.0f, RGBA(44, 38, 28, 52));
            r_round_rect(x + 5.0f, by + 6.0f, w + 1.0f, h, 3.0f, RGBA(44, 38, 28, 30));
            r_ring(fx - 2.0f, fy - 2.0f, fw + 4.0f, fh + 4.0f, 4.0f, COLOR_ALPHA(ac, 175));
        } else {
            r_round_rect(x + 3.0f, y_orig + h - 2.5f, w + 2.0f, 5.5f, 2.5f, RGBA(44, 38, 28, 36));
            r_round_rect(x + 2.5f, by + 2.5f, w, h - 1.0f, 2.5f, RGBA(44, 38, 28, 24));
        }
    } else if (selected) {
        r_round_rect(x + 2.0f, y_orig + h - 4.0f, w + 4.0f, 8.0f, 3.0f, RGBA(0, 0, 0, 120));
        r_round_rect(x + 5.0f, by + 6.0f, w + 1.0f, h, 3.0f, RGBA(0, 0, 0, 62));
        gfx_blend_add(1);
        r_glow(fx - 2.0f, fy - 2.0f, fw + 6.0f, fh + 4.0f, 9.0f, COLOR_ALPHA(ac, 70));
        gfx_blend_add(0);
    } else {
        r_round_rect(x + 3.0f, y_orig + h - 2.5f, w + 2.0f, 5.5f, 2.5f, RGBA(0, 0, 0, 95));
        r_round_rect(x + 2.5f, by + 2.5f, w, h - 1.0f, 2.5f, RGBA(0, 0, 0, 88));
    }

    /* Far-left curved spine outer edge */
    r_rect(fx - 1.0f, fy + 0.5f, 1.5f, fh - 0.5f, cov ? cover_darken(s_cover_spine[idx], 0.68f) : cover_darken(base, 0.68f));

    /* True hardcover board overhang: beveled right page block recessed 1.5px from top/bottom */
    float rpage[8] = {
        fx + fw,        fy + 1.5f,
        fx + fw + 3.5f, fy + 3.0f,
        fx + fw,        fy + fh - 1.5f,
        fx + fw + 3.5f, fy + fh
    };
    u32 rcols[4] = {
        RGBA(170, 162, 146, 255),
        RGBA(244, 240, 230, 255),
        RGBA(158, 150, 134, 255),
        RGBA(222, 216, 204, 255)
    };
    r_quad(rpage, rcols);
    /* Front-cover cast shadow along inner 1px of pages + 2 stacked leaf striations */
    r_rect(fx + fw, fy + 1.5f, 0.9f, fh - 3.0f, RGBA(40, 36, 28, 120));
    r_rect(fx + fw + 1.2f, fy + 2.2f, 0.6f, fh - 3.2f, RGBA(142, 134, 120, 140));
    r_rect(fx + fw + 2.4f, fy + 2.7f, 0.6f, fh - 3.5f, RGBA(152, 144, 130, 120));

    /* Crisp back-cover board extending past the recessed right page block */
    float bboard[8] = {
        fx + fw + 3.5f, fy + 2.0f,
        fx + fw + 5.0f, fy + 2.6f,
        fx + fw + 3.5f, fy + fh + 1.5f,
        fx + fw + 5.0f, fy + fh + 2.0f
    };
    u32 bcols[4] = { edge_col, edge_col, cover_darken(edge_col, 0.82f), cover_darken(edge_col, 0.82f) };
    r_quad(bboard, bcols);

    /* Beveled bottom page edge recessed between front & back boards */
    float bpage[8] = {
        fx + 1.5f,      fy + fh - 1.5f,
        fx + fw,        fy + fh - 1.5f,
        fx + 3.5f,      fy + fh + 1.5f,
        fx + fw + 3.5f, fy + fh
    };
    u32 bpcols[4] = {
        RGBA(208, 202, 188, 242),
        RGBA(200, 194, 180, 242),
        RGBA(168, 162, 148, 242),
        RGBA(164, 158, 144, 242)
    };
    r_quad(bpage, bpcols);

    /* Front cover board: exact 2x real cover art or generated fallback */
    if (cov) {
        r_tex(cov, fx, fy, fw, fh, 0xFFFFFFFF);
    } else {
        r_round_rect(fx, fy, fw, fh, 3.0f, base);
        char ini[2] = { book_initial(b->title), 0 };
        r_text(fx + fw * 0.5f + 2.0f, fy + fh * 0.58f, 0.90f, 1, RGBA(250, 246, 240, 235), ALIGN_CENTER, ini);
        r_rect(fx + 9.0f, fy + fh - 19.0f, fw - 16.0f, 2.0f, RGBA(255, 255, 255, 48));
        r_rect(fx + 9.0f, fy + fh - 14.0f, (fw - 16.0f) * 0.62f, 2.0f, RGBA(255, 255, 255, 38));
    }

    /* Realistic 3-stop cylindrical spine lighting on left edge (unobstructed cover text) */
    r_grad_h(fx, fy, 2.0f, fh, RGBA(0, 0, 0, 75), RGBA(0, 0, 0, 0));
    r_grad_h(fx + 1.5f, fy, 1.5f, fh, RGBA(255, 255, 255, 58), RGBA(255, 255, 255, 0));
    r_rect(fx + 3.5f, fy, 1.0f, fh, RGBA(0, 0, 0, 46));
    r_rect(fx + 4.5f, fy, 0.8f, fh, RGBA(255, 255, 255, 52));

    /* Delicate top glossy sheen, bottom vignette, and crisp hairline board edges */
    r_grad_v(fx, fy, fw, fh * 0.25f, RGBA(255, 255, 255, 22), RGBA(255, 255, 255, 0));
    r_grad_v(fx, fy + fh * 0.86f, fw, fh * 0.14f, RGBA(0, 0, 0, 0), RGBA(0, 0, 0, 28));
    r_rect(fx, fy, fw, 1.0f, RGBA(255, 255, 255, 48));
    r_rect(fx + fw - 1.0f, fy, 1.0f, fh, RGBA(0, 0, 0, 70));
    r_rect(fx, fy + fh - 1.0f, fw, 1.0f, RGBA(0, 0, 0, 70));

    /* Reading progress bar below cover */
    if (b->saved_off > 0 && b->size > 0) {
        int pct = (int)((float)b->saved_off / (float)b->size * 100.0f);
        if (pct > 100) pct = 100;
        if (pct > 0) {
            r_rect(fx, y_orig + h + 4.5f, fw, 2.0f, is_light_theme() ? th->rule : RGBA(255, 255, 255, 34));
            r_rect(fx, y_orig + h + 4.5f, fw * pct / 100.0f, 2.0f, ac);
        }
    } else if (selected) {
        r_rect(fx + fw * 0.2f, y_orig + h + 4.5f, fw * 0.6f, 1.5f, COLOR_ALPHA(ac, 180));
    }
}

static void draw_picker(const BookEntry *books, int nbooks, int sel, int scroll)
{
    const ReaderTheme *th = &s_themes[s_theme_idx];
    float vw = v_w(), px_m = picker_pad_x(), max_w = vw - px_m * 2.0f, bot = picker_bottom(), fy = picker_footer_y();
    font_set_serif(0);
    gfx_begin(th->bg);

    r_text(px_m, 34.0f, 0.86f, 1, th->heading, ALIGN_LEFT, "Books");
    char sub[32];
    snprintf(sub, sizeof(sub), "%d %s", nbooks, nbooks == 1 ? "book" : "books");
    r_text(vw - px_m, 34.0f, 0.54f, 0, th->dim, ALIGN_RIGHT, sub);
    if (nbooks > 0 && sel >= 0 && sel < nbooks) {
        float bw = text_width(0.86f, 1, "Books");
        float cw2 = text_width(0.54f, 0, sub);
        float avail = max_w - bw - cw2 - 26.0f;
        if (avail > 40.0f) {
            const BookEntry *b = &books[sel];
            char sel_txt[160], sel_fit[128];
            if (b->saved_off > 0 && b->size > 0) {
                int pct = (int)((float)b->saved_off / (float)b->size * 100.0f);
                if (pct > 100) pct = 100;
                snprintf(sel_txt, sizeof(sel_txt), "%s  ·  %d%%", b->title, pct);
            } else {
                snprintf(sel_txt, sizeof(sel_txt), "%s", b->title);
            }
            text_ellipsis(sel_fit, sizeof(sel_fit), sel_txt, 0.56f, avail);
            r_text(px_m + bw + 14.0f, 34.0f, 0.56f, 0, th->fg, ALIGN_LEFT, sel_fit);
        }
    }
    r_rect(px_m, 44.0f, max_w, 1.0f, th->rule);

    if (nbooks == 0) {
        r_text(vw / 2.0f, v_h() * 0.46f, 0.68f, 1, th->heading, ALIGN_CENTER, "No books found");
        r_text(vw / 2.0f, v_h() * 0.46f + 22.0f, 0.50f, 0, th->dim, ALIGN_CENTER,
               "Put .txt books in BOOKS/");
    } else {
        const int cols = picker_cols();
        const int rows = picker_rows();
        const float cw = s_rot == 0 ? 54.0f : 56.0f;
        const float ch = s_rot == 0 ? 74.0f : 78.0f;
        const float row_h = picker_row_h();
        const float y0 = picker_y0();
        const float cell_w = max_w / (float)cols;
        for (int r = 0; r < rows; r++) {
            int row_first = (scroll + r) * cols;
            if (row_first >= nbooks)
                break;
            for (int c = 0; c < cols; c++) {
                int idx = row_first + c;
                if (idx >= nbooks)
                    break;
                float cx = px_m + c * cell_w + (cell_w - cw) * 0.5f;
                float cy = y0 + r * row_h;
                draw_cover(&books[idx], idx, cx, cy, cw, ch, th, idx == sel);
                char fit[96];
                text_ellipsis(fit, sizeof(fit), books[idx].title, 0.44f, cell_w - 4.0f);
                r_text(cx + (cw - 4.5f) * 0.5f, cy + ch + (s_rot == 0 ? 15.0f : 16.0f), 0.44f, idx == sel,
                       idx == sel ? th->heading : th->dim, ALIGN_CENTER, fit);
            }
        }
    }

    r_rect(px_m, bot + 6.0f, max_w, 1.0f, th->rule);
    const char *hint = nbooks > 0 ? "X Read  ·  [] Theme  ·  START Rotate  ·  O Exit" : "O Exit";
    float hs = text_fit(0.46f, 0.32f, 0, max_w, hint);
    r_text(vw / 2.0f, fy + 12.0f, hs, 0, th->dim, ALIGN_CENTER, hint);
    gfx_end();
}

static void turn_to_offset(int next_off, int dir)
{
    memcpy(s_prev_lines, s_lines, sizeof(s_lines[0]) * s_nlines);
    s_prev_nlines = s_nlines;
    s_turn_dir = dir;
    /* The slide/crossfade redraws both pages every frame. Only animate when a
     * single page draw leaves room for the second page inside the frame; on
     * dense pages / heavier fonts flip instantly instead of dragging. */
    s_turn_anim = (s_last_page_us > 0 && s_last_page_us <= 18000) ? 1.0f : 0.0f;
    layout_page(next_off);
}

static void apply_display_option(int opt, int dir)
{
    switch (opt) {
    case 0: {
        const int n = font_reader_count();
        if (n > 1) {
            int slot = font_reader_slot(s_font_id);
            if (slot < 0)
                slot = 0;
            slot = (slot + (dir < 0 ? n - 1 : 1)) % n;
            const int nid = font_reader_id(slot);
            if (nid != s_font_id) {
                s_font_id = nid;
                font_set_reader(s_font_id);
                layout_page(s_cur_off);
            }
        }
        break;
    }
    case 1:
        s_theme_idx = (s_theme_idx + (dir < 0 ? THEME_COUNT - 1 : 1)) % THEME_COUNT;
        break;
    case 2:
        s_size_idx = (s_size_idx + (dir < 0 ? -1 : 1) + SIZE_COUNT) % SIZE_COUNT;
        layout_page(s_cur_off);
        break;
    case 3:
        s_spacing = (s_spacing + (dir < 0 ? 2 : 1)) % 3;
        layout_page(s_cur_off);
        break;
    case 4:
        s_margin = (s_margin + (dir < 0 ? 2 : 1)) % 3;
        layout_page(s_cur_off);
        break;
    case 5:
        s_justify = !s_justify;
        break;
    case 6:
        s_chrome = (s_chrome + (dir < 0 ? 2 : 1)) % 3;
        layout_page(s_cur_off);
        break;
    case 7: {
        int b = sys_brightness();
        if (b >= 1 && b <= 4) {
            int nb = b + (dir < 0 ? -1 : 1);
            if (nb < 1) nb = 1;
            if (nb > 4) nb = 4;
            sys_set_brightness(nb);
        }
        break;
    }
    }
}

static void read_book_loop(BookEntry *book, BookEntry *all_books, int nbooks, volatile int *running)
{
    books_set_cpu_fast(1);
    if (!load_book(book))
        return;

    load_bookmarks(book->name);
    s_turn_anim = 0.0f;
    s_prev_nlines = 0;
    font_set_reader(s_font_id);
    layout_page(s_cur_off);

    static const short SCREEN_OFF_S[] = { 0, 60, 180, 300, 600 };
    int menu_open = 0;
    int menu_tab = 0; /* 0 = Chapters, 1 = Bookmarks, 2 = Display */
    int chap_sel = 0;
    int chap_scroll = 0;
    int bmk_sel = 0;
    int opt_sel = 0;
    int dirty = 2;
    int dark = 0;
    int last_minute = -1;
    int stick_dir_prev = 0;
    u64 stick_next_us = 0;
    u32 rep_btn = 0;
    u64 rep_next_us = 0;
    int rep_steps = 0;
    int sq_prev = 0;       /* Square is held */
    int sq_armed = 0;      /* Square press started in normal reading mode */
    u64 sq_since_us = 0;

    char toast[96] = "L/R Page  ·  △ Menu  ·  SELECT Bookmark  ·  Hold [] Lookup";
    u64 start_t = sceKernelGetSystemTimeWide();
    u64 last_input = start_t;
    u64 last_t = start_t;
    u64 toast_until = start_t + 2600000ULL;

    u32 old = ~0u;

    while (*running) {
        if (sys_power_sleeping() || sys_power_resumed()) {
            if (dark == 1)
                sys_display(1);
            dark = 0;
            book->saved_off = s_cur_off;
            save_prefs_and_positions(all_books, nbooks);
            sys_wait_resume(running);
            books_set_cpu_fast(1);
            old = ~0u;
            sq_prev = 0;
            sq_armed = 0;
            dirty = 2;
            last_t = last_input = sceKernelGetSystemTimeWide();
            continue;
        }
        u64 now = sceKernelGetSystemTimeWide();
        float dt = (now - last_t) / 1000000.0f;
        last_t = now;
        if (dt > 0.05f) dt = 0.05f;

        SceCtrlData pad;
        sceCtrlPeekBufferPositive(&pad, 1);
        u32 home_btn = (dark == 1 && sys_has_ark()) ? sys_home_buttons()
                     : g_control_center ? sys_home_buttons()
                     : (sys_home_release(), 0u);
        u32 raw = (pad.Buttons & ~PSP_CTRL_HOME) | home_btn;
        u32 b = testrun_buttons(raw);
        u32 held = remap_dpad(b & ~PSP_CTRL_HOLD);
        u32 pressed = remap_dpad((b & ~old) & ~PSP_CTRL_HOLD);
        old = b;
        int sq_down = (b & PSP_CTRL_SQUARE) != 0;

        if (dark) {
            stick_dir_prev = 0;
            rep_btn = 0;
            rep_steps = 0;
            sq_prev = sq_down;
            sq_armed = 0;
            if (pressed) {
                if (dark == 1)
                    sys_display(1);
                dark = 0;
                last_input = now;
                dirty = 2;
                books_set_cpu_fast(1);
                continue;
            }
            sceKernelDelayThread(40000);
            continue;
        }

        int osd_was = osd_active();
        osd_update(dt);
        int osd_now = osd_active();
        if (osd_now || osd_was) {
            if (dirty < 1)
                dirty = 1;
            books_set_cpu_fast(1);
        }

        if (!menu_open && !(pad.Buttons & PSP_CTRL_HOLD)) {
            int sdir = 0;
            if (s_rot == 0)
                sdir = pad.Ly < 50 ? 1 : (pad.Ly > 205 ? -1 : 0);
            else if (s_rot == 1)
                sdir = pad.Lx < 50 ? 1 : (pad.Lx > 205 ? -1 : 0);
            else
                sdir = pad.Lx > 205 ? 1 : (pad.Lx < 50 ? -1 : 0);
            if (sdir != 0 && (sdir != stick_dir_prev || now >= stick_next_us)) {
                int b = sys_brightness();
                if (b >= 1 && b <= 4) {
                    int nb = b + sdir;
                    if (nb < 1) nb = 1;
                    if (nb > 4) nb = 4;
                    sys_set_brightness(nb);
                    snprintf(toast, sizeof(toast), "Brightness %d/4", nb);
                    toast_until = now + 1200000ULL;
                    sound_play(SND_TOGGLE);
                    last_input = now;
                    dirty = 2;
                    books_set_cpu_fast(1);
                }
                stick_next_us = now + 350000ULL;
            }
            stick_dir_prev = sdir;
        } else {
            stick_dir_prev = 0;
        }

        /* Update minute clock once per minute while idle */
        int hh = 0, mm = 0;
        if (local_hm(&hh, &mm) && mm != last_minute) {
            last_minute = mm;
            if (dirty < 2) dirty = 2;
        }

        if (toast[0] && now >= toast_until) {
            toast[0] = 0;
            dirty = 2;
        }

        if (menu_open) {
            u32 nav = held & (PSP_CTRL_UP | PSP_CTRL_DOWN);
            if (nav == PSP_CTRL_UP || nav == PSP_CTRL_DOWN) {
                if (nav != rep_btn) {
                    rep_btn = nav;
                    rep_steps = 0;
                    rep_next_us = now + 280000ULL;
                } else if (now >= rep_next_us) {
                    pressed |= nav;
                    rep_steps++;
                    u64 interval = rep_steps > 12 ? 40000ULL : (rep_steps > 4 ? 65000ULL : 95000ULL);
                    rep_next_us = now + interval;
                }
            } else {
                rep_btn = 0;
                rep_steps = 0;
            }
        } else if (s_lookup) {
            u32 nav = held & (PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT);
            int one = (nav == PSP_CTRL_UP || nav == PSP_CTRL_DOWN ||
                       nav == PSP_CTRL_LEFT || nav == PSP_CTRL_RIGHT);
            if (one) {
                if (nav != rep_btn) {
                    rep_btn = nav;
                    rep_steps = 0;
                    rep_next_us = now + 320000ULL;
                } else if (now >= rep_next_us) {
                    pressed |= nav;
                    rep_steps++;
                    u64 interval = rep_steps > 12 ? 45000ULL : (rep_steps > 4 ? 70000ULL : 105000ULL);
                    rep_next_us = now + interval;
                }
            } else {
                rep_btn = 0;
                rep_steps = 0;
            }
        } else {
            rep_btn = 0;
            rep_steps = 0;
        }

        /* Square: tap still cycles the theme (original shortcut); hold enters
         * word lookup for the visible page. */
        if (sq_down && !sq_prev) {
            sq_since_us = now;
            sq_armed = (!menu_open && !s_lookup);
        }
        if (!menu_open && !s_lookup) {
            if (sq_armed && sq_down && now - sq_since_us >= 420000ULL) {
                sq_armed = 0;
                books_set_cpu_fast(1);
                last_input = now;
                dirty = 2;
                if (lookup_enter()) {
                    toast[0] = 0;
                    toast_until = now;
                    sound_play(SND_OPEN);
                } else if (!dict_ready()) {
                    snprintf(toast, sizeof(toast), "Dictionary missing: PSP5/dictionary.dat");
                    toast_until = now + 2400000ULL;
                    sound_play(SND_BACK);
                } else {
                    snprintf(toast, sizeof(toast), "No words on this page");
                    toast_until = now + 1400000ULL;
                    sound_play(SND_BACK);
                }
            }
            if (!sq_down && sq_prev && sq_armed) {
                sq_armed = 0;
                s_theme_idx = (s_theme_idx + 1) % THEME_COUNT;
                snprintf(toast, sizeof(toast), "Theme: %s", s_themes[s_theme_idx].name);
                toast_until = now + 1200000ULL;
                sound_play(SND_TOGGLE);
                last_input = now;
                books_set_cpu_fast(1);
                dirty = 2;
            }
            if (sq_down)
                pressed &= ~PSP_CTRL_SQUARE;
        } else {
            sq_armed = 0;
        }
        sq_prev = sq_down;

        if (pressed) {
            books_set_cpu_fast(1);
            last_input = now;
            dirty = 2;

            if (s_lookup) {
                if (pressed & PSP_CTRL_HOME) {
                    lookup_exit();
                    sound_play(SND_BACK);
                    break;
                } else if (pressed & PSP_CTRL_CIRCLE) {
                    lookup_exit();
                    sound_play(SND_BACK);
                } else if (pressed & PSP_CTRL_SQUARE) {
                    lookup_exit();
                    sound_play(SND_BACK);
                } else if (pressed & PSP_CTRL_TRIANGLE) {
                    lookup_exit();
                    const int vis = chap_vis();
                    int ci = current_chapter_idx(s_cur_off);
                    chap_sel = ci >= 0 ? ci : 0;
                    chap_scroll = chap_sel > vis / 2 - 1 ? chap_sel - (vis / 2 - 1) : 0;
                    if (s_nchapters > vis && chap_scroll > s_nchapters - vis)
                        chap_scroll = s_nchapters - vis;
                    if (chap_scroll < 0) chap_scroll = 0;
                    if (bmk_sel >= s_nbmks) bmk_sel = s_nbmks > 0 ? s_nbmks - 1 : 0;
                    menu_open = 1;
                    menu_tab = 0;
                    sound_play(SND_OPEN);
                } else if (pressed & PSP_CTRL_LEFT) {
                    if (lookup_move_word(-1))
                        sound_play(SND_MOVE);
                } else if (pressed & PSP_CTRL_RIGHT) {
                    if (lookup_move_word(1))
                        sound_play(SND_MOVE);
                } else if (pressed & PSP_CTRL_UP) {
                    if (lookup_move_line(-1))
                        sound_play(SND_MOVE);
                } else if (pressed & PSP_CTRL_DOWN) {
                    if (lookup_move_line(1))
                        sound_play(SND_MOVE);
                } else if (pressed & (PSP_CTRL_RTRIGGER | PSP_CTRL_CROSS)) {
                    if (lookup_turn_page(1)) {
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    }
                } else if (pressed & PSP_CTRL_LTRIGGER) {
                    if (lookup_turn_page(-1)) {
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    }
                }
            } else if (menu_open) {
                if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_TRIANGLE | PSP_CTRL_HOME)) {
                    menu_open = 0;
                    sound_play(SND_BACK);
                } else if (pressed & PSP_CTRL_LTRIGGER) {
                    menu_tab = (menu_tab + 2) % 3;
                    sound_play(SND_MOVE);
                } else if (pressed & PSP_CTRL_RTRIGGER) {
                    menu_tab = (menu_tab + 1) % 3;
                    sound_play(SND_MOVE);
                } else if (menu_tab == 0) {
                    const int vis = chap_vis();
                    if (pressed & PSP_CTRL_UP) {
                        if (chap_sel > 0) { chap_sel--; sound_play(SND_MOVE); }
                    } else if (pressed & PSP_CTRL_DOWN) {
                        if (chap_sel + 1 < s_nchapters) { chap_sel++; sound_play(SND_MOVE); }
                    } else if ((pressed & PSP_CTRL_CROSS) && s_nchapters > 0) {
                        if (s_hist && s_nhist < HIST_MAX)
                            s_hist[s_nhist++] = s_cur_off;
                        turn_to_offset(s_chapters[chap_sel].offset, 1);
                        book->saved_off = s_cur_off;
                        menu_open = 0;
                        sound_play(SND_SELECT);
                    }
                    if (chap_sel < chap_scroll)
                        chap_scroll = chap_sel;
                    if (chap_sel >= chap_scroll + vis)
                        chap_scroll = chap_sel - vis + 1;
                } else if (menu_tab == 1) {
                    if (pressed & PSP_CTRL_UP) {
                        if (bmk_sel > 0) { bmk_sel--; sound_play(SND_MOVE); }
                    } else if (pressed & PSP_CTRL_DOWN) {
                        if (bmk_sel + 1 < s_nbmks) { bmk_sel++; sound_play(SND_MOVE); }
                    } else if ((pressed & PSP_CTRL_CROSS) && s_nbmks > 0) {
                        if (s_hist && s_nhist < HIST_MAX)
                            s_hist[s_nhist++] = s_cur_off;
                        turn_to_offset(s_bmks[bmk_sel], 1);
                        book->saved_off = s_cur_off;
                        menu_open = 0;
                        sound_play(SND_SELECT);
                    } else if ((pressed & PSP_CTRL_SQUARE) && s_nbmks > 0) {
                        for (int i = bmk_sel; i + 1 < s_nbmks; i++)
                            s_bmks[i] = s_bmks[i + 1];
                        s_nbmks--;
                        if (bmk_sel >= s_nbmks && bmk_sel > 0) bmk_sel--;
                        save_bookmarks(book->name);
                        sound_play(SND_BACK);
                    }
                } else {
                    if (pressed & PSP_CTRL_UP) {
                        opt_sel = (opt_sel + 7) % 8;
                        sound_play(SND_MOVE);
                    } else if (pressed & PSP_CTRL_DOWN) {
                        opt_sel = (opt_sel + 1) % 8;
                        sound_play(SND_MOVE);
                    } else if (pressed & PSP_CTRL_LEFT) {
                        apply_display_option(opt_sel, -1);
                        sound_play(SND_TOGGLE);
                    } else if (pressed & (PSP_CTRL_RIGHT | PSP_CTRL_CROSS)) {
                        apply_display_option(opt_sel, 1);
                        sound_play(SND_TOGGLE);
                    }
                }
            } else {
                if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_HOME)) {
                    sound_play(SND_BACK);
                    break;
                } else if (pressed & PSP_CTRL_SELECT) {
                    int r = toggle_bookmark(book->name);
                    snprintf(toast, sizeof(toast), "%s",
                             r > 0 ? "Page bookmarked" : r == 0 ? "Bookmark removed" : "Bookmark limit (24)");
                    toast_until = now + 1500000ULL;
                    sound_play(SND_TOGGLE);
                } else if (pressed & (PSP_CTRL_RTRIGGER | PSP_CTRL_RIGHT | PSP_CTRL_CROSS)) {
                    if (s_page_end < s_text_len) {
                        if (s_hist && s_nhist < HIST_MAX)
                            s_hist[s_nhist++] = s_cur_off;
                        turn_to_offset(s_page_end, 1);
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    }
                } else if (pressed & (PSP_CTRL_LTRIGGER | PSP_CTRL_LEFT)) {
                    if (s_nhist > 0 && s_hist) {
                        turn_to_offset(s_hist[--s_nhist], -1);
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    } else if (s_cur_off > 0) {
                        turn_to_offset(find_prev_fallback(s_cur_off), -1);
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    }
                } else if (pressed & PSP_CTRL_UP) {
                    if (s_size_idx < SIZE_COUNT - 1) {
                        s_size_idx++;
                        layout_page(s_cur_off);
                        snprintf(toast, sizeof(toast), "Text: %s", s_size_names[s_size_idx]);
                        toast_until = now + 1200000ULL;
                        sound_play(SND_TOGGLE);
                    }
                } else if (pressed & PSP_CTRL_DOWN) {
                    if (s_size_idx > 0) {
                        s_size_idx--;
                        layout_page(s_cur_off);
                        snprintf(toast, sizeof(toast), "Text: %s", s_size_names[s_size_idx]);
                        toast_until = now + 1200000ULL;
                        sound_play(SND_TOGGLE);
                    }
                } else if (pressed & PSP_CTRL_START) {
                    s_rot = (s_rot + 1) % 3;
                    s_nhist = 0;
                    s_turn_anim = 0.0f;
                    layout_page(s_cur_off);
                    snprintf(toast, sizeof(toast), "%s", s_rot_names[s_rot]);
                    toast_until = now + 1400000ULL;
                    sound_play(SND_TOGGLE);
                } else if (pressed & PSP_CTRL_TRIANGLE) {
                    const int vis = chap_vis();
                    int ci = current_chapter_idx(s_cur_off);
                    chap_sel = ci >= 0 ? ci : 0;
                    chap_scroll = chap_sel > vis / 2 - 1 ? chap_sel - (vis / 2 - 1) : 0;
                    if (s_nchapters > vis && chap_scroll > s_nchapters - vis)
                        chap_scroll = s_nchapters - vis;
                    if (chap_scroll < 0) chap_scroll = 0;
                    if (bmk_sel >= s_nbmks) bmk_sel = s_nbmks > 0 ? s_nbmks - 1 : 0;
                    menu_open = 1;
                    menu_tab = 0;
                    sound_play(SND_OPEN);
                }
            }
        }

        if (s_turn_anim > 0.0f) {
            s_turn_anim -= dt * 8.0f;
            if (s_turn_anim <= 0.0f) {
                s_turn_anim = 0.0f;
                dirty = 2;
            } else {
                dirty = 1;
            }
        }

        if (dirty > 0) {
            u64 draw_t0 = sceKernelGetSystemTimeWide();
            draw_reader_frame(book, menu_open, menu_tab, chap_sel, chap_scroll, bmk_sel, opt_sel, toast);
            if (!menu_open && !s_lookup && s_turn_anim <= 0.001f)
                s_last_page_us = sceKernelGetSystemTimeWide() - draw_t0;
            dirty--;
        } else {
            if (!osd_now && !rep_btn)
                books_set_cpu_fast(0);
            if (g_screen_off > 0 && (now - last_input) >= (u64)SCREEN_OFF_S[g_screen_off] * 1000000ULL) {
                book->saved_off = s_cur_off;
                save_prefs_and_positions(all_books, nbooks);
                if (sys_display(0)) {
                    dark = 1;
                } else {
                    gfx_begin(RGBA(0, 0, 0, 255));
                    gfx_end();
                    dark = 2;
                }
                continue;
            }
#ifdef PSP5_TEST
            testrun_frame(NULL);
#endif
            sceKernelDelayThread(16000);
        }
    }

    if (dark == 1)
        sys_display(1);
    books_set_cpu_fast(1);
    lookup_exit();
    font_set_serif(0);
    book->saved_off = s_cur_off;
    save_prefs_and_positions(all_books, nbooks);
    free_book();
}

static void clamp_picker_scroll(int sel, int *scroll)
{
    const int cols = picker_cols();
    const int rows = picker_rows();
    int row = sel / cols;
    if (row < *scroll)
        *scroll = row;
    if (row >= *scroll + rows)
        *scroll = row - rows + 1;
    if (*scroll < 0)
        *scroll = 0;
}

void books_run(volatile int *running)
{
    int nbooks = scan_books(s_books, MAX_BOOKS);
    s_cached_count = nbooks;
    load_prefs_and_positions(s_books, nbooks);
    s_font_id = font_reader_resolve(s_font_id);
    load_book_covers(s_books, nbooks);

    /* Always show the library screen first (covers), even with only one book.
     * A book picked in Search opens directly; Circle in the reader then returns here. */
    int open_idx = -1;
    if (s_open_name[0]) {
        for (int i = 0; i < nbooks; i++) {
            if (!strcasecmp(s_books[i].name, s_open_name)) {
                open_idx = i;
                break;
            }
        }
        s_open_name[0] = 0;
    }
    int sel = open_idx >= 0 ? open_idx : 0, scroll = 0, dirty = 2;
    if (open_idx >= 0) {
        clamp_picker_scroll(sel, &scroll);
        read_book_loop(&s_books[open_idx], s_books, nbooks, running);
        clamp_picker_scroll(sel, &scroll);
    }
    u32 old = ~0u;
    u64 last_input = sceKernelGetSystemTimeWide();

    while (*running) {
        if (sys_power_sleeping() || sys_power_resumed()) {
            save_prefs_and_positions(s_books, nbooks);
            sys_wait_resume(running);
            old = ~0u;
            dirty = 2;
            continue;
        }
        u64 now = sceKernelGetSystemTimeWide();
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(&pad, 1);
        u32 home_btn = g_control_center ? sys_home_buttons() : (sys_home_release(), 0u);
        u32 raw = (pad.Buttons & ~PSP_CTRL_HOME) | home_btn;
        u32 b = testrun_buttons(raw);
        u32 pressed = remap_dpad((b & ~old) & ~PSP_CTRL_HOLD);
        old = b;

        if (pressed) {
            last_input = now;
            dirty = 2;

            if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_SELECT | PSP_CTRL_HOME)) {
                sound_play(SND_BACK);
                break;
            } else if (pressed & PSP_CTRL_SQUARE) {
                s_theme_idx = (s_theme_idx + 1) % THEME_COUNT;
                sound_play(SND_TOGGLE);
            } else if (nbooks > 0 && (pressed & PSP_CTRL_START)) {
                s_rot = (s_rot + 1) % 3;
                clamp_picker_scroll(sel, &scroll);
                sound_play(SND_TOGGLE);
            } else if (nbooks > 0) {
                const int cols = picker_cols();
                if (pressed & PSP_CTRL_LEFT) {
                    if (sel > 0) { sel--; sound_play(SND_MOVE); }
                } else if (pressed & PSP_CTRL_RIGHT) {
                    if (sel + 1 < nbooks) { sel++; sound_play(SND_MOVE); }
                } else if (pressed & PSP_CTRL_UP) {
                    if (sel >= cols) { sel -= cols; sound_play(SND_MOVE); }
                } else if (pressed & PSP_CTRL_DOWN) {
                    if (sel + cols < nbooks) { sel += cols; sound_play(SND_MOVE); }
                } else if (pressed & PSP_CTRL_CROSS) {
                    sound_play(SND_SELECT);
                    read_book_loop(&s_books[sel], s_books, nbooks, running);
                    clamp_picker_scroll(sel, &scroll);
                    old = ~0u;
                    last_input = sceKernelGetSystemTimeWide();
                    dirty = 2;
                    continue;
                }
                clamp_picker_scroll(sel, &scroll);
            }
        }

        if (dirty > 0) {
            draw_picker(s_books, nbooks, sel, scroll);
            dirty--;
        } else {
            (void)last_input;
#ifdef PSP5_TEST
            testrun_frame(NULL);
#endif
            sceKernelDelayThread(16000);
        }
    }

    books_set_cpu_fast(1);
    font_set_serif(0);
    sys_home_release();
    free_book_covers();
    lookup_exit();
    dict_unload();
    save_prefs_and_positions(s_books, nbooks);
}
