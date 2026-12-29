// The shared look of the role-playing games' bottom screen. See rpg.h.
#include "rpg.h"
#include <stdio.h>
#include <stdlib.h>

static int ah = RPG_MH;                                     // height of the map area
static uint16_t dark(void) { return UI_DARK; }

void rpg_title(const char *place, const char *money) {
    int w = ui_text_w(&font_14, money);
    ui_text(ui_text_w(&font_14, place) + w < 300 ? &font_14 : &font_11, 6, ui_text_w(&font_14, place) + w < 300 ? 0 : 2, place, RPG_YELLOW);
    ui_text_r(&font_14, 314, 0, money, RPG_YELLOW);
}

// ------------------------------------------------------------------ party
static void face(const RpgMember *m, int x, int y, int size) {
    int w = m->fw, h = m->fh;
    if (w <= size && h <= size) {                           // as it is, in the middle
        x += (size - w) / 2; y += (size - h) / 2;
        for (int i = 0; i < h; i++) for (int k = 0; k < w; k++) ui_pix(x + k, y + i, m->face[i * w + k]);
        return;
    }
    int ow = w >= h ? size : size * w / h, oh = h >= w ? size : size * h / w;
    x += (size - ow) / 2; y += (size - oh) / 2;
    for (int i = 0; i < oh; i++) for (int k = 0; k < ow; k++) {     // smaller: the average of what a point covers
        int r = 0, g = 0, b = 0, n = 0;
        for (int yy = i * h / oh; yy < (i + 1) * h / oh || yy == i * h / oh; yy++) for (int xx = k * w / ow; xx < (k + 1) * w / ow || xx == k * w / ow; xx++) {
            uint16_t c = m->face[yy * w + xx]; r += c >> 11; g += c >> 5 & 63; b += c & 31; n++;
        }
        ui_pix(x + k, y + i, (uint16_t)(r / n << 11 | g / n << 5 | b / n));
    }
}
static void gauge(int x, int r, int y, const char *what, int v, int max, uint16_t c, uint16_t tc) {
    char s[24]; snprintf(s, sizeof s, "%d/%d", v, max);
    if (ui_text_w(&font_11, s) + 17 < r - x) ui_text(&font_11, x, y, what, RPG_GREY);     // 9999/9999 needs the room of the word
    ui_text_r(&font_11, r, y, s, tc);
    ui_bar(x, y + 13, r - x, 2, v, max, c);
}
void rpg_party(const RpgMember *m, int n) {
    if (n > 5) n = 5;
    int five = n > 4, step = five ? 37 : 47, size = five ? 32 : 36;
    for (int i = 0; i < n; i++, m++) {
        int y = RPG_MY + i * step, slot = m->face ? m->fw < size ? m->fw : size : 0, x = m->face ? 209 + slot : 208, r = 316, low = m->hp * 4 < m->hpmax;
        ui_box(203, y, 117, step - 1);
        if (m->face) face(m, 206 - (size - slot) / 2, y + (step - 1 - size) / 2, size);
        char s[16]; int bad = m->state && m->state[0];
        if (bad) snprintf(s, sizeof s, "%s", m->state); else snprintf(s, sizeof s, "Lv%d", m->lv);
        int lw = ui_text_w(&font_11, s); const Font *f = !five && ui_text_w(&font_14, m->name) + lw + 2 <= r - x ? &font_14 : &font_11;
        int ny = five ? y : y + 1;
        ui_text(f, x, ny, m->name, m->hp ? RPG_WHITE : RPG_RED);
        if (ui_text_w(f, m->name) + lw + 2 <= r - x) ui_text_r(&font_11, r, five ? y : y + 2, s, bad ? RPG_RED : RPG_YELLOW);
        gauge(x, r, five ? y + 10 : y + 14, "HP", m->hp, m->hpmax, low ? RPG_RED : RPG_GREEN, low ? RPG_RED : RPG_WHITE);
        if (m->mpmax >= 0) gauge(x, r, five ? y + 21 : y + 29, "MP", m->mp, m->mpmax, RPG_BLUE, RPG_WHITE);
    }
}

