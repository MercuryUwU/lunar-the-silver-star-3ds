// Mega Drive side: main CPU bus, controllers, Z80, frame loop, save states.
#include <string.h>
#include <stdlib.h>
#include "md.h"
#include "m68kbus.h"
#include "../ext/z80/z80.h"

MdState S;
int g_force_interp;
BusMap mainmap;
Poll Pmain, Psub;
uint32_t g_gate_ver;
uint8_t g_bios_rom[0x20000];

// A CPU that keeps reading the same register at the same place and gets the same answer is waiting for the
// other CPU: let it sleep until something changes.
void poll_check(Poll *p, uint32_t pc, uint32_t addr, uint32_t val, uint32_t clk, void (*brk)(void)) {
    if (p->pc == pc && p->addr == addr && p->val == val && p->ver == g_gate_ver && clk - p->clk < 120) {
        if (++p->n >= 3) { p->idle = 1; brk(); }
    } else { p->n = 0; p->pc = pc; p->addr = addr; p->val = val; p->ver = g_gate_ver; }
    p->clk = clk;
}

// ------------------------------------------------------------------ controllers (3 buttons)
static uint8_t pad_read(int p) {
    uint8_t th = S.pad_th[p], k = S.pad[p], v;
    if (th) {
        v = 0x7F;
        if (k & PAD_LEFT) v &= ~0x04;
        if (k & PAD_RIGHT) v &= ~0x08;
        if (k & PAD_B) v &= ~0x10;
        if (k & PAD_C) v &= ~0x20;
    } else {
        v = 0x33;
        if (k & PAD_A) v &= ~0x10;
        if (k & PAD_START) v &= ~0x20;
    }
    if (k & PAD_UP) v &= ~0x01;
    if (k & PAD_DOWN) v &= ~0x02;
    return (uint8_t)((v & ~S.pad_ctrl[p]) | ((th ? 0x40 : 0) & S.pad_ctrl[p]));
}
static uint8_t io_read(uint32_t a) {
    switch ((a >> 1) & 0x0F) {
    case 0: return 0x80;                         // USA, NTSC, expansion unit (the Sega CD) present
    case 1: return pad_read(0);
    case 2: return pad_read(1);
    case 3: return 0x7F;
    case 4: return S.pad_ctrl[0];
    case 5: return S.pad_ctrl[1];
    default: return 0;
    }
}
static void io_write(uint32_t a, uint8_t v) {
    switch ((a >> 1) & 0x0F) {
    case 1: S.pad_th[0] = (v & 0x40) ? 1 : 0; break;
    case 2: S.pad_th[1] = (v & 0x40) ? 1 : 0; break;
    case 4: S.pad_ctrl[0] = v; break;
    case 5: S.pad_ctrl[1] = v; break;
    }
}

