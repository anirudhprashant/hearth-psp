/* Hearth – Native zero-lag TXT book reader
 *
 * Designed for PSP Street E1004:
 * - Single-read RAM load (< 50 ms for typical books)
 * - Visible-page-only word wrapping via intraFont (< 0.5 ms per page turn)
 * - Instant chapter jump (## headings)
 * - 4 themes (Night, Sepia, Boreal, Paper) and 3 font sizes
 * - Persistent reading position, theme, and font size in <g_data_dir>/books.pos
 * - Battery saving: drops CPU to 66/33 MHz and stops redundant GU draws when idle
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
#include "books.h"
#include "config.h"
#include "gfx.h"
#include "image.h"
#include "sound.h"
#include "system.h"
#include "testrun.h"
#include "theme.h"

#define MAX_BOOKS     64
#define MAX_CHAPTERS  512
#define MAX_LINES     40
#define LINE_BUF_SZ   192
#define HIST_MAX      8192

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
    int  bold;
    int  is_heading;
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

static const float s_font_sizes[3] = { 0.54f, 0.62f, 0.72f };
static const float s_line_heights[3] = { 15.5f, 18.0f, 21.0f };
static const char *const s_size_names[3] = { "S", "M", "L" };

static int s_cached_count = -1;

/* Reader state (active only inside books_run) */
static char *s_text = NULL;
static int   s_text_len = 0;
static Chapter *s_chapters = NULL;
static int   s_nchapters = 0;

static PageLine s_lines[MAX_LINES];
static int   s_nlines = 0;
static int   s_cur_off = 0;
static int   s_page_end = 0;

static int  *s_hist = NULL;
static int   s_nhist = 0;

static int   s_theme_idx = 0;
static int   s_size_idx = 1; /* default M (0.62f) */
static int   s_rot = 0;      /* 0 = Landscape 480x272, 1 = Portrait CW (D-pad top), 2 = Portrait CCW (face buttons top) */

static BookEntry s_books[MAX_BOOKS];
static Texture *s_covers[MAX_BOOKS];
static u32 s_cover_spine[MAX_BOOKS];
static char s_pos_buf[4096];
static char s_open_name[128]; /* book picked in Search: opened directly on next books_run */

static const char *const s_rot_names[3] = { "Landscape", "Portrait", "Portrait (Flip)" };