// ------------------------------------------------------------------ enemies
void rpg_enemies(const RpgEnemy *e, int n) {
    ui_box(0, RPG_MY, RPG_MW, RPG_MH_FULL);
    if (n > 8) n = 8;
    int step = n > 6 ? 23 : 30, y = RPG_MY + 3;
    for (int i = 0; i < n; i++, e++, y += step) {
        char s[24]; int low = e->hp * 4 < e->hpmax; const Font *f = &font_14;
        snprintf(s, sizeof s, "%d/%d", e->hp, e->hpmax);
        if (ui_text_w(f, s) + ui_text_w(f, e->name) > 182) f = &font_11;
        ui_text(f, 7, y, e->name, RPG_WHITE); ui_text_r(f, 194, y, s, low ? RPG_RED : RPG_WHITE);
        ui_bar(7, y + 18, 187, n > 6 ? 3 : 5, e->hp, e->hpmax, low ? RPG_RED : RPG_GREEN);
    }
}

// ------------------------------------------------------------------ the guide
static void red_dot(int x, int y, int beat, void (*px)(int, int, uint16_t)) {        // 9 wide with its dark edge
    for (int i = -4; i <= 4; i++) for (int k = -4; k <= 4; k++) {
        int d = i * i + k * k;
        if (d <= 18) px(x + k, y + i, d <= (beat ? 10 : 8) ? RGB(238, 28, 30) : RGB(40, 0, 0));
    }
}
static void anywhere(int x, int y, uint16_t c) { ui_pix(x, y, c); }
void rpg_next(const char *what, const char *where) {
    if (!what[0]) return;
    uint16_t e = UI_FRAME; int y = RPG_MY + RPG_MH + 1, h = UI_RPG_H - y;
    ui_rect(0, y, RPG_MW, h, e); ui_rect(1, y + 1, RPG_MW - 2, h - 2, UI_BACK);
    red_dot(11, y + 23, 1, anywhere);
    ui_text(&font_11, 22, y + 1, "NEXT", RPG_YELLOW);
    const Font *f = ui_text_w(&font_14, what) <= 175 ? &font_14 : &font_11;
    ui_text(f, 22, y + (f == &font_14 ? 12 : 14), what, RPG_WHITE); ui_text(&font_11, 22, y + 29, where, UI_GREY);
}

