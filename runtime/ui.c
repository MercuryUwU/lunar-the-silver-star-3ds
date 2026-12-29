#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "game.h"
int info_soon;

#ifndef GAME_HINT
#define GAME_HINT "START skips dialogue.  Hold R to run fast."
#endif
#ifdef GAME_RPG
#define UI_RPG 1                            // Map, Items, Save and the speed as four buttons (rpg.h)
#else
#define UI_RPG 0
#endif
uint16_t ui_fb[240][320];
UiState U = { .pressed = -1, .size = 1, .speed = 1 };

void ui_pix(int x, int y, uint16_t c) { if ((unsigned)x < 320 && (unsigned)y < 240) ui_fb[y][x] = c; }
static inline void pix(int x, int y, uint16_t c) { if ((unsigned)x < 320 && (unsigned)y < 240) ui_fb[y][x] = c; }
static inline void mix(int x, int y, uint16_t c, int a) {
    if ((unsigned)x >= 320 || (unsigned)y >= 240 || a <= 0) return;
    uint16_t *p = &ui_fb[y][x];
    int r = ((*p >> 11) * (255 - a) + (c >> 11) * a) / 255, g = ((*p >> 5 & 63) * (255 - a) + (c >> 5 & 63) * a) / 255, b = ((*p & 31) * (255 - a) + (c & 31) * a) / 255;
    *p = (uint16_t)(r << 11 | g << 5 | b);
}
void ui_rect(int x, int y, int w, int h, uint16_t c) { for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) pix(i, j, c); }
void ui_frame(int x, int y, int w, int h, uint16_t c) { ui_rect(x, y, w, 1, c); ui_rect(x, y + h - 1, w, 1, c); ui_rect(x, y, 1, h, c); ui_rect(x + w - 1, y, 1, h, c); }
#define GLYPH(s) (((unsigned char)(s) < 32 || (unsigned char)(s) > 126 ? '?' : (s)) - 32)
int ui_text_w(const Font *f, const char *s) { int w = 0; for (; *s; s++) w += f->w[GLYPH(*s)]; return w; }
void ui_text(const Font *f, int x, int y, const char *s, uint16_t c) {
    for (; *s; s++) {
        int g = GLYPH(*s), w = f->w[g];
        const uint8_t *p = f->data + f->off[g];
        for (int yy = 0; yy < f->h; yy++) for (int xx = 0; xx < w; xx++) if (p[yy * w + xx]) mix(x + xx, y + yy, c, p[yy * w + xx]);
        x += w;
    }
}
void ui_text_r(const Font *f, int x, int y, const char *s, uint16_t c) { ui_text(f, x - ui_text_w(f, s), y, s, c); }
void ui_text_c(const Font *f, int cx, int cy, const char *s, uint16_t c) {
    int x = cx - ui_text_w(f, s) / 2, y = cy - f->h / 2;
    ui_text(f, x, y + 1, s, 0); ui_text(f, x, y, s, c);
}
static int shade(int v, int k) { v = v * k / 256; return v > 255 ? 255 : v; }
void ui_button(int x, int y, int w, int h, int r, int g, int b, const Font *f, const char *label, int down) {
    const int R = 5;
    if (down) { r = r * 3 / 5; g = g * 3 / 5; b = b * 3 / 5; }
    for (int yy = 0; yy < h; yy++) {
        int k = 270 - yy * 90 / h, R1 = shade(r, k), G1 = shade(g, k), B1 = shade(b, k);     // light at the top
        uint16_t c = yy == 0 ? RGB(R1 + (255 - R1) / 3, G1 + (255 - G1) / 3, B1 + (255 - B1) / 3) : RGB(R1, G1, B1);
        int cut = 0, d = yy < R ? R - yy : yy >= h - R ? yy - (h - R - 1) : 0;
        while (cut < R && (R - cut) * (R - cut) + d * d > R * R + 2 && d) cut++;
        for (int xx = cut; xx < w - cut; xx++) pix(x + xx, y + yy, c);
    }
    ui_text_c(f, x + w / 2, y + h / 2, label, RGB(255, 255, 255));
}
void ui_bar(int x, int y, int w, int h, int v, int max, uint16_t c) {
    ui_rect(x, y, w, h, UI_MIX(THEME_BACK, 0, 0, 0, 55));
    if (max > 0 && v > 0) { int k = v >= max ? w : w * v / max; ui_rect(x, y, k ? k : 1, h, c); }
}
void ui_background(void) {                       // darker at the top, behind the title
    static const int c[3] = { THEME_BACK }; int h = UI_RPG ? UI_RPG_H : UI_PAGE_H;
    for (int y = 0; y < h; y++) { int k = 55 + 35 * y / h; uint16_t v = RGB(c[0] * k / 100, c[1] * k / 100, c[2] * k / 100); for (int x = 0; x < 320; x++) ui_fb[y][x] = v; }
}
static void key(int x, int y, int w, int h, int bright, const Font *f, const char *label, int down) {      // a button in the game's colours; 100 = chosen
    static const int a[3] = { THEME_BACK }, b[3] = { THEME_KEY }; int c[3];
    for (int i = 0; i < 3; i++) c[i] = a[i] + (b[i] - a[i]) * bright / 100;
    ui_button(x, y, w, h, c[0], c[1], c[2], f, label, down);
}
#define KEY_ON 100
#define KEY_OFF 42

