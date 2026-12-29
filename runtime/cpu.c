// One 68000: dispatcher into the translated code, with the Musashi interpreter as the fallback.
// Compiled twice: main CPU, and sub CPU (-DM68K_SUB -include m68k_sub_names.h).
#include <string.h>
#include "m68kcpu.h"
#include "md.h"
#include "m68kops.h"
#ifdef M68K_SUB
#define F(x) sub_cpu_##x
#define RC(x) sub_rc_##x
#define HOOK g_sub_hook
#define CLK S.sub_clk
#define POLL Psub
#else
#define F(x) main_cpu_##x
#define RC(x) main_rc_##x
#define HOOK g_main_hook
#define CLK S.main_clk
#define POLL Pmain
#endif
int RC(run)(void);                   // translated code: runs from REG_PC; 0 = PC is not translated
void (*HOOK)(uint32_t pc);

static int run_start, break_saved;

void F(init)(void) { m68k_init(); m68k_set_cpu_type(M68K_CPU_TYPE_68000); }
void F(reset)(void) { m68k_pulse_reset(); RESET_CYCLES = 0; POLL.idle = POLL.n = 0; }
void F(break)(void) {
    if (m68ki_remaining_cycles > 0) { break_saved += m68ki_remaining_cycles; m68ki_remaining_cycles = 0; }
}
void F(irq)(int level) {
    uint old = CPU_INT_LEVEL;
    m68k_set_irq((unsigned)level);
    if ((uint)(level << 8) != old && (uint)(level << 8) > FLAG_INT_MASK) F(break)();
}
static inline int used_now(void) { return run_start - m68ki_remaining_cycles - break_saved; }
uint32_t F(clk)(void) { return CLK + (uint32_t)(run_start ? used_now() : 0); }
uint32_t F(pc)(void) { return REG_PC; }
uint32_t F(sp)(void) { return REG_A[7]; }

// ------------------------------------------------------------------ waiting loops
// A short loop that only reads plain memory and comes round with the same registers can only be ended by an
// interrupt (or by the other side changing something, which moves g_gate_ver). The CPU sleeps until then.
static int ea_words(uint16_t op, int size, uint32_t *pc, uint32_t *addr) {   // reading operand; 0 = not allowed
    int m = op >> 3 & 7, r = op & 7; *addr = ~0u;
    switch (m) {
    case 0: case 1: return 1;
    case 2: *addr = REG_A[r]; return 1;
    case 5: *addr = REG_A[r] + (uint32_t)(int16_t)bus_p16(*pc); *pc += 2; return 1;
    case 7:
        if (r == 0) { *addr = (uint32_t)(int16_t)bus_p16(*pc); *pc += 2; return 1; }
        if (r == 1) { *addr = bus_p32(*pc); *pc += 4; return 1; }
        if (r == 2) { *addr = *pc + (uint32_t)(int16_t)bus_p16(*pc); *pc += 2; return 1; }
        if (r == 4) { *pc += size == 2 ? 4 : 2; return 1; }
    }
    return 0;
}
static int loop_ok(uint32_t pc, uint32_t end) {                  // end = address of the closing branch
    while (pc < end) {
        uint16_t op = (uint16_t)bus_p16(pc); pc += 2;
        int size = op >> 6 & 3, ok = 0; uint32_t a = ~0u;
        if (op == 0x4E71 || (op & 0xF100) == 0x7000) continue;
        if ((op & 0xF000) == 0x6000) {                           // leaves the loop
            if ((op & 0x0F00) == 0x0100) return 0;
            if (!(op & 0xFF)) pc += 2;
            continue;
        }
        if ((op & 0xFF00) == 0x4A00 && size != 3) ok = ea_words(op, size, &pc, &a);
        else if ((op & 0xFF00) == 0x0C00 && size != 3) { pc += size == 2 ? 4 : 2; ok = ea_words(op, size, &pc, &a); }
        else if ((op & 0xFFC0) == 0x0800) { pc += 2; ok = ea_words(op, 0, &pc, &a); }
        else if ((op & 0xF1C0) == 0x0100 && (op & 0x38) != 8) ok = ea_words(op, 0, &pc, &a);
        else if (((op & 0xF000) == 0xB000 || (op & 0xF000) == 0xC000 || (op & 0xF000) == 0x8000 || (op & 0xF000) == 0x9000) && (op & 0x1C0) < 0xC0) ok = ea_words(op, size, &pc, &a);
        else if (((op & 0xFF38) == 0x0200 || (op & 0xFF38) == 0x0000 || (op & 0xFF38) == 0x0A00) && size != 3) { pc += size == 2 ? 4 : 2; ok = 1; }
        else if (((op & 0xFF38) == 0x4400 || (op & 0xFF38) == 0x4600) && size != 3) ok = 1;   // neg, not Dn
        else if ((op & 0xC000) == 0 && (op & 0x3000) && (op & 0x1C0) <= 0x40) ok = ea_words(op, (op & 0x3000) == 0x2000 ? 2 : 1, &pc, &a);
        if (!ok) return 0;
        a = a == ~0u ? a : a & 0xFFFFFF;
        if ((a >= 0xA1200E && a < 0xA12030) || (a >= 0xFF800E && a < 0xFF8030 && !BUSMAP.r[0xFF8])) continue;   // what the CPUs tell each other: every change moves g_gate_ver
        if (a != ~0u && !BUSMAP.r[a >> 12]) return 0;
    }
    return pc == end;
}
static struct { uint32_t to, from, ver, f[5]; uint32_t r[16]; } lp;
static struct { uint32_t to, op; } lp_bad[64];                   // loops that do work: not looked at again
void BUSF(loop)(void) {
    uint32_t to = REG_PC, from = REG_PPC;
    if (from - to > 32) return;
    unsigned h = to >> 1 & 63;
    if (lp_bad[h].to == to && lp_bad[h].op == bus_p32(to)) return;
    if (lp.to == to && lp.from == from && lp.ver == g_gate_ver && !memcmp(lp.r, REG_DA, sizeof lp.r) &&
        lp.f[0] == FLAG_X && lp.f[1] == FLAG_N && lp.f[2] == FLAG_Z && lp.f[3] == FLAG_V && lp.f[4] == FLAG_C) {
        if (loop_ok(to, from)) { POLL.idle = 1; POLL.ver = g_gate_ver; F(break)(); }
        else { lp_bad[h].to = to; lp_bad[h].op = bus_p32(to); }
        lp.to = ~0u;
        return;
    }
    if (lp.to != to || lp.from != from) { if (!loop_ok(to, from)) { lp_bad[h].to = to; lp_bad[h].op = bus_p32(to); return; } }
    lp.to = to; lp.from = from; lp.ver = g_gate_ver; memcpy(lp.r, REG_DA, sizeof lp.r);
    lp.f[0] = FLAG_X; lp.f[1] = FLAG_N; lp.f[2] = FLAG_Z; lp.f[3] = FLAG_V; lp.f[4] = FLAG_C;
}

