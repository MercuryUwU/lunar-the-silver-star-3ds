// The parts of the Sega CD BIOS that games use, written in C from its public documentation: disc commands, sector
// transfer, fader, backup RAM, start-up. In the machine it is a few bytes of 68000 code full of $Axxx opcodes,
// which the CPU core hands to main_hle() and sub_hle(). No Sega code is needed or included.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "md.h"

extern uint8_t g_bios_rom[0x20000];
extern uint32_t *main_cpu_regs(void), *sub_cpu_regs(void);
extern void sub_cpu_carry(int c), main_cpu_carry(int c);
extern unsigned sub_slow_r8(unsigned a);
extern void sub_slow_w16(unsigned a, unsigned v);
Bram g_bram;
int g_bram_dirty, g_cd_speed = 1, g_log;
#define LOG(...) do { if (g_log) fprintf(stderr, __VA_ARGS__); } while (0)

#define CDS C.cd
static uint8_t *mem(uint32_t a) {              // sub CPU address -> memory (the BIOS only gets pointers to plain memory)
    extern uint8_t *sub_mem_ptr(uint32_t a);
    return sub_mem_ptr(a & 0xFFFFFF);
}
static unsigned bcd(unsigned v) { return v / 10 % 10 << 4 | v % 10; }
static uint32_t msf(int lba) { lba += 150; if (lba < 0) lba = 0; return bcd((unsigned)lba / 4500) << 24 | bcd((unsigned)lba / 75 % 60) << 16 | bcd((unsigned)lba % 75) << 8; }
static int unbcd(unsigned v) { return (int)((v >> 4 & 15) * 10 + (v & 15)); }
static int msf_lba(uint32_t t) { return (unbcd(t >> 24) * 60 + unbcd(t >> 16 & 255)) * 75 + unbcd(t >> 8 & 255) - 150; }

