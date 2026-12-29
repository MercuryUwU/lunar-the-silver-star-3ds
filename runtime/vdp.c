// Mega Drive VDP (315-5313): ports, DMA, interrupts and a scanline renderer.
#include <string.h>
#include "md.h"
#include "m68kbus.h"

VdpState V;
static int sat_dirty = 1;                  // the sprite list has to be read again
static uint16_t fb_default[224][FB_W];
uint16_t (*g_fb)[FB_W] = fb_default;      // the platform may point it at its own buffer
int g_fb_width = 320;

static int pal_dirty = 1;
static uint16_t pal565[64], pal565_sh[64], pal565_hi[64];

static inline uint16_t c9_to_565(uint16_t c, int mode) {
    int r = (c >> 1) & 7, g = (c >> 5) & 7, b = (c >> 9) & 7;
    // 3 bit -> 0..14 normal levels; shadow = half, highlight = half + 7
    int R = r * 2, G = g * 2, B = b * 2;
    if (mode == 1) { R = r; G = g; B = b; }
    else if (mode == 2) { R = r + 7; G = g + 7; B = b + 7; }
    int r8 = R * 255 / 14, g8 = G * 255 / 14, b8 = B * 255 / 14;
    if (r8 > 255) r8 = 255; if (g8 > 255) g8 = 255; if (b8 > 255) b8 = 255;
    return (uint16_t)(((r8 >> 3) << 11) | ((g8 >> 2) << 5) | (b8 >> 3));
}
static void cram_update(int i) {
    pal_dirty = 1;
    pal565[i] = c9_to_565(V.cram[i], 0);
    pal565_sh[i] = c9_to_565(V.cram[i], 1);
    pal565_hi[i] = c9_to_565(V.cram[i], 2);
}
void vdp_cram_refresh(void) { sat_dirty = 1; for (int i = 0; i < 64; i++) cram_update(i); }

void vdp_reset(void) {
    memset(&V, 0, sizeof V);
    V.reg[12] = 0x81;
    V.reg[15] = 2;
    V.hint_counter = 0;
    vdp_cram_refresh();
}

static inline int h40(void) { return (V.reg[12] & 0x81) != 0; }

static void irq_update(void) {
    int lvl = 0;
    if (V.vint_pending && (V.reg[1] & 0x20)) lvl = 6;
    else if (V.hint_pending && (V.reg[0] & 0x10)) lvl = 4;
    main_cpu_irq(lvl);
}
void vdp_irq_update(void) { irq_update(); }

// ------------------------------------------------------------------ data writes
static void write_target(uint16_t v) {
    switch (V.code & 0x0F) {
    case 1: {   // VRAM
        uint16_t a = V.addr;
        if (a & 1) v = (uint16_t)((v >> 8) | (v << 8));
        V.vram[a & 0xFFFE] = (uint8_t)(v >> 8);
        V.vram[(a & 0xFFFE) | 1] = (uint8_t)v;
        sat_dirty = 1;
        break; }
    case 3: {   // CRAM
        int i = (V.addr >> 1) & 63;
        V.cram[i] = v & 0x0EEE;
        cram_update(i);
        break; }
    case 5: {   // VSRAM
        int i = (V.addr >> 1) & 63;
        if (i < 40) V.vsram[i] = v & 0x07FF;
        break; }
    default: break;
    }
    V.addr += V.reg[15];
}

static uint32_t dma_len(void) {
    uint32_t n = V.reg[19] | (V.reg[20] << 8);
    return n ? n : 0x10000;
}
static void dma_set_len_done(uint32_t src_words_advanced) {
    V.reg[19] = V.reg[20] = 0;
    (void)src_words_advanced;
}

