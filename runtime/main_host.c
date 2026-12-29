// PC test runner.
// host CUE FRAMES [-i] [-pad script] [-shot N dir] [-shots f,f,..] [-prof file] [-wav file] [-save FRAME file]
//      [-load file] [-bram file] [-log] [-auto seed] [-hash N] [-cdspeed N] [-poke addr byte] [-range a b]
// pad script lines: "FRAME LENGTH BUTTONS" or "R FROM TO EVERY LENGTH BUTTONS"; buttons U D L R A B C S joined with +
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "md.h"
#include "ui.h"
#include "m68kbus.h"

extern uint32_t *sub_cpu_regs(void);
extern void sub_cpu_set_pc(uint32_t pc);
void audio_kick(void) { audio_worker_run(); }
static uint32_t crc(uint32_t c, const void *pv, size_t n) {
    static uint32_t t[256]; const uint8_t *p = pv;
    if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t x = i; for (int k = 0; k < 8; k++) x = x >> 1 ^ (0xEDB88320u & (0u - (x & 1))); t[i] = x; }
    c = ~c; while (n--) c = c >> 8 ^ t[(c ^ *p++) & 255]; return ~c;
}
static void shot(const char *dir, int fr) {
    char nm[300]; snprintf(nm, sizeof nm, "%s/%06d.ppm", dir, fr);
    FILE *f = fopen(nm, "wb"); if (!f) return;
    static uint8_t b[224 * 320 * 3]; uint8_t *p = b;
    for (int y = 0; y < 224; y++) for (int x = 0; x < 320; x++) { uint16_t c = g_fb[y][x]; *p++ = (uint8_t)(c >> 11 << 3); *p++ = (uint8_t)((c >> 5 & 63) << 2); *p++ = (uint8_t)((c & 31) << 3); }
    fprintf(f, "P6 320 224 255\n"); fwrite(b, 1, sizeof b, f); fclose(f);
}
typedef struct { int from, to, every, len, b; } Pad;
static Pad pads[4096]; static int npads;
static int buttons(const char *s) {
    int b = 0;
    for (; *s; s++) switch (*s) { case 'U': b |= 1; break; case 'D': b |= 2; break; case 'L': b |= 4; break; case 'R': b |= 8; break; case 'B': b |= 16; break; case 'C': b |= 32; break; case 'A': b |= 64; break; case 'S': b |= 128; break; }
    return b;
}
static void load_pads(const char *fn) {
    FILE *f = fopen(fn, "r"); char l[200], bt[64]; if (!f) { perror(fn); exit(1); }
    while (fgets(l, sizeof l, f) && npads < 4096) {
        Pad p = { 0, 0, 1 << 30, 0, 0 };
        if (sscanf(l, "R %d %d %d %d %63s", &p.from, &p.to, &p.every, &p.len, bt) == 5) { p.b = buttons(bt); pads[npads++] = p; }
        else if (sscanf(l, "%d %d %63s", &p.from, &p.len, bt) == 3) { p.to = p.from + p.len; p.b = buttons(bt); pads[npads++] = p; }
    }
    fclose(f);
}
// ---- sound file: FM/PSG, PCM and CD audio mixed at 44100 Hz
static FILE *wf; static long wn;
static int16_t fm[8192][2], pc[8192][2]; static int nfm, npc; static double pfm, ppc;
static uint8_t cdb[2352]; static int cdpos = 2352, cd_lba, cd_seq = -1;
static void sound_frame(void) {
    nfm += audio_take(fm[nfm], 8192 - nfm); npc += pcm_take(pc[npc], 8192 - npc);
    if (!wf) { nfm = npc = 0; return; }
    int n = 736; static int16_t out[736][2];
    for (int i = 0; i < n; i++) {
        int l = 0, r = 0, a = (int)pfm, b = (int)ppc;
        if (a < nfm) { l += fm[a][0]; r += fm[a][1]; pfm += YM_RATE / 44100.0; }
        if (b < npc) { l += pc[b][0]; r += pc[b][1]; ppc += PCM_RATE / 44100.0; }
        if ((int)C.cd.play_seq != cd_seq) { cd_seq = (int)C.cd.play_seq; cd_lba = C.cd.play_lba; cdpos = 2352; }
        if (C.cd.state == CD_PLAY) {
            if (cdpos >= 2352) {
                DiscTrack *T = &g_track[C.cd.track];
                if (C.cd.loop == 1 && cd_lba >= T->start + T->len) cd_lba = T->start;
                disc_read_audio(cd_lba++, 1, cdb); cdpos = 0;
            }
            int16_t s[2]; memcpy(s, cdb + cdpos, 4); cdpos += 4;
            l += s[0] * C.cd.vol / 1024; r += s[1] * C.cd.vol / 1024;
        }
        out[i][0] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l); out[i][1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    int a = (int)pfm; if (a > nfm) a = nfm;
    memmove(fm, fm + a, (size_t)(nfm - a) * 4); nfm -= a; pfm -= a; if (pfm < 0) pfm = 0;
    a = (int)ppc; if (a > npc) a = npc;
    memmove(pc, pc + a, (size_t)(npc - a) * 4); npc -= a; ppc -= a; if (ppc < 0) ppc = 0;
    if (nfm > 6000) nfm = 0; if (npc > 6000) npc = 0;
    fwrite(out, 4, (size_t)n, wf); wn += n;
}
// ---- -prof FILE: how often each address was interpreted, per CPU
static uint32_t *prof[2];
static void hk0(uint32_t pc) { prof[0][pc >> 1]++; }
static void hk1(uint32_t pc) { prof[1][pc >> 1]++; }
static void prof_write(const char *fn, int frames) {
    FILE *f = fopen(fn, "w");
    for (int c = 0; c < 2; c++) {
        double t = 0; for (uint32_t i = 0; i < 0x800000; i++) t += prof[c][i];
        fprintf(f, "# %s CPU: %.0f instructions a frame\n", c ? "sub" : "main", t / frames);
        for (uint32_t i = 0; i < 0x800000; i++) if (prof[c][i]) fprintf(f, "%c %06X %u\n", c ? 's' : 'm', i * 2, prof[c][i]);
    }
    fclose(f);
}
// ---- -serve: commands on standard input, for scripts (tools/play.py)
// r FRAMES BUTTONS | shot FILE | save FILE | load FILE | peek HEX LEN | poke HEX BYTES | ppeek HEX LEN (sub CPU memory) | ui FILE | touch X Y | gate | sregs | sjump PC D0 | wpeek, ppoke, wpoke | bad | pad2 BUTTONS | q
// the last 65536 instructions of both CPUs: "trace 1" starts, "trace FILE" writes them (m/s, address)
static uint32_t tr[65536]; static uint16_t trn;
static void tr0(uint32_t pc) { tr[trn++] = pc & 0xFFFFFF; }
static void tr1(uint32_t pc) { tr[trn++] = pc | 0x80000000u; }
static int state_file(const char *fn, int save) {
    size_t n = md_state_size(); uint8_t *b = malloc(n); int ok = 0;
    FILE *f = fopen(fn, save ? "wb" : "rb");
    if (f && save) { md_state_save(b); ok = fwrite(b, 1, n, f) == n; }
    else if (f) ok = fread(b, 1, n, f) == n && !md_state_load(b, n);
    if (f) fclose(f);
    free(b); return ok;
}
static void ppm(const char *fn, int ui) {
    FILE *f = fopen(fn, "wb"); if (!f) return;
    int h = ui ? 240 : 224; fprintf(f, "P6 320 %d 255\n", h);
    for (int y = 0; y < h; y++) for (int x = 0; x < 320; x++) { uint16_t c = ui ? ui_fb[y][x] : g_fb[y][x]; fputc(c >> 11 << 3, f); fputc((c >> 5 & 63) << 2, f); fputc((c & 31) << 3, f); }
    fclose(f);
}
void info_debug(void) __attribute__((weak));
static void serve(void) {
    static char l[70000], a[300]; int n, x, y; unsigned h, pn;
    while (fgets(l, sizeof l, stdin)) {
        a[0] = 0;
        if (sscanf(l, "r %d %299s", &n, a) >= 1) {
            int b = a[0] == '-' ? 0 : buttons(a);
            for (int i = 0; i < n; i++) { S.pad[0] = skip_pad((uint8_t)b); g_skip_render = i < n - 1; md_run_frame(); audio_flush(1); sound_frame(); info_poll(); }
            printf("%u %06X %06X %06X %d %d\n", S.frame, main_cpu_pc(), sub_cpu_pc(), main_cpu_sp(), info_talk(), g_skipping);
        } else if (sscanf(l, "shot %299s", a) == 1) { ppm(a, 0); puts("ok"); }
        else if (sscanf(l, "ui %299s", a) == 1) { info_poll(); ui_draw(); ppm(a, 1); puts("ok"); }
        else if (sscanf(l, "touch %d %d", &x, &y) == 2) { printf("%d\n", ui_touch(x, y)); U.pressed = -1; }
        else if (sscanf(l, "save %299s", a) == 1) puts(state_file(a, 1) ? "ok" : "failed");
        else if (sscanf(l, "load %299s", a) == 1) puts(state_file(a, 0) ? "ok" : "failed");
        else if (sscanf(l, "peek %x %d", &h, &n) == 2) { for (int i = 0; i < n; i++) printf("%02X", main_peek(h + (unsigned)i)); puts(""); }
        else if (sscanf(l, "ppeek %x %d", &h, &n) == 2) { for (int i = 0; i < n; i++) printf("%02X", C.prg[(h + (unsigned)i) & 0x7FFFF]); puts(""); }
        else if (sscanf(l, "poke %x %n", &h, &n) >= 1) { for (char *p = l + n; p[0] > ' ' && p[1] > ' '; p += 2, h++) { unsigned v; sscanf(p, "%2x", &v); S.ram[h & 0xFFFF] = (uint8_t)v; } puts("ok"); }
        else if (sscanf(l, "wpeek %x %d", &h, &n) == 2) { for (int i = 0; i < n; i++) printf("%02X", C.word[(h + (unsigned)i) & 0x3FFFF]); puts(""); }
        else if (sscanf(l, "vpeek %x %d", &h, &n) == 2) { for (int i = 0; i < n; i++) printf("%02X", V.vram[(h + (unsigned)i) & 0xFFFF]); puts(""); }
        else if (!strncmp(l, "dbg", 3)) { if (info_debug) info_debug(); puts(""); }       // whatever the game's info code wants to tell a test
        else if (!strncmp(l, "cram", 4)) { for (int i = 0; i < 64; i++) printf("%04X", V.cram[i]); puts(""); }
        else if (sscanf(l, "ppoke %x %n", &h, &n) >= 1 || sscanf(l, "wpoke %x %n", &h, &n) >= 1) {
            for (char *p = l + n; p[0] > ' ' && p[1] > ' '; p += 2, h++) { unsigned v; sscanf(p, "%2x", &v); if (l[0] == 'p') C.prg[h & 0x7FFFF] = (uint8_t)v; else C.word[h & 0x3FFFF] = (uint8_t)v; }
            puts("ok"); }
        else if (sscanf(l, "sjump %x %x", &h, &pn) == 2) { sub_cpu_regs()[0] = pn; sub_cpu_set_pc(h); Psub.idle = 0; puts("ok"); }
        else if (!strncmp(l, "sregs", 5)) { for (int i = 0; i < 16; i++) printf("%X ", sub_cpu_regs()[i]); printf("%X\n", sub_cpu_pc()); }
        else if (!strncmp(l, "gate", 4)) { for (int i = 0; i < 0x80; i++) printf("%02X", C.g[i]); printf(" ifl2 %d sres %d sbrq %d dmna %d gfx %d pend %02X\n", C.ifl2, C.sres, C.sbrq, C.dmna, C.gfx_left, C.irq_pend); }
        else if (sscanf(l, "pad2 %299s", a) == 1) { S.pad[1] = (uint8_t)buttons(a); puts("ok"); }      // stays held
        else if (!strncmp(l, "bad", 3)) printf("%d\n", g_vdp_bad);
        else if (!strncmp(l, "trace 1", 7)) { g_main_hook = tr0; g_sub_hook = tr1; puts("ok"); }
        else if (sscanf(l, "trace %299s", a) == 1) { FILE *f = fopen(a, "w"); for (int i = 0; f && i < 65536; i++) { uint32_t t = tr[(uint16_t)(trn + i)]; fprintf(f, "%c %06X\n", t >> 31 ? 's' : 'm', t & 0xFFFFFF); } if (f) fclose(f); puts("ok"); }
        else if (l[0] == 'q') return;
        else puts("?");
        fflush(stdout);
    }
}
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "host CUE FRAMES [options]\n"); return 1; }
    int srv = 0, frames = atoi(argv[2]), every = 0, savef = -1, hash = 0, autos = -1, nsh = 0, sh[256], from = 0;
    const char *dir = ".", *wav = 0, *savefn = 0, *loadfn = 0, *bramfn = 0, *proffn = 0; uint32_t pa[64]; int pv[64], np = 0;
    for (int i = 3; i < argc; i++) {
        #define A(s) !strcmp(argv[i], s)
        if (A("-i")) g_force_interp = 1;
        else if (A("-pad")) load_pads(argv[++i]);
        else if (A("-shot")) { every = atoi(argv[++i]); dir = argv[++i]; }
        else if (A("-shotfrom")) from = atoi(argv[++i]);
        else if (A("-shots")) { char *s = argv[++i]; while (*s) { sh[nsh++] = (int)strtol(s, &s, 10); if (*s) s++; } dir = argv[++i]; }
        else if (A("-wav")) wav = argv[++i];
        else if (A("-save")) { savef = atoi(argv[++i]); savefn = argv[++i]; }
        else if (A("-load")) loadfn = argv[++i];
        else if (A("-bram")) bramfn = argv[++i];
        else if (A("-log")) g_log = 1;
        else if (A("-prof")) { proffn = argv[++i]; prof[0] = calloc(0x800000, 4); prof[1] = calloc(0x800000, 4); g_main_hook = hk0; g_sub_hook = hk1; }
        else if (A("-vcheck")) hash = g_vdp_check = 1 << 30;
        else if (A("-serve")) srv = 1;
        else if (A("-hash")) hash = atoi(argv[++i]);
        else if (A("-auto")) autos = atoi(argv[++i]);
        else if (A("-cdspeed")) g_cd_speed = atoi(argv[++i]);
        else if (A("-poke")) { pa[np] = (uint32_t)strtol(argv[++i], 0, 16); pv[np++] = (int)strtol(argv[++i], 0, 16); }
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 1; }
    }
    int rc = disc_open(argv[1]);
    if (rc) { fprintf(stderr, "disc: error %d\n", rc); return 1; }
    fprintf(stderr, "%d tracks, %d sectors\n", g_ntracks, g_leadout);
    if (bramfn) { FILE *f = fopen(bramfn, "rb"); if (f) { if (fread(&g_bram, 1, sizeof g_bram, f)) {} fclose(f); } }
    md_init(); md_reset();
    if (loadfn) {
        FILE *f = fopen(loadfn, "rb"); size_t n = md_state_size(); uint8_t *b = malloc(n);
        if (!f || fread(b, 1, n, f) != n || md_state_load(b, n)) { fprintf(stderr, "state load failed\n"); return 1; }
        fclose(f); free(b);
    }
    if (wav) { wf = fopen(wav, "wb"); fseek(wf, 44, SEEK_SET); }
    srand((unsigned)autos); int ab = 0, an = 0;
    if (srv) { serve(); frames = 0; }
    clock_t t0 = clock();
    for (int fr = 0; fr < frames; fr++) {
        int b = 0;
        for (int k = 0; k < npads; k++) if (fr >= pads[k].from && fr < pads[k].to && (fr - pads[k].from) % pads[k].every < pads[k].len) b |= pads[k].b;
        if (autos >= 0) {
            if (an-- <= 0) { int r = rand() % 16; ab = r < 8 ? 1 << (r & 3) : r < 12 ? PAD_C : r == 12 ? PAD_A : r == 13 ? PAD_B : 0; an = r < 8 ? 10 + rand() % 60 : 4; if (r >= 8) an = 4; }
            b |= (ab & 0xF0) && an > 2 ? 0 : ab;
        }
        S.pad[0] = skip_pad((uint8_t)b);
        for (int k = 0; k < np; k++) S.ram[pa[k] & 0xFFFF] = (uint8_t)pv[k];
        int want = every && fr >= from && fr % every == 0;
        for (int k = 0; k < nsh; k++) if (sh[k] == fr) want = 1;
        g_skip_render = !want && !hash;
        md_run_frame();
        audio_flush(1);
        sound_frame();
        if (want) shot(dir, fr);
        if (hash && fr % hash == 0) printf("%d %08X\n", fr, crc(crc(crc(crc(0, S.ram, sizeof S.ram), V.vram, sizeof V.vram), C.prg, sizeof C.prg), g_fb, 224 * FB_W * 2));
        if (fr == savef) { size_t n = md_state_size(); uint8_t *s = malloc(n); md_state_save(s); FILE *f = fopen(savefn, "wb"); fwrite(s, 1, n, f); fclose(f); free(s); }
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    fprintf(stderr, "%d frames in %.2f s (%.0f fps) main pc %06X sub pc %06X\n", frames, secs, frames / secs, main_cpu_pc(), sub_cpu_pc());
    if (bramfn && g_bram_dirty) { FILE *f = fopen(bramfn, "wb"); fwrite(&g_bram, 1, sizeof g_bram, f); fclose(f); }
    if (g_vdp_check) fprintf(stderr, "lines that differ: %d\n", g_vdp_bad);
    if (proffn) prof_write(proffn, frames);
    if (wf) {
        uint32_t d = (uint32_t)wn * 4, v; uint8_t h[44] = "RIFF....WAVEfmt "; uint16_t s;
        v = 36 + d; memcpy(h + 4, &v, 4); v = 16; memcpy(h + 16, &v, 4); s = 1; memcpy(h + 20, &s, 2); s = 2; memcpy(h + 22, &s, 2);
        v = 44100; memcpy(h + 24, &v, 4); v = 176400; memcpy(h + 28, &v, 4); s = 4; memcpy(h + 32, &s, 2); s = 16; memcpy(h + 34, &s, 2);
        memcpy(h + 36, "data", 4); memcpy(h + 40, &d, 4); fseek(wf, 0, SEEK_SET); fwrite(h, 1, 44, wf); fclose(wf);
    }
    return 0;
}