// ------------------------------------------------------------------ drive
void cd_reset(void) {
    memset(&CDS, 0, sizeof CDS);
    CDS.cur = -1; CDS.vol = CDS.vol_target = CDS.master = 0x400;
    CDS.play_seq++;
}
static void seek_to(int lba, int then) {
    int d = lba - CDS.lba; if (d < 0) d = -d;
    CDS.lba = lba;
    CDS.seek_wait = 6 + d * 40 / 270000;       // about a tenth of a second; the real drive needs up to 1.5 s
    CDS.next_state = then;
    CDS.state = then == CD_READ || then == CD_PAUSE_ROM ? CD_SEEK_ROM : CD_SEEK_MSC;
    CDS.qn = 0;
}
static void play(int lba, int track, int loop) {
    CDS.track = track; CDS.loop = loop; CDS.start = lba;
    seek_to(lba, CD_PLAY);
}
void cd_tick(void) {
    g_gate_ver++;                               // wakes a CPU that waits for the drive
    switch (CDS.state) {
    case CD_SEEK_ROM: case CD_SEEK_MSC:
        if (--CDS.seek_wait <= 0) {
            CDS.state = CDS.next_state;
            if (CDS.state == CD_PLAY) { CDS.play_lba = CDS.lba; CDS.play_seq++; }
        }
        break;
    case CD_READ:
        if (!CDS.cdc_on) break;
        for (int k = 0; k < g_cd_speed && CDS.qn < CDQ; k++) {
            if (CDS.end && CDS.lba >= CDS.end) { CDS.state = CD_PAUSE_ROM; break; }
            CDS.q[CDS.qn++] = CDS.lba++;
            g_gate_ver++;
        }
        sub_irq_raise(5);
        break;
    case CD_PLAY: {
        CDS.lba++;
        DiscTrack *T = &g_track[CDS.track];
        if (CDS.lba >= T->start + T->len) {
            if (CDS.loop == 1) CDS.lba = T->start;                       // the platform's stream repeats by itself
            else if (CDS.loop == 2 || CDS.track >= g_ntracks) CDS.state = CD_PAUSE_MSC;
            else { CDS.track++; CDS.lba = g_track[CDS.track].start; }
        }
        break; }
    }
}
void cd_frame(void) {
    if (CDS.vol != CDS.vol_target) {
        int d = CDS.vol_target - CDS.vol;
        if (d > CDS.vol_step) d = CDS.vol_step;
        if (d < -CDS.vol_step) d = -CDS.vol_step;
        CDS.vol += d;
        g_gate_ver++;
    }
}
int cd_dma_ready(void) { return CDS.cur >= 0 ? (CDS.pos < 2052 ? 0x40 : 0x80) : 0; }
unsigned cd_host_read(void) {
    if (CDS.cur < 0 || CDS.pos >= 2052) return 0;
    unsigned v = rd16(CDS.buf + CDS.pos); CDS.pos += 2;
    return v;
}
static int cdc_read(void) {                    // takes the oldest sector out of the buffer; 0 = none
    if (!CDS.qn) return 0;
    CDS.cur = CDS.q[0];
    wr32(CDS.buf, msf(CDS.cur) | 1);
    if (disc_read(CDS.cur, CDS.buf + 4)) LOG("disc read error at %d\n", CDS.cur);
    CDS.pos = 0;
    unsigned dst = C.g[4] & 7, a = rd16(C.g + 0x0A) << 3;
    if (dst == 5) { for (int i = 0; i < 2048; i++) C.prg[(a + i) & 0x7FFFF] = CDS.buf[4 + i]; }
    else if (dst == 7) {
        if (C.g[3] & 4) for (int i = 0; i < 2048; i++) C.bank[~C.g[3] & 1][(a + i) & 0x1FFFF] = CDS.buf[4 + i];
        else for (int i = 0; i < 2048; i++) C.word[(a + i) & 0x3FFFF] = CDS.buf[4 + i];
    } else if (dst == 4) { for (int i = 0; i < 2048; i++) pcm_write(0x1000 + ((((a & 0x1FFF) >> 1) + i) & 0xFFF), CDS.buf[4 + i]); }
    if (dst >= 4) { wr16(C.g + 0x0A, (rd16(C.g + 0x0A) + 256) & 0xFFFF); CDS.pos = 2052; }
    return 1;
}
static void write_status(void) {
    uint8_t *p = C.prg + 0x5E80;
    static const uint16_t st[] = { 0x0000, 0x0100, 0x0100, 0x0500, 0x0500, 0x0200, 0x0200 };
    static const uint8_t cdd[] = { 0x00, 0x01, 0x01, 0x04, 0x04, 0x02, 0x02 };
    int t = CDS.state == CD_PLAY || CDS.state == CD_PAUSE_MSC || CDS.state == CD_SEEK_MSC ? CDS.track : disc_track_at(CDS.lba);
    uint32_t abs = msf(CDS.lba), rel = msf(CDS.lba - g_track[t].start - 150), lo = msf(g_leadout);
    wr16(p, st[CDS.state]); wr16(p + 2, 0);
    p[4] = cdd[CDS.state]; p[5] = 0; p[6] = g_track[t].audio ? 0 : 4; p[7] = (uint8_t)t;
    wr32(p + 8, abs); wr32(p + 12, rel);
    p[16] = 1; p[17] = (uint8_t)bcd((unsigned)g_ntracks); p[18] = 0; p[19] = 0; wr32(p + 20, lo);
    wr16(p + 24, (unsigned)CDS.master); wr16(p + 26, (unsigned)CDS.vol);
    wr32(p + 28, CDS.cur >= 0 ? msf(CDS.cur) | 1 : 0);
}