int F(run)(int cycles) {
    int irq = CPU_INT_LEVEL > FLAG_INT_MASK;
    if (POLL.idle) {
        if (!irq && POLL.ver == g_gate_ver) { CLK += (uint32_t)cycles; return cycles; }
        POLL.idle = 0; POLL.n = 0;
    }
    if (CPU_STOPPED && !irq) { CLK += (uint32_t)cycles; return cycles; }
    run_start = cycles; break_saved = 0;
    SET_CYCLES(cycles);
    m68ki_check_interrupts();
    while (GET_CYCLES() > 0) {
        if (!g_force_interp && RC(run)()) { if (CPU_STOPPED) SET_CYCLES(0); continue; }
        if (HOOK) HOOK(REG_PC & 0xFFFFFF);
        REG_PPC = REG_PC;
        REG_IR = m68ki_read_imm_16();
        m68ki_instruction_jump_table[REG_IR]();
        USE_CYCLES(CYC_INSTRUCTION[REG_IR]);
        if (CPU_STOPPED) SET_CYCLES(0);
    }
    int used = used_now();
    if (used < 1) used = 1;
    run_start = 0;
    CLK += (uint32_t)used;
    return used;
}

size_t F(state_size)(void) { return offsetof(m68ki_cpu_core, mmu_crp_aptr); }   // the same on every machine: no pointers
void F(state_save)(uint8_t *b) { memcpy(b, &m68ki_cpu, F(state_size)()); }
void F(state_load)(const uint8_t *b) {
    memcpy(&m68ki_cpu, b, F(state_size)());
    POLL.idle = POLL.n = 0;
}

// register access for the built-in BIOS
uint32_t *F(regs)(void) { return (uint32_t *)REG_DA; }
void F(carry)(int c) { FLAG_C = c ? CFLAG_SET : 0; }
void F(set_pc)(uint32_t pc) { REG_PC = pc; }
