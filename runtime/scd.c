// Sega CD hardware: gate array, sub CPU bus, word RAM, rotation chip, PCM chip.
#include <string.h>
#include "md.h"
#include "m68kbus.h"

ScdState C;
BusMap submap;
static uint8_t bram_raw[0x2000];

// ------------------------------------------------------------------ memory maps
void scd_map_prg(void) {
    unsigned wp = C.g[2] * 0x200u, bank = (C.g[3] >> 6) * 0x20000u;
    for (unsigned i = 0; i < 0x80; i++) {
        submap.r[i] = C.prg;
        submap.w[i] = i * 0x1000 >= wp ? C.prg : 0;
    }
    int open = C.sbrq || !C.sres;                                  // the main CPU sees it only while the sub CPU is stopped
    for (unsigned i = 0; i < 0x20; i++) mainmap.r[0x20 + i] = mainmap.w[0x20 + i] = open ? C.prg + bank - 0x20000 : 0;
}
void scd_map_word(void) {
    int m1 = C.g[3] & 4, ret = C.g[3] & 1;
    for (unsigned i = 0; i < 0x40; i++) {
        uint8_t *m, *s;
        if (m1) { m = i < 0x20 ? C.bank[ret ? 1 : 0] - 0x200000 : 0; s = 0; }
        else    { m = ret ? C.word - 0x200000 : 0; s = C.word - 0x80000; }
        mainmap.r[0x200 + i] = mainmap.w[0x200 + i] = m;
        submap.r[0x80 + i] = submap.w[0x80 + i] = s;
    }
    for (unsigned i = 0; i < 0x20; i++) submap.r[0xC0 + i] = submap.w[0xC0 + i] = m1 ? C.bank[ret ? 0 : 1] - 0xC0000 : 0;
}
static void word_split(void) {
    for (unsigned i = 0; i < 0x10000; i++) {
        ((uint16_t *)C.bank[0])[i] = ((uint16_t *)C.word)[i * 2];
        ((uint16_t *)C.bank[1])[i] = ((uint16_t *)C.word)[i * 2 + 1];
    }
}
static void word_join(void) {
    for (unsigned i = 0; i < 0x10000; i++) {
        ((uint16_t *)C.word)[i * 2] = ((uint16_t *)C.bank[0])[i];
        ((uint16_t *)C.word)[i * 2 + 1] = ((uint16_t *)C.bank[1])[i];
    }
}

// 1M mode, main CPU $220000-$23FFFF: the bank seen as a picture, 64 cells wide, rearranged into cells
static unsigned cell_off(unsigned a) {
    unsigned x = a & 0x1FFFF, base, rows;
    if (x < 0x10000) { base = 0; rows = 32; }
    else if (x < 0x18000) { base = 0x10000; rows = 16; }
    else if (x < 0x1C000) { base = 0x18000; rows = 8; }
    else { base = x & 0x1E000; rows = 4; }
    unsigned o = x - base, line = (o >> 2) % (rows * 8), col = (o >> 2) / (rows * 8);
    return base + line * 256 + col * 4 + (o & 2);
}
// 1M mode, sub CPU $080000-$0BFFFF: one pixel per byte
static unsigned prio_mix(unsigned old, unsigned v) {
    switch ((C.g[3] >> 3) & 3) {
    case 0: return v;
    case 1: return ((old & 0x0F) ? (old & 0x0F) : (v & 0x0F)) | ((old & 0xF0) ? (old & 0xF0) : (v & 0xF0));
    case 2: return ((v & 0x0F) ? (v & 0x0F) : (old & 0x0F)) | ((v & 0xF0) ? (v & 0xF0) : (old & 0xF0));
    default: return old;
    }
}
unsigned word_cell_r16(int main_side, unsigned a) { (void)main_side; return rd16(C.bank[C.g[3] & 1] + cell_off(a)); }
void word_cell_w16(int main_side, unsigned a, unsigned v) { (void)main_side; wr16(C.bank[C.g[3] & 1] + cell_off(a), v); }