static void cdbios(uint32_t *r) {
    unsigned f = r[0] & 0xFFFF;
    uint8_t *a0 = mem(r[8]), *a1 = mem(r[9]);
    int cc = 0;
    if (f != 0x8A && f != 0x80 && f != 0x81 && f != 0x8B && f != 0x8C && f != 0x8D)
        LOG("[%u] CDBIOS %02X d1=%08X a0=%06X (%08X %08X) pc=%06X\n", S.frame, f, r[1], r[8], rd32(a0), rd32(a0 + 4), rd32(mem(r[15])));
    switch (f) {
    case 0x02: CDS.state = CD_STOP; CDS.qn = 0; CDS.cdc_on = 0; break;
    case 0x03: if (CDS.state == CD_PLAY) CDS.state = CD_PAUSE_MSC; else if (CDS.state == CD_SEEK_MSC) CDS.next_state = CD_PAUSE_MSC; break;
    case 0x04: if (CDS.state == CD_PAUSE_MSC) { CDS.state = CD_PLAY; CDS.play_lba = CDS.lba; CDS.play_seq++; } else if (CDS.state == CD_SEEK_MSC) CDS.next_state = CD_PLAY; break;
    case 0x05: case 0x06: case 0x07: break;                                  // scanning
    case 0x08: if (CDS.state == CD_READ) CDS.state = CD_PAUSE_ROM; else if (CDS.state == CD_SEEK_ROM) CDS.next_state = CD_PAUSE_ROM; break;
    case 0x09: if (CDS.state == CD_PAUSE_ROM) CDS.state = CD_READ; else if (CDS.state == CD_SEEK_ROM) CDS.next_state = CD_READ; break;
    case 0x0A: CDS.state = CD_STOP; CDS.lba = 0; CDS.qn = 0; break;
    case 0x10:                                                               // reads the table of contents, then pauses or plays
        CDS.state = CD_PAUSE_ROM; CDS.lba = 0; CDS.qn = 0;
        if (a0[0] & 0x80 && g_ntracks > 1) play(g_track[2].start, 2, 0);
        break;
    case 0x11: case 0x12: case 0x13: case 0x15: case 0x19: {
        int t = (int)rd16(a0);
        if (t < 1 || t > g_ntracks) break;
        play(g_track[t].start, t, f == 0x13 ? 1 : f == 0x12 || f == 0x19 ? 2 : 0);
        if (f == 0x15 || f == 0x19) CDS.next_state = CD_PAUSE_MSC;
        break; }
    case 0x14: case 0x16: {
        int l = msf_lba(rd32(a0));
        play(l, disc_track_at(l), 0);
        if (f == 0x16) CDS.next_state = CD_PAUSE_MSC;
        break; }
    case 0x17: case 0x18: case 0x20: case 0x21: {
        int l = (int)rd32(a0);
        CDS.end = f == 0x20 ? l + (int)rd32(a0 + 4) : f == 0x21 ? (int)rd32(a0 + 4) + 1 : 0;
        CDS.cdc_on = f != 0x18;
        CDS.cur = -1;
        seek_to(l, f == 0x18 ? CD_PAUSE_ROM : CD_READ);
        disc_ahead(l);                                                       // the seek leaves time to read ahead
        break; }
    case 0x80: cc = CDS.state == CD_SEEK_ROM || CDS.state == CD_SEEK_MSC; break;
    case 0x81: write_status(); r[8] = 0x5E80; break;
    case 0x82: break;
    case 0x83: {
        unsigned t = r[1] & 0xFF; t = (unsigned)unbcd(t) <= (unsigned)g_ntracks && (t >> 4) ? (unsigned)unbcd(t) : t;
        if (t < 1 || t > (unsigned)g_ntracks) { r[0] = 0; cc = 1; break; }
        r[0] = msf(g_track[t].start) | bcd(t); r[1] = (r[1] & ~0xFFu) | (g_track[t].audio ? 0 : 0xFF);
        break; }
    case 0x84: break;
    case 0x85: if (r[1] & 0x8000) CDS.master = (int)(r[1] & 0x7FFF); else { CDS.vol = CDS.vol_target = (int)(r[1] & 0x7FFF); } break;
    case 0x86: CDS.vol_target = (int)(r[1] >> 16 & 0x7FFF); CDS.vol_step = (int)(r[1] & 0xFFFF); if (!CDS.vol_step) CDS.vol_step = 1; break;
    case 0x87: case 0x88: CDS.cdc_on = 1; break;
    case 0x89: CDS.cdc_on = 0; CDS.qn = 0; break;
    case 0x8A: cc = CDS.qn == 0; break;
    case 0x8B: if (cdc_read()) r[0] = rd32(CDS.buf); else cc = 1; break;
    case 0x8C:
        if (CDS.cur < 0) { cc = 1; break; }
        memcpy(a1, CDS.buf, 4); memcpy(a0, CDS.buf + 4, 2048);
        CDS.pos = 2052; r[8] += 2048; r[9] += 4;
        break;
    case 0x8D:
        if (CDS.qn) { CDS.qn--; memmove(CDS.q, CDS.q + 1, (size_t)CDS.qn * 4); }
        CDS.cur = -1;
        break;
    case 0x8E: case 0x8F: case 0x90: case 0x91: break;
    case 0x92: case 0x93: case 0x94: cc = 1; break;
    case 0x95: case 0x96: break;
    default: LOG("  unknown CDBIOS call %02X\n", f);
    }
    if (f == 0x80 || f == 0x81 || f == 0x8A) {   // asked again and again: waits for the drive
        Psub.clk = sub_cpu_clk();
        poll_check(&Psub, rd32(mem(r[15])), 0x100 + f, (uint32_t)cc, Psub.clk, sub_cpu_break);
    } else g_gate_ver++;
    sub_cpu_carry(cc);
}