static inline uint32_t dma_word(uint32_t a) {
    const uint8_t *p = mainmap.r[(a >> 12) & 0xFFF];
    return p ? rd16(p + (a & 0xFFFFFE)) : md_read16(a);
}
static void dma_68k(void) {
    uint32_t len = dma_len();
    uint32_t src = ((V.reg[23] & 0x7F) << 17) | (V.reg[22] << 9) | (V.reg[21] << 1);
    // word RAM answers one word late: the chip gets the word before the one it asked for
    uint32_t late = (src & 0xFC0000) == 0x200000 ? 2 : 0;
    uint32_t i = 0;
    if ((V.code & 0x0F) == 1 && V.reg[15] == 2 && !(V.addr & 1)) {      // the usual case: whole blocks into VRAM
        sat_dirty = 1;
        while (i < len) {
            uint32_t a = src - late, n = len - i, k;
            const uint8_t *p = mainmap.r[(a >> 12) & 0xFFF];
            if (!p) break;
            if (n > (k = (0x1000 - (a & 0xFFF)) / 2)) n = k;
            if (n > (k = (0x20000 - (src & 0x1FFFF)) / 2)) n = k;
            if (n > (k = (0x10000u - V.addr) / 2)) n = k;
            memcpy(V.vram + V.addr, p + (a & 0xFFFFFE), n * 2);
            V.addr = (uint16_t)(V.addr + n * 2); i += n;
            src = (src & 0xFE0000) | ((src + n * 2) & 0x1FFFF);
        }
    }
    for (; i < len; i++) {
        uint16_t w = (uint16_t)dma_word(src - late);
        src = (src & 0xFE0000) | ((src + 2) & 0x1FFFF);
        write_target(w);
    }
    V.reg[21] = (uint8_t)(src >> 1);
    V.reg[22] = (uint8_t)(src >> 9);
    dma_set_len_done(len);
    // CPU is stalled while the DMA runs; rough bandwidth model
    int inblank = V.line >= 224 || !(V.reg[1] & 0x40);
    int per_line = inblank ? (h40() ? 205 : 167) : (h40() ? 18 : 16);
    int bytes = (int)len * ((V.code & 0x0F) == 1 ? 2 : 2);
    V.dma_cycles += bytes * M68K_PER_LINE / per_line / 2;
}

static void dma_fill(uint16_t data) {
    sat_dirty = 1;
    uint32_t len = dma_len();
    if ((V.code & 0x0F) == 1) {
        for (uint32_t i = 0; i < len; i++) {
            V.vram[V.addr ^ 1] = (uint8_t)(data >> 8);
            V.addr += V.reg[15];
        }
    } else {
        for (uint32_t i = 0; i < len; i++) write_target(data);
    }
    uint32_t src = (V.reg[22] << 8) | V.reg[21];
    src += len;
    V.reg[21] = (uint8_t)src; V.reg[22] = (uint8_t)(src >> 8);
    dma_set_len_done(len);
}

static void dma_copy(void) {
    sat_dirty = 1;
    uint32_t len = dma_len();
    uint16_t src = (uint16_t)((V.reg[22] << 8) | V.reg[21]);
    for (uint32_t i = 0; i < len; i++) {
        V.vram[V.addr ^ 1] = V.vram[src ^ 1];
        src++;
        V.addr += V.reg[15];
    }
    V.reg[21] = (uint8_t)src; V.reg[22] = (uint8_t)(src >> 8);
    dma_set_len_done(len);
}

void vdp_write_data(uint16_t v) {
    V.pending = 0;
    if (V.fill_pending) {
        V.fill_pending = 0;
        write_target(v);
        V.addr -= V.reg[15];
        dma_fill(v);
        return;
    }
    write_target(v);
}