// ------------------------------------------------------------------ interrupts of the sub CPU
void sub_irq_update(void) {
    int p = C.irq_pend & C.g[0x33] & 0x7E, l = 0;
    if (p) l = 31 - __builtin_clz((unsigned)p);
    sub_cpu_irq(l);
}
void sub_irq_raise(int level) {
    if (level != 2 && !(C.g[0x33] >> level & 1)) return;
    C.irq_pend |= (uint8_t)(1 << level);
    sub_irq_update();
}
int sub_int_ack(int level) {
    C.irq_pend &= (uint8_t)~(1 << level);
    if (level == 2) C.ifl2 = 0;
    sub_irq_update();
    return -1;
}

// ------------------------------------------------------------------ gate array, main CPU side
unsigned gate_main_r8(unsigned r) {
    unsigned v;
    switch (r) {
    case 0x00: return (C.g[0x33] & 4) << 5 | C.ifl2;
    case 0x01: return (unsigned)(C.sbrq << 1 | C.sres);
    case 0x02: return C.g[2];
    case 0x03: v = C.g[3] & 0xC7; break;
    case 0x04: return cd_dma_ready() | (C.g[4] & 7);
    case 0x05: return 0;
    case 0x06: return C.hint_vec >> 8;
    case 0x07: return C.hint_vec & 0xFF;
    case 0x0C: return ((main_cpu_clk() * 1u - C.stopwatch) / 236) >> 8 & 0x0F;
    case 0x0D: return ((main_cpu_clk() * 1u - C.stopwatch) / 236) & 0xFF;
    default:
        if (r >= 0x30) return 0xFF;
        v = C.g[r];
        if (r < 0x0F || (r >= 0x10 && r < 0x20)) return v;
    }
    poll_check(&Pmain, main_cpu_pc(), r, v, main_cpu_clk(), main_cpu_break);
    return v;
}
void gate_main_w8(unsigned r, unsigned v) {
    switch (r) {
    case 0x00:
        if (v & 1 && C.g[0x33] & 4) { C.ifl2 = 1; g_gate_ver++; sub_irq_raise(2); main_cpu_break(); }
        return;
    case 0x01: {
        int res = v & 1, brq = (v >> 1) & 1;
        if (res && !C.sres) sub_cpu_reset();
        C.sres = (uint8_t)res; C.sbrq = (uint8_t)(res ? brq : 1);
        scd_map_prg(); g_gate_ver++;
        return; }
    case 0x02: C.g[2] = (uint8_t)v; scd_map_prg(); return;
    case 0x03: {
        unsigned old = C.g[3];
        g_gate_ver++; cpus_talk(); main_cpu_break();
        C.g[3] = (uint8_t)((old & 0x3F) | (v & 0xC0));
        if (old & 4) {
            if (v & 2) C.dmna = 1;
            else C.g[3] |= 2;                          // 1M mode: ask for the banks to be swapped
        } else if (v & 2) {
            C.dmna = 1;
            C.g[3] = (uint8_t)((C.g[3] & ~1) | 2);     // 2M mode: word RAM goes to the sub CPU
            scd_map_word();
        }
        if ((old ^ v) & 0xC0) scd_map_prg();
        return; }
    case 0x06: C.hint_vec = (uint16_t)((C.hint_vec & 0xFF) | v << 8); extern uint8_t g_bios_rom[]; g_bios_rom[0x72] = (uint8_t)v; return;
    case 0x07: C.hint_vec = (uint16_t)((C.hint_vec & 0xFF00) | v); g_bios_rom[0x73] = (uint8_t)v; return;
    case 0x0E: case 0x0F: if (C.g[0x0E] != v) { C.g[0x0E] = (uint8_t)v; g_gate_ver++; cpus_talk(); main_cpu_break(); } return;
    default:
        if (r >= 0x10 && r < 0x20 && C.g[r] != v) { C.g[r] = (uint8_t)v; g_gate_ver++; cpus_talk(); main_cpu_break(); }
        return;
    }
}