// ------------------------------------------------------------------ backup RAM: 125 blocks of 64 bytes
static BramFile *bram_find(const uint8_t *n) {
    for (int i = 0; i < g_bram.n; i++) if (!memcmp(g_bram.f[i].name, n, 11)) return &g_bram.f[i];
    return 0;
}
static int bram_used(void) { int u = 0; for (int i = 0; i < g_bram.n; i++) u += g_bram.f[i].blocks; return u; }
#define BRAM_BLOCKS 125
static void bram_check(void) { if (g_bram.magic != 0x4D415242) { memset(&g_bram, 0, sizeof g_bram); g_bram.magic = 0x4D415242; } }
static void bram_del(BramFile *f) {
    int s = f->start * 64, n = f->blocks * 64, i = (int)(f - g_bram.f);
    memmove(g_bram.data + s, g_bram.data + s + n, (size_t)(BRAM_SIZE - s - n));
    for (int k = 0; k < g_bram.n; k++) if (g_bram.f[k].start > f->start) g_bram.f[k].start = (uint16_t)(g_bram.f[k].start - n / 64);
    memmove(f, f + 1, (size_t)(g_bram.n - i - 1) * sizeof *f);
    g_bram.n--;
}
static void buram(uint32_t *r) {
    unsigned f = r[0] & 0xFFFF; int cc = 0;
    uint8_t *a0 = mem(r[8]), *a1 = mem(r[9]);
    char nm[12]; memcpy(nm, a0, 11); nm[11] = 0;
    LOG("[%u] BURAM %X d1=%08X a0=%06X \"%.11s\" a1=%06X\n", S.frame, f, r[1], r[8], f >= 2 ? nm : "", r[9]);
    bram_check();
    BramFile *b;
    switch (f) {
    case 0: r[0] = 2; r[1] = 0; break;                                       // 8 KB, formatted
    case 1: r[0] = (uint32_t)(BRAM_BLOCKS - bram_used()); r[1] = (uint32_t)g_bram.n; break;
    case 2: case 3:
        b = bram_find(a0);
        if (!b) { cc = 1; r[0] = 0; break; }
        if (f == 3) memcpy(a1, g_bram.data + b->start * 64, (size_t)b->blocks * 64);
        r[0] = (uint32_t)b->blocks * (b->mode ? 2 : 1); r[1] = b->mode ? 0xFF : 0;
        break;
    case 4: {
        int mode = a0[11], blocks = (int)rd16(a0 + 12);
        if (mode) blocks = (blocks + 1) / 2;
        b = bram_find(a0);
        if (bram_used() - (b ? b->blocks : 0) + blocks > BRAM_BLOCKS || (!b && g_bram.n >= 60)) { cc = 1; break; }
        if (b) bram_del(b);
        int start = bram_used();
        b = &g_bram.f[g_bram.n++];
        memcpy(b->name, a0, 11); b->mode = (uint8_t)mode; b->blocks = (uint16_t)blocks; b->start = (uint16_t)start;
        memcpy(g_bram.data + start * 64, a1, (size_t)blocks * 64);
        g_bram_dirty = 1;
        break; }
    case 5: b = bram_find(a0); if (b) { bram_del(b); g_bram_dirty = 1; } else cc = 1; break;
    case 6: g_bram.magic = 0; bram_check(); g_bram_dirty = 1; break;
    case 7: {
        int skip = (int)(r[1] >> 16), max = (int)(r[1] & 0xFFFF), n = 0;
        int plen = 0; while (plen < 11 && a0[plen] && a0[plen] != '*') plen++;
        for (int i = 0; i < g_bram.n; i++) {
            if (memcmp(g_bram.f[i].name, a0, (size_t)plen)) continue;
            if (skip-- > 0) continue;
            if ((n + 1) * 16 > max) { cc = 1; break; }
            memcpy(a1 + n * 16, g_bram.f[i].name, 11); a1[n * 16 + 11] = 0;
            wr16(a1 + n * 16 + 12, g_bram.f[i].start); wr16(a1 + n * 16 + 14, g_bram.f[i].blocks);
            n++;
        }
        a1[n * 16] = 0;
        break; }
    case 8:
        b = bram_find(a0);
        if (!b) { cc = 1; r[0] = 0; }
        else if (memcmp(a1, g_bram.data + b->start * 64, (size_t)b->blocks * 64)) { cc = 1; r[0] = 0xFF; }
        break;
    default: cc = 1;
    }
    sub_cpu_carry(cc);
}