void vdp_write_ctrl(uint16_t v) {
    if (!V.pending) {
        if ((v & 0xC000) == 0x8000) {
            int r = (v >> 8) & 0x1F;
            if (r < 24) {
                uint8_t old = V.reg[r];
                V.reg[r] = (uint8_t)v;
                sat_dirty = 1;
                if ((r == 0 || r == 1) && old != V.reg[r]) irq_update();
            }
            V.code = 0;   // register writes clear the code (CD1-0)
            return;
        }
        V.code = (uint8_t)((V.code & 0x3C) | (v >> 14));
        V.addr = (uint16_t)((V.addr & 0xC000) | (v & 0x3FFF));
        V.pending = 1;
        return;
    }
    V.pending = 0;
    V.addr = (uint16_t)((V.addr & 0x3FFF) | ((v & 3) << 14));
    V.code = (uint8_t)((V.code & 0x03) | ((v >> 2) & 0x3C));
    if ((V.code & 0x20) && (V.reg[1] & 0x10)) {
        switch (V.reg[23] >> 6) {
        case 0: case 1: dma_68k(); break;
        case 2: V.fill_pending = 1; break;
        case 3: dma_copy(); break;
        }
    }
}

uint16_t vdp_read_data(void) {
    V.pending = 0;
    uint16_t r = 0;
    switch (V.code & 0x0F) {
    case 0: r = (uint16_t)((V.vram[V.addr & 0xFFFE] << 8) | V.vram[(V.addr & 0xFFFE) | 1]); break;
    case 4: { int i = (V.addr >> 1) & 63; r = i < 40 ? V.vsram[i] : V.vsram[0]; break; }
    case 8: r = V.cram[(V.addr >> 1) & 63]; break;
    default: r = 0; break;
    }
    V.addr += V.reg[15];
    return r;
}

uint16_t vdp_read_status(void) {
    uint16_t s = 0x3600;   // FIFO empty + open bus bits
    if (V.vint_pending) s |= 0x80;
    if (V.sprite_ovf) s |= 0x40;
    if (V.sprite_col) s |= 0x20;
    if (V.odd) s |= 0x10;
    int vis_end = 224;
    if (V.line >= vis_end || !(V.reg[1] & 0x40)) s |= 0x08;
    int c = md_line_cyc();
    if (c < 0) c = 0;
    if (c > M68K_PER_LINE - 90) s |= 0x04;     // hblank (approx)
    V.pending = 0;
    V.sprite_ovf = V.sprite_col = 0;
    return s;
}

uint16_t vdp_read_hv(void) {
    if (V.hv_latched) return V.hv_latch;
    int c = md_line_cyc();
    if (c < 0) c = 0;
    if (c >= M68K_PER_LINE) c = M68K_PER_LINE - 1;
    int h;
    if (h40()) { h = c * 210 / M68K_PER_LINE; h = h <= 0xB6 ? h : h - 0xB7 + 0xE4; }
    else       { h = c * 171 / M68K_PER_LINE; h = h <= 0x93 ? h : h - 0x94 + 0xE9; }
    int vl = V.line;
    int v = vl <= 0xEA ? vl : vl - 0xEB + 0xE5;
    return (uint16_t)(((v & 0xFF) << 8) | (h & 0xFF));
}

// ------------------------------------------------------------------ renderer
// layer pixel bytes: bit6 = priority, bits5-4 palette, bits3-0 colour (0 = transparent)
#define M 16
static uint8_t lineA[M + 320 + M], lineB[M + 320 + M], lineS[320 + 16];
static uint16_t rankS[128], rankA[128], rankB[128];
static int ranks_ready;
static void ranks_init(void) {
    for (int v = 0; v < 128; v++) {
        int c = v & 15, pr = (v & 0x40) != 0, idx = v & 0x3F;
        rankS[v] = c ? (uint16_t)(((pr ? 6 : 3) << 8) | idx) : 0;
        rankA[v] = c ? (uint16_t)(((pr ? 5 : 2) << 8) | idx) : 0;
        rankB[v] = c ? (uint16_t)(((pr ? 4 : 1) << 8) | idx) : 0;
    }
    ranks_ready = 1;
}