// ------------------------------------------------------------------ Z80
static z80 Z;
static uint32_t z80_frame_base;
static int32_t z80_target;
int g_z80_running;
static int zl_bad;                    // the loop did something that cannot be stepped over
static uint8_t zbus_read(void *u, uint16_t a) {
    (void)u;
    if (a < 0x4000) return S.zram[a & 0x1FFF];
    if (a < 0x6000) return ym_read_status();
    zl_bad = 1;
    if (a < 0x8000) return 0xFF;
    uint32_t addr = S.zbank | (a & 0x7FFF);
    if (addr >= 0xA00000 && addr < 0xA10000) return 0xFF;
    return (uint8_t)bus_r8(addr);
}
static void zbus_write(void *u, uint16_t a, uint8_t v) {
    (void)u; zl_bad = 1;
    if (a < 0x4000) { S.zram[a & 0x1FFF] = v; return; }
    if (a < 0x6000) { audio_sync(); ym_write(a & 3, v); return; }
    if (a < 0x6100) { S.zbank = ((S.zbank >> 1) | ((uint32_t)(v & 1) << 23)) & 0xFF8000; return; }
    if (a >= 0x7F00 && a < 0x7F20) { if (a & 1 && (a & 0x18) == 0x10) { audio_sync(); psg_write(v); } return; }
    if (a < 0x8000) return;
    bus_w8(S.zbank | (a & 0x7FFF), v);
}
static uint8_t zport_in(z80 *z, uint8_t p) { (void)z; (void)p; return 0xFF; }
static void zport_out(z80 *z, uint8_t p, uint8_t v) { (void)z; (void)p; (void)v; }
static void z80_hook(void) { Z.read_byte = zbus_read; Z.write_byte = zbus_write; Z.port_in = zport_in; Z.port_out = zport_out; Z.userdata = NULL; }
void z80g_init(void) { z80_init(&Z); z80_hook(); }
void z80g_reset(void) { unsigned long c = Z.cyc; z80_init(&Z); z80_hook(); Z.cyc = c; }
// Sound drivers spend most of their time in a loop that waits for a timer of the FM chip or for a new command.
// When the loop comes round with the same registers and without having written anything, it is stepped over
// in whole rounds until the next timer event, an interrupt, or a write from the 68000.
static struct { uint16_t pc; int seen, idle; uint32_t cyc, len; uint8_t regs[40]; } zl;
#define ZREGLEN (offsetof(z80, l_) - offsetof(z80, pc))          // everything but R
static void z80_loop(void) {
    if (zl.seen && zl.pc == Z.pc && !zl_bad && !memcmp(zl.regs, &Z.pc, ZREGLEN) && !Z.int_pending) { zl.idle = 1; zl.len = (uint32_t)Z.cyc - zl.cyc; }
    else { zl.pc = Z.pc; memcpy(zl.regs, &Z.pc, ZREGLEN); zl.seen = 1; zl_bad = 0; }
    zl.cyc = (uint32_t)Z.cyc;
}
// LDIR in one go, as far as the time allows; the last byte is left to the normal code, which sets the flags.
// Dungeon Explorer's driver copies its variables to an address where nothing is for the whole frame.
static void z80_ldir(int32_t left) {
    uint32_t src = (uint32_t)Z.h << 8 | Z.l, dst = (uint32_t)Z.d << 8 | Z.e, n = ((uint32_t)Z.b << 8 | Z.c) - 1u, k = (uint32_t)left / 21u;
    n &= 0xFFFF; if (k < n) n = k;
    if (n < 2 || src + n > 0x2000 || Z.int_pending) return;
    if (dst >= 0x8000 && dst + n <= 0x10000 && S.zbank < 0x200000 && !mainmap.w[(S.zbank | (dst & 0x7FFF)) >> 12]
        && !mainmap.w[(S.zbank | ((dst + n - 1) & 0x7FFF)) >> 12]) { }              // nothing is there
    else if (dst + n <= 0x2000 && !(Z.pc + 1u >= dst && Z.pc < dst + n)) { for (uint32_t i = 0; i < n; i++) S.zram[dst + i] = S.zram[src + i]; }
    else return;
    uint32_t bc = ((uint32_t)Z.b << 8 | Z.c) - n;
    src += n; dst += n;
    Z.h = (uint8_t)(src >> 8); Z.l = (uint8_t)src; Z.d = (uint8_t)(dst >> 8); Z.e = (uint8_t)dst; Z.b = (uint8_t)(bc >> 8); Z.c = (uint8_t)bc;
    Z.r = (uint8_t)((Z.r & 0x80) | ((Z.r + 2 * n) & 0x7F)); Z.cyc += 21 * n;
    zl_bad = 1;
}
void z80g_wake(void) { zl.idle = zl.seen = 0; }
void z80g_run(int cycles) {
    z80_target += cycles;
    if (S.z80_reset || S.z80_busreq) { Z.cyc = z80_frame_base + (uint32_t)z80_target; zl.idle = zl.seen = 0; return; }
    for (;;) {
        int32_t now = (int32_t)((uint32_t)Z.cyc - z80_frame_base);
        if (now >= z80_target) break;
        if (zl.idle) {
            int32_t ev = ym_next_event(), to = z80_target;
            if (ev - (int32_t)zl.len < to) to = ev - (int32_t)zl.len;
            if (to > now) { Z.cyc += (uint32_t)(to - now + (int32_t)zl.len - 1) / zl.len * zl.len; if (to == z80_target) break; }
            zl.idle = zl.seen = 0;
        }
        g_z80_running = 1;
        now = z80_target + (int32_t)z80_frame_base;
        while ((int32_t)((uint32_t)Z.cyc - (uint32_t)now) < 0 && !zl.idle) {
            uint16_t pc = Z.pc;
            if (pc < 0x1FFF && S.zram[pc] == 0xED && S.zram[pc + 1] == 0xB0) z80_ldir((int32_t)((uint32_t)now - (uint32_t)Z.cyc));
            z80_step(&Z);
            if (Z.pc < pc && pc - Z.pc < 48) z80_loop();
        }
        g_z80_running = 0;
    }
}
void z80g_irq(int on) { zl.idle = zl.seen = 0; if (on && !S.z80_reset) z80_gen_int(&Z, 0xFF); else Z.int_pending = 0; }
uint32_t z80g_now(void) { return (uint32_t)Z.cyc - z80_frame_base; }