int sub_hle(unsigned op) {
    uint32_t *r = sub_cpu_regs();
    switch (op) {
    case 0xA000: cdbios(r); return 1;
    case 0xA001: buram(r); return 1;
    case 0xA0FF: LOG("[%u] sub CPU exception, pc %06X stack %08X %08X %08X\n", S.frame, sub_cpu_pc(), rd32(mem(r[15])), rd32(mem(r[15] + 4)), rd32(mem(r[15] + 8))); return 1;
    }
    return 0;
}
// Calls into the main CPU's boot ROM library. Games made outside Japan use almost none of them.
int main_hle(unsigned op) {
    uint32_t *r = main_cpu_regs();
    if (op == 0xA0FF) { LOG("[%u] main CPU exception, sp %06X:", S.frame, r[15]); for (int i = 0; i < 12; i++) LOG(" %04X", rd16(S.ram + ((r[15] + (unsigned)i * 2) & 0xFFFE))); LOG("\n"); if (getenv("DUMPW")) { FILE *f = fopen(getenv("DUMPW"), "wb"); fwrite(C.word, 1, sizeof C.word, f); fwrite(S.ram, 1, 65536, f); fwrite(C.prg, 1, 524288, f); fclose(f); } return 1; }
    if ((op & 0xFF00) != 0xA100) return 0;
    unsigned f = op & 0xFF;
    LOG("[%u] boot ROM call $%03X d0=%08X d1=%08X a0=%08X a1=%08X\n", S.frame, 0x280 + f * 4, r[0], r[1], r[8], r[9]);
    if (0x280 + f * 4 == 0x368) wr32(S.ram + 0xFD08, r[9]);                  // the game's vertical interrupt routine
    if (0x280 + f * 4 == 0x360) { C.ifl2 = 1; sub_irq_raise(2); }
    if (0x280 + f * 4 == 0x368) { wr16(S.ram + 0xFD06, 0x4EF9); wr32(S.ram + 0xFD08, r[9]); }      // the game's vertical interrupt routine
    return 1;
}