static inline uint32_t pat_row(uint16_t entry, int row) {
    int tile = entry & 0x7FF;
    if (entry & 0x1000) row = 7 - row;
    const uint8_t *p = &V.vram[(tile * 32 + row * 4) & 0xFFFF];
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static inline void put8(uint8_t *dst, uint16_t entry, uint32_t bits) {
    if (!bits) { memset(dst, 0, 8); return; }
    uint8_t attr = (uint8_t)((((entry >> 15) & 1) << 6) | (((entry >> 13) & 3) << 4));
    if (entry & 0x0800) {
        for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)((bits >> (i * 4)) & 15); dst[i] = c ? (uint8_t)(attr | c) : 0; }
    } else {
        for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)((bits >> (28 - i * 4)) & 15); dst[i] = c ? (uint8_t)(attr | c) : 0; }
    }
}

static const int plane_cells[4] = { 32, 64, 32, 128 };

// draws the whole line of plane A (0) or B (1) into out[M + x]
static void render_plane(uint8_t *out, int width, int y, int plane) {
    int pw = plane_cells[V.reg[16] & 3];
    int ph = plane_cells[(V.reg[16] >> 4) & 3];
    if (pw == 128) ph = 32;
    else if (pw == 64 && ph == 128) ph = 64;
    uint32_t nt = plane == 0 ? (uint32_t)(V.reg[2] & 0x38) << 10 : (uint32_t)(V.reg[4] & 7) << 13;
    uint32_t hsb = (uint32_t)(V.reg[13] & 0x3F) << 10;
    int hsoff;
    switch (V.reg[11] & 3) {
    case 0: hsoff = 0; break;
    case 1: hsoff = (y & 7) * 4; break;
    case 2: hsoff = (y & ~7) * 4; break;
    default: hsoff = y * 4; break;
    }
    uint32_t ha = (hsb + hsoff + plane * 2) & 0xFFFF;
    int hs = ((V.vram[ha] << 8) | V.vram[ha + 1]) & 0x3FF;
    int wmask = pw * 8 - 1, hmask = ph * 8 - 1;
    int col2 = (V.reg[11] & 4) != 0;
    int fine = hs & 7;
    int vs = V.vsram[plane];
    int py = (y + vs) & hmask;
    uint32_t rowbase = nt + (uint32_t)((py >> 3) * pw) * 2;
    for (int sx = fine - 8; sx < width; sx += 8) {
        int px = (sx - hs) & wmask;
        if (col2) {
            int vcol = sx < 0 ? 0 : sx >> 4;
            vs = V.vsram[(vcol * 2 + plane) % 40];
            py = (y + vs) & hmask;
            rowbase = nt + (uint32_t)((py >> 3) * pw) * 2;
        }
        uint32_t ea = (rowbase + (uint32_t)(px >> 3) * 2) & 0xFFFF;
        uint16_t entry = (uint16_t)((V.vram[ea] << 8) | V.vram[ea + 1]);
        put8(out + M + sx, entry, pat_row(entry, py & 7));
    }
}

static void render_window(uint8_t *out, int y, int x_from, int x_to) {
    int ww = h40() ? 64 : 32;
    uint32_t nt = h40() ? (uint32_t)(V.reg[3] & 0x3C) << 10 : (uint32_t)(V.reg[3] & 0x3E) << 10;
    int cy = y >> 3;
    for (int sx = x_from & ~7; sx < x_to; sx += 8) {
        int cx = sx >> 3;
        uint32_t ea = (nt + (uint32_t)(cy * ww + cx) * 2) & 0xFFFF;
        uint16_t entry = (uint16_t)((V.vram[ea] << 8) | V.vram[ea + 1]);
        put8(out + M + sx, entry, pat_row(entry, y & 7));
    }
}