// ------------------------------------------------------------------ gate array, sub CPU side
static void sub_mode_w(unsigned v) {
    unsigned old = C.g[3];
    g_gate_ver++; cpus_talk(); sub_cpu_break();
    if (v & 4) {
        if (!(old & 4)) word_split();
        if (v & 1) C.dmna = 0;
        if ((v ^ old) & 5) C.g[3] = (uint8_t)((old & 0xE0) | (v & 0x1D));     // swap done: DMNA clears
        else C.g[3] = (uint8_t)((old & ~0x1C) | (v & 0x1C));
    } else {
        if (old & 4) {
            word_join();
            v |= !C.dmna;
            C.g[3] = (uint8_t)((old & 0xE0) | (v & 0x19) | (v & 1 ? 0 : 2));
        } else if (v & 1) { C.dmna = 0; C.g[3] = (uint8_t)((old & 0xE0) | (v & 0x1D)); }
        else C.g[3] = (uint8_t)((old & ~0x1C) | (v & 0x1C));
    }
    if ((C.g[3] ^ old) & 5) scd_map_word();
}
static unsigned font_r(unsigned r) {
    unsigned bits = rd16(C.g + 0x4E) >> ((((r & 6) ^ 6)) << 1), out = 0;
    for (int i = 0; i < 4; i++) out |= (unsigned)((bits >> i & 1) ? C.g[0x4D] >> 4 : C.g[0x4D] & 15) << (i * 4);
    return out;
}
static unsigned gate_r8(unsigned r) {
    unsigned v;
    switch (r) {
    case 0x00: return C.g[0];
    case 0x01: return 1;
    case 0x03: v = C.g[3] & 0x1F; break;
    case 0x04: v = cd_dma_ready() | (C.g[4] & 7); break;
    case 0x0E: v = C.g[0x0E]; break;
    case 0x0C: return ((sub_cpu_clk() - C.stopwatch) / 384) >> 8 & 0x0F;
    case 0x0D: return ((sub_cpu_clk() - C.stopwatch) / 384) & 0xFF;
    case 0x58: v = C.gfx_left > 0 ? 0x80 : 0; break;
    default:
        if (r >= 0x50 && r < 0x58) { v = font_r(r); return (r & 1) ? (v & 0xFF) : v >> 8; }
        v = C.g[r];
        if (r < 0x10 || r >= 0x20) return v;
    }
    poll_check(&Psub, sub_cpu_pc(), r, v, sub_cpu_clk(), sub_cpu_break);
    return v;
}
static void gate_w8(unsigned r, unsigned v) {
    switch (r) {
    case 0x00: C.g[0] = (uint8_t)v; return;
    case 0x01: return;
    case 0x02: case 0x03: sub_mode_w(v); return;
    case 0x04: C.g[4] = (uint8_t)(v & 7); C.g[0x0A] = C.g[0x0B] = 0; return;
    case 0x0C: case 0x0D: C.stopwatch = sub_cpu_clk(); return;
    case 0x0E: case 0x0F: if (C.g[0x0F] != v) { C.g[0x0F] = (uint8_t)v; g_gate_ver++; cpus_talk(); sub_cpu_break(); } return;
    case 0x30: case 0x31: C.g[0x31] = (uint8_t)v; C.timer_left = v ? (int32_t)(v + 1) * 384 : 0; return;
    case 0x32: return;
    case 0x33:
        C.g[0x33] = (uint8_t)v; g_gate_ver++;
        if (!(v & 2)) C.irq_pend &= ~2;
        sub_irq_update();
        return;
    case 0x4C: case 0x4D: C.g[0x4D] = (uint8_t)v; return;
    default:
        if (r >= 0x10 && r < 0x20) return;             // the main CPU's words
        if (r >= 0x20 && r < 0x30 && C.g[r] != v) { g_gate_ver++; cpus_talk(); sub_cpu_break(); }
        C.g[r] = (uint8_t)v;
        if (r == 0x67) gfx_start();
    }
}

