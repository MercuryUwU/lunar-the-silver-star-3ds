// 3DS app for the Sega CD ports. Everything about one game is in games/<game>/.
#include <3ds.h>
#include <citro2d.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <opendsp.h>
#include "md.h"
#include "ui.h"
#include "game.h"

#define BASE "sdmc:/3ds/" GAME_DIR
#define BASE_FS "/3ds/" GAME_DIR
u32 __stacksize__ = 128 * 1024;

static int status_timer, ui_dirty = 1;
static FILE *log_f;
// Writing to the SD card can take a tenth of a second. During play a thread of low priority does it, never the game's.
static Thread th_io; static LightEvent ev_io; static LightLock log_lock;
static char log_buf[4096]; static int log_n;
static volatile int settings_new, bram_new;                // to be written by that thread
static void log_flush(void) {
    static char b[sizeof log_buf];
    LightLock_Lock(&log_lock); int n = log_n; memcpy(b, log_buf, (size_t)n); log_n = 0; LightLock_Unlock(&log_lock);
    if (n && log_f) { fwrite(b, 1, (size_t)n, log_f); fflush(log_f); }
}
static void logmsg(const char *fmt, ...) {
    char l[256];
    va_list ap; va_start(ap, fmt); int n = vsnprintf(l, sizeof l - 1, fmt, ap); va_end(ap);
    if (n > (int)sizeof l - 2) n = sizeof l - 2;
    l[n++] = '\n';
    LightLock_Lock(&log_lock);
    if (log_n + n <= (int)sizeof log_buf) { memcpy(log_buf + log_n, l, (size_t)n); log_n += n; }
    LightLock_Unlock(&log_lock);
    if (th_io) LightEvent_Signal(&ev_io); else log_flush();
}
static double ms_since(u64 t) { return (double)(svcGetSystemTick() - t) / CPU_TICKS_PER_MSEC; }

// ------------------------------------------------------------------ disc search (the disc image is never bundled)
static int disc_err, other_discs;
static int try_cue(const char *path) {
    static u8 b[2048];
    int rc = disc_open(path);
    logmsg("disc: %s: %d", path, rc);
    if (rc) { if (disc_err != -3) disc_err = rc; return 0; }
    if (disc_read(0, b) || !memmem(b + 0x180, 16, GAME_CODE, strlen(GAME_CODE))) { disc_close(); other_discs++; return 0; }
    logmsg("%d tracks, %d sectors", g_ntracks, g_leadout);
    return 1;
}
static int scan_dir(const char *dir, int depth) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e; static char sub[24][300]; int nsub = 0, ok = 0; char path[600];
    while (!ok && (e = readdir(d))) {
        const char *x = strrchr(e->d_name, '.');
        if (e->d_type == DT_DIR) { if (depth && e->d_name[0] != '.' && nsub < 24) snprintf(sub[nsub++], 300, "%s", e->d_name); continue; }
        if (!x || strcasecmp(x, ".cue")) continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        ok = try_cue(path);
    }
    closedir(d);
    for (int i = 0; i < nsub && !ok; i++) { snprintf(path, sizeof path, "%s/%s", dir, sub[i]); ok = scan_dir(path, 0); }
    return ok;
}
static int find_disc(void) {
    static const char *const dirs[] = { BASE, "sdmc:/roms/segacd", "sdmc:/roms/megacd", "sdmc:/roms/scd", "sdmc:/roms/sega cd", "sdmc:/roms", "sdmc:/segacd", "sdmc:" };
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; i++) if (scan_dir(dirs[i], i < 7)) return 1;
    return 0;
}

