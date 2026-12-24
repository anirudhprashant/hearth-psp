/* Hearth - offline dictionary for Books.
 *
 * Reads dictionary.dat built by tools/make_dictionary.py from WordNet 3.0:
 *   header (32 bytes) + NUL-separated sorted word list + {u32 word_off, u32 def_off}[] + defs
 * The word list + index (~1.5 MB) are held in RAM while the dictionary is in use;
 * definitions are read on demand from the file.
 */
#include <pspkernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "dict.h"
#include "system.h"

#define DICT_HEADER_SIZE 32
#define DICT_DEF_BUF      600

static SceUID s_fd = -1;
static char  *s_words = NULL;
static u32   *s_index = NULL;
static u32    s_n = 0;
static u32    s_words_off = 0;
static u32    s_words_bytes = 0;
static int    s_tried = 0;
static int    s_ok = 0;

static int read_full(SceUID fd, void *buf, int len)
{
    int total = 0;
    while (total < len) {
        int got = sceIoRead(fd, (u8 *)buf + total, len - total);
        if (got <= 0)
            return total;
        total += got;
    }
    return total;
}

void dict_unload(void)
{
    if (s_fd >= 0) {
        sceIoClose(s_fd);
        s_fd = -1;
    }
    free(s_words);
    s_words = NULL;
    free(s_index);
    s_index = NULL;
    s_n = 0;
    s_words_off = 0;
    s_words_bytes = 0;
    s_tried = 0;
    s_ok = 0;
}

int dict_ready(void)
{
    if (s_ok)
        return 1;
    if (s_tried)
        return 0;
    s_tried = 1;

    char path[96];
    snprintf(path, sizeof(path), "%s/dictionary.dat", g_data_dir);
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return 0;

    u8 hdr[DICT_HEADER_SIZE];
    if (read_full(fd, hdr, sizeof(hdr)) != (int)sizeof(hdr) || memcmp(hdr, "HRTHDICT", 8) != 0) {
        sceIoClose(fd);
        return 0;
    }
    u32 v[6];
    memcpy(v, hdr + 8, sizeof(v)); /* version, n, words_off, words_bytes, idx_off, defs_off */
    if (v[0] != 1 || v[1] == 0 || v[1] > 500000 ||
        v[3] == 0 || v[3] > 8u * 1024u * 1024u ||
        v[2] < DICT_HEADER_SIZE || v[4] < v[2] + v[3] || v[5] < v[4] + v[1] * 8u) {
        sceIoClose(fd);
        return 0;
    }

    u32 n = v[1], words_off = v[2], words_bytes = v[3], idx_off = v[4];
    char *words = (char *)malloc(words_bytes + 1);
    u32 *idx = (u32 *)malloc((size_t)n * 8);
    if (!words || !idx) {
        free(words);
        free(idx);
        sceIoClose(fd);
        return 0;
    }
    if (sceIoLseek(fd, (SceOff)words_off, PSP_SEEK_SET) < 0 ||
        read_full(fd, words, (int)words_bytes) != (int)words_bytes ||
        sceIoLseek(fd, (SceOff)idx_off, PSP_SEEK_SET) < 0 ||
        read_full(fd, idx, (int)(n * 8)) != (int)(n * 8)) {
        free(words);
        free(idx);
        sceIoClose(fd);
        return 0;
    }
    words[words_bytes] = 0;

    s_words = words;
    s_index = idx;
    s_n = n;
    s_words_off = words_off;
    s_words_bytes = words_bytes;
    s_fd = fd;
    s_ok = 1;
    return 1;
}

static const char *word_at(u32 i)
{
    u32 off = s_index[i * 2];
    if (off < s_words_off || off >= s_words_off + s_words_bytes)
        return "";
    return s_words + (off - s_words_off);
}