// ------------------------------------------------------------------ sub CPU bus (plain memory is in submap)
unsigned sub_slow_r16(unsigned a) {
    if (a >= 0x80000 && a < 0xC0000) {                 // 1M mode, pixels
        unsigned b = C.bank[~C.g[3] & 1][(a >> 1) & 0x1FFFF];
        return (b & 0x0F) | (b << 4 & 0xF00);
    }
    if (a >= 0xFF0000) {
        if (!(a & 0x8000)) return pcm_read((a >> 1) & 0x1FFF);
        unsigned r = a & 0x1FE;
        if (r == 8) return cd_host_read();
        if (r >= 0x80) return 0;
        if (r >= 0x10 && r < 0x20) {
            unsigned v = rd16(C.g + r);
            poll_check(&Psub, sub_cpu_pc(), r, v, sub_cpu_clk(), sub_cpu_break);
            return v;
        }
        unsigned hi = gate_r8(r);
        return hi << 8 | gate_r8(r | 1);
    }
    if (a >= 0xFE0000) return bram_raw[(a >> 1) & 0x1FFF];
    return 0xFFFF;
}
unsigned sub_slow_r8(unsigned a) {
    if (a >= 0x80000 && a < 0xC0000) { unsigned b = C.bank[~C.g[3] & 1][(a >> 1) & 0x1FFFF]; return (a & 1) ? (b & 15) : b >> 4; }
    if (a >= 0xFF8000) { unsigned r = a & 0x1FF; return r < 0x80 ? gate_r8(r) : 0; }
    unsigned w = sub_slow_r16(a & ~1u);
    return (a & 1) ? (w & 0xFF) : w >> 8;
}
void sub_slow_w8(unsigned a, unsigned v) {
    if (a < 0x80000) { if (a >= C.g[2] * 0x200u) C.prg[a] = (uint8_t)v; return; }
    if (a < 0xC0000) {
        uint8_t *p = &C.bank[~C.g[3] & 1][(a >> 1) & 0x1FFFF];
        unsigned n = (a & 1) ? (*p & 0xF0) | (v & 15) : (*p & 0x0F) | (v << 4 & 0xF0);
        *p = (uint8_t)prio_mix(*p, n);
        return;
    }
    if (a >= 0xFF0000) {
        if (!(a & 0x8000)) { if (a & 1) pcm_write((a >> 1) & 0x1FFF, v); return; }
        if ((a & 0x1FF) < 0x80) gate_w8(a & 0x1FF, v);
        return;
    }
    if (a >= 0xFE0000 && (a & 1)) bram_raw[(a >> 1) & 0x1FFF] = (uint8_t)v;
}
void sub_slow_w16(unsigned a, unsigned v) {
    if (a < 0x80000) { if (a >= C.g[2] * 0x200u) wr16(C.prg + a, v); return; }
    if (a < 0xC0000) {
        uint8_t *p = &C.bank[~C.g[3] & 1][(a >> 1) & 0x1FFFF];
        *p = (uint8_t)prio_mix(*p, (v & 15) | (v >> 4 & 0xF0));
        return;
    }
    if (a >= 0xFF0000) {
        if (!(a & 0x8000)) { pcm_write((a >> 1) & 0x1FFF, v & 0xFF); return; }
        unsigned r = a & 0x1FE;
        if (r >= 0x80) return;
        if (r == 2 || r == 0x0E || r == 0x30 || r == 0x32 || r == 0x4C) { gate_w8(r | 1, v & 0xFF); return; }
        gate_w8(r, v >> 8); gate_w8(r | 1, v & 0xFF);
        return;
    }
    if (a >= 0xFE0000) bram_raw[(a >> 1) & 0x1FFF] = (uint8_t)v;
}

