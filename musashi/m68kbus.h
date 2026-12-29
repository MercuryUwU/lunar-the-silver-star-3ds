// Memory access of the two 68000s. Included by m68kconf.h, compiled once per CPU (M68K_SUB = sub CPU).
// Memory is mapped in 4 KB pages; a page without a pointer goes to the slow functions in bus_*.c.
#ifndef M68KBUS_H
#define M68KBUS_H
#include <stdint.h>
#ifdef M68K_SUB
#include "m68k_sub_names.h"
#define BUSF(x) sub_##x
#define BUSMAP submap
#else
#define BUSF(x) main_##x
#define BUSMAP mainmap
#endif
typedef struct { uint8_t *r[4096]; uint8_t *w[4096]; } BusMap;   // pointer - page address, 0 = not plain memory
extern BusMap mainmap, submap;
unsigned BUSF(slow_r8)(unsigned a);
unsigned BUSF(slow_r16)(unsigned a);
void BUSF(slow_w8)(unsigned a, unsigned v);
void BUSF(slow_w16)(unsigned a, unsigned v);
int BUSF(int_ack)(int level);
int BUSF(hle)(unsigned op);
void BUSF(loop)(void);                  // after a short branch backwards (cpu.c)
#define bus_loop BUSF(loop)
#define bus_int_ack BUSF(int_ack)
#define bus_hle BUSF(hle)
#define BUS_LIKELY(x) __builtin_expect(!!(x), 1)
static inline unsigned bus_r8(unsigned a) {
    const uint8_t *p = BUSMAP.r[a >> 12];
    return BUS_LIKELY(p) ? p[a] : BUSF(slow_r8)(a);
}
static inline unsigned bus_r16(unsigned a) {
    const uint8_t *p = BUSMAP.r[a >> 12];
    return BUS_LIKELY(p) ? __builtin_bswap16(*(const uint16_t *)(p + (a & ~1u))) : BUSF(slow_r16)(a & ~1u);
}
typedef uint32_t __attribute__((aligned(2), may_alias)) u32a2;
static inline unsigned bus_r32(unsigned a) {
    const uint8_t *p = BUSMAP.r[a >> 12];
    if (BUS_LIKELY(p && (a & 0xFFF) < 0xFFD)) return __builtin_bswap32(*(const u32a2 *)(p + (a & ~1u)));
    unsigned hi = bus_r16(a);
    return hi << 16 | bus_r16((a + 2) & 0xFFFFFF);
}
static inline void bus_w8(unsigned a, unsigned v) {
    uint8_t *p = BUSMAP.w[a >> 12];
    if (BUS_LIKELY(p)) p[a] = (uint8_t)v; else BUSF(slow_w8)(a, v & 0xFF);
}
static inline void bus_w16(unsigned a, unsigned v) {
    uint8_t *p = BUSMAP.w[a >> 12];
    if (BUS_LIKELY(p)) *(uint16_t *)(p + (a & ~1u)) = __builtin_bswap16((uint16_t)v); else BUSF(slow_w16)(a & ~1u, v & 0xFFFF);
}
static inline void bus_w32(unsigned a, unsigned v) {
    uint8_t *p = BUSMAP.w[a >> 12];
    if (BUS_LIKELY(p && (a & 0xFFF) < 0xFFD)) { *(u32a2 *)(p + (a & ~1u)) = __builtin_bswap32(v); return; }
    bus_w16(a, v >> 16); bus_w16((a + 2) & 0xFFFFFF, v & 0xFFFF);
}
#define m68k_read_memory_8 bus_r8
#define m68k_read_memory_16 bus_r16
#define m68k_read_memory_32 bus_r32
#define m68k_write_memory_8 bus_w8
#define m68k_write_memory_16 bus_w16
#define m68k_write_memory_32 bus_w32
// Addresses that come from the program counter are not masked by the core.
static inline unsigned bus_p8(unsigned a) { return bus_r8(a & 0xFFFFFF); }
static inline unsigned bus_p16(unsigned a) { return bus_r16(a & 0xFFFFFF); }
static inline unsigned bus_p32(unsigned a) { return bus_r32(a & 0xFFFFFF); }
#define m68k_read_immediate_16 bus_p16
#define m68k_read_immediate_32 bus_p32
#define m68k_read_pcrelative_8 bus_p8
#define m68k_read_pcrelative_16 bus_p16
#define m68k_read_pcrelative_32 bus_p32
#endif