// ------------------------------------------------------------------ main CPU bus (plain memory is in mainmap)
unsigned md_read8(unsigned a) {
    if (a >= 0xC00000 && a < 0xE00000) { unsigned w = md_read16(a & ~1u); return (a & 1) ? (w & 0xFF) : (w >> 8); }
    if (a >= 0xA00000 && a < 0xA10000) {
        if (!S.z80_busreq && !S.z80_reset) return 0xFF;
        unsigned za = a & 0xFFFF;
        if (za < 0x4000) return S.zram[za & 0x1FFF];
        if (za < 0x6000) return ym_read_status();
        return 0xFF;
    }
    if (a >= 0xA10000 && a < 0xA10020) return io_read(a);
    if ((a & 0xFFFF00) == 0xA11100) return S.z80_busreq && !S.z80_reset ? 0x00 : 0x01;
    if ((a & 0xFFFF00) == 0xA12000) return gate_main_r8(a & 0x3F);
    return 0xFF;
}
extern unsigned word_cell_r16(int main_side, unsigned a);
extern void word_cell_w16(int main_side, unsigned a, unsigned v);
unsigned md_read16(unsigned a) {
    a &= 0xFFFFFE;
    if (mainmap.r[a >> 12]) return rd16(mainmap.r[a >> 12] + a);
    if (a >= 0xC00000 && a < 0xE00000) {
        switch (a & 0x1F) {
        case 0x00: case 0x02: return vdp_read_data();
        case 0x04: case 0x06: return vdp_read_status();
        case 0x08: case 0x0A: case 0x0C: case 0x0E: return vdp_read_hv();
        default: return 0xFFFF;
        }
    }
    if ((a & 0xFFFF00) == 0xA12000) {
        unsigned r = a & 0x3F;
        if (r == 0x08) return cd_host_read();
        if (r >= 0x20 && r < 0x30) {
            unsigned v = rd16(C.g + r);
            poll_check(&Pmain, main_cpu_pc(), a, v, main_cpu_clk(), main_cpu_break);
            return v;
        }
        unsigned hi = gate_main_r8(r);
        return hi << 8 | gate_main_r8(r | 1);
    }
    if (a >= 0xA00000 && a < 0xA10020) { unsigned b = md_read8(a); return b << 8 | b; }
    if ((a & 0xFFFF00) == 0xA11100) return (S.z80_busreq && !S.z80_reset ? 0x0000 : 0x0100) | 0xFEFE;
    if (a >= 0x220000 && a < 0x240000 && (C.g[3] & 4)) return word_cell_r16(1, a);
    return 0xFFFF;
}
void md_write8(unsigned a, unsigned v) {
    v &= 0xFF;
    if (a >= 0xC00000 && a < 0xE00000) {
        if ((a & 0x1F) >= 0x10 && (a & 0x1F) < 0x18) { if (a & 1) { audio_sync(); psg_write((uint8_t)v); } return; }
        md_write16(a & ~1u, v << 8 | v);
        return;
    }
    if (a >= 0xA00000 && a < 0xA10000) {
        if (!S.z80_busreq && !S.z80_reset) return;
        unsigned za = a & 0xFFFF;
        z80g_wake();
        if (za < 0x4000) { S.zram[za & 0x1FFF] = (uint8_t)v; return; }
        if (za < 0x6000) { audio_sync(); ym_write(za & 3, (uint8_t)v); return; }
        if (za < 0x6100) { S.zbank = ((S.zbank >> 1) | ((uint32_t)(v & 1) << 23)) & 0xFF8000; return; }
        if (za >= 0x7F00 && (za & 1)) { audio_sync(); psg_write((uint8_t)v); }
        return;
    }
    if (a >= 0xA10000 && a < 0xA10020) { io_write(a, (uint8_t)v); return; }
    if ((a & 0xFFFF00) == 0xA11100) { if (!(a & 1)) { S.z80_busreq = v & 1; z80g_wake(); } return; }
    if ((a & 0xFFFF00) == 0xA11200) {
        if (!(a & 1)) {
            int rst = !(v & 1);
            if (rst && !S.z80_reset) { audio_sync(); z80g_reset(); ym_reset(); }
            S.z80_reset = (uint8_t)rst; z80g_wake();
        }
        return;
    }
    if ((a & 0xFFFF00) == 0xA12000) { gate_main_w8(a & 0x3F, v); return; }
    if (a >= 0x220000 && a < 0x240000 && (C.g[3] & 4)) {
        unsigned w = word_cell_r16(1, a & ~1u);
        word_cell_w16(1, a & ~1u, (a & 1) ? (w & 0xFF00) | v : (w & 0xFF) | v << 8);
    }
}
void md_write16(unsigned a, unsigned v) {
    a &= 0xFFFFFE; v &= 0xFFFF;
    if (a >= 0xC00000 && a < 0xE00000) {
        switch (a & 0x1F) {
        case 0x00: case 0x02: vdp_write_data((uint16_t)v); break;
        case 0x04: case 0x06: {
            uint8_t ie = V.reg[1] & 0x20, hie = V.reg[0] & 0x10;
            vdp_write_ctrl((uint16_t)v);
            if ((V.reg[1] & 0x20) != ie || (V.reg[0] & 0x10) != hie || V.dma_cycles) main_cpu_break();
            break; }
        case 0x10: case 0x12: case 0x14: case 0x16: audio_sync(); psg_write((uint8_t)v); break;
        }
        return;
    }
    if (a >= 0xA00000 && a < 0xA10000) { md_write8(a, v >> 8); return; }
    if (a >= 0xA10000 && a < 0xA10020) { io_write(a, (uint8_t)v); return; }
    if ((a & 0xFFFF00) == 0xA11100 || (a & 0xFFFF00) == 0xA11200) { md_write8(a, v >> 8); return; }
    if ((a & 0xFFFF00) == 0xA12000) {
        unsigned r = a & 0x3F;
        gate_main_w8(r, v >> 8); gate_main_w8(r | 1, v & 0xFF);
        return;
    }
    if (a >= 0x220000 && a < 0x240000 && (C.g[3] & 4)) word_cell_w16(1, a, v);
}
unsigned main_slow_r8(unsigned a) { return md_read8(a); }
unsigned main_slow_r16(unsigned a) { return md_read16(a); }
void main_slow_w8(unsigned a, unsigned v) { md_write8(a, v); }
void main_slow_w16(unsigned a, unsigned v) { md_write16(a, v); }

