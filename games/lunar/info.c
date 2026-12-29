// Lunar: The Silver Star - the pages of the bottom screen, and what is on screen (for START = skip dialogue).
// Everything is read from the game's memory; nothing is ever written to it.
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "md.h"
#include "rpg.h"
#include "guide.h"
#include "guide_data.h"

static unsigned r8(unsigned a) { return S.ram[a & 0xFFFF]; }
static unsigned r16(unsigned a) { return r8(a) << 8 | r8(a + 1); }
static unsigned r32(unsigned a) { return r16(a) << 16 | r16(a + 2); }
static unsigned p16(const uint8_t *p) { return (unsigned)(p[0] << 8 | p[1]); }

// ---------------------------------------------------------------- what is going on, read from the return addresses on the game's stack
#define T_FIELD 16
#define T_BATTLE 32
static int look(void) {
    unsigned sp = main_cpu_sp();
    if (sp < 0xFFF000 || sp >= 0xFFFD00) return TALK_NONE;         // starting up
    int wait = 0, page = 0, event = 0, module = 0, battle = 0, list = 0, walk = 0;
    unsigned end = 0xFF0000 | r16(0xE6FE);                         // where the stack starts while walking around
    if (end < 0xFFFC00 || end > 0xFFFCFE || end <= sp) end = 0xFFFCFE;
    for (unsigned a = sp & ~1u; a < end; a += 2) {
        unsigned r = r32(a);
        if (r >> 16 != 0xFF && r >> 16 != 0x23) continue;
        switch (r) {
            case 0xFF0506: list = 1; break;                        // a list with a cursor
            case 0xFF0548: case 0xFF056C: wait = 1; break;         // waits for any button
            case 0xFF2578: case 0xFF25C0: page = 1; break;         // text box
            case 0xFF5690: walk = 1; break;
            case 0xFF562C: case 0xFF5B16: case 0xFF5898: case 0xFF55D8: event = 1; break;   // an event of the map, or a map being loaded
        }
        if (r >= 0xFF55DC && r <= 0xFF5612) return TALK_NONE | T_FIELD;      // main loop: walking around
        if (r >= 0xFF005C && r <= 0xFF0084) event = 1;             // another part of the world is read from the disc
        if (r >= 0xFF6414 && r <= 0xFF6474) battle = 1;
        if (r >= 0x23C000 && r < 0x240000) module = 1;
    }
    battle *= T_BATTLE;
    if (list) return TALK_CHOICE | battle;
    if (wait) return TALK_WAIT | battle;
    if (page) return TALK_BUSY | battle;
    if (event && module && !battle) return TALK_SCENE;
    return event ? TALK_EVENT | battle : walk ? TALK_NONE | T_FIELD : TALK_NONE | battle;
}
int info_talk(void) { return look() & 15; }

// ---------------------------------------------------------------- the copy the pages are drawn from
#define NAMES 0x9D6
#define MAXBLK 33000
typedef struct { uint8_t id, level, item[8], spell[24]; uint16_t hp, hpm, mp, mpm; uint32_t exp; int32_t next; } Who;
typedef struct { uint8_t row_hi, id; uint16_t row, col; } Dot;
static struct {
    int ok, n, area, ndot;
    uint32_t silver;
    Who who[9];
    uint8_t bag[32];
    uint16_t row, col, dir, danger;                                // danger: monsters can appear here
    int goal, mapid, serial;                                       // what comes next in the story; serial counts changes of the map
    int battle, nfoe; struct { uint8_t kind; uint16_t hp, hpm; } foe[8];
} I;
static Dot dots[56];
static uint8_t names[NAMES]; static int have_names;                // names of spells and items
static uint8_t foe_name[64][20];                                   // read from the battle's program
static uint16_t face[14][32 * 32]; static uint8_t have_face[14];
#define SIZES 8
static const uint8_t size_of[SIZES] = { 16, 12, 8, 6, 4, 3, 2, 1 };        // a block's pictures, so many pixels wide ...
static const uint16_t pic_at[SIZES] = { 0, 256, 400, 464, 500, 516, 525, 529 };    // ... and where each starts
#define PICS 530
static struct {
    int ok, bad, rows, cols, mode;
    uint8_t light5[32], light6[64];                                // dark caves are shown brighter than they are
    unsigned map, meta, off, key;
    uint8_t blk[MAXBLK * 2];
    int r0, c0, r1, c1;                                            // the part of the map that is not empty
    uint16_t b[512][PICS], a[256][PICS]; uint8_t al[256][PICS], wa[256], wb[512];    // each 16 x 16 block, back and front layer, in all sizes, one
                                                                   // after the other; al: how much of a point the front layer covers (0..4)
} M;
static int zoom, sel = -1;