// ------------------------------------------------------------------ start-up
static void put(uint8_t *p, const uint16_t *w, int n) { for (int i = 0; i < n; i++) wr16(p + i * 2, w[i]); }
static void jmp(uint8_t *p, uint32_t to) { wr16(p, 0x4EF9); wr32(p + 2, to); }
void bios_boot(void) {
    static uint8_t ipsp[0x8000];
    for (int i = 0; i < 16; i++) disc_read(i, ipsp + i * 2048);
    // main CPU: exception table in the ROM -> jump table at $FFFD00 -> game
    uint8_t *R = g_bios_rom;
    memset(R, 0, 0x20000);
    wr32(R, 0xFFFD00); wr32(R + 4, 0x210);
    static const uint16_t err[] = { 0xA0FF, 0x60FE }, rte[] = { 0x4E73 };
    put(R + 0x200, err, 2); put(R + 0x208, rte, 1);
    for (int v = 2; v < 64; v++) wr32(R + v * 4, 0x200);
    static const struct { uint16_t vec, slot; } t[] = { {30, 0xFD06}, {26, 0xFD12}, {3, 0xFD7E}, {4, 0xFD84}, {5, 0xFD8A}, {6, 0xFD90}, {7, 0xFD96}, {8, 0xFD9C}, {9, 0xFDA2} };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) wr32(R + t[i].vec * 4, 0xFF0000u | t[i].slot);
    for (int i = 0; i < 16; i++) wr32(R + 0x80 + i * 4, 0xFFFD18u + (unsigned)i * 6);
    for (int a = 0xFD00; a < 0xFDA8; a += 6) jmp(S.ram + a, a == 0xFD06 || a == 0xFD0C || a == 0xFD12 ? 0x208 : 0x200);
    // $FFFDAE: backup RAM cartridge calls. None is fitted: size 0, carry set.
    static const uint16_t nocart[] = { 0x7000, 0x7200, 0x003C, 0x0001, 0x4E75 };
    put(R + 0x220, nocart, 5); jmp(S.ram + 0xFDAE, 0x220); jmp(S.ram + 0xFDA8, 0x226);
    wr32(R + 0x70, 0xFFFFFD0C); C.hint_vec = 0xFD0C;
    static const uint16_t start[] = { 0x46FC, 0x2700, 0x4EF9, 0x00FF, 0x0000 };
    put(R + 0x210, start, 5);
    for (int i = 0; i < 0x60; i++) { wr16(R + 0x280 + i * 4, 0xA100u | (unsigned)i); wr16(R + 0x282 + i * 4, 0x4E75); }
    // The main CPU's program starts at 0x200 of the disc (security block first), also when the header names 0x800 as its start.
    uint32_t spo = rd32(ipsp + 0x40), spn = rd32(ipsp + 0x44);
    if (spo > 0x7000 || spo < 0x800) spo = 0x1000;
    memcpy(S.ram, ipsp + 0x200, spo - 0x200);
    // video as the boot ROM leaves it
    static const uint8_t vr[] = { 0x04, 0x24, 0x30, 0x28, 0x07, 0x5C, 0, 0, 0, 0, 0, 0, 0x81, 0x2F, 0, 2, 1, 0, 0 };
    memcpy(V.reg, vr, sizeof vr);
    // sub CPU
    uint8_t *P = C.prg;
    if (spn > 0x8000 - spo) spn = 0x8000 - spo;
    memcpy(P + 0x6000, ipsp + spo, spn);
    static const uint16_t code[] = {
        /* 400 start */   0x4FF8, 0x5E80, 0x4EB8, 0x5F28, 0x46FC, 0x2000, 0x4EB8, 0x5F2E, 0x60FA, 0x4E71,
        /* 414 level 2 */ 0x48E7, 0xFFFE, 0x4EB8, 0x5F34, 0x50F8, 0x5EA4, 0x4CDF, 0x7FFF, 0x4E73, 0x4E71,
        /* 428 wait */    0x4238, 0x5EA4, 0x4A38, 0x5EA4, 0x67FA, 0x4E75,
        /* 434 rte */     0x4E73, 0x4E71,
        /* 438 error */   0xA0FF, 0x60FE,
        /* 43C rts */     0x4E75, 0x4E71 };
    put(P + 0x400, code, sizeof code / 2);
    wr32(P, 0x5E80); wr32(P + 4, 0x400);
    for (int v = 2; v < 64; v++) wr32(P + v * 4, 0x438);
    static const uint16_t sl[] = { 0x5F40, 0x5F46, 0x5F4C, 0x5F52, 0x5F58, 0x5F5E, 0x5F64, 0x5F6A, 0x5F70 };  // address error ... line F
    for (int i = 0; i < 9; i++) wr32(P + (3 + i) * 4, sl[i]);
    for (int i = 1; i < 8; i++) wr32(P + (24 + i) * 4, 0x5F70u + (unsigned)i * 6);
    for (int i = 0; i < 16; i++) wr32(P + 0x80 + i * 4, 0x5FA0u + (unsigned)i * 6);
    for (int a = 0x5F0A; a < 0x6000; a += 6) jmp(P + a, a < 0x5F40 ? 0x43C : a >= 0x5F76 && a < 0x5FA0 ? 0x434 : 0x438);
    jmp(P + 0x5F10, 0x428); jmp(P + 0x5F7C, 0x414);
    static const uint16_t cb[] = { 0xA000, 0x4E75 }, bu[] = { 0xA001, 0x4E75 };
    put(P + 0x5F22, cb, 2); put(P + 0x5F16, bu, 2);
    // the disc's own module: a header with the offsets of its four routines
    uint32_t tab = 0x6000 + rd32(P + 0x6018);
    for (int i = 0; i < 4; i++) {
        unsigned o = rd16(P + ((tab + (unsigned)i * 2) & 0x7FFFF));
        if (!o) break;
        jmp(P + 0x5F28 + i * 6, tab + o);
    }
    C.g[0x33] = 0x34;
    C.g[2] = 0x2A;                                            // the first 0x5400 bytes are write protected; Dungeon Explorer clears address 0
    C.sres = 1; C.sbrq = 0;
    scd_map_prg();
    sub_cpu_reset();
    S.zram[0] = 0xF3; S.zram[1] = 0x18; S.zram[2] = 0xFE;     // the Z80 is running, in an endless loop
    S.z80_reset = 0;
    CDS.state = CD_STOP;
    bram_check();
}