/* Virtual viewport geometry for current orientation */
static float v_w(void) { return s_rot == 0 ? (float)SCREEN_W : (float)SCREEN_H; }
static float v_h(void) { return s_rot == 0 ? (float)SCREEN_H : (float)SCREEN_W; }
static float pad_x(void) { return s_rot == 0 ? 22.0f : 16.0f; }
static float pad_top(void) { return s_rot == 0 ? 18.0f : 20.0f; }
static float text_max_w(void) { return v_w() - pad_x() * 2.0f; }
static float text_bottom(void) { return v_h() - 36.0f; }
static float footer_y(void) { return v_h() - 26.0f; }
static int   chap_vis(void) { return s_rot == 0 ? 8 : 16; }
static int picker_cols(void) { return s_rot == 0 ? 5 : 3; }
static float picker_row_h(void) { return s_rot == 0 ? 98.0f : 108.0f; }
static float picker_y0(void)    { return s_rot == 0 ? 49.0f : 54.0f; }
static int picker_rows(void)
{
    int r = (int)((text_bottom() - picker_y0() + 10.0f) / picker_row_h());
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
                if (val >= 0 && val < 3)
                    s_size_idx = val;
            } else if (strcmp(p, "__rot") == 0) {
                if (val >= 0 && val < 3)
                    s_rot = val;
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
    int n = snprintf(line, sizeof(line), "__theme=%d\n__size=%d\n__rot=%d\n", s_theme_idx, s_size_idx, s_rot);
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
    float lh = s_line_heights[s_size_idx];
    float hsize = fsize + 0.14f;
    float hlh = lh + 5.0f;
    float max_w = text_max_w();
    float bot = text_bottom();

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

        /* Heading line: "## Title" */
        int is_heading = (trimmed_end - pos > 3 && s_text[pos] == '#' && s_text[pos + 1] == '#' && s_text[pos + 2] == ' ');
        if (is_heading) {
            if (s_nlines > 0) {
                /* If near the bottom of the page, start heading cleanly on next page */
                if (y + hlh * 1.4f > bot)
                    break;
                y += lh * 0.55f;
            }
            int hpos = pos + 3;
            int first_hline = 1;
            while (hpos < trimmed_end && s_nlines < MAX_LINES) {
                if (y > bot)
                    break;
                int np = hpos;
                PageLine *pl = &s_lines[s_nlines];
                int n = wrap_one_line(hpos, trimmed_end, hsize, 1, max_w, pl->text, sizeof(pl->text), &np);
                if (n <= 0)
                    break;
                pl->y = y;
                pl->size = hsize;
                pl->bold = 1;
                pl->is_heading = first_hline ? 1 : 2;
                s_nlines++;
                first_hline = 0;
                y += hlh;
                hpos = np;
            }
            if (hpos < trimmed_end) {
                pos = hpos;
                break;
            }
            y += lh * 0.25f;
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
    /* Approximate chars per page based on font size */
    static const int est_chars[3] = { 660, 500, 360 };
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

static void draw_reader_frame(const BookEntry *book, int show_chapters, int chap_sel, int chap_scroll,
                              int show_hud_hint, const char *toast)
{
    const ReaderTheme *th = &s_themes[s_theme_idx];
    float vw = v_w(), vh = v_h();
    float px_m = pad_x(), max_w = text_max_w(), bot = text_bottom(), fy = footer_y();

    gfx_begin(th->bg);

    /* Subtle heading divider & text lines */
    for (int i = 0; i < s_nlines; i++) {
        const PageLine *pl = &s_lines[i];
        u32 col = pl->is_heading ? th->heading : th->fg;
        r_text(px_m, pl->y, pl->size, pl->bold, col, ALIGN_LEFT, pl->text);
        if (pl->is_heading && (i + 1 >= s_nlines || !s_lines[i + 1].is_heading)) {
            r_rect(px_m, pl->y + 4.5f, 44.0f, 1.5f, reader_accent());
        }
    }

    /* Thin progress bar across bottom edge */
    float pct = (s_text_len > 0) ? (float)s_page_end / (float)s_text_len : 0.0f;
    if (pct > 1.0f) pct = 1.0f;
    if (pct < 0.0f) pct = 0.0f;
    r_rect(0, vh - 2, vw, 2, th->rule);
    r_rect(0, vh - 2, vw * pct, 2, reader_accent());

    /* Subtle footer separator */
    r_rect(px_m, bot + 6.0f, max_w, 1.0f, th->rule);

    /* Footer left: current chapter title (or book title) */
    int cidx = current_chapter_idx(s_cur_off);
    const char *chap_lbl = (cidx >= 0) ? s_chapters[cidx].title : book->title;
    char right_lbl[48];
    int hh = 0, mm = 0;
    int bat = scePowerGetBatteryLifePercent();
    int ipct = (int)(pct * 100.0f + 0.5f);
    if (ipct > 100) ipct = 100;
    if (local_hm(&hh, &mm)) {
        if (s_rot == 0 && bat >= 0 && bat <= 100)
            snprintf(right_lbl, sizeof(right_lbl), "%d%%  ·  %d%% bat  ·  %02d:%02d", ipct, bat, hh, mm);
        else
            snprintf(right_lbl, sizeof(right_lbl), "%d%%  ·  %02d:%02d", ipct, hh, mm);
    } else {
        if (s_rot == 0 && bat >= 0 && bat <= 100)
            snprintf(right_lbl, sizeof(right_lbl), "%d%%  ·  %d%% bat", ipct, bat);
        else if (bat >= 0 && bat <= 100)
            snprintf(right_lbl, sizeof(right_lbl), "%d%%  ·  %d%%", ipct, bat);
        else
            snprintf(right_lbl, sizeof(right_lbl), "%d%%", ipct);
    }

    float rw = text_width(0.48f, 0, right_lbl);
    char left_fit[96];
    text_ellipsis(left_fit, sizeof(left_fit), chap_lbl, 0.48f, max_w - rw - 14.0f);
    r_text(px_m, fy + 12.0f, 0.48f, 0, th->dim, ALIGN_LEFT, left_fit);
    r_text(vw - px_m, fy + 12.0f, 0.48f, 0, th->dim, ALIGN_RIGHT, right_lbl);

    /* Transient toast / initial brief hint (bottom-center above footer) */
    if (toast && toast[0]) {
        float tw = text_width(0.50f, 0, toast) + 22.0f;
        float tx = (vw - tw) / 2.0f;
        float ty = bot - 24.0f;
        r_round_rect(tx, ty, tw, 22.0f, 11.0f, th->panel);
        r_ring(tx, ty, tw, 22.0f, 11.0f, th->rule);
        r_text(vw / 2.0f, ty + 15.0f, 0.50f, 0, th->heading, ALIGN_CENTER, toast);
    } else if (show_hud_hint) {
        const char *hint = s_rot == 0
            ? "L/R Page  ·  [] Theme  ·  ^ Chap  ·  START Rotate  ·  O Exit"
            : "L/R Page  ·  [] Theme  ·  START Rotate";
        float hw = text_width(0.46f, 0, hint) + 20.0f;
        if (hw > vw - 16.0f) hw = vw - 16.0f;
        float hx = (vw - hw) / 2.0f;
        float hy = bot - 22.0f;
        r_round_rect(hx, hy, hw, 20.0f, 10.0f, th->panel);
        r_ring(hx, hy, hw, 20.0f, 10.0f, th->rule);
        r_text(vw / 2.0f, hy + 14.0f, 0.46f, 0, th->dim, ALIGN_CENTER, hint);
    }

    /* Chapter Jump overlay (Triangle) */
    if (show_chapters) {
        r_rect(0, 0, vw, vh, is_light_theme() ? RGBA(28, 24, 18, 92) : RGBA(0, 0, 0, 145));
        float px = s_rot == 0 ? 38.0f : 16.0f;
        float py = s_rot == 0 ? 26.0f : 34.0f;
        float pw = vw - px * 2.0f;
        float ph = vh - py * 2.0f;
        r_round_rect(px, py, pw, ph, 10.0f, th->panel);
        r_ring(px, py, pw, ph, 10.0f, th->rule);

        r_text(px + 16.0f, py + 24.0f, 0.66f, 1, th->heading, ALIGN_LEFT, "Chapters");
        char cnt[24];
        snprintf(cnt, sizeof(cnt), "%d", s_nchapters);
        r_text(px + pw - 16.0f, py + 24.0f, 0.52f, 0, th->dim, ALIGN_RIGHT, cnt);
        r_rect(px + 14.0f, py + 32.0f, pw - 28.0f, 1.0f, th->rule);

        if (s_nchapters <= 0) {
            r_text(vw / 2.0f, py + ph / 2.0f + 4.0f, 0.58f, 0, th->dim, ALIGN_CENTER,
                   "No chapter headings found");
        } else {
            const int vis = chap_vis();
            const float rh = s_rot == 0 ? 20.0f : 22.0f;
            const float y0 = py + 38.0f;
            for (int i = 0; i < vis && chap_scroll + i < s_nchapters; i++) {
                int idx = chap_scroll + i;
                float ry = y0 + i * rh;
                if (idx == chap_sel)
                    r_round_rect(px + 10.0f, ry, pw - 20.0f, rh - 1.0f, 5.0f, th->sel_bg);
                int cpct = (s_text_len > 0) ? (int)((float)s_chapters[idx].offset / (float)s_text_len * 100.0f) : 0;
                char cp[12];
                snprintf(cp, sizeof(cp), "%d%%", cpct);
                float cpw = text_width(0.46f, 0, cp);
                char fit[96];
                text_ellipsis(fit, sizeof(fit), s_chapters[idx].title, 0.52f, pw - 48.0f - cpw);
                r_text(px + 18.0f, ry + rh * 0.68f, 0.52f, idx == chap_sel, idx == chap_sel ? th->heading : th->fg,
                       ALIGN_LEFT, fit);
                r_text(px + pw - 18.0f, ry + rh * 0.68f, 0.46f, 0, idx == chap_sel ? reader_accent() : th->dim,
                       ALIGN_RIGHT, cp);
            }
        }
        r_text(vw / 2.0f, py + ph - 10.0f, 0.46f, 0, th->dim, ALIGN_CENTER,
               s_rot == 0 ? "Up/Down Select  ·  L/R Page  ·  X Jump  ·  O Close"
                          : "Up/Dn  ·  X Jump  ·  O Close");
    }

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
    float vw = v_w(), px_m = pad_x(), max_w = text_max_w(), bot = text_bottom(), fy = footer_y();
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

static void read_book_loop(BookEntry *book, BookEntry *all_books, int nbooks, volatile int *running)
{
    if (!load_book(book))
        return;

    layout_page(s_cur_off);

    int show_chapters = 0;
    int chap_sel = 0;
    int chap_scroll = 0;
    int dirty = 2; /* draw both GU buffers on any state change */
    int last_minute = -1;
    int prev_hint = 1;

    char toast[48] = "";
    u64 toast_until = 0;
    u64 start_t = sceKernelGetSystemTimeWide();
    u64 last_input = start_t;
    u64 hint_until = start_t + 2600000ULL;

    u32 old = ~0u;

    while (*running) {
        if (sys_power_sleeping() || sys_power_resumed()) {
            book->saved_off = s_cur_off;
            save_prefs_and_positions(all_books, nbooks);
            sys_wait_resume(running);
            old = ~0u;
            dirty = 2;
            continue;
        }
        u64 now = sceKernelGetSystemTimeWide();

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
        int show_hint = (!show_chapters && !toast[0] && now < hint_until);
        if (show_hint != prev_hint) {
            prev_hint = show_hint;
            dirty = 2;
        }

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

            if (show_chapters) {
                const int vis = chap_vis();
                if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_TRIANGLE | PSP_CTRL_SELECT | PSP_CTRL_HOME)) {
                    show_chapters = 0;
                    sound_play(SND_BACK);
                } else if (pressed & PSP_CTRL_UP) {
                    if (chap_sel > 0) {
                        chap_sel--;
                        sound_play(SND_MOVE);
                    }
                } else if (pressed & PSP_CTRL_DOWN) {
                    if (chap_sel + 1 < s_nchapters) {
                        chap_sel++;
                        sound_play(SND_MOVE);
                    }
                } else if (pressed & PSP_CTRL_LTRIGGER) {
                    chap_sel = chap_sel > vis ? chap_sel - vis : 0;
                    sound_play(SND_MOVE);
                } else if (pressed & PSP_CTRL_RTRIGGER) {
                    chap_sel += vis;
                    if (chap_sel >= s_nchapters) chap_sel = s_nchapters - 1;
                    sound_play(SND_MOVE);
                } else if ((pressed & PSP_CTRL_CROSS) && s_nchapters > 0) {
                    if (s_hist && s_nhist < HIST_MAX)
                        s_hist[s_nhist++] = s_cur_off;
                    layout_page(s_chapters[chap_sel].offset);
                    book->saved_off = s_cur_off;
                    show_chapters = 0;
                    sound_play(SND_SELECT);
                }
                if (chap_sel < chap_scroll)
                    chap_scroll = chap_sel;
                if (chap_sel >= chap_scroll + vis)
                    chap_scroll = chap_sel - vis + 1;
            } else {
                if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_SELECT | PSP_CTRL_HOME)) {
                    sound_play(SND_BACK);
                    break;
                } else if (pressed & (PSP_CTRL_RTRIGGER | PSP_CTRL_RIGHT | PSP_CTRL_CROSS)) {
                    if (s_page_end < s_text_len) {
                        if (s_hist && s_nhist < HIST_MAX)
                            s_hist[s_nhist++] = s_cur_off;
                        layout_page(s_page_end);
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    }
                } else if (pressed & (PSP_CTRL_LTRIGGER | PSP_CTRL_LEFT)) {
                    if (s_nhist > 0 && s_hist) {
                        layout_page(s_hist[--s_nhist]);
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    } else if (s_cur_off > 0) {
                        layout_page(find_prev_fallback(s_cur_off));
                        book->saved_off = s_cur_off;
                        sound_play(SND_MOVE);
                    }
                } else if (pressed & PSP_CTRL_UP) {
                    if (s_size_idx < 2) {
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
                } else if (pressed & PSP_CTRL_SQUARE) {
                    s_theme_idx = (s_theme_idx + 1) % THEME_COUNT;
                    snprintf(toast, sizeof(toast), "Theme: %s", s_themes[s_theme_idx].name);
                    toast_until = now + 1200000ULL;
                    sound_play(SND_TOGGLE);
                } else if (pressed & PSP_CTRL_START) {
                    s_rot = (s_rot + 1) % 3;
                    s_nhist = 0;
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
                    show_chapters = 1;
                    sound_play(SND_OPEN);
                }
            }
        }

        if (dirty > 0) {
            draw_reader_frame(book, show_chapters, chap_sel, chap_scroll, show_hint, toast);
            dirty--;
        } else {
            /* Battery-saving idle: zero GPU redraws and hardware WAIT sleep between polls */
            (void)last_input;
#ifdef PSP5_TEST
            testrun_frame(NULL);
#endif
            sceKernelDelayThread(16000);
        }
    }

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

    sys_home_release();
    free_book_covers();
    save_prefs_and_positions(s_books, nbooks);
}