// ------------------------------------------------------------------ settings and saves
static void set_status(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(U.status, sizeof U.status, fmt, ap); va_end(ap);
    status_timer = 180; ui_dirty = 1;
    logmsg("status: %s", U.status);
}
static void save_settings(void) {
    FILE *f = fopen(BASE "/settings.ini", "w");
    if (!f) return;
    fprintf(f, "size=%d\nslot=%d\npage=%d\n", U.size, U.slot, U.page);
    fclose(f);
}
static void load_settings(void) {
    FILE *f = fopen(BASE "/settings.ini", "r");
    U.page = info_pages;
    if (!f) return;
    char l[64]; int v;
    while (fgets(l, sizeof l, f)) {
        if (sscanf(l, "size=%d", &v) == 1 && v >= 0 && v < 3) U.size = v;
        if (sscanf(l, "slot=%d", &v) == 1 && v >= 0 && v < 3) U.slot = v;
        if (sscanf(l, "page=%d", &v) == 1 && v >= 0 && v <= info_pages) U.page = v;
    }
    fclose(f);
}
// Files that must survive a power cut are written flushed to a temporary file, then renamed over the old one.
static int fs_write_file(const char *path, const char *tmp, const void *data, u32 size) {
    FS_Archive sd; Handle fh; int ok = 0;
    if (R_FAILED(FSUSER_OpenArchive(&sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) return -1;
    FSUSER_DeleteFile(sd, fsMakePath(PATH_ASCII, tmp));
    if (R_SUCCEEDED(FSUSER_OpenFile(&fh, sd, fsMakePath(PATH_ASCII, tmp), FS_OPEN_WRITE | FS_OPEN_CREATE, 0))) {
        u32 wrote = 0;
        ok = R_SUCCEEDED(FSFILE_Write(fh, &wrote, 0, data, size, FS_WRITE_FLUSH)) && wrote == size && R_SUCCEEDED(FSFILE_Flush(fh));
        FSFILE_Close(fh);
    }
    if (ok) {
        FSUSER_DeleteFile(sd, fsMakePath(PATH_ASCII, path));
        ok = R_SUCCEEDED(FSUSER_RenameFile(sd, fsMakePath(PATH_ASCII, tmp), sd, fsMakePath(PATH_ASCII, path)));
    }
    FSUSER_CloseArchive(sd);
    return ok ? 0 : -1;
}
static u8 *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *b = l > 0 ? malloc((size_t)l) : NULL;
    *n = b ? fread(b, 1, (size_t)l, f) : 0;
    fclose(f);
    return b;
}
// the game's own saves (backup RAM)
#define BRM "/" GAME_DIR ".brm"
static void bram_load(void) {
    size_t n; u8 *b = read_file(BASE BRM, &n);
    if (!b) b = read_file(BASE BRM ".tmp", &n);              // power was lost between delete and rename
    if (b && n == sizeof g_bram) { memcpy(&g_bram, b, n); logmsg("backup RAM: %d files", (int)g_bram.n); }
    free(b);
}
static void bram_save(void) {                               // on the card thread, or when the game has stopped
    static u8 copy[sizeof g_bram];
    g_bram_dirty = 0; memcpy(copy, &g_bram, sizeof g_bram);
    int rc = fs_write_file(BASE_FS BRM, BASE_FS BRM ".tmp", copy, sizeof copy);
    logmsg("backup RAM written: %d", rc);
    if (rc) g_bram_dirty = 1;
}
static void slot_scan(void) {
    char p[96]; struct stat st;
    for (int i = 0; i < 3; i++) { snprintf(p, sizeof p, BASE "/states/slot%d.state", i + 1); U.used[i] = stat(p, &st) == 0; }
}
static void do_save(void) {
    size_t n = md_state_size();
    u8 *b = malloc(n); char p[96], t[96];
    if (!b) { set_status("Save failed (memory)"); return; }
    md_state_save(b);
    snprintf(p, sizeof p, BASE_FS "/states/slot%d.state", U.slot + 1);
    snprintf(t, sizeof t, BASE_FS "/states/slot%d.tmp", U.slot + 1);
    int ok = fs_write_file(p, t, b, (u32)n) == 0;
    free(b); slot_scan();
    if (ok) set_status("Saved to slot %d", U.slot + 1); else set_status("Save failed, is the SD card full?");
}
static void do_load(void) {
    char p[96]; size_t n = 0;
    snprintf(p, sizeof p, BASE "/states/slot%d.state", U.slot + 1);
    u8 *b = read_file(p, &n);
    if (!b) { set_status("Slot %d is empty", U.slot + 1); return; }
    int ok = n > 8 && md_state_load(b, n) == 0;
    free(b);
    if (ok) set_status("Loaded slot %d", U.slot + 1); else set_status("Slot %d is from another version", U.slot + 1);
}

// ------------------------------------------------------------------ threads: FM synthesis, bottom screen, CD music
static bool n3ds; static volatile int quit;
static Thread th_fm, th_ui, th_cd, th_disc;
static LightEvent ev_fm, ev_fm_done, ev_ui, ev_cd, ev_disc;
static volatile int ui_busy;
static volatile double fm_ms;
static void fm_fn(void *a) {
    (void)a;
    while (LightEvent_Wait(&ev_fm), !quit) { u64 t = svcGetSystemTick(); audio_worker_run(); fm_ms = ms_since(t); LightEvent_Signal(&ev_fm_done); }
}
void audio_kick(void) { if (th_fm) LightEvent_Signal(&ev_fm); else audio_worker_run(); }
static void fm_idle(void) { while (th_fm && audio_busy()) LightEvent_WaitTimeout(&ev_fm_done, 1000000); }

static u16 *bfb;
static void ui_show(void) {
    for (int y = 0; y < 240; y++) { const uint16_t *s = ui_fb[y]; u16 *d = bfb + 239 - y; for (int x = 0; x < 320; x++, d += 240) *d = s[x]; }
    GSPGPU_FlushDataCache(bfb, 320 * 240 * 2);
}
static double ui_worst, info_worst, info_sum;      // ms: drawing the bottom screen (its own thread), and looking at the game for it (in the game's time)
static void ui_fn(void *a) { (void)a; while (LightEvent_Wait(&ev_ui), !quit) { u64 t = svcGetSystemTick(); ui_draw(); ui_show(); double m = ms_since(t); if (m > ui_worst) ui_worst = m; __atomic_store_n(&ui_busy, 0, __ATOMIC_RELEASE); } }
static void ui_update(void) {                 // the drawing thread only starts when it has finished the last picture
    if (!ui_dirty || __atomic_load_n(&ui_busy, __ATOMIC_ACQUIRE)) return;
    ui_dirty = 0;
    if (!th_ui) { ui_draw(); ui_show(); return; }
    ui_busy = 1; LightEvent_Signal(&ev_ui);
}

// ------------------------------------------------------------------ sound: channel 0 FM + PSG, 1 PCM chip, 2 CD music
#define LCD_FPS 59.8261f
#define MD_FPS  59.9227f
static int have_sound, use_opendsp;
typedef struct { int ch, max, next; float rate; ndspWaveBuf w[8]; s16 *mem; } Stream;
static Stream s_fm = { .ch = 0, .max = 2200, .rate = YM_RATE }, s_pcm = { .ch = 1, .max = 1400, .rate = PCM_RATE };
#define CDSEC 12                               // sectors in one buffer
#define CDBUF 6
static ndspWaveBuf cdw[CDBUF]; static u8 *cdmem;
static volatile int cd_on, cd_seq = -1, cd_lba0, cd_track0, cd_loop0; static int cd_underruns;

static void stream_init(Stream *s) {
    ndspChnReset(s->ch); ndspChnSetInterp(s->ch, NDSP_INTERP_POLYPHASE); ndspChnSetFormat(s->ch, NDSP_FORMAT_STEREO_PCM16);
    ndspChnSetRate(s->ch, s->rate * LCD_FPS / MD_FPS);
    float mix[12] = { 0.85f, 0.85f }; ndspChnSetMix(s->ch, mix);
    s->mem = linearAlloc((size_t)s->max * 4 * 8);
    for (int i = 0; i < 8; i++) { s->w[i].data_vaddr = s->mem + i * s->max * 2; s->w[i].status = NDSP_WBUF_DONE; }
}
static int wfree(const ndspWaveBuf *w) { return w->status == NDSP_WBUF_DONE || w->status == NDSP_WBUF_FREE; }
static void stream_put(Stream *s, const s16 *in, int n) {
    int queued = 0, qs = 0;
    for (int i = 0; i < 8; i++) if (!wfree(&s->w[i])) { queued++; qs += (int)s->w[i].nsamples; }
    if (n > s->max) n = s->max;
    if (n < 8 || queued >= 7 || !wfree(&s->w[s->next])) return;
    // hold about 3 frames queued by bending the rate a little (under half a percent)
    float r = s->rate * LCD_FPS / MD_FPS, one = s->rate / 60, err = ((float)qs - 3 * one) / (3 * one);
    err = err > 1 ? 1 : err < -1 ? -1 : err;
    ndspChnSetRate(s->ch, r * (1.0f + 0.004f * err));
    for (int k = queued ? 0 : 2; k >= 0; k--) {            // ran dry (start, or a long hitch): two frames of silence first
        ndspWaveBuf *w = &s->w[s->next]; if (!wfree(w)) return;
        int m = k ? (int)one : n;
        if (k) memset((void *)w->data_vaddr, 0, (size_t)m * 4); else memcpy((void *)w->data_vaddr, in, (size_t)m * 4);
        w->nsamples = (u32)m; DSP_FlushDataCache(w->data_vaddr, (u32)m * 4); ndspChnWaveBufAdd(s->ch, w);
        s->next = (s->next + 1) % 8;
    }
}
static void audio_feed(int frames) {
    static s16 a[2200 * 2], b[700 * 8 * 2];
    int n = audio_take(a, 2200), m = pcm_take(b, 700 * 8);
    if (!have_sound) return;
    stream_put(&s_fm, a, n);
    if (frames > 1) {                          // faster: blend the first part into the last, so the pitch stays
        m /= frames; const s16 *z = b + m * (frames - 1) * 2;
        for (int i = 0; i < m; i++) for (int k = 0; k < 2; k++) b[i * 2 + k] = (s16)((b[i * 2 + k] * (m - i) + z[i * 2 + k] * i) / m);
    }
    stream_put(&s_pcm, b, m);
    float v = (float)C.cd.vol / 1024.0f; if (v > 1) v = 1;
    static float last = -1;
    if (v != last) { float mix[12] = { 0.85f * v, 0.85f * v }; ndspChnSetMix(2, mix); last = v; }
    int on = C.cd.state == CD_PLAY;
    if ((int)C.cd.play_seq != cd_seq || on != cd_on) {
        cd_lba0 = C.cd.play_lba; cd_track0 = C.cd.track; cd_loop0 = C.cd.loop; cd_on = on;
        __atomic_store_n(&cd_seq, (int)C.cd.play_seq, __ATOMIC_RELEASE); LightEvent_Signal(&ev_cd);
    }
}
static void cd_fn(void *arg) {
    (void)arg; int seq = -1, lba = 0, track = 1, loop = 0, next = 0, filled = 0;
    while (!quit) {
        LightEvent_WaitTimeout(&ev_cd, 30000000);
        int q = __atomic_load_n(&cd_seq, __ATOMIC_ACQUIRE);
        if (q != seq) { seq = q; lba = cd_lba0; track = cd_track0; loop = cd_loop0; ndspChnWaveBufClear(2); next = 0; filled = 0; for (int i = 0; i < CDBUF; i++) cdw[i].status = NDSP_WBUF_FREE; }
        ndspChnSetPaused(2, !cd_on);
        if (!cd_on || !have_sound) continue;
        while (!quit && cd_on && seq == cd_seq && wfree(&cdw[next])) {
            DiscTrack *T = &g_track[track]; int end = T->start + T->len, n = CDSEC;
            if (loop == 1) { if (lba >= end) lba = T->start; if (lba + n > end) n = end - lba; }
            if (n <= 0) break;
            u8 *m = cdmem + next * CDSEC * 2352;
            disc_read_audio(lba, n, m); lba += n;
            if (seq != cd_seq) break;
            if (filled && !ndspChnIsPlaying(2)) cd_underruns++;
            memset(&cdw[next], 0, sizeof cdw[next]);
            cdw[next].data_vaddr = m; cdw[next].nsamples = (u32)n * 588; DSP_FlushDataCache(m, (u32)n * 2352);
            ndspChnWaveBufAdd(2, &cdw[next]); next = (next + 1) % CDBUF; filled = 1;
        }
    }
}
static void audio_init(void) {
    struct stat st; Result rc = -1;
    if (stat("sdmc:/3ds/dspfirm.cdc", &st) == 0) { rc = ndspInit(); logmsg("audio: dspfirm.cdc %08lX", (unsigned long)rc); }
    if (R_FAILED(rc)) { rc = opendspInit(); use_opendsp = R_SUCCEEDED(rc); logmsg("audio: OpenDSP %08lX", (unsigned long)rc); }
    have_sound = R_SUCCEEDED(rc);
    if (!have_sound) return;
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    stream_init(&s_fm); stream_init(&s_pcm);
    ndspChnReset(2); ndspChnSetInterp(2, NDSP_INTERP_POLYPHASE); ndspChnSetFormat(2, NDSP_FORMAT_STEREO_PCM16); ndspChnSetRate(2, 44100);
    cdmem = linearAlloc(CDBUF * CDSEC * 2352);
}
static void io_fn(void *a) {
    (void)a;
    while (LightEvent_Wait(&ev_io), !quit) {
        if (__atomic_exchange_n(&settings_new, 0, __ATOMIC_ACQ_REL)) save_settings();
        if (__atomic_exchange_n(&bram_new, 0, __ATOMIC_ACQ_REL)) bram_save();
        log_flush();
    }
}
static void disc_fn(void *a) { (void)a; while (LightEvent_Wait(&ev_disc), !quit) disc_ahead_run(); }
static void wake_disc(void) { LightEvent_Signal(&ev_disc); }
static void threads_start(void) {
    LightEvent_Init(&ev_disc, RESET_ONESHOT);
    LightEvent_Init(&ev_fm, RESET_ONESHOT); LightEvent_Init(&ev_fm_done, RESET_ONESHOT); LightEvent_Init(&ev_ui, RESET_ONESHOT); LightEvent_Init(&ev_cd, RESET_ONESHOT);
    int core = n3ds ? 2 : -2;
    if (n3ds) { th_fm = threadCreate(fm_fn, NULL, 32 * 1024, 0x20, core, false); th_ui = threadCreate(ui_fn, NULL, 32 * 1024, 0x28, core, false); }
    if (have_sound) th_cd = threadCreate(cd_fn, NULL, 32 * 1024, 0x18, core, false);
    th_disc = threadCreate(disc_fn, NULL, 32 * 1024, 0x19, core, false); if (th_disc) disc_wake = wake_disc;
    th_io = threadCreate(io_fn, NULL, 32 * 1024, 0x30, core, false);
    logmsg("new 3ds: %d, threads %d %d %d", n3ds, th_fm != NULL, th_ui != NULL, th_cd != NULL);
}
static void threads_stop(void) {
    fm_idle(); quit = 1;
    LightEvent_Signal(&ev_fm); LightEvent_Signal(&ev_ui); LightEvent_Signal(&ev_cd); LightEvent_Signal(&ev_disc); LightEvent_Signal(&ev_io);
    Thread t[5] = { th_fm, th_ui, th_cd, th_disc, th_io }; th_fm = th_io = NULL; disc_wake = NULL;
    for (int i = 0; i < 5; i++) if (t[i]) { threadJoin(t[i], U64_MAX); threadFree(t[i]); }
}

// ------------------------------------------------------------------ top screen
static C3D_RenderTarget *top, *big_rt;
static C3D_Tex tex, big; static uint16_t (*fbbuf[2])[FB_W]; static int fbi;
static void video_init(void) {
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE); C2D_Init(64); C2D_Prepare();
    top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_TexInit(&tex, 512, 256, GPU_RGB565);
    C3D_TexSetFilter(&tex, GPU_NEAREST, GPU_NEAREST);
    if (C3D_TexInitVRAM(&big, 1024, 512, GPU_RGB565)) { C3D_TexSetFilter(&big, GPU_LINEAR, GPU_LINEAR); big_rt = C3D_RenderTargetCreateFromTex(&big, GPU_TEXFACE_2D, 0, -1); }
    for (int i = 0; i < 2; i++) { fbbuf[i] = linearAlloc(512 * 256 * 2); memset(fbbuf[i], 0, 512 * 256 * 2); }
    g_fb = fbbuf[0];
}
static void draw_top(int fresh) {
    if (fresh) GSPGPU_FlushDataCache(g_fb, 512 * 224 * 2);
    C3D_FrameBegin(0);
    if (fresh) {
        C3D_SyncDisplayTransfer((u32 *)g_fb, GX_BUFFER_DIM(512, 256), (u32 *)tex.data, GX_BUFFER_DIM(512, 256),
            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(1) | GX_TRANSFER_RAW_COPY(0) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565) |
            GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
        fbi ^= 1; g_fb = fbbuf[fbi];
    }
    int sw = g_fb_width;
    float w = U.size == 0 ? (float)sw : U.size == 1 ? 320 : 400, h = U.size == 0 ? 224 : 240;
    float x0 = (float)(320 - sw) / 2 / 512;
    const Tex3DS_SubTexture sub = { (u16)sw, 224, x0, 1.0f, x0 + (float)sw / 512, 1.0f - 224.0f / 256.0f };
    const Tex3DS_SubTexture big_sub = { (u16)(sw * 2), 448, 0, 1.0f, (float)sw * 2 / 1024, 1.0f - 448.0f / 512.0f };
    C2D_Image img = { &tex, &sub };
    if (U.size && big_rt) {                                // stretched: blend only where two of the game's pixels meet on one of the screen's
        C2D_SceneBegin(big_rt);
        C2D_DrawImageAt(img, 0, 0, 0.5f, NULL, 2, 2);
        img.tex = &big; img.subtex = &big_sub;
    }
    C2D_TargetClear(top, C2D_Color32(0, 0, 0, 255));
    C2D_SceneBegin(top);
    C2D_DrawImageAt(img, (400 - w) / 2, (240 - h) / 2, 0.5f, NULL, w / img.subtex->width, h / img.subtex->height);
    C3D_FrameEnd(0);
}