int main_int_ack(int level) {
    if (level == 6) V.vint_pending = 0;
    else if (level == 4) V.hint_pending = 0;
    vdp_irq_update();
    return -1;   // autovector
}

// ------------------------------------------------------------------ frame
unsigned main_peek(unsigned a) { const uint8_t *p = mainmap.r[(a & 0xFFFFFF) >> 12]; return p ? p[a & 0xFFFFFF] : 0; }
void main_read(void *to, unsigned a, unsigned n) {
    uint8_t *d = to;
    while (n) {
        a &= 0xFFFFFF;
        unsigned k = 0x1000 - (a & 0xFFF); if (k > n) k = n;
        const uint8_t *p = mainmap.r[a >> 12];
        if (p) memcpy(d, p + a, k); else memset(d, 0, k);
        d += k; a += k; n -= k;
    }
}
uint32_t md_now_68k(void) { return main_cpu_clk() - S.frame_clk; }
int32_t md_line_cyc(void) { int32_t c = (int32_t)md_now_68k() - V.line * M68K_PER_LINE; return c < 0 ? 0 : c; }

// Runs both CPUs for a stretch of time. When one waits for the other it gives up its turn at once,
// so a handshake does not have to wait for the next scan line.
// The two CPUs take turns. Normally the main CPU runs a whole stretch and the sub CPU then catches up with it. After
// one of them has changed something the other may be waiting for, they run in small steps for a while: games
// hand the word RAM over without checking everything, and then a hundred cycles decide who comes first.
#define TOGETHER  800                      // main CPU cycles in small steps
#define STEP      24
int32_t g_together;
void cpus_talk(void) { g_together = TOGETHER; }
static inline int32_t sub_cyc(int32_t m) { return m > 0 ? m * 835 >> 9 : 0; }      // main CPU cycles -> sub CPU cycles
static void run_cpus(int mc, int sc) {
    S.main_left += mc; S.sub_left += sc;
    while (S.main_left > 0 || S.sub_left > 0) {
        int32_t behind = S.sub_left - sub_cyc(S.main_left);          // how far the main CPU is ahead
        if (S.main_left > 0 && behind <= 0) {
            int32_t n = g_together > 0 && S.main_left > STEP ? STEP : S.main_left;
            n = main_cpu_run(n);
            S.main_left -= n; g_together -= n;
            if (V.dma_cycles > 0) { S.main_left -= V.dma_cycles; S.main_clk += (uint32_t)V.dma_cycles; V.dma_cycles = 0; }
        } else {
            if (behind > S.sub_left) behind = S.sub_left;
            if (C.sres && !C.sbrq) S.sub_left -= sub_cpu_run(behind);
            else { S.sub_clk += (uint32_t)behind; S.sub_left -= behind; }
        }
    }
}

