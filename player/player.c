/* Hearth Player – Standalone MP4 (H.264 + AAC) player using Sony's official
 * real-PSP-verified sceMp4 + sceMpegAvcResourceInit + sceMpegAvcDecode + sceMp4AacDecode
 * pipeline (same sequence as pspautotests/tests/video/mp4/mp4timing.c & Sony PlayView).
 *
 * Launched by Hearth via ms0:/PSP5/PLAYER.PBP with target movie path in ms0:/PSP5/play.txt.
 * Uses PSP_HEAP_SIZE_KB(1024) so 0x08C00000 stays completely free for sceMpegAvcResourceInit(1).
 * Exits via sceKernelExitGame(), which returns straight to Hearth when launched from ARK. */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspctrl.h>
#include <pspaudio.h>
#include <psppower.h>
#include <psprtc.h>
#include <psputility.h>
#include <psputility_modules.h>
#include <pspmpeg.h>
#include <intraFont.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

PSP_MODULE_INFO("hearth_player", PSP_MODULE_USER, 0, 1);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
/* CRITICAL: keeps 0x08C00000 free for sceMpegAvcResourceInit(1) */
PSP_HEAP_SIZE_KB(1024);

#define PSP_MODULE_AV_MP4 0x0308
#define MP4_TRACK_VIDEO   0x11
#define MP4_TRACK_AUDIO   0x20
#define ALREADY_LOADED    0x80020139
#define ALREADY_LOADED2   0x80111102

#define SCREEN_W      480
#define SCREEN_H      272
#define BUF_W         512
#define FB_SIZE       (BUF_W * SCREEN_H * 4)
#define STREAM_BUF_SZ (128 * 1024)
#define AUDIO_BUFS    16
#define AUDIO_SAMPLES 1024
#define MAX_HIGH_ALLOC 32

#define RGBA(r, g, b, a) ((u32)(r) | ((u32)(g) << 8) | ((u32)(b) << 16) | ((u32)(a) << 24))
#define FOURCC(a, b, c, d) ((u32)(a) << 24 | (u32)(b) << 16 | (u32)(c) << 8 | (u32)(d))

/* sceMp4 & sceMpegAvcResource prototypes (provided by mp4_imports.S) */
typedef struct SceMp4Callbacks {
    void *param;
    SceOff (*tell)(void *param);
    SceOff (*seek)(void *param, SceOff offset, int whence);
    int (*read)(void *param, void *buf, int size);
} SceMp4Callbacks;

int sceMp4Init(int unk1, int unk2);
int sceMp4Finish(void);
int sceMp4Create(u32 *mp4, SceMp4Callbacks *callbacks, void *readBuffer, int readBufferSize);
int sceMp4Delete(u32 *mp4);
int sceMp4GetMovieInfo(u32 *mp4, u32 *info);
int sceMp4GetNumberOfSpecificTrack(u32 *mp4, int trackType);
int sceMp4RegistTrack(u32 *mp4, int trackType, int unknown, SceMp4Callbacks *callbacks, void *track);
int sceMp4UnregistTrack(u32 *mp4, void *track);
int sceMp4TrackSampleBufQueryMemSize(int trackType, int numSamples, int maxSampleSize, int unknown, int readBufferSize);
int sceMp4TrackSampleBufConstruct(u32 *mp4, void *track, void *buffer, int memSize, int numSamples, int maxSampleSize, int unknown, int readBufferSize);
int sceMp4TrackSampleBufDestruct(u32 *mp4, void *track);
int sceMp4GetAvcTrackInfoData(u32 *mp4, void *track, u32 *info);
int sceMp4GetAacTrackInfoData(u32 *mp4, void *track, u32 *info);
int sceMp4TrackSampleBufFlush(u32 *mp4, void *track);
int sceMp4PutSampleNum(u32 *mp4, void *track, int sample);
int sceMp4TrackSampleBufAvailableSize(u32 *mp4, void *track, int *writableSamples, int *writableBytes);
int sceMp4TrackSampleBufPut(u32 *mp4, void *track, int samples);
int sceMp4GetAvcAu(u32 *mp4, void *track, SceMpegAu *au, void *info);
int sceMp4GetAacAu(u32 *mp4, void *track, SceMpegAu *au, void *info);
int sceMp4AacDecodeInitResource(int unknown);
int sceMp4AacDecodeInit(void *aac);
int sceMp4AacDecode(void *aac, SceMpegAu *au, void *out, int init, int frequency);
int sceMp4AacDecodeExit(void *aac);
int sceMp4AacDecodeTermResource(void);

int sceMpegAvcResourceInit(int unknown);
int sceMpegAvcResourceFinish(void);
void *sceMpegAvcResourceGetAvcDecTopAddr(void);
void *sceMpegAvcResourceGetAvcEsBuf(void);

/* --- Global state & exit callback --- */

static volatile int g_running = 1;
static char g_data_dir[24] = "ms0:/PSP5";
static char g_movie_path[256];
static const char *g_movie_name = "";

static SceUID g_high_ids[MAX_HIGH_ALLOC];
static int g_nhigh = 0;

static unsigned int __attribute__((aligned(64))) g_list[64 * 1024];
static intraFont *g_font = NULL;
static int g_gu_ready = 0;
static int g_draw_buf = 0;

/* Sony MP4/MPEG state (64-byte aligned) */
static u32 g_mp4[64] __attribute__((aligned(64)));
static u8  g_videoTrack[16384] __attribute__((aligned(64)));
static u8  g_audioTrack[16384] __attribute__((aligned(64)));
static u32 g_aac[16] __attribute__((aligned(64)));
static SceMpeg g_mpeg;
static SceMpegAu g_videoAu, g_audioAu;
static u32 g_auInfo[16];

static void *g_frameBuf[2];
static void *g_stopBufs[4];
static void *g_audioBufs[AUDIO_BUFS];
static volatile int g_audioDecoded = 0;
static volatile int g_audioPlayed = 0;
static volatile u64 g_audioTickUs = 0;
static volatile int g_audioPaused = 0;
static volatile int g_audioQuit = 0;
static volatile int g_audioResetBase = 0;
static int g_sampleRate = 48000;

#ifdef PLAYER_TEST
#include <stdarg.h>

static void tlog(const char *fmt, ...)
{
    char path[64];
    snprintf(path, sizeof(path), "%s/player_test.log", g_data_dir);
    SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0666);
    if (fd < 0)
        return;
    char buf[384];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n > 0) {
        if (n >= (int)sizeof(buf) - 1)
            n = (int)sizeof(buf) - 2;
        buf[n++] = '\n';
        sceIoWrite(fd, buf, n);
    }
    sceIoClose(fd);
}