static void render_sprites(uint8_t *out, int width, int y) {
    memset(out, 0, (size_t)width);
    uint32_t sat = h40() ? (uint32_t)(V.reg[5] & 0x7E) << 9 : (uint32_t)(V.reg[5] & 0x7F) << 9;
    int maxspr = h40() ? 80 : 64;
    int maxline = h40() ? 20 : 16;
    int maxpix = h40() ? 320 : 256;
    int link = 0, count = 0, online = 0, pix = 0, masked = 0, had_nonzero_x = 0;
    do {
        uint32_t e = (sat + link * 8) & 0xFFFF;
        const uint8_t *p = &V.vram[e];
        int sy = ((p[0] << 8) | p[1]) & 0x3FF;
        int vsz = (p[2] & 3) + 1, hsz = ((p[2] >> 2) & 3) + 1;
        int nlink = p[3] & 0x7F;
        uint16_t attr = (uint16_t)((p[4] << 8) | p[5]);
        int sx = ((p[6] << 8) | p[7]) & 0x1FF;
        int row = y + 128 - sy;
        if (row >= 0 && row < vsz * 8) {
            if (++online > maxline) { V.sprite_ovf = 1; break; }
            if (sx == 0) { if (had_nonzero_x) masked = 1; }
            else had_nonzero_x = 1;
            int x0 = sx - 128;
            int vf = (attr >> 12) & 1, hf = (attr >> 11) & 1;
            int r = vf ? vsz * 8 - 1 - row : row;
            int tile_y = r >> 3, ry = r & 7;
            uint8_t a = (uint8_t)(((attr >> 15) & 1) << 6 | ((attr >> 13) & 3) << 4);
            for (int c = 0; c < hsz; c++) {
                if (pix >= maxpix) { V.sprite_ovf = 1; break; }
                pix += 8;
                if (masked) continue;
                int tc = hf ? hsz - 1 - c : c;
                int tile = (attr + tc * vsz + tile_y) & 0x7FF;
                const uint8_t *q = &V.vram[(tile * 32 + ry * 4) & 0xFFFF];
                uint32_t bits = ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3];
                int bx = x0 + c * 8;
                for (int i = 0; i < 8; i++) {
                    int x = bx + i;
                    if ((unsigned)x >= (unsigned)width) continue;
                    int col = hf ? (bits >> (i * 4)) & 15 : (bits >> (28 - i * 4)) & 15;
                    if (!col) continue;
                    if (out[x]) { V.sprite_col = 1; continue; }
                    out[x] = (uint8_t)(a | col);
                }
            }
            if (pix >= maxpix) break;
        }
        link = nlink;
    } while (link && ++count < maxspr);
}