static uint16_t col565(unsigned w) { return (uint16_t)((w >> 1 & 7) * 36 >> 3 << 11 | ((w >> 5 & 7) * 36 >> 2) << 5 | (w >> 9 & 7) * 36 >> 3); }
static void read_faces(void) {                                     // 32 x 32 pixels, tiles in columns, third palette
    for (int k = 0; k < 14; k++) for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
        unsigned t = (unsigned)(x >> 3) * 4 + (unsigned)(y >> 3), b = C.prg[0x18010 + (14 + k) * 512 + t * 32 + (unsigned)(y & 7) * 4 + (unsigned)(x >> 1 & 3)];
        b = x & 1 ? b & 15 : b >> 4;
        face[k][y * 32 + x] = col565(r16(0xA370 + 64 + b * 2));
    }
}
// the pictures of one 16 x 16 block of a layer
static void shrink(unsigned meta, uint16_t *out, uint8_t *cover, uint8_t *wall) {       // wall: a bit for each 8 x 8 cell one cannot enter
    static const uint8_t from[SIZES] = { 0, 0, 0, 1, 2, 3, 4, 6 }; static const uint16_t full[SIZES] = { 1, 16, 4, 64, 16, 256, 64, 256 };    // made from which size; most a point can sum up to
    static uint16_t sum[SIZES][256][4]; uint16_t color[2][16];             // red, green, blue (0..7 each), seen; summed up on the way to the smaller pictures
    for (int i = 0; i < 32; i++) color[i >> 4][i & 15] = (uint16_t)r16(0xA370 + (unsigned)i * 2);
    *wall = 0;
    for (int t = 0; t < 4; t++) {
        uint8_t b2[2]; main_read(b2, M.meta + meta * 8 + (unsigned)t * 2, 2); unsigned w = p16(b2);
        if (w & 0x4000) *wall |= (uint8_t)(1 << t);
        const uint8_t *g = &V.vram[(w & 0x3FF) * 32]; const uint16_t *pal = color[w >> 13 & 1];        // bits 10 and 14 are the game's own flags
        for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
            int yy = w & 0x1000 ? 7 - y : y, xx = w & 0x800 ? 7 - x : x, o = ((t >> 1) * 8 + y) * 16 + (t & 1) * 8 + x;
            unsigned v = g[yy * 4 + (xx >> 1)]; v = xx & 1 ? v & 15 : v >> 4;
            unsigned c = pal[v]; uint16_t *q = sum[0][o];
            if (v) { q[0] = c >> 1 & 7; q[1] = c >> 5 & 7; q[2] = c >> 9 & 7; q[3] = 1; out[o] = col565(c); cover[o] = 4; }
            else { memset(q, 0, 8); out[o] = 0; cover[o] = 0; }
        }
    }
    for (int k = 1; k < SIZES; k++) {                              // always four points into one, for 12 out of 16 with these weights:
        static const uint8_t part[3][2] = { { 3, 1 }, { 2, 2 }, { 1, 3 } };
        int to = size_of[k], w = size_of[from[k]]; uint16_t (*in)[4] = sum[from[k]]; uint16_t *o = out + pic_at[k]; uint8_t *co = cover + pic_at[k];
        for (int y = 0; y < to; y++) for (int x = 0; x < to; x++) {
            uint16_t *q = sum[k][y * to + x];
            if (k == 1) {
                const uint16_t *a = in[(y / 3 * 4 + y % 3) * w + x / 3 * 4 + x % 3], *b = a + w * 4; unsigned x0 = part[x % 3][0], x1 = part[x % 3][1], y0 = part[y % 3][0], y1 = part[y % 3][1];
                for (int i = 0; i < 4; i++) q[i] = (uint16_t)((a[i] * x0 + a[i + 4] * x1) * y0 + (b[i] * x0 + b[i + 4] * x1) * y1);
            } else {
                const uint16_t *a = in[y * 2 * w + x * 2], *b = a + w * 4;
                for (int i = 0; i < 4; i++) q[i] = (uint16_t)(a[i] + a[i + 4] + b[i] + b[i + 4]);
            }
            *o++ = q[3] ? (uint16_t)(q[0] * 36u / q[3] >> 3 << 11 | (q[1] * 36u / q[3] >> 2) << 5 | q[2] * 36u / q[3] >> 3) : 0;
            *co++ = (uint8_t)((q[3] * 4u + full[k] / 2) / full[k]);
        }
    }
}
static void blocks(const uint8_t *p, unsigned *front, unsigned *back) {     // the two 16 x 16 blocks of a place on the map
    unsigned w = p16(p);
    if (M.mode) { *back = w >> 3 & 0xFF; *front = (w << 8 | w >> 8) >> 3 & 0xFF; }
    else { *front = (w << 7 | w >> 9) >> 3 & 0x7F; *back = w >> 3 & 0x1FF; }
}
static inline uint16_t blend(uint16_t b, uint16_t a, int al) {
    if (al >= 4) return a;
    if (!al) return b;
    return (uint16_t)(((b >> 11) * (4 - al) + (a >> 11) * al) >> 2 << 11 | ((b >> 5 & 63) * (4 - al) + (a >> 5 & 63) * al) >> 2 << 5 | ((b & 31) * (4 - al) + (a & 31) * al) >> 2);
}
static void content(void) {                                        // cut off the black rows and columns around a place
    M.r0 = M.rows; M.c0 = M.cols; M.r1 = M.c1 = 0; unsigned sum = 0, n = 0;
    for (int r = 0; r < M.rows; r++) for (int c = 0; c < M.cols; c++) {
        unsigned f, k; blocks(M.blk + (r * M.cols + c) * 2, &f, &k);
        if (!(M.b[k][PICS - 1] | (M.al[f][PICS - 1] ? M.a[f][PICS - 1] : 0))) continue;
        unsigned v = blend(M.b[k][PICS - 1], M.a[f][PICS - 1], M.al[f][PICS - 1]); sum += (v >> 11) * 2 + (v >> 5 & 63) * 2 + (v & 31); n++;
        if (r < M.r0) M.r0 = r;
        if (r >= M.r1) M.r1 = r + 1;
        if (c < M.c0) M.c0 = c;
        if (c >= M.c1) M.c1 = c + 1;
    }
    unsigned mean = n ? sum / n : 45, by = mean >= 45 ? 16 : mean < 18 ? 40 : 45 * 16 / mean;       // out of 219; towns have 30 to 60, dark caves 6 to 15
    for (unsigned i = 0; i < 64; i++) { unsigned v = i * by / 16; M.light6[i] = (uint8_t)(v > 63 ? 63 : v); v = i * by / 16; if (i < 32) M.light5[i] = (uint8_t)(v > 31 ? 31 : v); }
    if (M.r1 <= M.r0) { M.r0 = M.c0 = 0; M.r1 = M.rows; M.c1 = M.cols; }
}
static uint8_t want[768]; static int nwant, twice;                // blocks to read: 0 no, 1 yes, 2 done; twice: polls until everything is looked at again
static void mark(const uint8_t *p, int n) {                        // the blocks these places of the map use
    for (; n--; p += 2) { unsigned f, k; blocks(p, &f, &k); if (!want[f]) { want[f] = 1; nwant++; } if (!want[256 + k]) { want[256 + k] = 1; nwant++; } }
}
static void read_blocks(int max) {
    static uint8_t dummy[PICS];
    for (int i = 0; i < 768 && nwant && max; i++) if (want[i] == 1) {
        if (i < 256) shrink((unsigned)i, M.a[i], M.al[i], &M.wa[i]); else shrink((unsigned)(i - 256) + (M.mode ? M.off : 0), M.b[i - 256], dummy, &M.wb[i - 256]);
        want[i] = 2; nwant--; max--;
    }
}
static unsigned map_key(void) { return r16(0xE5E0) >> 8 | r8(0xE5EB) << 8 | (r32(0xB4AC) & 0x3FFFF) << 14; }
static int map_poll(void) {
    unsigned key = map_key(); int again = 0;
    if (M.ok && twice && !--twice && !M.bad) again = 1;            // once more a little later, in case something came late
    if (key != M.key || again) {
        if (key != M.key) { M.ok = 0; twice = 0; }
        M.key = key; M.rows = (int)r16(0xB47C); M.cols = (int)r16(0xB47E);
        M.map = r32(0xB4AC); M.meta = r32(0xB9A2); M.mode = r16(0xB99E) != 0; M.off = r16(0xB9A0) / 8;
        M.bad = M.rows < 1 || M.cols < 1 || M.rows > 1000 || M.cols > 1000 || M.rows * M.cols > MAXBLK || M.off > 0x2000;
        if (M.bad) { M.ok = 0; return 0; }
        main_read(M.blk, M.map, (unsigned)(M.rows * M.cols) * 2);
        memset(want, 0, sizeof want); nwant = 0; mark(M.blk, M.rows * M.cols);
    }
    if (M.bad) return 0;
    if (nwant) {
        read_blocks(25); info_soon = nwant > 0;                    // about 3 ms each time, a place is there after 5 to 15 pictures
        if (nwant) return 0;
        content(); if (!M.ok) { M.ok = 1; twice = 45; read_faces(); memset(have_face, 1, sizeof have_face); }
        return 1;
    }
    static unsigned t;                                             // doors, chests, bridges: look at the rows around the player now and then
    if (++t % 8 == 0) {
        int r = (int)(I.row / 2) - 12 + (int)(t / 8 % 25); uint8_t l[2048], *o = M.blk + r * M.cols * 2;
        if (r >= 0 && r < M.rows) {
            main_read(l, M.map + (unsigned)(r * M.cols) * 2, (unsigned)M.cols * 2);
            if (memcmp(l, o, (size_t)M.cols * 2)) { memcpy(o, l, (size_t)M.cols * 2); mark(o, M.cols); return !nwant; }
        }
    }
    return 0;
}
// the names stand in the battle's program, one after the other, behind the table with the monsters' values. Every region has its
// own program with its own few names, so look again when it is another one.
static unsigned foe_code; static uint8_t foe_mark[26];
static unsigned foe_table(unsigned at) {
    uint8_t b[6]; main_read(b, at, 6);
    if (b[0] != 0xC0 || b[1] != 0xFC || b[3] != 0x16 || b[4] != 0x41 || b[5] != 0xFA) return 0;     // mulu #22,d0; lea table(pc),a0
    unsigned t = at + 6; main_read(b, t, 2); t += (unsigned)(int16_t)p16(b);
    main_read(b, t - 4, 4); t = (p16(b) << 16 | p16(b + 2)) + 2;
    return t < 0x230000 || t > 0x23F000 ? 0 : t;
}
static int read_foe_names(void) {                                  // 1: new names
    static unsigned at = 0x230000; uint8_t b[26]; unsigned t = 0;
    if (foe_code) {
        t = foe_table(foe_code);
        if (t) { main_read(b, t - 2, 26); if (!memcmp(b, foe_mark, 26)) return 0; }
        else { foe_code = 0; memset(foe_name, 0, sizeof foe_name); return 1; }
    }
    for (int k = 0; k < 1500 && !t; k++) {
        if (main_peek(at) == 0xC0 && (t = foe_table(at)) != 0) { foe_code = at; at = 0x230000; break; }
        if ((at += 2) >= 0x23CFF0) at = 0x230000;
    }
    if (!t) return 0;
    main_read(foe_mark, t - 2, 26); memset(foe_name, 0, sizeof foe_name);
    int last = (int)p16(foe_mark);                                 // number of the last name
    for (int i = 0; i <= last && i < 64 && t < 0x23FF00; i++) {
        int n = 0; uint8_t c;
        while ((c = (uint8_t)main_peek(t++)) != 0 && t < 0x23FFF0) if (c >= 32 && c < 127 && n < 19) { foe_name[i][n] = n && foe_name[i][n - 1] != ' ' ? (uint8_t)tolower(c) : c; n++; }
    }
    return 1;
}
static int person(unsigned id) { for (int k = 0; k < I.n; k++) if (I.who[k].id == id) return 1; return 0; }
static int has_item(unsigned n) {
    for (int i = 0; i < 32; i++) if (I.bag[i] == n) return 1;
    for (int k = 0; k < I.n; k++) for (int i = 0; i < 8; i++) if (I.who[k].item[i] == n) return 1;
    return 0;
}
static int next_goal(void) {                                       // the first one not done behind the last flag that is set
    int n = (int)(sizeof g_goal / sizeof *g_goal), i = n;
    #define DONE(G) (g_goal[G].kind == 'f' ? r8(0xE5FA + g_goal[G].n / 8) >> (g_goal[G].n % 8) & 1 : g_goal[G].kind == 'i' ? (unsigned)has_item(g_goal[G].n) : (unsigned)person(g_goal[G].n))
    while (i > 0 && !(g_goal[i - 1].proves && DONE(i - 1))) i--;
    while (i < n && DONE(i)) i++;
    return i < n ? i : -1;
}
static int read_foes(void) {
    I.nfoe = 0; memset(I.foe, 0, sizeof I.foe);
    for (unsigned k = 0; k < 8; k++) {
        unsigned a = 0xCAD6 + k * 0x40, hp = r16(a), m = r16(a + 2);
        if (!m || m > 30000 || hp > m || !hp) continue;            // beaten ones leave the list
        I.foe[I.nfoe].kind = (uint8_t)r8(a + 0xE); I.foe[I.nfoe].hp = (uint16_t)hp; I.foe[I.nfoe++].hpm = (uint16_t)m;
    }
    return I.nfoe ? read_foe_names() : 0;
}
int info_poll(void) {
    static uint32_t last; static int was; uint32_t h = 2166136261u;
    int n = (int)r8(0xE5EE), t = look(); info_soon = 0;
    if (n < 1 || n > 10 || r8(0xE5EF) > 10) { int c = I.ok; was = 0; I.ok = 0; M.key = 0; M.ok = 0; return c; }
    I.n = 0;
    for (int k = 0; k < n && I.n < 9; k++) {
        unsigned id = r8(0xE5EF + (unsigned)k), a = 0xE300 + id * 0x40;
        if (!id || id > 10) continue;                              // 0 = Nall
        Who *w = &I.who[I.n++];
        w->id = (uint8_t)id; w->hp = (uint16_t)r16(a); w->hpm = (uint16_t)r16(a + 2); w->mp = (uint16_t)r16(a + 4); w->mpm = (uint16_t)r16(a + 6);
        w->level = (uint8_t)r8(a + 0x31); w->exp = r32(a + 0x32);
        for (unsigned i = 0; i < 8; i++) w->item[i] = (uint8_t)r8(a + 0x10 + i);
        for (unsigned i = 0; i < 24; i++) w->spell[i] = (uint8_t)r8(a + 0x18 + i);
        // points needed for the next level: the game's table in the sub CPU's memory
        const uint8_t *tb = &C.prg[0x2D900 + id * 4]; unsigned o = p16(tb); w->next = -1;
        if (o < 0x2700) { const uint8_t *e = tb + o; int d = w->level - (int)p16(e); if (d >= 0 && d < 100) { e += 2 + d * 14; uint32_t x = p16(e) << 16 | p16(e + 2); if (!(x >> 31)) w->next = x > w->exp ? (int32_t)(x - w->exp) : 0; } }
    }
    I.silver = r32(0xE5F6) & 0xFFFFFF;
    for (unsigned i = 0; i < 32; i++) I.bag[i] = (uint8_t)r8(0xE5C0 + i);
    I.goal = next_goal();
    // On the way through a door the game changes the numbers of the place long before the map itself. Until the player walks again,
    // the old place stays on the screen as a whole; the new one with a dot meant for the old map would be wrong.
    int talk = (t & 15) == TALK_WAIT || (t & 15) == TALK_BUSY || (t & 15) == TALK_CHOICE;
    if (talk && !(t & T_BATTLE) && M.key && M.key != map_key()) { M.ok = 0; M.key = 0; I.ok = 0; }      // a scene in another place, or a loaded slot
    if (t & T_FIELD || !I.ok) { I.area = (int)r8(0xE5EB); I.mapid = GMAP(I.area, (int)r8(0xE5E0)); }
    int c = 0;
    if (!have_names && main_peek(0x23D100) == 0 && main_peek(0x23D101) == 8 && main_peek(0x23D102) == 3 && main_peek(0x23D103) == 0xCE) { main_read(names, 0x23D100, NAMES); names[NAMES - 1] = 0; have_names = 1; c = 1; }
    I.battle = (t & T_BATTLE) != 0; I.nfoe = 0;
    if (I.battle) c |= read_foes();
    if (t & T_FIELD) {
        I.row = (uint16_t)r16(0xA3F8); I.col = (uint16_t)r16(0xA3FA); I.dir = (uint16_t)(r8(0xA404) & 3);
        I.ndot = 0; I.danger = r32(0xB4C4) != 0;
        for (unsigned k = 0, a = 0xA5F2; k < 56; k++, a += 0x40) if (r8(a) & 1 && r8(a + 5) & 0x80) { dots[I.ndot].row = (uint16_t)r16(a + 6); dots[I.ndot++].col = (uint16_t)r16(a + 8); }
        if (map_poll()) { I.serial++; c = 1; }
        if (was && !M.ok && !M.bad) return 0;                      // the new map comes with one of the next polls
    }
    for (const uint8_t *p = (const uint8_t *)&I; p < (const uint8_t *)(&I + 1); p++) h = (h ^ *p) * 16777619u;
    if (U.page == 0) for (int k = 0; k < I.ndot; k++) h = (h ^ dots[k].row ^ (uint32_t)dots[k].col << 16) * 16777619u;
    I.ok = 1;
    if (!was || h != last) { was = 1; last = h; c = 1; }
    return c;
}