void md_run_frame(void) {
    S.frame_clk = S.frame * (uint32_t)M68K_PER_FRAME;
    z80_frame_base = (uint32_t)Z.cyc;
    z80_target = 0;
    cd_frame();
    for (int line = 0; line < LINES_PER_FRAME; line++) {
        V.line = (uint16_t)line;
        if (line <= 224) {
            if (--V.hint_counter < 0) { V.hint_counter = V.reg[10]; V.hint_pending = 1; vdp_irq_update(); }
        } else V.hint_counter = V.reg[10];
        if (line == 224) {
            V.vint_pending = 1;
            run_cpus(20, 32);
            vdp_irq_update();
            z80g_irq(1);
            run_cpus(M68K_PER_LINE - 20, SUB_PER_LINE - 32);
        } else if (line < 224) {
            run_cpus(100, 164);     // a horizontal interrupt's changes land on this line
            vdp_render_line(line);
            run_cpus(M68K_PER_LINE - 100, SUB_PER_LINE - 164);
        } else run_cpus(M68K_PER_LINE, SUB_PER_LINE);
        z80g_run(Z80_PER_LINE);
        if (line == 224) z80g_irq(0);
        scd_line_end();
    }
    V.odd ^= 1;
    S.frame++;
    audio_frame_end();
    pcm_run_to(S.sub_clk);
}

void md_init(void) {
    main_cpu_init(); sub_cpu_init();
    z80g_init(); ym_init();
    for (int i = 0; i < 0x200; i++) mainmap.r[0xE00 + i] = mainmap.w[0xE00 + i] = S.ram + (i & 15) * 0x1000 - ((0xE00 + i) << 12);
    for (int i = 0; i < 0x20; i++) mainmap.r[i] = g_bios_rom;      // page i of the ROM is at rom + i * 4096
}
void md_reset(void) {
    memset(&S, 0, sizeof S);
    S.z80_reset = 1;
    S.pad_th[0] = S.pad_th[1] = 1;
    vdp_reset(); psg_reset(); ym_reset(); z80g_reset();
    scd_reset();
    bios_boot();
    main_cpu_reset();
}

// ------------------------------------------------------------------ save states (the same on the PC and the 3DS)
#define STATE_MAGIC 0x53434433u
#define ZREGS (offsetof(z80, int_data) + 2 - offsetof(z80, pc))
#define CREST (sizeof C - offsetof(ScdState, g))
size_t md_state_size(void) {
    return 8 + sizeof S + sizeof V + sizeof C.prg + sizeof C.word + CREST + main_cpu_state_size() + sub_cpu_state_size() + 4 + ZREGS + ym_state_size();
}
void md_state_save(uint8_t *b) {
    uint32_t h[2] = { STATE_MAGIC, (uint32_t)md_state_size() }, zc = (uint32_t)Z.cyc;
#define PUT(p, n) memcpy(b, p, n); b += n;
    PUT(h, 8) PUT(&S, sizeof S) PUT(&V, sizeof V) PUT(C.prg, sizeof C.prg)
    PUT(C.g[3] & 4 ? C.bank[0] : C.word, sizeof C.word)      // only the layout that is in use
    PUT(C.g, CREST)
    main_cpu_state_save(b); b += main_cpu_state_size();
    sub_cpu_state_save(b); b += sub_cpu_state_size();
    PUT(&zc, 4) PUT(&Z.pc, ZREGS)
    ym_state_save(b);
}
int md_state_load(const uint8_t *b, size_t len) {
    uint32_t h[2], zc, seq = C.cd.play_seq;
#define GET(p, n) memcpy(p, b, n); b += n;
    GET(h, 8)
    if (len != md_state_size() || h[0] != STATE_MAGIC || h[1] != len) return -1;
    GET(&S, sizeof S) GET(&V, sizeof V) GET(C.prg, sizeof C.prg)
    const uint8_t *w = b; b += sizeof C.word;
    GET(C.g, CREST)
    memcpy(C.g[3] & 4 ? C.bank[0] : C.word, w, sizeof C.word);
    main_cpu_state_load(b); b += main_cpu_state_size();
    sub_cpu_state_load(b); b += sub_cpu_state_size();
    GET(&zc, 4) GET(&Z.pc, ZREGS)
    Z.cyc = zc; z80g_wake();
    if (ym_state_load(b, ym_state_size())) return -1;
    vdp_cram_refresh();
    scd_map_word(); scd_map_prg();
    vdp_irq_update(); sub_irq_update();
    C.cd.play_seq = seq + 1;                      // the platform restarts its audio stream here
    C.cd.play_lba = C.cd.lba;
    g_gate_ver++;
    return 0;
}