// ------------------------------------------------------------------ the fast way: 4 pixels at a time
// line pixel: 0 = backdrop, else bit 6 = priority, bits 5-0 = colour. Planes are laid over each other as they
// are drawn, sprites come last. Not for shadow/highlight mode.
typedef uint32_t __attribute__((packed, may_alias)) u32u;
static uint16_t exp2[256], exp2f[256];     // two pixels -> two bytes, and mirrored
static uint8_t L[M + 320 + M];
static void fast_init(void) {
    for (int i = 0; i < 256; i++) { exp2[i] = (uint16_t)(i >> 4 | (i & 15) << 8); exp2f[i] = (uint16_t)((i & 15) | i >> 4 << 8); }
}
#define NZ(v) (((((v) + 0x7F7F7F7Fu) & 0x80808080u) >> 7) * 255u)          // 0xFF where the pixel is not 0
#define HI(v) ((((v) & 0x40404040u) >> 6) * 255u)                          // 0xFF where the pixel has priority
static inline void over8(uint8_t *d, uint16_t entry, const uint8_t *p) {
    if (!*(const u32u *)p) return;
    uint32_t a, b, at = ((entry >> 9 & 0x40u) | (entry >> 9 & 0x30u)) * 0x01010101u;
    if (entry & 0x0800) { a = exp2f[p[3]] | (uint32_t)exp2f[p[2]] << 16; b = exp2f[p[1]] | (uint32_t)exp2f[p[0]] << 16; }
    else { a = exp2[p[0]] | (uint32_t)exp2[p[1]] << 16; b = exp2[p[2]] | (uint32_t)exp2[p[3]] << 16; }
    u32u *o = (u32u *)d;
    if (a) { uint32_t m = NZ(a), v = o[0]; if (!(entry & 0x8000)) m &= ~HI(v); o[0] = (v & ~m) | ((a | at) & m); }
    if (b) { uint32_t m = NZ(b), v = o[1]; if (!(entry & 0x8000)) m &= ~HI(v); o[1] = (v & ~m) | ((b | at) & m); }
}
static inline const uint8_t *pat_ptr(uint16_t entry, int row) { return &V.vram[(entry & 0x7FF) * 32 + (entry & 0x1000 ? 7 - row : row) * 4]; }
static inline uint16_t vent(uint32_t a) { return (uint16_t)rd16(&V.vram[a & 0xFFFE]); }
static void fast_plane(int from, int to, int y, int plane) {
    int pw = plane_cells[V.reg[16] & 3], ph = plane_cells[(V.reg[16] >> 4) & 3];
    if (pw == 128) ph = 32; else if (pw == 64 && ph == 128) ph = 64;
    uint32_t nt = plane == 0 ? (uint32_t)(V.reg[2] & 0x38) << 10 : (uint32_t)(V.reg[4] & 7) << 13;
    static const uint8_t hm[4] = { 0, 7, 0xF8, 0xFF };
    int hs = vent(((uint32_t)(V.reg[13] & 0x3F) << 10) + (uint32_t)(y & hm[V.reg[11] & 3]) * 4 + (uint32_t)plane * 2) & 0x3FF;
    int wmask = pw - 1, hmask = ph * 8 - 1, col2 = V.reg[11] & 4;
    int py = (y + V.vsram[plane]) & hmask;
    uint32_t row = nt + (uint32_t)((py >> 3) * pw) * 2;
    int sx = (hs & 7) - 8; if (sx < from - 7) sx += (from - sx) & ~7;
    for (int cx = (sx - hs) >> 3; sx < to; sx += 8, cx++) {
        if (col2) { py = (y + V.vsram[((sx < 0 ? 0 : sx >> 4) * 2 + plane) % 40]) & hmask; row = nt + (uint32_t)((py >> 3) * pw) * 2; }
        uint16_t e = vent(row + (uint32_t)(cx & wmask) * 2);
        over8(L + M + sx, e, pat_ptr(e, py & 7));
    }
}
static void fast_window(int y, int from, int to) {
    uint32_t nt = (h40() ? (uint32_t)(V.reg[3] & 0x3C) << 10 : (uint32_t)(V.reg[3] & 0x3E) << 10) + (uint32_t)((y >> 3) * (h40() ? 64 : 32)) * 2;
    for (int sx = from; sx < to; sx += 8) { uint16_t e = vent(nt + (uint32_t)(sx >> 3) * 2); over8(L + M + sx, e, pat_ptr(e, y & 7)); }
}
static struct { int16_t top, sx; uint16_t attr; uint8_t v, h; } spr[80];
static int nspr;
static void sprite_list(void) {            // follows the links once a frame, or after a change
    uint32_t sat = h40() ? (uint32_t)(V.reg[5] & 0x7E) << 9 : (uint32_t)(V.reg[5] & 0x7F) << 9;
    int maxspr = h40() ? 80 : 64, link = 0;
    nspr = 0; sat_dirty = 0;
    do {
        const uint8_t *p = &V.vram[(sat + (uint32_t)link * 8) & 0xFFFF];
        spr[nspr].top = (int16_t)((rd16(p) & 0x3FF) - 128); spr[nspr].v = (uint8_t)((p[2] & 3) + 1); spr[nspr].h = (uint8_t)((p[2] >> 2 & 3) + 1);
        spr[nspr].attr = (uint16_t)rd16(p + 4); spr[nspr].sx = (int16_t)(rd16(p + 6) & 0x1FF);
        link = p[3] & 0x7F;
    } while (++nspr < maxspr && link);
}
static void fast_sprites(int width, int y) {
    int maxline = h40() ? 20 : 16, pix = 0, online = 0, masked = 0, nonzero_x = 0, any = 0;
    static uint8_t SL[M * 3 + 320 + M * 3];   // sprites may hang over both edges
    #define SB (SL + M * 2)
    for (int k = 0; k < nspr; k++) {
        int row = y - spr[k].top, vs = spr[k].v, hz = spr[k].h;
        if ((unsigned)row >= (unsigned)(vs * 8)) continue;
        if (++online > maxline) { V.sprite_ovf = 1; break; }
        if (spr[k].sx == 0) { if (nonzero_x) masked = 1; } else nonzero_x = 1;
        int x = spr[k].sx - 128; uint16_t attr = spr[k].attr;
        if (attr & 0x1000) row = vs * 8 - 1 - row;
        uint32_t at = ((attr >> 9 & 0x40u) | (attr >> 9 & 0x30u)) * 0x01010101u;
        for (int c = 0; c < hz; c++, x += 8) {
            if (pix >= width) { V.sprite_ovf = 1; break; }
            pix += 8;
            if (masked || x <= -8 || x >= width) continue;
            const uint8_t *p = &V.vram[((attr + (attr & 0x800 ? hz - 1 - c : c) * vs + (row >> 3)) & 0x7FF) * 32 + (row & 7) * 4];
            if (!*(const u32u *)p) continue;
            if (!any) { any = 1; memset(SL, 0, sizeof SL); }
            uint32_t w[2]; u32u *o = (u32u *)(SB + x);
            if (attr & 0x800) { w[0] = exp2f[p[3]] | (uint32_t)exp2f[p[2]] << 16; w[1] = exp2f[p[1]] | (uint32_t)exp2f[p[0]] << 16; }
            else { w[0] = exp2[p[0]] | (uint32_t)exp2[p[1]] << 16; w[1] = exp2[p[2]] | (uint32_t)exp2[p[3]] << 16; }
            for (int i = 0; i < 2; i++) if (w[i]) {
                uint32_t v = o[i], m = NZ(w[i]), t = NZ(v);
                if (m & t) V.sprite_col = 1;
                o[i] = v | ((w[i] | at) & m & ~t);
            }
        }
        if (pix >= width) break;
    }
    if (!any) return;
    const u32u *s = (const u32u *)SB; u32u *d = (u32u *)(L + M);
    for (int i = 0; i < width / 4; i++) {
        uint32_t a = s[i]; if (!a) continue;
        uint32_t v = d[i], m = NZ(a) & (HI(a) | ~HI(v));
        d[i] = (v & ~m) | (a & m);
    }
}
static void fast_line(int y, int width, uint16_t *dst) {
    if (!exp2[1]) fast_init();
    if (sat_dirty || y == 0) sprite_list();
    memset(L, 0, sizeof L);
    fast_plane(0, width, y, 1);
    int wvp = (V.reg[18] & 0x1F) * 8, wdown = V.reg[18] & 0x80;
    if (wdown ? y >= wvp : y < wvp) fast_window(y, 0, width);
    else {
        int whp = (V.reg[17] & 0x1F) * 16; if (whp > width) whp = width;
        if (!whp && !(V.reg[17] & 0x80)) fast_plane(0, width, y, 0);
        else {                              // both on one line: plane A must not show under the window
            static uint8_t keep[M + 320 + M]; memcpy(keep, L, sizeof L);
            int a0 = V.reg[17] & 0x80 ? 0 : whp, a1 = V.reg[17] & 0x80 ? whp : width;
            fast_plane(0, width, y, 0);
            if (a0) memcpy(L + M, keep + M, (size_t)a0);
            if (a1 < width) memcpy(L + M + a1, keep + M + a1, (size_t)(width - a1));
            if (a0) fast_window(y, 0, a0);
            if (a1 < width) fast_window(y, a1, width);
        }
    }
    fast_sprites(width, y);
    static uint16_t pal[128];
    if (pal_dirty) { pal_dirty = 0; memcpy(pal, pal565, sizeof pal565); memcpy(pal + 64, pal565, sizeof pal565); }
    pal[0] = pal565[V.reg[7] & 63];
    const uint8_t *q = L + M; uint32_t *o = (uint32_t *)(void *)dst;
    for (int x = 0; x < width; x += 4, q += 4, o += 2) {
        uint32_t v = *(const uint32_t *)(const void *)q;
        o[0] = pal[v & 0xFF] | (uint32_t)pal[v >> 8 & 0xFF] << 16; o[1] = pal[v >> 16 & 0xFF] | (uint32_t)pal[v >> 24] << 16;
    }
}