// ------------------------------------------------------------------ the map
void rpg_mpix(int x, int y, uint16_t c) { if ((unsigned)x < RPG_MW && y >= RPG_MY && y < RPG_MY + ah) ui_fb[y][x] = c; }
static int you_x = -99, you_y, you_beat;
void rpg_area(int height) { ah = height; you_x = -99; ui_rect(0, RPG_MY, RPG_MW, height, dark()); }
int rpg_vx(RpgView v, int x) { return (x - v.x0) * v.num / v.den; }
int rpg_vy(RpgView v, int y) { return RPG_MY + (y - v.y0) * v.num / v.den; }
RpgView rpg_map(const uint16_t *pix, int w, int h, int stride, int x, int y, int height) {
    rpg_area(height);
    x -= RPG_MW / 2; y -= height / 2;                       // keep the point in the middle, but show no more than the map has
    if (x > w - RPG_MW) x = w - RPG_MW;
    if (x < 0) x = 0;
    if (y > h - height) y = h - height;
    if (y < 0) y = 0;
    if (w < RPG_MW) x = -(RPG_MW - w) / 2;
    if (h < height) y = -(height - h) / 2;
    for (int sy = 0; sy < height; sy++) if (y + sy >= 0 && y + sy < h)
        for (int sx = 0; sx < RPG_MW; sx++) if (x + sx >= 0 && x + sx < w) ui_fb[RPG_MY + sy][sx] = pix[(y + sy) * stride + x + sx];
    return (RpgView){ x, y, 1, 1 };
}
void rpg_label(int x, int y, const char *s, uint16_t c) {
    int w = ui_text_w(&font_11, s);
    if (x + w > RPG_MW - 2) x = RPG_MW - 2 - w;
    if (x < 2) x = 2;
    if (y > RPG_MY + ah - 14) y = RPG_MY + ah - 14;
    if (y < RPG_MY) y = RPG_MY;
    for (int i = -1; i < 2; i++) for (int k = -1; k < 2; k++) if (i || k) ui_text(&font_11, x + k, y + i, s, 0);
    ui_text(&font_11, x, y, s, c);
}
static void you_dot(int x, int y) {
    for (int i = -4; i <= 4; i++) for (int k = -4; k <= 4; k++) {
        int d = i * i + k * k;
        if (d <= 18) rpg_mpix(x + k, y + i, d <= (you_beat & 1 ? 8 : 5) ? RGB(255, 255, 255) : 0);
    }
}
void rpg_you(int x, int y) {
    int r = RPG_MW - 5, b = RPG_MY + ah - 5; x = x < 4 ? 4 : x > r ? r : x; y = y < RPG_MY + 4 ? RPG_MY + 4 : y > b ? b : y;       // whole, also at the edge
    you_x = x; you_y = y; you_beat++; you_dot(x, y);
}
void rpg_place(int x, int y) {
    for (int i = -2; i <= 2; i++) for (int k = -2; k <= 2; k++) rpg_mpix(x + k, y + i, abs(i) == 2 || abs(k) == 2 ? 0 : RPG_YELLOW);
}
void rpg_goal(int x, int y) {
    static int blink; blink++;
    int l = 5, r = RPG_MW - 6, t = RPG_MY + 5, b = RPG_MY + ah - 6;
    x = x < l ? l : x > r ? r : x; y = y < t ? t : y > b ? b : y;                // out of sight: at the edge, on the side where it is
    red_dot(x, y, blink >> 1 & 1, rpg_mpix);
    int dx = you_x - x, dy = you_y - y;
    if (dx * dx + dy * dy > 16) you_dot(you_x, you_y);                           // the player stays on top
    else for (int i = -1; i <= 1; i++) for (int k = -1; k <= 1; k++) rpg_mpix(you_x + k, you_y + i, RPG_WHITE);      // there: a red dot with a white middle
}

// ------------------------------------------------------------------ lists
int rpg_list(const char *const *name, const char *const *kind, const int *count, int n, int page, const char *empty) {
    int pages = n ? (n + 19) / 20 : 1; char s[48];
    page %= pages;
    ui_box(0, RPG_MY, 320, RPG_MH_FULL);
    if (!n) ui_text_c(&font_14, 160, 104, empty, RPG_GREY);
    for (int i = page * 20; i < n && i < page * 20 + 20; i++) {
        int k = i - page * 20, x = 8 + k / 10 * 156, y = RPG_MY + 2 + k % 10 * 17, w = count ? 122 : 146;
        const Font *f = ui_text_w(&font_14, name[i]) <= w ? &font_14 : &font_11;
        ui_text(f, x, y + (f == &font_11) * 2, name[i], RPG_WHITE);
        int tx = x + ui_text_w(f, name[i]) + 5;
        if (kind && kind[i] && tx + ui_text_w(&font_11, kind[i]) < x + w + 2) ui_text(&font_11, tx, y + 3, kind[i], RPG_GREY);
        if (count) { snprintf(s, sizeof s, "%d", count[i]); ui_text_r(&font_14, x + 146, y, s, RPG_YELLOW); }
    }
    if (pages > 1) { snprintf(s, sizeof s, "Page %d of %d, tap for more", page + 1, pages); ui_text_c(&font_11, 160, UI_RPG_H - 9, s, RPG_GREY); }
    return pages;
}
const char *rpg_compass(int dx, int dy) {
    static const char *const n[9] = { "North-west", "North", "North-east", "West", "", "East", "South-west", "South", "South-east" };
    int ax = abs(dx), ay = abs(dy), x = ax * 5 < ay * 2 ? 1 : dx < 0 ? 0 : dx > 0 ? 2 : 1, y = ay * 5 < ax * 2 ? 1 : dy < 0 ? 0 : dy > 0 ? 2 : 1;
    return n[y * 3 + x];
}
int rpg_party_at(int x, int y, int n) {
    int k = (y - RPG_MY) / (n > 4 ? 37 : 47);
    return x < 203 || y < RPG_MY || k >= n ? -1 : k;
}