static void error_screen(const char *l1, const char *l2, const char *l3) {
    logmsg("error: %s %s %s", l1, l2, l3);
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & (KEY_START | KEY_B)) break;
        ui_background(); ui_rect(0, UI_PAGE_H, 320, 40, RGB(22, 28, 69));
        ui_text(&font_18, 8, 8, GAME_TITLE, RGB(255, 214, 60));
        ui_text(&font_14, 8, 56, l1, 0xFFFF); ui_text(&font_14, 8, 80, l2, 0xFFFF); ui_text(&font_14, 8, 104, l3, 0xFFFF);
        ui_text(&font_11, 8, 140, "The .cue file and all its .bin files must be there,", RGB(170, 176, 200));
        ui_text(&font_11, 8, 156, "unpacked, not in a .7z or .zip.", RGB(170, 176, 200));
        ui_text(&font_14, 8, 206, "Press START to leave.", RGB(170, 176, 200));
        ui_show();
        draw_top(1);        // the screens are only switched on by the first frame that is presented
        gspWaitForVBlank();
    }
}
#ifndef KEY_FOR_A                      // a game can choose in its game.h
#define KEY_FOR_A (KEY_X | KEY_Y)
#define KEY_FOR_B (KEY_B)
#define KEY_FOR_C (KEY_A)
#endif
static u8 read_pad(u32 k) {
    u8 p = 0;
    if (k & KEY_UP) p |= PAD_UP;
    if (k & KEY_DOWN) p |= PAD_DOWN;
    if (k & KEY_LEFT) p |= PAD_LEFT;
    if (k & KEY_RIGHT) p |= PAD_RIGHT;
    if (k & (KEY_FOR_C)) p |= PAD_C;
    if (k & (KEY_FOR_B)) p |= PAD_B;
    if (k & (KEY_FOR_A)) p |= PAD_A;
    if (k & KEY_START) p |= PAD_START;
    if ((p & 3) == 3) p &= (u8)~3;
    if ((p & 12) == 12) p &= (u8)~12;
    return p;
}