int g_vdp_check, g_vdp_bad;                // PC build: draw every line both ways and compare
static void slow_line(int y, int width, uint16_t *dst, uint16_t backdrop) {
    render_plane(lineB, width, y, 1);
    int wvp = (V.reg[18] & 0x1F) * 8, wdown = V.reg[18] & 0x80;
    int in_win_v = wdown ? (y >= wvp) : (y < wvp);
    if (in_win_v) {
        render_window(lineA, y, 0, width);
    } else {
        int whp = (V.reg[17] & 0x1F) * 16, wright = V.reg[17] & 0x80;
        if (whp > width) whp = width;
        render_plane(lineA, width, y, 0);
        if (wright) { if (whp < width) render_window(lineA, y, whp, width); }
        else if (whp > 0) render_window(lineA, y, 0, whp);
    }
    render_sprites(lineS, width, y);
    const uint8_t *A = lineA + M, *B = lineB + M, *Sp = lineS;
    if (!(V.reg[12] & 0x08)) {
        for (int x = 0; x < width; x++) {
            uint16_t m = rankS[Sp[x] & 0x7F], t = rankA[A[x] & 0x7F];
            if (t > m) m = t;
            t = rankB[B[x] & 0x7F];
            if (t > m) m = t;
            dst[x] = m ? pal565[m & 63] : backdrop;
        }
    } else {
        for (int x = 0; x < width; x++) {
            uint8_t a = A[x], b = B[x], s = Sp[x];
            uint16_t ms = rankS[s & 0x7F], mp = rankA[a & 0x7F], t = rankB[b & 0x7F];
            if (t > mp) mp = t;                 // best plane pixel
            int shadow = !((a | b) & 0x40);
            int pidx = mp ? (mp & 63) : (V.reg[7] & 63);
            if (ms > mp && (s & 0x3F) == 0x3E) { dst[x] = shadow ? pal565[pidx] : pal565_hi[pidx]; continue; }
            if (ms > mp && (s & 0x3F) == 0x3F) { dst[x] = pal565_sh[pidx]; continue; }
            if (ms > mp) {
                int idx = s & 0x3F;
                dst[x] = ((s & 0x40) || (s & 0x0F) == 0x0E) ? pal565[idx] : (shadow ? pal565_sh[idx] : pal565[idx]);
                continue;
            }
            dst[x] = shadow ? pal565_sh[pidx] : pal565[pidx];
        }
    }
    if (V.reg[0] & 0x20) for (int x = 0; x < 8; x++) dst[x] = backdrop;
}
int g_skip_render;
void vdp_render_line(int y) {
    if (g_skip_render) return;
    if (!ranks_ready) ranks_init();
    int width = h40() ? 320 : 256;
    g_fb_width = width;
    uint16_t *dst = g_fb[y] + (320 - width) / 2;
    if (width != 320) {
        for (int x = 0; x < (320 - width) / 2; x++) { g_fb[y][x] = 0; g_fb[y][319 - x] = 0; }
    }
    uint16_t backdrop = pal565[V.reg[7] & 63];
    if (!(V.reg[1] & 0x40)) {
        for (int x = 0; x < width; x++) dst[x] = backdrop;
        return;
    }
    if (!(V.reg[12] & 0x08)) {
        fast_line(y, width, dst);
        if (V.reg[0] & 0x20) for (int x = 0; x < 8; x++) dst[x] = backdrop;
        if (!g_vdp_check) return;
        static uint16_t cmp[320]; memcpy(cmp, dst, (size_t)width * 2);
        slow_line(y, width, dst, backdrop);
        if (memcmp(cmp, dst, (size_t)width * 2)) g_vdp_bad++;
        return;
    }
    slow_line(y, width, dst, backdrop);
}
