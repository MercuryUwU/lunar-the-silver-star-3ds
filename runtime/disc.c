// Disc image: a .cue sheet with one .bin per track, or one .bin for the whole disc (2352-byte sectors).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "md.h"

DiscTrack g_track[100];
int g_ntracks, g_leadout, g_disc_errors;
static int track_start0[100];      // LBA of the first sector the file holds for this track (index 00)
static FILE *fdata, *faudio;
static int audio_open = -1;
#define AHEAD 64
static uint8_t ahead[AHEAD][2048]; static int ahead_lba[AHEAD]; static volatile int ahead_want = -1; static FILE *fahead;

void disc_close(void) {
    if (fdata) fclose(fdata);
    if (faudio) fclose(faudio);
    fdata = faudio = 0; audio_open = -1;
    if (fahead) fclose(fahead);
    fahead = 0; ahead_want = -1; memset(ahead_lba, 0, sizeof ahead_lba);
    for (int i = 0; i < 100; i++) { free(g_track[i].file); g_track[i].file = 0; }
    g_ntracks = 0;
}
static long file_len(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) return -1;
    fseek(f, 0, SEEK_END); long n = ftell(f); fclose(f); return n;
}
int disc_open(const char *cue) {
    disc_close();
    FILE *f = fopen(cue, "r");
    if (!f) return -1;
    char line[512], dir[512], cur[1024] = "";
    snprintf(dir, sizeof dir, "%s", cue);
    char *sl = strrchr(dir, '/'); if (sl) sl[1] = 0; else dir[0] = 0;
    int base = 0, t = -1, pregap = 0; long flen = 0; int newfile = 0;
    while (fgets(line, sizeof line, f)) {
        char *p = line; while (*p == ' ' || *p == '\t') p++;
        int n, m, s, fr;
        if (!strncasecmp(p, "FILE", 4)) {
            base += (int)(flen / 2352);
            char *a = strchr(p, '"'), *b = a ? strchr(a + 1, '"') : 0;
            if (!b) { fclose(f); return -2; }
            *b = 0;
            snprintf(cur, sizeof cur, "%s%s", dir, a + 1);
            flen = file_len(cur);
            if (flen < 0) { fclose(f); return -3; }
            newfile = 1;
        } else if (sscanf(p, "TRACK %d", &n) == 1) {
            if (n < 1 || n > 99) continue;
            t = n; if (n > g_ntracks) g_ntracks = n;
            g_track[t].audio = strstr(p, "AUDIO") != 0;
            g_track[t].file = strdup(cur);
            track_start0[t] = -1; pregap = 0;
        } else if (sscanf(p, "PREGAP %d:%d:%d", &m, &s, &fr) == 3) { pregap = (m * 60 + s) * 75 + fr; base += pregap; }
        else if (sscanf(p, "INDEX %d %d:%d:%d", &n, &m, &s, &fr) == 4 && t > 0) {
            int lba = base + (m * 60 + s) * 75 + fr;
            if (track_start0[t] < 0) track_start0[t] = lba;
            if (n == 1) { g_track[t].start = lba; g_track[t].offset = (uint32_t)((m * 60 + s) * 75 + fr) * 2352u; }
        }
        (void)newfile;
    }
    base += (int)(flen / 2352);
    fclose(f);
    g_leadout = base;
    for (int i = 1; i <= g_ntracks; i++) g_track[i].len = (i < g_ntracks ? track_start0[i + 1] : base) - g_track[i].start;
    if (!g_ntracks || g_track[1].audio) return -4;
    fdata = fopen(g_track[1].file, "rb");
    if (!fdata) return -5;
    setvbuf(fdata, 0, _IOFBF, 2352 * 16);
    return 0;
}
int disc_track_at(int lba) {
    int t = 1;
    for (int i = 1; i <= g_ntracks; i++) if (lba >= g_track[i].start) t = i;
    return t;
}
// Sectors are read ahead on another thread, if the platform has one: it gives disc_wake and calls disc_ahead_run() there.
// A slot's number is set after its data; the reader is always behind the 32 sectors the thread may be writing.
void (*disc_wake)(void); int g_disc_sync;
void disc_ahead(int lba) { if (disc_wake) { __atomic_store_n(&ahead_want, lba, __ATOMIC_RELEASE); disc_wake(); } }
void disc_ahead_run(void) {
    static uint8_t raw[8][2352]; int w;
again:
    w = __atomic_load_n(&ahead_want, __ATOMIC_ACQUIRE);
    if (w < 0 || !fdata) return;
    if (!fahead) { fahead = fopen(g_track[1].file, "rb"); if (!fahead) return; setvbuf(fahead, 0, _IONBF, 0); }
    for (int l = w; l < w + 32 && l < g_track[1].len; l++) {
        if (ahead_lba[l % AHEAD] == l + 1) continue;
        int n = 1; while (n < 8 && l + n < w + 32 && l + n < g_track[1].len && ahead_lba[(l + n) % AHEAD] != l + n + 1) n++;
        fseek(fahead, (long)l * 2352, SEEK_SET);
        if (fread(raw, 2352, (size_t)n, fahead) != (size_t)n) { fclose(fahead); fahead = 0; return; }      // the game's own read reports the error
        for (int k = 0; k < n; k++) {
            int i = (l + k) % AHEAD;
            __atomic_store_n(&ahead_lba[i], 0, __ATOMIC_RELEASE); __atomic_thread_fence(__ATOMIC_SEQ_CST);
            memcpy(ahead[i], raw[k] + 16, 2048);
            __atomic_store_n(&ahead_lba[i], l + k + 1, __ATOMIC_RELEASE);
        }
        if (w != __atomic_load_n(&ahead_want, __ATOMIC_ACQUIRE)) goto again;
        l += n - 1;
    }
}
int disc_read(int lba, uint8_t *b) {
    static int next = -1;
    if (disc_wake && lba >= 0) {
        int i = lba % AHEAD, hit = __atomic_load_n(&ahead_lba[i], __ATOMIC_ACQUIRE) == lba + 1;
        if (hit) { memcpy(b, ahead[i], 2048); hit = __atomic_load_n(&ahead_lba[i], __ATOMIC_ACQUIRE) == lba + 1; }
        disc_ahead(lba + 1);
        if (hit) return 0;
        g_disc_sync++;
    }
    if (!fdata || lba < 0 || lba >= g_track[1].len) { memset(b, 0, 2048); return -1; }
    long o = (long)lba * 2352;
    uint8_t h[16];
    if (next != lba) fseek(fdata, o, SEEK_SET);
    next = lba + 1;
    int ok = fread(h, 1, 16, fdata) == 16 && fread(b, 1, 2048, fdata) == 2048;
    uint8_t tail[288];
    ok = ok && fread(tail, 1, 288, fdata) == 288;
    if (!ok) { g_disc_errors++; next = -1; clearerr(fdata); }
    return ok ? 0 : -1;
}
int disc_read_audio(int lba, int n, uint8_t *b) {
    while (n > 0) {
        int t = disc_track_at(lba), k = 1;
        DiscTrack *T = &g_track[t];
        if (lba < 0 || lba >= g_leadout || !T->audio || lba >= T->start + T->len) memset(b, 0, 2352);
        else {
            if (audio_open != t) {
                if (faudio) fclose(faudio);
                faudio = fopen(T->file, "rb"); audio_open = t;
                if (faudio) setvbuf(faudio, 0, _IONBF, 0);
            }
            k = T->start + T->len - lba; if (k > n) k = n;
            size_t got = 0;
            if (faudio) { fseek(faudio, (long)(T->offset + (uint32_t)(lba - T->start) * 2352u), SEEK_SET); got = fread(b, 1, (size_t)k * 2352, faudio); }
            if (got < (size_t)k * 2352) { memset(b + got, 0, (size_t)k * 2352 - got); g_disc_errors++; audio_open = -1; if (faudio) fclose(faudio); faudio = 0; }
        }
        lba += k; n -= k; b += k * 2352;
    }
    return 0;
}