int main(void) {
    osSetSpeedupEnable(true);
    LightEvent_Init(&ev_io, RESET_ONESHOT); LightLock_Init(&log_lock);
    gfxInit(GSP_BGR8_OES, GSP_RGB565_OES, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    gfxSwapBuffersGpu();
    bfb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    ptmuInit(); APT_CheckNew3DS(&n3ds);
    mkdir("sdmc:/3ds", 0777); mkdir(BASE, 0777); mkdir(BASE "/states", 0777);
    log_f = fopen(BASE "/log.txt", "w");
    logmsg(GAME_TITLE " " GAME_VERSION);
    video_init();
    ui_background(); ui_rect(0, UI_PAGE_H, 320, 40, RGB(22, 28, 69));                    // the search can take a second or two
    ui_text(&font_18, 8, 8, GAME_TITLE, RGB(255, 214, 60)); ui_text(&font_14, 8, 56, "Looking for the disc on the SD card...", 0xFFFF);
    ui_show(); draw_top(1);
    if (!find_disc()) {
        if (disc_err == -3) error_screen("A .bin file named in the .cue is missing.", "Please copy the whole disc folder to", "/3ds/" GAME_DIR "/ on the SD card.");
        else error_screen(other_discs ? "The disc found is not this one:" : "No disc image found. Please put", GAME_DISC, "in /3ds/" GAME_DIR "/ on SD.");
        C2D_Fini(); C3D_Fini(); ptmuExit(); gfxExit(); return 0;
    }
    load_settings(); slot_scan(); logmsg("settings read");
    audio_init();
    md_init(); bram_load(); md_reset();
    threads_start();
    int frame = 0, touch = 0, skip = 0, bat = -1;
    double acc = 0, worst = 0, fmacc = 0; u64 t0 = osGetTime(); u32 mdframes = 0; int waiting = 0;
    while (aptMainLoop()) {
        hidScanInput();
        u32 k = hidKeysHeld();
        u8 pad = read_pad(k);
        if (k & KEY_TOUCH) {
            touchPosition t; hidTouchRead(&t);
            if (!touch) switch (ui_touch(t.px, t.py)) {
                case UA_NONE: break;
                case UA_SAVE: fm_idle(); do_save(); break;
                case UA_LOAD: fm_idle(); do_load(); break;
                case UA_SPEED: case UA_REDRAW: settings_new = 1; LightEvent_Signal(&ev_io); ui_dirty = 1; break;
                default: settings_new = 1; LightEvent_Signal(&ev_io); ui_dirty = 1;
            }
            if (U.pressed >= 0) ui_dirty = 1;
            touch = 1;
        } else if (touch) { touch = 0; if (U.pressed >= 0) { U.pressed = -1; ui_dirty = 1; } }

        // One picture per screen refresh; at higher speeds as many game frames as fit, up to the chosen number.
        int want = k & (KEY_R | KEY_ZR) ? GAME_MAXSPEED : U.speed, n = 0;
        // When they do not fit into one refresh, twice as many share two: 30 pictures a second, but near the full speed.
        static double each; int two = want > 1 && !g_skipping && each * (want + 1) > 15.0;   // the loop below keeps one frame of room
        double room = two ? 31.0 : 15.0; if (two) want *= 2;
        if (g_skipping) want = 8;                       // START skips dialogue: run through it
        u64 a = svcGetSystemTick(); double one = 0;
        fm_idle();
        for (;;) {
            u64 b = svcGetSystemTick();
            int last = n + 1 >= want || (n > 0 && (!two || (n & 1)) && ms_since(a) + one * (two ? 2.5 : 2) > room);   // two: an even number
            g_skip_render = !last || skip;
            int was = g_skipping;
            S.pad[0] = skip_pad(pad);
            if (was && !g_skipping) { want = n + 1; last = 1; g_skip_render = skip; }   // the player's turn: show it at once
            md_run_frame(); n++;
            one = ms_since(b);
            if (last) break;
        }
        { int k1 = two && n > 1 ? n / 2 : n; audio_flush(k1); audio_feed(k1); }      // two refreshes need two frames of sound
        mdframes += (u32)n;
        double ms = ms_since(a); each = ms / n; acc += ms; fmacc += fm_ms; if (ms > worst) worst = ms;
#ifdef LOG_SLOW
        if (ms > LOG_SLOW) logmsg("frame %d took %.1f ms", frame, ms);
#endif
        draw_top(!skip);
        skip = !skip && n == 1 && ms > 15.5;            // slow scene: draw every other frame, keep the game's speed
        if (status_timer && !--status_timer) { U.status[0] = 0; ui_dirty = 1; }
        if (frame % 600 == 0) {
            u8 l = 0, c = 0; if (R_SUCCEEDED(PTMU_GetBatteryLevel(&l))) { PTMU_GetBatteryChargeState(&c); if (l * 2 + c != bat) { bat = l * 2 + c; U.battery = l; U.charging = c; ui_dirty = 1; } } else U.battery = -1;
        }
        if ((frame % 4 == 0 || info_soon) && !ui_busy) {
            u64 b = svcGetSystemTick(); if (info_poll() && U.page < info_pages) ui_dirty = 1;
            double m = ms_since(b); info_sum += m; if (m > info_worst) info_worst = m;
        }
        ui_update();
        if (g_bram_dirty && ++waiting > 30) { bram_new = 1; LightEvent_Signal(&ev_io); waiting = 0; }
        if (frame % 600 == 599) {
            u64 t = osGetTime();
            logmsg("frame %d: %.1f fps, game %.1f fps, work %.1f ms average, %.1f worst, fm %.1f ms, cd underruns %d, disc errors %d, late sectors %d", frame + 1, 600000.0 / (double)(t - t0), (double)mdframes * 1000 / (double)(t - t0), acc / 600, worst, fmacc / 600, cd_underruns, g_disc_errors, g_disc_sync);
            logmsg("  bottom screen: %.2f ms a look average, %.1f worst; %.1f worst to draw", info_sum / 150, info_worst, ui_worst); info_sum = info_worst = ui_worst = 0;
            t0 = t; acc = worst = fmacc = 0; mdframes = 0;
        }
        frame++;
        C3D_FrameSync();
    }
    threads_stop(); if (g_bram_dirty) bram_save();
    save_settings();
    logmsg("exit");
    if (have_sound) { if (use_opendsp) opendspExit(); else ndspExit(); }
    if (log_f) fclose(log_f);
    C2D_Fini(); C3D_Fini(); ptmuExit(); gfxExit();
    return 0;
}