void ui_box(int x, int y, int w, int h) {
    uint16_t e = UI_LINE;
    ui_rect(x + 1, y + 1, w - 2, h - 2, UI_BACK);
    ui_rect(x + 1, y, w - 2, 1, e); ui_rect(x + 1, y + h - 1, w - 2, 1, e); ui_rect(x, y + 1, 1, h - 2, e); ui_rect(x + w - 1, y + 1, 1, h - 2, e);
}

// ------------------------------------------------------------------ menu page
static const char *const size_name[3] = { "Original", "4:3", "Full" };
enum { B_SAVE, B_LOAD, B_SLOT1, B_SLOT2, B_SLOT3, B_SIZE, B_SPEED, NBTN, B_TAB };
static const struct { short x, y, w, h; } btn[NBTN] = {
    { 8, 32, 149, 58 }, { 163, 32, 149, 58 }, { 8, 95, 98, 32 }, { 111, 95, 98, 32 }, { 214, 95, 98, 32 }, { 8, 132, 176, 44 }, { 190, 132, 122, 44 },
};
static void menu_draw(void) {
    char s[64];
    ui_background();
    ui_text(ui_text_w(&font_18, GAME_TITLE) < 205 ? &font_18 : &font_14, 8, ui_text_w(&font_18, GAME_TITLE) < 205 ? 3 : 6, GAME_TITLE, RGB(255, 214, 60));
    if (U.battery >= 0) { snprintf(s, sizeof s, "v" GAME_VERSION "  bat %d/5%s", U.battery, U.charging ? " +" : ""); ui_text_r(&font_11, 312, 9, s, UI_GREY); }
#define BT(i, r, g, b, f, l) ui_button(btn[i].x, btn[i].y, btn[i].w, btn[i].h, r, g, b, f, l, U.pressed == i)
#define KT(i, k, f, l) key(btn[i].x, btn[i].y, btn[i].w, btn[i].h, k, f, l, U.pressed == i)
    KT(B_SAVE, 80, &font_18, "Save");
    KT(B_LOAD, 80, &font_18, "Load");
    for (int i = 0; i < 3; i++) {
        snprintf(s, sizeof s, "Slot %d: %s", i + 1, U.used[i] ? "saved" : "empty");
        if (i == U.slot) KT(B_SLOT1 + i, KEY_ON, &font_11, s); else KT(B_SLOT1 + i, KEY_OFF, &font_11, s);
    }
    snprintf(s, sizeof s, "Screen size: %s", size_name[U.size]);
    char size_line[64]; strcpy(size_line, s);
    if (!UI_RPG) KT(B_SIZE, 60, &font_14, s);
    snprintf(s, sizeof s, "Speed: %dx", U.speed);
    if (UI_RPG) key(8, 132, 304, 44, 60, &font_14, size_line, U.pressed == B_SIZE);
    else if (U.speed > 1) BT(B_SPEED, 190, 70, 60, &font_14, s); else KT(B_SPEED, KEY_OFF, &font_14, s);
    ui_text_c(&font_11, 160, 188, U.status[0] ? U.status : GAME_HINT, U.status[0] ? RGB(150, 255, 170) : UI_GREY);
}
static int tabs(void) { return info_pages + 1; }
static void rpg_tabs(void) {
    int n = tabs() + 1, w = 320 / n; char s[8];
    ui_rect(0, UI_RPG_H, 320, 240 - UI_RPG_H, UI_DARK); ui_rect(0, UI_RPG_H, 320, 1, UI_LINE);
    for (int i = 0; i < n - 1; i++) {
        const char *l = i < info_pages ? info_tab[i] : "Save";
        if (i == U.page) key(i * w + 2, 209, w - 4, 29, KEY_ON, &font_14, l, 0); else key(i * w + 2, 209, w - 4, 29, KEY_OFF, &font_14, l, U.pressed == B_TAB + i);
    }
    snprintf(s, sizeof s, "%dx", U.speed);
    if (U.speed > 1) ui_button((n - 1) * w + 2, 209, w - 4, 29, 190, 70, 60, &font_14, s, 0); else ui_button((n - 1) * w + 2, 209, w - 4, 29, 60, 100, 70, &font_14, s, 0);
}
void ui_draw(void) {
    if (U.page < info_pages) info_draw(U.page); else menu_draw();
    if (UI_RPG) { rpg_tabs(); return; }
    int n = tabs(), w = 320 / n;
    ui_rect(0, UI_PAGE_H, 320, 240 - UI_PAGE_H, UI_DARK);
    for (int i = 0; i < n; i++) {
        const char *l = i < info_pages ? info_tab[i] : "Menu";
        int x = i * w + 2, ww = w - 4;
        if (i == U.page) key(x, 204, ww, 34, KEY_ON, &font_14, l, 0); else key(x, 204, ww, 34, KEY_OFF, &font_14, l, U.pressed == B_TAB + i);
    }
}
int ui_touch(int x, int y) {
    if (UI_RPG && y >= UI_RPG_H) {
        int t = x / (320 / (tabs() + 1));
        if (t >= tabs()) { U.speed = U.speed >= GAME_MAXSPEED ? 1 : U.speed * 2; return UA_SPEED; }
        U.page = t; U.pressed = B_TAB + t; return UA_REDRAW;
    }
    if (!UI_RPG && y >= UI_PAGE_H) { int t = x / (320 / tabs()); if (t < tabs()) { U.page = t; U.pressed = B_TAB + t; } return UA_REDRAW; }
    if (U.page < info_pages) return info_touch(U.page, x, y) ? UA_REDRAW : UA_NONE;
    if (UI_RPG && y >= 132 && y < 176) { U.pressed = B_SIZE; U.size = (U.size + 1) % 3; return UA_SIZE; }
    for (int i = 0; i < NBTN; i++) if (x >= btn[i].x && x < btn[i].x + btn[i].w && y >= btn[i].y && y < btn[i].y + btn[i].h) {
        U.pressed = i;
        switch (i) {
        case B_SAVE: return UA_SAVE;
        case B_LOAD: return UA_LOAD;
        case B_SIZE: U.size = (U.size + 1) % 3; return UA_SIZE;
        case B_SPEED: U.speed = U.speed >= GAME_MAXSPEED ? 1 : U.speed * 2; return UA_SPEED;
        default: U.slot = i - B_SLOT1; return UA_SLOT;
        }
    }
    return UA_NONE;
}