// ---------------------------------------------------------------- drawing
const int info_pages = 2;
const char *const info_tab[] = { "Map", "Items" };
#define WHITE RPG_WHITE
#define GREY  RPG_GREY
#define GOLD  RPG_YELLOW
static const char *const who_name[11] = { "Nall", "Alex", "Luna", "Mia", "Jessica", "Nash", "Kyle", "Tempest", "Ramus", "Laike", "Ghaleon" };
static const uint8_t who_face[11] = { 0, 1, 4, 5, 7, 8, 9, 10, 11, 12, 13 };
static const struct { uint8_t area; const char *name; } place[] = {        // the towns are those of the game's own list of places
    { 0x28, "Burg" }, { 0x2A, "Saith" }, { 0x30, "Meribia" }, { 0x31, "Althena's Shrine" }, { 0x3C, "Vane" }, { 0x37, "Nanza" }, { 0x38, "Lann" }, { 0x40, "Iluk" },
    { 0x3E, "Reza" }, { 0x3F, "Meryod" }, { 0x32, "Damon's Spire" }, { 0x41, "Chamber of Wisdom" }, { 0x44, "Lyton" }, { 0x45, "Tamur" }, { 0x46, "Myght's Lab" },
    { 0x47, "Pao" }, { 0x4A, "Cadin" }, { 0x4C, "Talon Mine" }, { 0x4B, "Marke" }, { 0x4D, "Ruid" }, { 0x3A, "Goddess' Tower" }, { 0x39, "The Grindery" },
    { 0x2B, "White Dragon's Cave" }, { 0x2C, "Weird Woods" }, { 0x2D, "Sewer" }, { 0x2E, "Old Hag's House" }, { 0x2F, "Lighthouse" }, { 0x35, "Mel's Mansion" },
    { 0x36, "Island Cave" }, { 0x3B, "Ghaleon's Fortress" }, { 0x3D, "Cave of Trial" }, { 0x42, "Red Dragon's Cave" }, { 0x43, "Transmission Spring" },
    { 0x48, "Cave of Darkness" }, { 0x49, "Blue Dragon's Cave" }, { 0x4E, "Black Dragon's Cave" }, { 0x4F, "Crystal Tower" }, { 0x50, "Dark Fortress" },
    { 0x51, "Silver Spire" }, { 0x52, "Magic Guild" },
};
static const char *area_name(int area) { for (unsigned i = 0; i < sizeof place / sizeof *place; i++) if (place[i].area == area) return place[i].name; return NULL; }
static int on_world(void) { return M.ok && M.mode && M.rows > 130; }
static const char *place_name(void) {
    const char *n = area_name(I.area);
    if (on_world()) return "World map";
    if (I.mapid == GMAP(0x28, 9)) return "The spring";
    if (n) return n;
    return I.danger ? "Dungeon" : "Lunar";
}
static const char *name_of(int table, int n, char *out) {                  // table 0 spells, 1 items; numbers count from 1
    const uint8_t *p = names + p16(names + table * 2), *e = names + (table ? NAMES : 0x3CE); int k = 0;
    out[0] = 0;
    if (!have_names || !n) return out;
    while (n-- && p < e) p += strlen((const char *)p) + 1;                 // entry 0 is empty
    for (int cap = 1; p < e && *p && k < 23; p++) {
        if (*p < 32 || *p > 126) continue;
        out[k++] = (char)(cap ? toupper(*p) : tolower(*p)); cap = !isalpha(*p) && *p != '\'';
    }
    out[k] = 0; return out;
}
static void draw_people(void) {
    RpgMember m[5]; int n = I.n < 5 ? I.n : 5;
    for (int i = 0; i < n; i++) {
        const Who *w = &I.who[i];
        m[i] = (RpgMember){ who_name[w->id], w->level, w->hp, w->hpm, w->mp, w->mpm, w->hp ? NULL : "Down", have_face[0] ? face[who_face[w->id]] : NULL, 32, 32 };
    }
    rpg_party(m, n);
}
static void draw_foes(void) {
    RpgEnemy e[8]; char s[8][28];
    for (int i = 0; i < I.nfoe; i++) {
        int same = 0, no = 1;                                              // several of a kind: A, B, C
        for (int k = 0; k < I.nfoe; k++) if (k != i && I.foe[k].kind == I.foe[i].kind) { same = 1; no += k < i; }
        snprintf(s[i], sizeof s[i], same ? "%s %d" : "%s", foe_name[I.foe[i].kind & 63][0] ? (const char *)foe_name[I.foe[i].kind & 63] : "Enemy", no);
        e[i] = (RpgEnemy){ s[i], I.foe[i].hp, I.foe[i].hpm };
    }
    rpg_enemies(e, I.nfoe);
}
static void draw_person(const Who *w) {                                    // gear and spells, in the place of the map
    char s[48];
    ui_box(0, RPG_MY, RPG_MW, RPG_MH_FULL);
    ui_text(&font_14, 7, 20, who_name[w->id], WHITE);
    if (w->next >= 0) { snprintf(s, sizeof s, "Next level: %ld", (long)w->next); ui_text_r(&font_11, 194, 22, s, GREY); }
    ui_text(&font_11, 7, 38, "Carries", GOLD); ui_text(&font_11, 104, 38, "Magic", GOLD);
    for (int i = 0, k = 0; i < 8; i++) if (w->item[i]) ui_text(&font_11, 7, 52 + 14 * k++, name_of(1, w->item[i], s), WHITE);
    for (int i = 0, k = 0; i < 24 && k < 10; i++) if (w->spell[i]) ui_text(&font_11, 104, 52 + 14 * k++, name_of(0, w->spell[i], s), WHITE);
    ui_text_c(&font_11, RPG_MW / 2, 197, "Touch to go back", GREY);
}
static int item_page;
static void draw_items(void) {
    char s[48], t[32]; uint8_t done[32] = { 0 }; int k = 0, used = 0, kinds = 0;
    ui_box(0, RPG_MY, RPG_MW, RPG_MH_FULL);
    for (int i = 0; i < 32; i++) { int f = 0; for (int j = 0; j < i; j++) f |= I.bag[j] == I.bag[i]; used += I.bag[i] != 0; kinds += I.bag[i] && !f; }
    if (item_page * 11 >= kinds) item_page = 0;
    for (int i = 0; i < 32; i++) {
        if (!I.bag[i] || done[i]) continue;
        int n = 0, q = k++ - item_page * 11; for (int j = i; j < 32; j++) if (I.bag[j] == I.bag[i]) { done[j] = 1; n++; }
        if (q < 0 || q >= 11) continue;
        ui_text(&font_11, 7, 21 + q * 15, name_of(1, I.bag[i], t), WHITE);
        if (n > 1) { snprintf(s, sizeof s, "x%d", n); ui_text_r(&font_11, 194, 21 + q * 15, s, GOLD); }
    }
    if (!k) ui_text_c(&font_14, RPG_MW / 2, 100, "The satchel is empty", GREY);
    snprintf(s, sizeof s, kinds > 11 ? "%d of 32, touch for more" : "%d of 32", used); ui_text_r(&font_11, 194, 190, s, GREY);
}
// ---------------------------------------------------------------- the guide: where to go for the next step of the story
static GuideWay way;
static int same_map(int m) { for (unsigned i = 0; i < sizeof g_same / sizeof *g_same; i++) if (g_same[i].map == m) return g_same[i].as; return m; }
static void find_way(void) {
    static const GuideWorld world = { g_exit, sizeof g_exit / sizeof *g_exit, g_node, sizeof g_node / sizeof *g_node };
    static uint8_t blocked[GUIDE_CELLS]; static int goal = -2, serial = -1, map = -1;
    int m = same_map(I.mapid), fresh = 0;
    if (goal != I.goal) { goal = I.goal; guide_goal(&world, goal < 0 ? -1 : g_goal[goal].node); fresh = 1; }
    if (serial != I.serial || map != m || (way.trail && guide_lost(I.row, I.col))) { serial = I.serial; map = m; fresh = 1; }
    if (!fresh) return;
    int R = M.rows * 2, C2 = M.cols * 2;
    way = (GuideWay){ GUIDE_NONE, 0, 0, -1, -1, 0 };
    if (goal < 0 || R * C2 > GUIDE_CELLS) return;
    for (int r = 0; r < R; r++) {                                          // two cells wide: a cell is free when it and the one to its right are
        uint8_t *b = blocked + r * C2;
        for (int c = 0; c < C2; c++) { unsigned f, k; blocks(M.blk + ((r >> 1) * M.cols + (c >> 1)) * 2, &f, &k); b[c] = (M.wa[f] | M.wb[k]) >> ((r & 1) * 2 + (c & 1)) & 1; }
        for (int c = 0; c < C2; c++) b[c] |= c + 1 < C2 ? b[c + 1] : 1;
    }
    way = guide_way(m, blocked, R, C2, I.row, I.col, g_goal[goal].row < 0 ? -1 : g_goal[goal].map, g_goal[goal].row, g_goal[goal].col);
    if (way.how == GUIDE_LEAVE && g_goal[goal].map == m && g_goal[goal].row < 0) way.how = GUIDE_NONE;     // the whole place is the goal
    if (!way.trail) way.how = GUIDE_NONE;                                  // no walk there: say only what comes next, a wrong dot is worse than none
}
static const char *way_words(char *s, int n) {                             // the second line of the NEXT box
    int dy = way.row - I.row, dx = way.col - I.col; const char *h = g_goal[I.goal].hint, *c = rpg_compass(dx, dy);
    if (h[0]) return h;
    if (way.how == GUIDE_HERE && c[0]) { snprintf(s, (size_t)n, "%s of you", c); return s; }
    if (way.how == GUIDE_LEAVE) { const char *a = area_name(0x28 + way.to / 32); if (a && way.to / 32 + 0x28 != I.area) { snprintf(s, (size_t)n, "First to: %s", a); return s; } return "Go to the red dot"; }
    return "";
}
static void draw_map(void) {
    int guide = I.goal >= 0, H = guide ? RPG_MH : RPG_MH_FULL; char s[40];
    rpg_area(H);
    if (guide) { if (M.ok) find_way(); else way.how = GUIDE_NONE; rpg_next(g_goal[I.goal].what, way_words(s, sizeof s)); }
    if (!M.ok) { ui_text_c(&font_11, RPG_MW / 2, 100, M.key ? "Drawing the map..." : "The map comes after the scene", GREY); return; }
    // The biggest size that shows the whole place, but blocks at least 4 pixels wide. A touch: closer, or all of a big place.
    int W2 = M.c1 - M.c0, H2 = M.r1 - M.r0, fit = 0;
    while (fit < SIZES - 1 && (W2 * size_of[fit] > RPG_MW + size_of[fit] || H2 * size_of[fit] > H + size_of[fit])) fit++;
    int k = fit > 4 ? zoom ? fit : 4 : !zoom ? fit : fit > 2 ? fit - 2 : 0, S = size_of[k];
    int w = W2 * S, h = H2 * S, ox = (I.col - M.c0 * 2 + 1) * S / 2 - RPG_MW / 2, oy = (I.row - M.r0 * 2 + 1) * S / 2 - H / 2;
    if (ox > w - RPG_MW) ox = w - RPG_MW;
    if (ox < 0 || w <= RPG_MW) ox = w < RPG_MW ? -((RPG_MW - w) / 2) : 0;
    if (oy > h - H) oy = h - H;
    if (oy < 0 || h <= H) oy = h < H ? -((H - h) / 2) : 0;
    for (int y = 0; y < H; ) {                                             // block after block, only what is inside the area
        int my = y + oy; if (my < 0) { y++; continue; }
        if (my >= h) break;
        int part = my % S; const uint8_t *row = M.blk + (my / S + M.r0) * M.cols * 2; uint16_t *to = ui_fb[RPG_MY + y];
        for (int x = ox < 0 ? -ox : 0; x < RPG_MW; ) {
            int mx = x + ox; if (mx >= w) break;
            unsigned ia, ib; blocks(row + (mx / S + M.c0) * 2, &ia, &ib);
            const uint16_t *pb = M.b[ib] + pic_at[k] + part * S, *pa = M.a[ia] + pic_at[k] + part * S; const uint8_t *al = M.al[ia] + pic_at[k] + part * S;
            for (int q = mx % S; q < S && x < RPG_MW; q++, x++) { unsigned v = al[q] == 0 ? pb[q] : al[q] >= 4 ? pa[q] : blend(pb[q], pa[q], al[q]); if (v) to[x] = (uint16_t)(M.light5[v >> 11] << 11 | M.light6[v >> 5 & 63] << 5 | M.light5[v & 31]); }   // black: the area's own dark blue
        }
        y++;
    }
#define SX(C) (((C) - M.c0 * 2) * S / 2 - ox)
#define SY(R) (RPG_MY + ((R) - M.r0 * 2) * S / 2 - oy)
    for (int i = 0; i < I.ndot && S >= 6; i++) {                             // people and things; on a small map they would only be in the way
        int r = dots[i].row / 2, c = dots[i].col / 2;                      // things the game keeps outside the place are not shown
        if (r < M.r0 || r >= M.r1 || c < M.c0 || c >= M.c1) continue;
        int px = SX(dots[i].col + 1), py = SY(dots[i].row + 1);
        for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) if (x * x + y * y <= 5) rpg_mpix(px + x, py + y, x * x + y * y <= 1 ? RGB(150, 225, 255) : RGB(16, 44, 84));
    }
    rpg_you(SX(I.col + 1), SY(I.row + 1));
    if (way.how != GUIDE_NONE && guide) rpg_goal(SX(way.col + 1), SY(way.row + 1));
}
void info_draw(int page) {
    char s[32];
    ui_background();
    if (!I.ok) { ui_text_c(&font_14, 160, 90, info_tab[page], GOLD); ui_text_c(&font_11, 160, 112, "This page fills in once the adventure begins.", GREY); return; }
    snprintf(s, sizeof s, "%lu silver", (unsigned long)I.silver); rpg_title(I.battle ? "Battle" : place_name(), s);
    draw_people();
    if (sel >= I.n) sel = -1;
    if (sel >= 0) draw_person(&I.who[sel]); else if (page == 1) draw_items(); else if (I.battle) draw_foes(); else draw_map();
}
int info_touch(int page, int x, int y) {
    if (!I.ok || y < RPG_MY) return 0;
    int k = rpg_party_at(x, y, I.n);
    if (sel >= 0) { sel = k == sel ? -1 : k; return 1; }
    if (k >= 0) { sel = k; return 1; }
    if (x >= RPG_MW) return 0;
    if (page == 1) { item_page++; return 1; }
    if (I.battle) return 0;
    zoom ^= 1; return 1;
}