static int find_key(const char *key)
{
    int lo = 0, hi = (int)s_n - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int c = strcmp(word_at((u32)mid), key);
        if (c == 0)
            return mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

static int read_def(int idx, char *out, int out_sz)
{
    if (idx < 0 || !out || out_sz <= 0)
        return 0;
    u32 def_off = s_index[(u32)idx * 2 + 1];
    if (sceIoLseek(s_fd, (SceOff)def_off, PSP_SEEK_SET) < 0)
        return 0;
    u8 buf[DICT_DEF_BUF];
    int want = sizeof(buf);
    if (want > out_sz + 1)
        want = out_sz + 1;
    int got = sceIoRead(s_fd, buf, want);
    if (got < 2)
        return 0;
    int len = (int)buf[0] | ((int)buf[1] << 8);
    if (len > got - 2)
        len = got - 2;
    if (len >= out_sz)
        len = out_sz - 1;
    memcpy(out, buf + 2, (size_t)len);
    out[len] = 0;
    return len > 0;
}

static int try_candidate(const char *cand, char *def, int def_sz, char *base, int base_sz)
{
    if (!cand || !cand[0])
        return 0;
    int idx = find_key(cand);
    if (idx < 0 || !read_def(idx, def, def_sz))
        return 0;
    if (base && base_sz)
        snprintf(base, (size_t)base_sz, "%s", cand);
    return 1;
}

/* Lowercase ASCII + curly apostrophes; returns 0 for words with unsupported chars. */
static int normalize(const char *in, char *out, int out_sz)
{
    int n = 0;
    const u8 *p = (const u8 *)in;
    while (*p) {
        u8 c = *p;
        if (c == 0xE2 && p[1] == 0x80 && (p[2] == 0x99 || p[2] == 0x98)) {
            if (n < out_sz - 1)
                out[n++] = '\'';
            p += 3;
            continue;
        }
        if (c >= 0x80)
            return 0;
        if (isalpha(c) || c == '\'' || c == '-') {
            if (n >= out_sz - 1)
                return 0;
            out[n++] = (char)tolower(c);
        } else if (isdigit(c)) {
            if (n >= out_sz - 1)
                return 0;
            out[n++] = (char)c;
        }
        p++;
    }
    while (n > 0 && (out[n - 1] == '\'' || out[n - 1] == '-'))
        n--;
    while (n > 0 && (out[0] == '\'' || out[0] == '-')) {
        memmove(out, out + 1, (size_t)n);
        n--;
    }
    out[n] = 0;
    return n > 0;
}

/* English inflection/derivation candidates, most likely first. */
static int lookup_root(const char *w, char *def, int def_sz, char *base, int base_sz)
{
    char c[80];
    size_t n = strlen(w);

#define TRY(s) do { if (try_candidate((s), def, def_sz, base, base_sz)) return 1; } while (0)
#define TRY_COPY(prefix_len) do { \
        if ((size_t)(prefix_len) < sizeof(c)) { \
            memcpy(c, w, (size_t)(prefix_len)); c[(prefix_len)] = 0; TRY(c); \
        } \
    } while (0)
#define TRY_ADD(prefix_len, suffix) do { \
        if ((size_t)(prefix_len) + strlen(suffix) < sizeof(c)) { \
            memcpy(c, w, (size_t)(prefix_len)); \
            strcpy(c + (prefix_len), (suffix)); TRY(c); \
        } \
    } while (0)

    /* possessive / contractions */
    if (n > 2 && w[n - 2] == '\'' && w[n - 1] == 's')
        TRY_COPY(n - 2);
    if (n > 2 && w[n - 2] == 's' && w[n - 1] == '\'')
        TRY_COPY(n - 2);
    if (n > 3 && strcmp(w + n - 3, "n't") == 0) {
        if (strcmp(w, "can't") == 0) TRY("can");
        else if (strcmp(w, "won't") == 0) TRY("will");
        else if (strcmp(w, "shan't") == 0) TRY("shall");
        else TRY_COPY(n - 3);
    }
    /* plural / 3rd person */
    if (n > 3 && w[n - 1] == 's') {
        if (strcmp(w + n - 3, "ies") == 0) {
            TRY_ADD(n - 3, "y");
        }
        TRY_COPY(n - 1);
        if (n > 4) TRY_COPY(n - 2); /* boxes -> box, watches -> watch, goes -> go */
    }
    /* -ing */
    if (n > 4 && strcmp(w + n - 3, "ing") == 0) {
        size_t sl = n - 3;
        if (n > 4 && strcmp(w + n - 4, "ying") == 0 && n - 4 >= 1) {
            /* lying -> lie, dying -> die, tying -> tie (before dye etc.) */
            TRY_ADD(n - 4, "ie");
        }
        TRY_ADD(sl, "e"); /* making -> make, using -> use */
        TRY_COPY(sl);     /* walking -> walk */
        if (sl >= 3 && w[sl - 1] == w[sl - 2]) /* running -> run */
            TRY_COPY(sl - 1);
    }
    /* -ed */
    if (n > 3 && strcmp(w + n - 2, "ed") == 0) {
        size_t sl = n - 2;
        if (n > 4 && strcmp(w + n - 3, "ied") == 0) {
            TRY_ADD(n - 3, "y"); /* tried -> try, studied -> study */
        }
        TRY_ADD(sl, "e"); /* hoped -> hope, baked -> bake, died -> die */
        TRY_COPY(sl);     /* walked -> walk */
        if (sl >= 3 && w[sl - 1] == w[sl - 2]) /* stopped -> stop */
            TRY_COPY(sl - 1);
    }
    /* comparative / superlative */
    {
        int is_est = (n > 5 && strcmp(w + n - 3, "est") == 0);
        int is_er  = (n > 4 && strcmp(w + n - 2, "er") == 0);
        if (is_er && n > 5 && strcmp(w + n - 3, "ier") == 0) {
            TRY_ADD(n - 3, "y"); /* happier -> happy */
        }
        if (is_est && n > 6 && strcmp(w + n - 4, "iest") == 0) {
            TRY_ADD(n - 4, "y"); /* happiest -> happy */
        }
        if (is_est || is_er) {
            size_t sl = is_est ? n - 3 : n - 2;
            TRY_ADD(sl, "e"); /* nicer -> nice, largest -> large */
            TRY_COPY(sl);     /* faster -> fast */
            if (sl >= 3 && w[sl - 1] == w[sl - 2])
                TRY_COPY(sl - 1); /* bigger -> big */
        }
    }
    /* adverbs */
    if (n > 4 && strcmp(w + n - 2, "ly") == 0) {
        size_t sl = n - 2;
        if (n > 5 && strcmp(w + n - 3, "ily") == 0)
            TRY_ADD(n - 3, "y");
        if (n > 6 && strcmp(w + n - 6, "ically") == 0) {
            TRY_ADD(n - 6, "ic"); /* basically -> basic, musically -> music */
        }
        TRY_ADD(sl, "e"); /* gently -> gentle */
        TRY_COPY(sl);     /* quickly -> quick */
        if (sl >= 3 && w[sl - 1] == w[sl - 2])
            TRY_COPY(sl - 1);
    }
    /* hyphenated compounds: try each part */
    {
        const char *dash = strchr(w, '-');
        if (dash && dash != w && dash[1]) {
            TRY(dash + 1);
        }
    }
#undef TRY
#undef TRY_COPY
#undef TRY_ADD
    return 0;
}

int dict_lookup(const char *word, char *def, int def_sz, char *base, int base_sz)
{
    if (!dict_ready())
        return -1;
    if (!word || !def || def_sz <= 0)
        return 0;
    if (base && base_sz > 0)
        base[0] = 0;

    char w[64];
    if (!normalize(word, w, sizeof(w)))
        return 0;

    if (try_candidate(w, def, def_sz, base, base_sz))
        return 1;
    if (lookup_root(w, def, def_sz, base, base_sz))
        return 1;
    return 0;
}