// ------------------------------------------------------------------ rotation and scaling chip
// The whole picture is drawn when the operation starts; the "busy" flag and the interrupt keep the real timing.
void gfx_start(void) {
    if (C.g[3] & 4) return;
    unsigned mode = C.g[0x59], lines = C.g[0x65], w = rd16(C.g + 0x62) & 0x1FF;
    int big = mode & 2, large = mode & 4, repeat = mode & 1;
    unsigned sshift = big ? 16 : 15;                                     // 1 stamp in 13.11 fixed point
    unsigned mshift = large ? (big ? 7 : 8) : (big ? 3 : 4);
    uint32_t range = large ? 0x7FFFFF : 0x07FFFF;
    static const uint32_t mask[4] = { 0x3FE00, 0x3FF80, 0x20000, 0x38000 };
    const uint8_t *map = C.word + ((rd16(C.g + 0x5A) << 2) & mask[(mode >> 1) & 3]);
    unsigned trace = (rd16(C.g + 0x66) << 2) & 0x3FFF8;
    unsigned cellstep = ((C.g[0x5D] & 0x1Fu) + 1) * 64 - 7;              // from the last pixel of a cell to the next column
    unsigned start = ((rd16(C.g + 0x5E) << 3) & 0x7FFC0) + (C.g[0x61] & 0x3F);
    unsigned smask = big ? 0x7FC : 0x7FF, cmask = big ? 31 : 15, crow = big ? 5 : 4;
    unsigned pm = (C.g[3] >> 3) & 3;
    for (unsigned y = 0; y < lines; y++, start += 8) {
        uint32_t x = rd16(C.word + trace) << 8, yy = rd16(C.word + trace + 2) << 8;
        int32_t dx = (int16_t)rd16(C.word + trace + 4), dy = (int16_t)rd16(C.word + trace + 6);
        trace = (trace + 8) & 0x3FFFF;
        unsigned out = start;
        uint32_t last = ~0u; unsigned sd = 0; const uint8_t *sp = 0;
        for (unsigned i = 0; i < w; i++, x += (uint32_t)dx, yy += (uint32_t)dy) {
            unsigned c = 0;
            if (repeat) { x &= range; yy &= range; } else { x &= 0xFFFFFF; yy &= 0xFFFFFF; }
            if (!((x | yy) & ~range)) {
                uint32_t cell = (x >> sshift) | (yy >> sshift) << mshift;
                if (cell != last) {
                    last = cell; sd = rd16(map + cell * 2);
                    sp = (sd & smask) ? C.word + ((sd & smask) << 7) : 0;
                }
                if (sp) {
                    unsigned px = (x >> 11) & cmask, py = (yy >> 11) & cmask;
                    if (sd & 0x8000) px ^= cmask;                         // mirror first, then the turns
                    if (sd & 0x4000) { px ^= cmask; py ^= cmask; }
                    if (sd & 0x2000) { unsigned t = px; px = py ^ cmask; py = t; }
                    // a stamp is stored column of cells by column of cells
                    unsigned idx = ((px >> 3) << (crow + 3)) + (py << 3) + (px & 7);
                    c = sp[idx >> 1]; c = (idx & 1) ? (c & 15) : c >> 4;
                }
            }
            uint8_t *d = &C.word[(out >> 1) & 0x3FFFF];
            unsigned old = *d, oc = (out & 1) ? (old & 15) : old >> 4;
            if (pm == 1) { if (oc) c = oc; } else if (pm == 2) { if (!c) c = oc; } else if (pm == 3) c = oc;
            *d = (uint8_t)((out & 1) ? (old & 0xF0) | c : (old & 0x0F) | c << 4);
            out += (out & 7) == 7 ? cellstep : 1;
        }
    }
    unsigned per_line = 3 * (4 + 2 * w + ((w + (C.g[0x61] & 3) + 3) >> 2));
    C.gfx_left = (int32_t)(per_line * lines) + 1;
    C.g[0x65] = 0;
    g_gate_ver++;
}