static void tshot(const char *name)
{
    char dir[64], req[96];
    snprintf(dir, sizeof(dir), "%s/shots", g_data_dir);
    sceIoMkdir(dir, 0777);
    snprintf(req, sizeof(req), "%s/%s.req", dir, name);
    SceUID fd = sceIoOpen(req, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
    if (fd >= 0)
        sceIoClose(fd);
    for (int i = 0; i < 300; i++) {
        SceUID chk = sceIoOpen(req, PSP_O_RDONLY, 0);
        if (chk < 0)
            break;
        sceIoClose(chk);
        sceKernelDelayThread(50000);
    }
}

typedef struct {
    int type; /* 0=wait, 1=press, 2=shot, 3=quit */
    int val;
    u32 btn;
    char name[48];
} TestCmd;

static TestCmd g_tcmds[128];
static int g_ntcmds = 0;
static int g_tidx = 0;
static int g_twait = 0;
static int g_tactive = 0;

static void tload_script(void)
{
    char logp[64], path[64];
    snprintf(logp, sizeof(logp), "%s/player_test.log", g_data_dir);
    SceUID lfd = sceIoOpen(logp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
    if (lfd >= 0)
        sceIoClose(lfd);

    snprintf(path, sizeof(path), "%s/player_test.txt", g_data_dir);
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return;
    static char buf[4096];
    int got = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (got <= 0)
        return;
    buf[got] = 0;
    char *line = buf;
    while (*line && g_ntcmds < 128) {
        char *eol = strchr(line, '\n');
        if (eol) *eol = 0;
        char *cr = strchr(line, '\r');
        if (cr) *cr = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (*line && *line != '#') {
            TestCmd *c = &g_tcmds[g_ntcmds];
            memset(c, 0, sizeof(*c));
            if (strncmp(line, "wait ", 5) == 0) {
                c->type = 0;
                c->val = atoi(line + 5);
                g_ntcmds++;
            } else if (strncmp(line, "press ", 6) == 0) {
                const char *b = line + 6;
                c->type = 1;
                if (strcasecmp(b, "RIGHT") == 0) c->btn = PSP_CTRL_RIGHT;
                else if (strcasecmp(b, "LEFT") == 0) c->btn = PSP_CTRL_LEFT;
                else if (strcasecmp(b, "R") == 0) c->btn = PSP_CTRL_RTRIGGER;
                else if (strcasecmp(b, "L") == 0) c->btn = PSP_CTRL_LTRIGGER;
                else if (strcasecmp(b, "CROSS") == 0) c->btn = PSP_CTRL_CROSS;
                else if (strcasecmp(b, "CIRCLE") == 0) c->btn = PSP_CTRL_CIRCLE;
                else if (strcasecmp(b, "TRIANGLE") == 0) c->btn = PSP_CTRL_TRIANGLE;
                if (c->btn) g_ntcmds++;
            } else if (strncmp(line, "shot ", 5) == 0) {
                c->type = 2;
                snprintf(c->name, sizeof(c->name), "%s", line + 5);
                g_ntcmds++;
            } else if (strcmp(line, "quit") == 0) {
                c->type = 3;
                g_ntcmds++;
            }
        }
        if (!eol) break;
        line = eol + 1;
    }
    g_tactive = (g_ntcmds > 0);
    tlog("SCRIPT loaded=%d movie=%s", g_ntcmds, g_movie_path);
}

static u32 tstep_buttons(int *want_quit, char *shot_name, int shot_sz)
{
    *want_quit = 0;
    shot_name[0] = 0;
    if (!g_tactive)
        return 0;
    while (g_tidx < g_ntcmds) {
        TestCmd *c = &g_tcmds[g_tidx];
        if (c->type == 0) {
            if (g_twait <= 0)
                g_twait = c->val;
            g_twait--;
            if (g_twait <= 0)
                g_tidx++;
            return 0;
        } else if (c->type == 1) {
            g_tidx++;
            return c->btn;
        } else if (c->type == 2) {
            snprintf(shot_name, shot_sz, "%s", c->name);
            g_tidx++;
            return 0;
        } else if (c->type == 3) {
            g_tidx++;
            *want_quit = 1;
            return 0;
        }
    }
    return 0;
}
#endif

/* --- High-partition allocator (keeps 0x08C00000 completely untouched) --- */

static void *alloc_high(int size)
{
    if (size <= 0 || g_nhigh >= MAX_HIGH_ALLOC)
        return NULL;
    SceUID id = sceKernelAllocPartitionMemory(2, "hplay", PSP_SMEM_High, size + 64, NULL);
    if (id < 0)
        return NULL;
    g_high_ids[g_nhigh++] = id;
    return (void *)(((u32)sceKernelGetBlockHeadAddr(id) + 63) & ~63);
}

static void free_all_high(void)
{
    for (int i = g_nhigh - 1; i >= 0; i--)
        sceKernelFreePartitionMemory(g_high_ids[i]);
    g_nhigh = 0;
}

/* --- Exit callback --- */

static int exit_cb(int arg1, int arg2, void *common)
{
    g_running = 0;
    return 0;
}

static int cb_thread(SceSize args, void *argp)
{
    int cbid = sceKernelCreateCallback("ExitCb", exit_cb, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static void setup_callbacks(void)
{
    int th = sceKernelCreateThread("cb_th", cb_thread, 0x11, 0xFA0, 0, NULL);
    if (th >= 0)
        sceKernelStartThread(th, 0, 0);
}

/* --- Graphics helpers --- */

typedef struct { u32 color; float x, y, z; } CVert;
typedef struct { u16 u, v; s16 x, y, z; } TVert16;
typedef struct { float u, v; u32 color; float x, y, z; } TVertF;

static void gu_init(void)
{
    if (g_gu_ready)
        return;
    sceGuInit();
    sceGuStart(GU_DIRECT, g_list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_W);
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
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
    g_gu_ready = 1;
}

static void load_hud_font(void)
{
    intraFontInit();
    g_font = intraFontLoad("flash0:/font/ltn0.pgf", INTRAFONT_CACHE_MED);
    if (!g_font)
        g_font = intraFontLoad("ms0:/PSP5/font/ltn0.pgf", INTRAFONT_CACHE_MED);
    if (g_font)
        intraFontSetEncoding(g_font, INTRAFONT_STRING_UTF8);
}

static void draw_rect(float x, float y, float w, float h, u32 color)
{
    CVert *v = (CVert *)sceGuGetMemory(2 * sizeof(CVert));
    v[0] = (CVert){ color, x, y, 0 };
    v[1] = (CVert){ color, x + w, y + h, 0 };
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
}

static void draw_grad_v(float x, float y, float w, float h, u32 top, u32 bot)
{
    CVert *v = (CVert *)sceGuGetMemory(4 * sizeof(CVert));
    v[0] = (CVert){ top, x, y, 0 };
    v[1] = (CVert){ top, x + w, y, 0 };
    v[2] = (CVert){ bot, x, y + h, 0 };
    v[3] = (CVert){ bot, x + w, y + h, 0 };
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_TRIANGLE_STRIP, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 4, 0, v);
}

static float text_w(float size, const char *s)
{
    if (!g_font || !s)
        return 0;
    intraFontSetStyle(g_font, size, 0xFFFFFFFF, 0, 0.0f, 0);
    return intraFontMeasureText(g_font, s);
}

static void draw_text(float x, float y, float size, u32 color, int align, const char *s)
{
    if (!g_font || !s || !s[0])
        return;
    intraFontSetStyle(g_font, size, color, 0, 0.0f, 0);
    if (align == 1)
        x -= intraFontMeasureText(g_font, s) * 0.5f;
    else if (align == 2)
        x -= intraFontMeasureText(g_font, s);
    intraFontPrint(g_font, x, y, s);
    sceGuDisable(GU_DEPTH_TEST);
}

static void text_ellipsis(char *out, int out_sz, const char *s, float size, float max_w)
{
    snprintf(out, out_sz, "%s", s);
    if (!g_font || text_w(size, out) <= max_w)
        return;
    int n = (int)strlen(out);
    while (n > 0) {
        while (n > 0 && ((u8)out[--n] & 0xC0) == 0x80)
            ;
        out[n] = 0;
        char tmp[160];
        snprintf(tmp, sizeof(tmp), "%s...", out);
        if (text_w(size, tmp) <= max_w) {
            snprintf(out, out_sz, "%s", tmp);
            return;
        }
    }
    snprintf(out, out_sz, "...");
}

/* Strip-blits decoded 512-stride frame buffer (15 x 32-px strips avoids texture cache thrashing). */
static void blit_video_frame(void *fb, int vw, int vh)
{
    if (!fb)
        return;
    sceGuEnable(GU_TEXTURE_2D);
    sceGuDisable(GU_BLEND);
    sceGuTexFlush();
    sceGuTexMode(GU_PSM_8888, 0, 0, 0);
    sceGuTexImage(0, 512, 512, 512, fb);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);

    if (vw == SCREEN_W && vh == SCREEN_H) {
        sceGuTexFilter(GU_NEAREST, GU_NEAREST);
        for (int strip = 0; strip < 15; strip++) {
            TVert16 *v = (TVert16 *)sceGuGetMemory(2 * sizeof(TVert16));
            v[0] = (TVert16){ (u16)(strip * 32), 0, (s16)(strip * 32), 0, 0 };
            v[1] = (TVert16){ (u16)(strip * 32 + 32), SCREEN_H, (s16)(strip * 32 + 32), SCREEN_H, 0 };
            sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
        }
    } else {
        float dw = (float)SCREEN_W, dh = (float)SCREEN_H;
        float dx = 0.0f, dy = 0.0f;
        if (vw > 0 && vh > 0) {
            float sa = (float)vw / (float)vh;
            float da = (float)SCREEN_W / (float)SCREEN_H;
            if (sa > da + 0.01f) {
                dh = (float)SCREEN_W / sa;
                dy = ((float)SCREEN_H - dh) * 0.5f;
            } else if (sa < da - 0.01f) {
                dw = (float)SCREEN_H * sa;
                dx = ((float)SCREEN_W - dw) * 0.5f;
            }
        }
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        int strips = 16;
        for (int i = 0; i < strips; i++) {
            float u0 = (float)vw * i / strips;
            float u1 = (float)vw * (i + 1) / strips;
            float x0 = dx + dw * i / strips;
            float x1 = dx + dw * (i + 1) / strips;
            TVertF *v = (TVertF *)sceGuGetMemory(2 * sizeof(TVertF));
            v[0] = (TVertF){ u0, 0.0f, 0xFFFFFFFF, x0, dy, 0.0f };
            v[1] = (TVertF){ u1, (float)vh, 0xFFFFFFFF, x1, dy + dh, 0.0f };
            sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
        }
    }
    sceGuEnable(GU_BLEND);
}

static void show_error(const char *step, int code)
{
    gu_init();
    if (!g_font)
        load_hud_font();
#ifdef PLAYER_TEST
    tlog("ERROR %s 0x%08X", step, (unsigned)code);
    for (int f = 0; f < 3; f++) {
        sceGuStart(GU_DIRECT, g_list);
        sceGuDrawBufferList(GU_PSM_8888, (void *)(g_draw_buf ? FB_SIZE : 0), BUF_W);
        sceGuClearColor(RGBA(12, 14, 18, 255));
        sceGuClear(GU_COLOR_BUFFER_BIT);
        char line[128];
        if (code != 0)
            snprintf(line, sizeof(line), "%s (0x%08X)", step, (unsigned)code);
        else
            snprintf(line, sizeof(line), "%s", step);
        draw_text(SCREEN_W / 2, 108, 0.72f, RGBA(248, 236, 216, 255), 1, "Cannot play video");
        draw_text(SCREEN_W / 2, 134, 0.54f, RGBA(220, 128, 108, 255), 1, line);
        draw_text(SCREEN_W / 2, 174, 0.50f, RGBA(168, 172, 180, 220), 1, "Press O to return to Hearth");
        sceGuFinish();
        sceGuSync(0, 0);
        sceDisplaySetFrameBuf((void *)(0x04000000 + (g_draw_buf ? FB_SIZE : 0)), BUF_W,
                              PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
        sceDisplayWaitVblankStart();
        g_draw_buf ^= 1;
    }
    if (g_tactive) {
        tshot("error");
        return;
    }
#endif
    u32 old = ~0u;
    while (g_running) {
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(&pad, 1);
        if ((pad.Buttons & ~old) & (PSP_CTRL_CIRCLE | PSP_CTRL_CROSS | PSP_CTRL_SELECT))
            break;
        old = pad.Buttons;

        sceGuStart(GU_DIRECT, g_list);
        sceGuDrawBufferList(GU_PSM_8888, (void *)(g_draw_buf ? FB_SIZE : 0), BUF_W);
        sceGuClearColor(RGBA(12, 14, 18, 255));
        sceGuClear(GU_COLOR_BUFFER_BIT);
        char line[128];
        if (code != 0)
            snprintf(line, sizeof(line), "%s (0x%08X)", step, (unsigned)code);
        else
            snprintf(line, sizeof(line), "%s", step);
        draw_text(SCREEN_W / 2, 108, 0.72f, RGBA(248, 236, 216, 255), 1, "Cannot play video");
        draw_text(SCREEN_W / 2, 134, 0.54f, RGBA(220, 128, 108, 255), 1, line);
        draw_text(SCREEN_W / 2, 174, 0.50f, RGBA(168, 172, 180, 220), 1, "Press O to return to Hearth");
        sceGuFinish();
        sceGuSync(0, 0);
        sceDisplaySetFrameBuf((void *)(0x04000000 + (g_draw_buf ? FB_SIZE : 0)), BUF_W,
                              PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
        sceDisplayWaitVblankStart();
        g_draw_buf ^= 1;
    }
}

/* --- Independent buffered FileStreams for sceMp4 callbacks --- */

typedef struct {
    SceUID fd;
    SceOff size;
    SceOff pos;
    u8 *buf;
    SceOff buf_pos;
    int buf_len;
} FileStream;

static FileStream g_fs_container, g_fs_video, g_fs_audio;

static int fs_open(FileStream *fs, const char *path)
{
    memset(fs, 0, sizeof(*fs));
    fs->fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fs->fd < 0)
        return -1;
    fs->size = sceIoLseek(fs->fd, 0, PSP_SEEK_END);
    sceIoLseek(fs->fd, 0, PSP_SEEK_SET);
    fs->buf = (u8 *)alloc_high(STREAM_BUF_SZ);
    fs->pos = 0;
    fs->buf_pos = 0;
    fs->buf_len = 0;
    return fs->size > 0 ? 0 : -1;
}

static void fs_close(FileStream *fs)
{
    if (fs->fd >= 0) {
        sceIoClose(fs->fd);
        fs->fd = -1;
    }
    fs->buf = NULL;
}

static SceOff cb_tell(void *param)
{
    FileStream *fs = (FileStream *)param;
    return fs->pos;
}

static SceOff cb_seek(void *param, SceOff offset, int whence)
{
    FileStream *fs = (FileStream *)param;
    SceOff np = whence == PSP_SEEK_SET ? offset
              : whence == PSP_SEEK_CUR ? fs->pos + offset
              : fs->size + offset;
    if (np < 0 || np > fs->size)
        return -1;
    fs->pos = np;
    return np;
}

static int cb_read(void *param, void *out, int size)
{
    FileStream *fs = (FileStream *)param;
    if (size <= 0 || fs->pos >= fs->size)
        return 0;
    if (fs->pos + size > fs->size)
        size = (int)(fs->size - fs->pos);

    if (!fs->buf || size > STREAM_BUF_SZ) {
        if (sceIoLseek(fs->fd, fs->pos, PSP_SEEK_SET) < 0)
            return 0;
        int got = sceIoRead(fs->fd, out, size);
        if (got > 0)
            fs->pos += got;
        return got > 0 ? got : 0;
    }

    int total = 0;
    u8 *dst = (u8 *)out;
    while (total < size) {
        if (fs->pos < fs->buf_pos || fs->pos >= fs->buf_pos + fs->buf_len) {
            if (sceIoLseek(fs->fd, fs->pos, PSP_SEEK_SET) < 0)
                break;
            int got = sceIoRead(fs->fd, fs->buf, STREAM_BUF_SZ);
            if (got <= 0)
                break;
            fs->buf_pos = fs->pos;
            fs->buf_len = got;
        }
        int avail = (int)((fs->buf_pos + fs->buf_len) - fs->pos);
        int take = size - total;
        if (take > avail)
            take = avail;
        memcpy(dst + total, fs->buf + (fs->pos - fs->buf_pos), take);
        fs->pos += take;
        total += take;
    }
    return total;
}

/* --- Lightweight MP4 pre-scan (dimensions, max sample sizes, keyframe table) --- */

typedef struct { u32 type, body, end; } Box;

static u32 be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static u16 be16(const u8 *p)
{
    return (u16)(((u16)p[0] << 8) | p[1]);
}

static int rd_at(SceUID fd, u32 pos, void *buf, int len)
{
    return sceIoLseek32(fd, pos, PSP_SEEK_SET) >= 0 && sceIoRead(fd, buf, len) == len;
}

static int box_at(SceUID fd, u32 pos, u32 end, Box *b)
{
    u8 h[16];
    if (pos >= end || end - pos < 8 || !rd_at(fd, pos, h, 8))
        return 0;
    u32 sz = be32(h), hl = 8;
    if (sz == 1) {
        if (!rd_at(fd, pos + 8, h + 8, 8) || be32(h + 8))
            return 0;
        sz = be32(h + 12);
        hl = 16;
    } else if (sz == 0) {
        sz = end - pos;
    }
    if (sz < hl || sz > end - pos)
        return 0;
    b->type = be32(h + 4);
    b->body = pos + hl;
    b->end = pos + sz;
    return 1;
}

static int find_box(SceUID fd, u32 start, u32 end, u32 type, Box *out)
{
    Box b;
    for (u32 pos = start; box_at(fd, pos, end, &b); pos = b.end) {
        if (b.type == type) {
            *out = b;
            return 1;
        }
    }
    return 0;
}

static u32 scan_max_stsz(SceUID fd, const Box *stsz)
{
    if (stsz->end - stsz->body < 12)
        return 0;
    u8 h[12];
    if (!rd_at(fd, stsz->body, h, 12))
        return 0;
    u32 fixed = be32(h + 4);
    if (fixed)
        return fixed;
    u32 n = be32(h + 8);
    if (n == 0)
        return 0;
    u32 pos = stsz->body + 12;
    u32 max_sz = 0;
    static u8 chunk[4096];
    u32 rem = n;
    while (rem > 0 && pos < stsz->end) {
        u32 batch = rem > 1024 ? 1024 : rem;
        u32 bytes = batch * 4;
        if (pos + bytes > stsz->end)
            break;
        if (!rd_at(fd, pos, chunk, (int)bytes))
            break;
        for (u32 i = 0; i < batch; i++) {
            u32 s = be32(chunk + i * 4);
            if (s > max_sz)
                max_sz = s;
        }
        pos += bytes;
        rem -= batch;
    }
    return max_sz;
}

typedef struct {
    int width, height;
    u32 max_vid_sample;
    u32 max_aud_sample;
    u32 *stss;
    u32 nstss;
} Mp4Scan;

static void prescan_mp4(const char *path, Mp4Scan *sc)
{
    memset(sc, 0, sizeof(*sc));
    sc->width = 480;
    sc->height = 272;
    sc->max_vid_sample = 131072;
    sc->max_aud_sample = 2048;

    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return;
    SceOff fsz64 = sceIoLseek(fd, 0, PSP_SEEK_END);
    if (fsz64 <= 0 || fsz64 > 0xFFFFFFFFULL) {
        sceIoClose(fd);
        return;
    }
    u32 fsz = (u32)fsz64;

    Box moov;
    if (!find_box(fd, 0, fsz, FOURCC('m', 'o', 'o', 'v'), &moov)) {
        sceIoClose(fd);
        return;
    }

    Box trak;
    for (u32 pos = moov.body; box_at(fd, pos, moov.end, &trak); pos = trak.end) {
        if (trak.type != FOURCC('t', 'r', 'a', 'k'))
            continue;
        Box mdia, hdlr, minf, stbl, stsz;
        u8 h[12];
        if (!find_box(fd, trak.body, trak.end, FOURCC('m', 'd', 'i', 'a'), &mdia) ||
            !find_box(fd, mdia.body, mdia.end, FOURCC('h', 'd', 'l', 'r'), &hdlr) ||
            hdlr.end - hdlr.body < 12 || !rd_at(fd, hdlr.body, h, 12))
            continue;
        u32 htype = be32(h + 8);
        if (!find_box(fd, mdia.body, mdia.end, FOURCC('m', 'i', 'n', 'f'), &minf) ||
            !find_box(fd, minf.body, minf.end, FOURCC('s', 't', 'b', 'l'), &stbl))
            continue;

        if (htype == FOURCC('v', 'i', 'd', 'e')) {
            Box stsd, avc1, stss;
            if (find_box(fd, stbl.body, stbl.end, FOURCC('s', 't', 's', 'd'), &stsd) && stsd.end - stsd.body >= 16) {
                if (find_box(fd, stsd.body + 8, stsd.end, FOURCC('a', 'v', 'c', '1'), &avc1) &&
                    avc1.end - avc1.body >= 30) {
                    u8 wh[4];
                    if (rd_at(fd, avc1.body + 24, wh, 4)) {
                        int w = be16(wh), ht = be16(wh + 2);
                        if (w > 0 && ht > 0) {
                            sc->width = w;
                            sc->height = ht;
                        }
                    }
                }
            }
            if (find_box(fd, stbl.body, stbl.end, FOURCC('s', 't', 's', 'z'), &stsz)) {
                u32 m = scan_max_stsz(fd, &stsz);
                if (m > sc->max_vid_sample)
                    sc->max_vid_sample = m;
            }
            if (find_box(fd, stbl.body, stbl.end, FOURCC('s', 't', 's', 's'), &stss) && stss.end - stss.body >= 8) {
                u8 sh[8];
                if (rd_at(fd, stss.body, sh, 8)) {
                    u32 n = be32(sh + 4);
                    if (n > 0 && n <= 65536 && stss.body + 8 + n * 4 <= stss.end) {
                        u32 *tbl = (u32 *)alloc_high((int)(n * 4));
                        if (tbl && rd_at(fd, stss.body + 8, tbl, (int)(n * 4))) {
                            for (u32 i = 0; i < n; i++) {
                                u32 sn = be32((const u8 *)&tbl[i]);
                                tbl[i] = sn > 0 ? sn - 1 : 0; /* 0-based */
                            }
                            sc->stss = tbl;
                            sc->nstss = n;
                        }
                    }
                }
            }
        } else if (htype == FOURCC('s', 'o', 'u', 'n')) {
            if (find_box(fd, stbl.body, stbl.end, FOURCC('s', 't', 's', 'z'), &stsz)) {
                u32 m = scan_max_stsz(fd, &stsz);
                if (m > sc->max_aud_sample)
                    sc->max_aud_sample = m;
            }
        }
    }

    if (sc->max_vid_sample < 131072) sc->max_vid_sample = 131072;
    if (sc->max_vid_sample > 524288) sc->max_vid_sample = 524288;
    if (sc->max_aud_sample < 2048)   sc->max_aud_sample = 2048;
    if (sc->max_aud_sample > 16384)  sc->max_aud_sample = 16384;

    sceIoClose(fd);
}

static u32 find_keyframe_dir(const Mp4Scan *sc, u32 target, u32 curSample, int dir)
{
    if (!sc->stss || sc->nstss == 0)
        return target;
    u32 idx = 0;
    u32 lo = 0, hi = sc->nstss;
    while (lo < hi) {
        u32 mid = (lo + hi) >> 1;
        if (sc->stss[mid] <= target) {
            idx = mid;
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (dir > 0 && sc->stss[idx] <= curSample && idx + 1 < sc->nstss)
        idx++;
    else if (dir < 0 && sc->stss[idx] >= curSample && idx > 0)
        idx--;
    return sc->stss[idx];
}

static u32 sample_to_pts90k(u32 sample, u32 dur90k, u32 total)
{
    if (total > 0 && dur90k > 0)
        return (u32)((u64)sample * dur90k / total);
    return sample * 3003U;
}

static u32 sec_to_sample(s64 sec, u32 dur90k, u32 total)
{
    if (sec <= 0 || dur90k == 0 || total == 0)
        return 0;
    u64 s = (u64)sec * 90000ULL * total / dur90k;
    return s >= total ? total - 1 : (u32)s;
}

/* --- Resume positions (<data_dir>/video.pos) --- */

static void vpos_path(char *out, int out_sz)
{
    snprintf(out, out_sz, "%s/video.pos", g_data_dir);
}

static int load_resume_sec(const char *fname)
{
    char p[64];
    vpos_path(p, sizeof(p));
    SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
    if (fd < 0)
        return 0;
    static char buf[4096];
    int got = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (got <= 0)
        return 0;
    buf[got] = 0;
    char *line = buf;
    while (*line) {
        char *eol = strchr(line, '\n');
        if (eol) *eol = 0;
        char *cr = strchr(line, '\r');
        if (cr) *cr = 0;
        char *eq = strrchr(line, '=');
        if (eq) {
            *eq = 0;
            if (strcmp(line, fname) == 0)
                return atoi(eq + 1);
        }
        if (!eol) break;
        line = eol + 1;
    }
    return 0;
}

static void save_resume_sec(const char *fname, int sec)
{
    char p[64];
    vpos_path(p, sizeof(p));
    static char old_buf[4096];
    int old_len = 0;
    SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
    if (fd >= 0) {
        old_len = sceIoRead(fd, old_buf, sizeof(old_buf) - 1);
        sceIoClose(fd);
        if (old_len < 0) old_len = 0;
    }
    old_buf[old_len] = 0;

    fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
    if (fd < 0)
        return;
    char *line = old_buf;
    while (*line) {
        char *eol = strchr(line, '\n');
        if (eol) *eol = 0;
        char *cr = strchr(line, '\r');
        if (cr) *cr = 0;
        char *eq = strrchr(line, '=');
        if (eq) {
            *eq = 0;
            if (strcmp(line, fname) != 0) {
                char out[256];
                int n = snprintf(out, sizeof(out), "%s=%s\n", line, eq + 1);
                if (n > 0 && n < (int)sizeof(out))
                    sceIoWrite(fd, out, n);
            }
        }
        if (!eol) break;
        line = eol + 1;
    }
    if (sec > 5) {
        char out[256];
        int n = snprintf(out, sizeof(out), "%s=%d\n", fname, sec);
        if (n > 0 && n < (int)sizeof(out))
            sceIoWrite(fd, out, n);
    }
    sceIoClose(fd);
}

/* --- Audio output thread (SRC channel supports both 44.1 kHz and 48 kHz) --- */

static int sound_thread(SceSize args, void *argp)
{
    int ok = 0;
    for (int i = 0; i < 60; i++) {
        int rr = sceAudioSRCChRelease();
        if (rr >= 0 || (u32)rr == 0x80260008U) /* released or not reserved */
            break;
        sceKernelDelayThread(5000);
    }
    if (sceAudioSRCChReserve(AUDIO_SAMPLES, g_sampleRate, 2) >= 0)
        ok = 1;

    while (!g_audioQuit) {
        if (g_audioResetBase) {
            g_audioDecoded = 0;
            g_audioPlayed = 0;
            g_audioTickUs = 0;
            g_audioResetBase = 0;
            sceKernelDelayThread(2000);
            continue;
        }
        if (ok && !g_audioPaused && g_audioPlayed < g_audioDecoded) {
            void *buf = g_audioBufs[g_audioPlayed % AUDIO_BUFS];
            sceAudioSRCOutputBlocking(0x8000, buf);
            g_audioTickUs = sceKernelGetSystemTimeWide();
            g_audioPlayed++;
        } else {
            sceKernelDelayThread(2000);
        }
    }

    if (ok) {
        for (int i = 0; i < 40 && sceAudioSRCChRelease() < 0; i++)
            sceKernelDelayThread(5000);
    }
    return 0;
}

/* --- Top up sceMp4 track sample buffer (capped to stay snappy) --- */

static void top_up(void *track)
{
    int samples = 0, bytes = 0;
    if (sceMp4TrackSampleBufAvailableSize(g_mp4, track, &samples, &bytes) == 0 && samples > 0) {
        if (samples > 16)
            samples = 16;
        sceMp4TrackSampleBufPut(g_mp4, track, samples);
    }
}

/* --- HUD rendering --- */

static void fmt_time(char *out, int out_sz, s64 sec)
{
    if (sec < 0) sec = 0;
    int s = (int)sec;
    int h = s / 3600;
    int m = (s % 3600) / 60;
    int r = s % 60;
    if (h > 0)
        snprintf(out, out_sz, "%d:%02d:%02d", h, m, r);
    else
        snprintf(out, out_sz, "%02d:%02d", m, r);
}

static void draw_hud(const char *title, s64 pos_sec, s64 dur_sec, int paused, float alpha)
{
    if (alpha <= 0.01f)
        return;
    int a_bg = (int)(175 * alpha);
    int a_fg = (int)(246 * alpha);
    int a_dim = (int)(190 * alpha);

    draw_grad_v(0, 0, SCREEN_W, 44, RGBA(0, 0, 0, a_bg), RGBA(0, 0, 0, 0));
    draw_grad_v(0, SCREEN_H - 64, SCREEN_W, 64, RGBA(0, 0, 0, 0), RGBA(0, 0, 0, (int)(210 * alpha)));

    char clean[128], fit[128];
    snprintf(clean, sizeof(clean), "%s", title);
    char *dot = strrchr(clean, '.');
    if (dot) *dot = 0;

    char info[40] = "";
    ScePspDateTime now;
    int have_time = sceRtcGetCurrentClockLocalTime(&now) >= 0;
    int bat = scePowerGetBatteryLifePercent();
    if (have_time) {
        if (bat >= 0 && bat <= 100)
            snprintf(info, sizeof(info), "%d%% bat  ·  %02d:%02d", bat, now.hour, now.minute);
        else
            snprintf(info, sizeof(info), "%02d:%02d", now.hour, now.minute);
    }
    int hr = have_time ? now.hour : 12;
    u32 accent = (hr >= 5 && hr <= 10)  ? RGBA(146, 206, 232, a_fg) /* Morning: Frost Sky */
               : (hr >= 11 && hr <= 16) ? RGBA(110, 212, 168, a_fg) /* Day: Boreal Emerald */
               : (hr >= 17 && hr <= 20) ? RGBA(126, 184, 255, a_fg) /* Evening: Alpine Twilight */
                                        : RGBA(122, 214, 242, a_fg);/* Night: Aurora Ice Cyan */
    float iw = text_w(0.48f, info);
    text_ellipsis(fit, sizeof(fit), clean, 0.62f, SCREEN_W - 44.0f - iw);
    draw_text(18.0f, 24.0f, 0.62f, RGBA(244, 246, 250, a_fg), 0, fit);
    if (info[0])
        draw_text(SCREEN_W - 18.0f, 23.0f, 0.48f, RGBA(208, 214, 224, a_dim), 2, info);

    if (paused) {
        draw_rect(SCREEN_W / 2 - 20, SCREEN_H / 2 - 20, 40, 40, RGBA(0, 0, 0, (int)(160 * alpha)));
        draw_rect(SCREEN_W / 2 - 9, SCREEN_H / 2 - 11, 6, 22, RGBA(244, 246, 250, a_fg));
        draw_rect(SCREEN_W / 2 + 3, SCREEN_H / 2 - 11, 6, 22, RGBA(244, 246, 250, a_fg));
    }

    float pct = (dur_sec > 0) ? (float)pos_sec / (float)dur_sec : 0.0f;
    if (pct < 0.0f) pct = 0.0f;
    if (pct > 1.0f) pct = 1.0f;

    float bx = 18.0f, by = SCREEN_H - 35.0f, bw = SCREEN_W - 36.0f;
    draw_rect(bx, by, bw, 3.5f, RGBA(255, 255, 255, (int)(70 * alpha)));
    if (pct > 0.0f)
        draw_rect(bx, by, bw * pct, 3.5f, accent);
    draw_rect(bx + bw * pct - 3.0f, by - 2.5f, 6.0f, 8.5f, RGBA(244, 246, 250, a_fg));

    char tcur[24], tdur[24];
    fmt_time(tcur, sizeof(tcur), pos_sec);
    fmt_time(tdur, sizeof(tdur), dur_sec);
    draw_text(bx, SCREEN_H - 15.0f, 0.48f, RGBA(244, 246, 250, a_fg), 0, tcur);
    draw_text(SCREEN_W / 2.0f, SCREEN_H - 15.0f, 0.45f, RGBA(208, 214, 224, a_dim), 1,
              "X Pause  ·  < > 15s  ·  L/R 60s  ·  O Exit");
    draw_text(SCREEN_W - 18.0f, SCREEN_H - 15.0f, 0.48f, RGBA(208, 214, 224, a_dim), 2, tdur);
}

/* --- Module load helper --- */

static int load_mod(int id)
{
    int r = sceUtilityLoadModule(id);
    if (r >= 0)
        return 1;
    if ((u32)r == ALREADY_LOADED || (u32)r == ALREADY_LOADED2)
        return 0;
    return -1;
}

/* --- Read movie path from <data_dir>/play.txt --- */

static int read_play_path(void)
{
    char p[64];
    snprintf(p, sizeof(p), "%s/play.txt", g_data_dir);
    SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
    if (fd < 0)
        return 0;
    int got = sceIoRead(fd, g_movie_path, sizeof(g_movie_path) - 1);
    sceIoClose(fd);
    if (got <= 0)
        return 0;
    g_movie_path[got] = 0;
    while (got > 0 && (g_movie_path[got - 1] == '\n' || g_movie_path[got - 1] == '\r' || g_movie_path[got - 1] == ' '))
        g_movie_path[--got] = 0;
    const char *sl = strrchr(g_movie_path, '/');
    g_movie_name = sl ? sl + 1 : g_movie_path;
    return got > 0;
}

/* --- Main entry point --- */

int main(int argc, char *argv[])
{
    setup_callbacks();
    if (scePowerGetCpuClockFrequency() < 333)
        scePowerSetClockFrequency(333, 333, 166);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    if (argc > 0 && argv[0] && strncasecmp(argv[0], "ef0:", 4) == 0)
        snprintf(g_data_dir, sizeof(g_data_dir), "ef0:/PSP5");

    if (!read_play_path()) {
        show_error("Missing PSP5/play.txt", 0);
        sceKernelExitGame();
        return 0;
    }

#ifdef PLAYER_TEST
    tload_script();
#endif

    int m_av = 0, m_mb = 0, m_aac = 0, m_mp4 = 0;
    int mpeg_inited = 0, avc_res_inited = 0, mpeg_created = 0;
    int mp4_inited = 0, mp4_created = 0;
    int vtrack_reg = 0, vbuf_ok = 0;
    int atrack_reg = 0, abuf_ok = 0, aac_res_ok = 0, aac_ok = 0;
    int has_audio = 0;
    SceUID sound_th = -1;
    int save_sec = 0;

    /* 1. Pre-scan MP4 metadata (dimensions, max sample sizes, keyframe table) */
    static Mp4Scan sc;
    prescan_mp4(g_movie_path, &sc);

    /* 2. Open 3 independent buffered streams for container / video / audio */
    if (fs_open(&g_fs_container, g_movie_path) < 0 ||
        fs_open(&g_fs_video, g_movie_path) < 0 ||
        fs_open(&g_fs_audio, g_movie_path) < 0) {
        show_error("Cannot open movie file", 0);
        goto cleanup;
    }

    static SceMp4Callbacks cb_container = { &g_fs_container, cb_tell, cb_seek, cb_read };
    static SceMp4Callbacks cb_video     = { &g_fs_video,     cb_tell, cb_seek, cb_read };
    static SceMp4Callbacks cb_audio     = { &g_fs_audio,     cb_tell, cb_seek, cb_read };

    /* 3. Load Sony AV modules via sceUtilityLoadModule */
    int r;
    if ((r = load_mod(PSP_MODULE_AV_AVCODEC)) < 0) { show_error("AVCODEC load failed", r); goto cleanup; }
    m_av = r;
    if ((r = load_mod(PSP_MODULE_AV_MPEGBASE)) < 0) { show_error("MPEGBASE load failed", r); goto cleanup; }
    m_mb = r;
    if ((r = load_mod(PSP_MODULE_AV_AAC)) < 0) { show_error("AAC load failed", r); goto cleanup; }
    m_aac = r;
    if ((r = load_mod(PSP_MODULE_AV_MP4)) < 0) { show_error("MP4 load failed", r); goto cleanup; }
    m_mp4 = r;

    /* 4. Initialize Sony MPEG AVC decoder (claims 0x08C00000) */
    r = sceMpegInit();
    if (r < 0) { show_error("sceMpegInit failed", r); goto cleanup; }
    mpeg_inited = 1;

    r = sceMpegAvcResourceInit(1);
    if (r < 0) { show_error("sceMpegAvcResourceInit failed", r); goto cleanup; }
    avc_res_inited = 1;

    void *decTop = sceMpegAvcResourceGetAvcDecTopAddr();
    void *esBuf  = sceMpegAvcResourceGetAvcEsBuf();
    if (!decTop || !esBuf) { show_error("AVC resource unavailable (0x08C00000)", 0); goto cleanup; }

    int mpegSize = sceMpegQueryMemSize(1);
    void *mpegData = alloc_high(mpegSize);
    if (!mpegData) { show_error("Out of memory (mpegData)", 0); goto cleanup; }

    r = sceMpegCreate(&g_mpeg, mpegData, mpegSize, NULL, 512, 1, (int)decTop);
    if (r != 0) { show_error("sceMpegCreate failed", r); goto cleanup; }
    mpeg_created = 1;

    /* 5. Initialize Sony MP4 container reader (before loading HUD font for max headroom) */
    r = sceMp4Init(1, 1);
    if (r < 0) { show_error("sceMp4Init failed", r); goto cleanup; }
    mp4_inited = 1;

    void *readBuf = alloc_high(0x40000);
    if (!readBuf) { show_error("Out of memory (readBuf)", 0); goto cleanup; }

    r = sceMp4Create(g_mp4, &cb_container, readBuf, 0x40000);
    if (r != 0) { show_error("sceMp4Create failed", r); goto cleanup; }
    mp4_created = 1;

    u32 movieInfo[16] = { 0 };
    sceMp4GetMovieInfo(g_mp4, movieInfo);

    /* 6. Register video track */
    r = sceMp4RegistTrack(g_mp4, MP4_TRACK_VIDEO, 0, &cb_video, g_videoTrack);
    if (r != 0) { show_error("No H.264 video track", r); goto cleanup; }
    vtrack_reg = 1;

    int vNum = 32;
    int vMax = (int)sc.max_vid_sample;
    int vSize = sceMp4TrackSampleBufQueryMemSize(MP4_TRACK_VIDEO, vNum, vMax, vMax * 4, 0x10000);
    void *vBuf = alloc_high(vSize);
    if (!vBuf) { show_error("Out of memory (vBuf)", vSize); goto cleanup; }

    r = sceMp4TrackSampleBufConstruct(g_mp4, g_videoTrack, vBuf, vSize, vNum, vMax, vMax * 4, 0x10000);
    if (r != 0) { show_error("Video sample buf failed", r); goto cleanup; }
    vbuf_ok = 1;

    sceMpegInitAu(&g_mpeg, esBuf, &g_videoAu);
    u32 videoInfo[16] = { 0 };
    sceMp4GetAvcTrackInfoData(g_mp4, g_videoTrack, videoInfo);
    u32 videoTotal = videoInfo[2];
    u32 videoDur90k = videoInfo[1];
    s64 durSec = (s64)videoDur90k / 90000LL;

    /* 7. Register optional AAC audio track */
    u32 audioTotal = 0;
    if (sceMp4GetNumberOfSpecificTrack(g_mp4, MP4_TRACK_AUDIO) > 0) {
        if (sceMp4RegistTrack(g_mp4, MP4_TRACK_AUDIO, 0, &cb_audio, g_audioTrack) == 0) {
            atrack_reg = 1;
            int aMax = (int)sc.max_aud_sample;
            int aSize = sceMp4TrackSampleBufQueryMemSize(MP4_TRACK_AUDIO, 50, aMax, 0x4000, 0x10000);
            void *aBuf = alloc_high(aSize);
            void *audioEs = alloc_high(0x10000);
            if (aBuf && audioEs &&
                sceMp4TrackSampleBufConstruct(g_mp4, g_audioTrack, aBuf, aSize, 50, aMax, 0x4000, 0x10000) == 0) {
                abuf_ok = 1;
                sceMpegInitAu(&g_mpeg, audioEs, &g_audioAu);
                u32 audioInfo[16] = { 0 };
                sceMp4GetAacTrackInfoData(g_mp4, g_audioTrack, audioInfo);
                audioTotal = audioInfo[2];
                g_sampleRate = audioInfo[3] ? (int)audioInfo[3] : 48000;
                if (sceMp4AacDecodeInitResource(1) == 0) {
                    aac_res_ok = 1;
                    if (sceMp4AacDecodeInit(g_aac) == 0) {
                        aac_ok = 1;
                        has_audio = 1;
                    }
                }
            }
        }
    }

    /* 8. Double-buffered frame output + audio ring buffers */
    g_frameBuf[0] = alloc_high(FB_SIZE);
    g_frameBuf[1] = alloc_high(FB_SIZE);
    for (int i = 0; i < 4; i++)
        g_stopBufs[i] = alloc_high(FB_SIZE);
    if (!g_frameBuf[0] || !g_frameBuf[1]) {
        show_error("Out of memory (frame buffers)", 0);
        goto cleanup;
    }
    memset(g_frameBuf[0], 0, FB_SIZE);
    memset(g_frameBuf[1], 0, FB_SIZE);
    sceKernelDcacheWritebackInvalidateRange(g_frameBuf[0], FB_SIZE);
    sceKernelDcacheWritebackInvalidateRange(g_frameBuf[1], FB_SIZE);
    for (int i = 0; i < 4; i++) {
        if (g_stopBufs[i]) {
            memset(g_stopBufs[i], 0, FB_SIZE);
            sceKernelDcacheWritebackInvalidateRange(g_stopBufs[i], FB_SIZE);
        }
    }

    /* 9. Now safe to init GU & load HUD font */
    gu_init();
    load_hud_font();

    if (has_audio) {
        u8 *abase = (u8 *)alloc_high(AUDIO_BUFS * AUDIO_SAMPLES * 4);
        if (!abase) {
            has_audio = 0;
        } else {
            memset(abase, 0, AUDIO_BUFS * AUDIO_SAMPLES * 4);
            for (int i = 0; i < AUDIO_BUFS; i++)
                g_audioBufs[i] = abase + i * AUDIO_SAMPLES * 4;
        }
    }

    /* 10. Seek to resume timestamp if saved */
    u32 startSample = 0;
    u32 audStartSample = 0;
    int resumeSec = load_resume_sec(g_movie_name);
    if (resumeSec > 5 && durSec > 15 && resumeSec < durSec - 15) {
        u32 tgt = sec_to_sample(resumeSec, videoDur90k, videoTotal);
        startSample = find_keyframe_dir(&sc, tgt, 0, 0);
        if (has_audio && videoTotal > 0)
            audStartSample = (u32)((u64)startSample * audioTotal / videoTotal);
    }

#ifdef PLAYER_TEST
    tlog("OPEN ok videoTotal=%u videoDur90k=%u durSec=%lld res=%dx%d nstss=%u has_audio=%d sampleRate=%d resumeSec=%d startSample=%u",
         videoTotal, videoDur90k, (long long)durSec, sc.width, sc.height, sc.nstss, has_audio, g_sampleRate, resumeSec, startSample);
#endif

    sceMp4TrackSampleBufFlush(g_mp4, g_videoTrack);
    sceMp4PutSampleNum(g_mp4, g_videoTrack, (int)startSample);
    if (has_audio) {
        sceMp4TrackSampleBufFlush(g_mp4, g_audioTrack);
        sceMp4PutSampleNum(g_mp4, g_audioTrack, (int)audStartSample);
        g_audioDecoded = 0;
        g_audioPlayed = 0;
        g_audioPaused = 0;
        g_audioQuit = 0;
        sound_th = sceKernelCreateThread("hp_sound", sound_thread, 0x1E, 0x4000, 0, NULL);
        if (sound_th >= 0)
            sceKernelStartThread(sound_th, 0, NULL);
        else
            has_audio = 0;
    }

    /* 11. Main playback loop (exact pattern from mp4timing.c) */
    int front = 0, back = 1;
    int hasFrame = 0;
    int framePending = 0;
    int seekPreview = 0;
    u32 baseSample = startSample;
    u32 ausDelivered = startSample;
    u32 audDelivered = audStartSample;
    u32 framesShownSinceSeek = 0;
    int skipPictures = 0;
    u32 basePts90k = sample_to_pts90k(baseSample, videoDur90k, videoTotal);
    u32 framePts90k = basePts90k;
    int stopped = 0, flushLeft = 0, flushIdx = 0;
    int paused = 0;
    int aacFirst = 1;
    int lastTickS = -1;
    u64 wallBaseUs = sceKernelGetSystemTimeWide() - ((s64)basePts90k * 1000000LL / 90000LL);
    u64 hudUntil = sceKernelGetSystemTimeWide() + 3000000ULL;
    u32 old = ~0u;
    save_sec = (int)(basePts90k / 90000U);
#ifdef PLAYER_TEST
    int loopCnt = 0;
#endif

    while (g_running) {
        u64 now = sceKernelGetSystemTimeWide();
        if ((int)(now / 1000000ULL) != lastTickS) {
            lastTickS = (int)(now / 1000000ULL);
            scePowerTick(PSP_POWER_TICK_ALL);
        }

        SceCtrlData pad;
        sceCtrlPeekBufferPositive(&pad, 1);
        u32 pressed = pad.Buttons & ~old;
        old = pad.Buttons;

#ifdef PLAYER_TEST
        int tquit = 0;
        char tshotName[48];
        tshotName[0] = 0;
        if (g_tactive) {
            u32 tb = tstep_buttons(&tquit, tshotName, sizeof(tshotName));
            pressed |= tb;
            if (tquit) {
                tlog("QUIT framePts90k=%u sec=%u aus=%u audPlayed=%d", framePts90k, framePts90k / 90000U, ausDelivered, g_audioPlayed);
                break;
            }
        }
        if ((++loopCnt % 60) == 0) {
            tlog("STAT loop=%d sec=%u pts=%u aus=%u audDel=%u audDec=%d audPlay=%d paused=%d hasFrame=%d pend=%d",
                 loopCnt, framePts90k / 90000U, framePts90k, ausDelivered, audDelivered, g_audioDecoded, g_audioPlayed, paused, hasFrame, framePending);
        }
#endif

        int seekDelta = 0;
        if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_SELECT)) {
            save_sec = (int)(framePts90k / 90000U);
#ifdef PLAYER_TEST
            tlog("EXIT save_sec=%d", save_sec);
#endif
            break;
        } else if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
            paused = !paused;
            g_audioPaused = paused;
            g_audioTickUs = 0;
            if (!paused) {
                wallBaseUs = now - ((s64)framePts90k * 1000000LL / 90000LL);
                seekPreview = 0;
            }
            hudUntil = paused ? ~0ULL : now + 2600000ULL;
#ifdef PLAYER_TEST
            tlog("PAUSE %d sec=%u", paused, framePts90k / 90000U);
#endif
        } else if (pressed & PSP_CTRL_RIGHT) {
            seekDelta = 15;
        } else if (pressed & PSP_CTRL_LEFT) {
            seekDelta = -15;
        } else if (pressed & PSP_CTRL_RTRIGGER) {
            seekDelta = 60;
        } else if (pressed & PSP_CTRL_LTRIGGER) {
            seekDelta = -60;
        } else if (pressed & (PSP_CTRL_TRIANGLE | PSP_CTRL_UP | PSP_CTRL_DOWN)) {
            if (hudUntil > now)
                hudUntil = 0;
            else
                hudUntil = paused ? ~0ULL : now + 3500000ULL;
        }

        if (seekDelta != 0) {
            s64 curSec = (s64)framePts90k / 90000LL;
            s64 tgtSec = curSec + seekDelta;
            if (tgtSec < 0) tgtSec = 0;
            if (durSec > 2 && tgtSec > durSec - 2) tgtSec = durSec - 2;
            u32 curSample = baseSample + (framesShownSinceSeek > 0 ? framesShownSinceSeek - 1 : 0);
            u32 tgt = sec_to_sample(tgtSec, videoDur90k, videoTotal);
            u32 kf = find_keyframe_dir(&sc, tgt, curSample, seekDelta > 0 ? 1 : -1);

            /* Reset sample buffers; keep the AVC decoder running (DecodeStop
             * permanently stalls it), drop its one stale held picture instead. */
            g_audioPaused = 1;
            sceMp4TrackSampleBufFlush(g_mp4, g_videoTrack);
            sceMp4PutSampleNum(g_mp4, g_videoTrack, (int)kf);
            if (has_audio) {
                u32 newAud = videoTotal ? (u32)((u64)kf * audioTotal / videoTotal) : 0;
                sceMp4TrackSampleBufFlush(g_mp4, g_audioTrack);
                sceMp4PutSampleNum(g_mp4, g_audioTrack, (int)newAud);
                audDelivered = newAud;
                g_audioResetBase = 1;
                for (int i = 0; i < 100 && g_audioResetBase; i++)
                    sceKernelDelayThread(1000);
                g_audioPaused = paused;
            }
            baseSample = kf;
            ausDelivered = kf;
            basePts90k = sample_to_pts90k(baseSample, videoDur90k, videoTotal);
            framePts90k = basePts90k;
            framesShownSinceSeek = 0;
            framePending = 0;
            skipPictures = 1;
            seekPreview = paused;
            stopped = 0;
            flushLeft = 0;
            wallBaseUs = now - ((s64)basePts90k * 1000000LL / 90000LL);
            save_sec = (int)(basePts90k / 90000U);
            hudUntil = paused ? ~0ULL : now + 2600000ULL;
#ifdef PLAYER_TEST
            tlog("SEEK delta=%d curSec=%lld tgtSec=%lld curSample=%u kf=%u newSec=%u paused=%d",
                 seekDelta, (long long)curSec, (long long)tgtSec, curSample, kf, basePts90k / 90000U, paused);
#endif
        }

        /* Catch up cleanly if video falls > 100 ms behind audio after a transient SD hitch */
        int decodeSteps = 1;
        if (has_audio && !paused && framePending) {
            int ap = g_audioPlayed;
            u64 at = g_audioTickUs;
            u64 subUs = (at > 0 && now > at) ? (now - at) : 0;
            if (subUs > 25000ULL) subUs = 25000ULL;
            u32 catchClock = basePts90k
                + (u32)((u64)ap * AUDIO_SAMPLES * 90000ULL / (u64)g_sampleRate)
                + (u32)(subUs * 90000ULL / 1000000ULL);
            u32 np = sample_to_pts90k(baseSample + framesShownSinceSeek, videoDur90k, videoTotal);
            if (catchClock > np + 9000U)
                decodeSteps = 2;
        }

        if (!paused || seekPreview) {
            top_up(g_videoTrack);
            if (has_audio && !paused) {
                top_up(g_audioTrack);
                while (audDelivered < audioTotal && g_audioDecoded - g_audioPlayed < AUDIO_BUFS - 2) {
                    if (sceMp4GetAacAu(g_mp4, g_audioTrack, &g_audioAu, g_auInfo) != 0)
                        break;
                    sceMp4AacDecode(g_aac, &g_audioAu, g_audioBufs[g_audioDecoded % AUDIO_BUFS],
                                    aacFirst, g_sampleRate);
                    aacFirst = 0;
                    g_audioDecoded++;
                    audDelivered++;
                }
            }

            for (int ds = 0; ds < decodeSteps; ds++) {
                if (framePending && ds == 0)
                    break;
                if (framePending && ds > 0) {
                    /* Drop behind-schedule pending frame and decode one more */
                    int tmp = front; front = back; back = tmp;
                    hasFrame = 1;
                    framePending = 0;
                    framePts90k = sample_to_pts90k(baseSample + framesShownSinceSeek, videoDur90k, videoTotal);
                    framesShownSinceSeek++;
                    save_sec = (int)(framePts90k / 90000U);
                }
                SceInt32 status = 0;
                if (ausDelivered < videoTotal) {
                    if (sceMp4GetAvcAu(g_mp4, g_videoTrack, &g_videoAu, g_auInfo) == 0) {
                        ausDelivered++;
                        void *dst = g_frameBuf[back];
                        sceKernelDcacheInvalidateRange(dst, FB_SIZE);
                        int dr = sceMpegAvcDecode(&g_mpeg, &g_videoAu, 512, &dst, &status);
                        if (dr != 0) {
                            /* Fatal decode error: report clearly */
                            show_error("sceMpegAvcDecode failed", dr);
                            save_sec = (int)(framePts90k / 90000U);
                            goto cleanup;
                        }
                        if (status != 0) {
                            if (skipPictures > 0)
                                skipPictures--;
                            else
                                framePending = 1;
                        }
                    }
                } else if (!stopped) {
                    sceMpegAvcDecodeStop(&g_mpeg, 512, g_stopBufs, &status);
                    stopped = 1;
                    flushLeft = status;
                    flushIdx = 0;
                    if (flushLeft <= 0) {
                        save_sec = 0;
                        goto done_playback;
                    }
                }
                if (stopped) {
                    if (flushLeft > 0) {
                        g_frameBuf[back] = g_stopBufs[flushIdx++];
                        flushLeft--;
                        framePending = 1;
                    } else {
                        save_sec = 0;
                        goto done_playback;
                    }
                }
            }
        }

        /* Pace frame flip BEFORE drawing to eliminate an extra VBlank of latency */
        u32 clock90k;
        if (paused) {
            clock90k = framePts90k;
        } else if (has_audio) {
            int ap = g_audioPlayed;
            u64 at = g_audioTickUs;
            u64 subUs = (at > 0 && now > at) ? (now - at) : 0;
            if (subUs > 25000ULL) subUs = 25000ULL;
            clock90k = basePts90k
                + (u32)((u64)ap * AUDIO_SAMPLES * 90000ULL / (u64)g_sampleRate)
                + (u32)(subUs * 90000ULL / 1000000ULL);
        } else {
            clock90k = (u32)((u64)(now - wallBaseUs) * 90000ULL / 1000000ULL);
        }

        u32 nextPts90k = sample_to_pts90k(baseSample + framesShownSinceSeek, videoDur90k, videoTotal);
        if ((seekPreview || !hasFrame) && framePending) {
            int tmp = front; front = back; back = tmp;
            hasFrame = 1;
            framePending = 0;
            framePts90k = nextPts90k;
            framesShownSinceSeek++;
            seekPreview = 0;
            save_sec = (int)(framePts90k / 90000U);
        } else if (framePending && nextPts90k <= clock90k) {
            int tmp = front; front = back; back = tmp;
            framePending = 0;
            framePts90k = nextPts90k;
            framesShownSinceSeek++;
            save_sec = (int)(framePts90k / 90000U);
        }

        /* Draw current front buffer + HUD */
        float hudAlpha = (paused || now < hudUntil) ? 1.0f : 0.0f;
        sceGuStart(GU_DIRECT, g_list);
        sceGuDrawBufferList(GU_PSM_8888, (void *)(g_draw_buf ? FB_SIZE : 0), BUF_W);
        if (!hasFrame || sc.width != SCREEN_W || sc.height != SCREEN_H) {
            sceGuClearColor(RGBA(0, 0, 0, 255));
            sceGuClear(GU_COLOR_BUFFER_BIT);
        }
        if (hasFrame)
            blit_video_frame(g_frameBuf[front], sc.width, sc.height);
        draw_hud(g_movie_name, (s64)(framePts90k / 90000U), durSec, paused, hudAlpha);
        sceGuFinish();
        sceGuSync(0, 0);

        /* Present the buffer just drawn before waiting, so we never draw into
         * the framebuffer that is currently on screen. */
        sceDisplaySetFrameBuf((void *)(0x04000000 + (g_draw_buf ? FB_SIZE : 0)), BUF_W,
                              PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
        sceDisplayWaitVblankStart();
        now = sceKernelGetSystemTimeWide();
        g_draw_buf ^= 1;

#ifdef PLAYER_TEST
        if (tshotName[0]) {
            tlog("SHOT %s sec=%u pts=%u aus=%u audPlay=%d paused=%d hasFrame=%d",
                 tshotName, framePts90k / 90000U, framePts90k, ausDelivered, g_audioPlayed, paused, hasFrame);
            tshot(tshotName);
        }
#endif
    }

done_playback:

cleanup:
    save_resume_sec(g_movie_name, save_sec);

    if (sound_th >= 0) {
        g_audioQuit = 1;
        SceUInt to = 500000;
        sceKernelWaitThreadEnd(sound_th, &to);
        sceKernelDeleteThread(sound_th);
    }

    if (g_gu_ready) {
        sceGuDisplay(GU_FALSE);
        sceGuTerm();
        g_gu_ready = 0;
    }
    if (g_font) {
        intraFontUnload(g_font);
        g_font = NULL;
        intraFontShutdown();
    }

    if (aac_ok) sceMp4AacDecodeExit(g_aac);
    if (aac_res_ok) sceMp4AacDecodeTermResource();
    if (abuf_ok) sceMp4TrackSampleBufDestruct(g_mp4, g_audioTrack);
    if (atrack_reg) sceMp4UnregistTrack(g_mp4, g_audioTrack);
    if (vbuf_ok) sceMp4TrackSampleBufDestruct(g_mp4, g_videoTrack);
    if (vtrack_reg) sceMp4UnregistTrack(g_mp4, g_videoTrack);
    if (mp4_created) sceMp4Delete(g_mp4);
    if (mp4_inited) sceMp4Finish();
    if (mpeg_created) sceMpegDelete(&g_mpeg);
    if (avc_res_inited) sceMpegAvcResourceFinish();
    if (mpeg_inited) sceMpegFinish();

    fs_close(&g_fs_audio);
    fs_close(&g_fs_video);
    fs_close(&g_fs_container);
    free_all_high();

    if (m_mp4) sceUtilityUnloadModule(PSP_MODULE_AV_MP4);
    if (m_aac) sceUtilityUnloadModule(PSP_MODULE_AV_AAC);
    if (m_mb)  sceUtilityUnloadModule(PSP_MODULE_AV_MPEGBASE);
    if (m_av)  sceUtilityUnloadModule(PSP_MODULE_AV_AVCODEC);

    sceKernelExitGame();
    return 0;
}