// ------------------------------------------------------------------ PCM chip (RF5C164)
#define PRING 8192
static int16_t pring[PRING][2];
static volatile uint32_t pr_w, pr_r;
void pcm_reset(void) { memset(&C.pcm, 0, sizeof C.pcm); memset(C.pcm.pan, 0xFF, 8); C.pcm.clk = S.sub_clk; }
void pcm_run_to(uint32_t clk) {
    PcmState *p = &C.pcm;
    int n = (int32_t)(clk - p->clk) / 384;
    if (n <= 0) return;
    p->clk += (uint32_t)n * 384;
    int live[8], nl = 0;
    if (p->enabled) for (int c = 0; c < 8; c++) if (p->on >> c & 1) live[nl++] = c;
    while (n--) {
        int l = 0, r = 0;
        for (int k = 0; k < nl; k++) {
            int c = live[k];
            unsigned d = p->ram[(p->addr[c] >> 11) & 0xFFFF];
            if (d == 0xFF) { p->addr[c] = (uint32_t)p->ls[c] << 11; d = p->ram[p->ls[c]]; if (d == 0xFF) continue; }
            else p->addr[c] += p->fd[c];
            int v = (d & 0x80) ? (int)(d & 0x7F) : -(int)d;
            v *= p->env[c];
            l += (v * (p->pan[c] & 15)) >> 5;
            r += (v * (p->pan[c] >> 4)) >> 5;
        }
        l = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
        r = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
        uint32_t w = pr_w;
        if (w - pr_r < PRING) { pring[w % PRING][0] = (int16_t)l; pring[w % PRING][1] = (int16_t)r; __atomic_store_n(&pr_w, w + 1, __ATOMIC_RELEASE); }
    }
}
int pcm_take(int16_t *o, int max) {
    int n = 0; uint32_t w = __atomic_load_n(&pr_w, __ATOMIC_ACQUIRE);
    while (n < max && pr_r != w) { o[n * 2] = pring[pr_r % PRING][0]; o[n * 2 + 1] = pring[pr_r % PRING][1]; pr_r++; n++; }
    return n;
}
unsigned pcm_read(unsigned r) {
    pcm_run_to(sub_cpu_clk());
    if (r >= 0x1000) return C.pcm.ram[C.pcm.bank * 0x1000u + (r & 0xFFF)];
    if (r >= 0x10 && r < 0x20) return (C.pcm.addr[(r >> 1) & 7] >> ((r & 1) ? 19 : 11)) & 0xFF;
    return 0xFF;
}
void pcm_write(unsigned r, unsigned v) {
    PcmState *p = &C.pcm;
    if (r >= 0x1000) {
        if (p->enabled && (p->on)) pcm_run_to(sub_cpu_clk());
        p->ram[p->bank * 0x1000u + (r & 0xFFF)] = (uint8_t)v;
        return;
    }
    pcm_run_to(sub_cpu_clk());
    int i = p->index;
    switch (r) {
    case 0: p->env[i] = (uint8_t)v; break;
    case 1: p->pan[i] = (uint8_t)v; break;
    case 2: p->fd[i] = (uint16_t)((p->fd[i] & 0xFF00) | v); break;
    case 3: p->fd[i] = (uint16_t)((p->fd[i] & 0xFF) | v << 8); break;
    case 4: p->ls[i] = (uint16_t)((p->ls[i] & 0xFF00) | v); break;
    case 5: p->ls[i] = (uint16_t)((p->ls[i] & 0xFF) | v << 8); break;
    case 6: p->st[i] = v << 19; if (!(p->on >> i & 1)) p->addr[i] = p->st[i]; break;
    case 7: if (v & 0x40) p->index = v & 7; else p->bank = v & 15; p->enabled = (v & 0x80) != 0; break;
    case 8: p->on = (uint8_t)~v; for (int c = 0; c < 8; c++) if (v >> c & 1) p->addr[c] = p->st[c]; break;
    }
}

// ------------------------------------------------------------------ timing, once per scan line
void scd_line_end(void) {
    C.sector_left -= SUB_PER_LINE;
    if (C.sector_left <= 0) { C.sector_left += SUB_PER_SECTOR; cd_tick(); }
    if (C.timer_left > 0) {
        C.timer_left -= SUB_PER_LINE;
        if (C.timer_left <= 0) {
            do C.timer_left += (C.g[0x31] + 1) * 384; while (C.timer_left <= 0);
            sub_irq_raise(3);
        }
    }
    if (C.gfx_left > 0) {
        C.gfx_left -= SUB_PER_LINE;
        if (C.gfx_left <= 0) { C.gfx_left = 0; g_gate_ver++; sub_irq_raise(1); }
    }
}
void scd_reset(void) {
    memset(&C, 0, sizeof C);
    C.g[3] = 1;                                         // word RAM belongs to the main CPU
    C.sbrq = 1; C.hint_vec = 0xFFFF;
    C.sector_left = SUB_PER_SECTOR;
    pcm_reset();
    cd_reset();
    scd_map_prg(); scd_map_word();
}
uint8_t *sub_mem_ptr(uint32_t a) {
    static uint8_t none[0x1000];
    if (a < 0x80000) return C.prg + a;
    uint8_t *p = submap.r[a >> 12];
    return p ? p + a : none;
}
