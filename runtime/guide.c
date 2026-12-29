#include <string.h>
#include "guide.h"

#define FAR 30000
#define EDGE(r, c) ((r) < GUIDE_TOP || (c) < 1 || (r) >= rows - 1 || (c) >= cols - 2)     // cells that count as leaving over the edge
#define BARRIER 30                     // a part of the same map that cannot be reached on foot: only when nothing else is left
static const GuideWorld *W;
static uint16_t cost[GUIDE_NODES];
static uint16_t field[GUIDE_CELLS]; static uint32_t queue[GUIDE_CELLS];
static int frows, fcols, goal_cell; static const uint8_t *cells;
static uint8_t door[GUIDE_CELLS / 8 + 1];    // cells that take the player to another map: a way may end there, but never lead across

void guide_goal(const GuideWorld *w, int node) {
    static uint16_t best[65536 / 8];   // cheapest node of each map; the map numbers must be below 8192
    W = w; for (int i = 0; i < GUIDE_NODES; i++) cost[i] = FAR;
    if (!w || node < 0 || node >= w->nnode || w->nnode > GUIDE_NODES) return;
    memset(best, 0x7F, sizeof best); cost[node] = 0;
    for (int again = 1, n = 0; again && n < 400; n++) {
        again = 0;
        for (int i = 0; i < w->nnode; i++) {
            unsigned m = w->map[i] & 8191;
            if (cost[i] < best[m]) { best[m] = cost[i]; again = 1; }
            if (best[m] + BARRIER < cost[i]) { cost[i] = best[m] + BARRIER; again = 1; }
        }
        for (int i = 0; i < w->nex; i++) { const GuideExit *e = &w->ex[i]; if (cost[e->to] + 1 < cost[e->from]) { cost[e->from] = cost[e->to] + 1; again = 1; } }
    }
}
// steps from one cell to every other; stops early when the cell "until" is reached
static void flood(const uint8_t *blocked, int from, int until) {
    int n = frows * fcols, a = 0, b = 0;
    memset(field, 0xFF, (size_t)n * 2);
    field[from] = 0; queue[b++] = (uint32_t)from;
    while (a < b) {
        int p = (int)queue[a++], c = p % fcols; uint16_t d = (uint16_t)(field[p] + 1);
        if (p == until) return;
        if (d > 1 && door[p >> 3] >> (p & 7) & 1) continue;
#define GO(q) do { int Q = q; if (field[Q] == 0xFFFF && !blocked[Q]) { field[Q] = d; queue[b++] = (uint32_t)Q; } } while (0)
        if (c) GO(p - 1);
        if (c < fcols - 1) GO(p + 1);
        if (p >= fcols) GO(p - fcols);
        if (p < n - fcols) GO(p + fcols);
    }
}
// nearest reached cell in a box; returns its steps
static unsigned nearest(int r0, int c0, int r1, int c1, int *cell) {
    unsigned d = 0xFFFF;
    if (r0 < 0) r0 = 0;
    if (c0 < 0) c0 = 0;
    for (int r = r0; r <= r1 && r < frows; r++) for (int c = c0; c <= c1 && c < fcols; c++) if (field[r * fcols + c] < d) { d = field[r * fcols + c]; *cell = r * fcols + c; }
    return d;
}
static GuideWay find(int map, const uint8_t *blocked, int rows, int cols, int row, int col, int goal_map, int gr, int gc, int doors) {
    GuideWay g = { GUIDE_NONE, 0, 0, -1, -1, 0 };
    frows = fcols = 0;
    if (rows * cols > GUIDE_CELLS || rows < 1 || cols < 1 || row < 0 || col < 0 || row >= rows || col >= cols) return g;
    frows = rows; fcols = cols;
    int me = row * cols + col, cell = me, edge = -1; unsigned edge_d = 0xFFFF;      // the edge is looked at once
    memset(door, 0, sizeof door);
    int edges = 0;
    if (doors && W) {
        for (int i = 0; i < W->nex; i++) {
            const GuideExit *e = &W->ex[i]; if (W->map[e->from] != map) continue;
            if (e->r0 < 0 && !edges++) for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) { if (EDGE(r, c)) door[(r * cols + c) >> 3] |= (uint8_t)(1 << ((r * cols + c) & 7)); else if (c == 1 && r > 2 && r < rows - 1) c = cols - 3; }
            for (int r = e->r0; r >= 0 && r <= e->r1 && r < rows; r++) for (int c = e->c0; c <= e->c1 && c < cols; c++) door[(r * cols + c) >> 3] |= (uint8_t)(1 << ((r * cols + c) & 7));
        }
    }
    flood(blocked, me, -1);
    if (map == goal_map) {                                  // a person or a chest stands on a blocked cell: next to it is enough
        g.how = GUIDE_HERE; g.row = gr; g.col = gc;
        for (int k = 0; k <= 5 && !g.trail; k++) g.trail = nearest(gr - k, gc - k, gr + k, gc + k, &cell) < 0xFFFF;
    }
    if (!g.trail && W) {
        unsigned best = map == goal_map ? BARRIER : FAR, bd = 0;  // the goal is on this map: only a real way round is better than pointing at it
        for (int i = 0; i < W->nex; i++) {
            const GuideExit *e = &W->ex[i]; int at = me;
            if (W->map[e->from] != map || cost[e->to] >= FAR || (W->strict && cost[e->to] + 1 > cost[e->from])) continue;   // an exit that leads away: following it would walk in circles
            unsigned d, k = cost[e->to];
            if (e->r0 >= 0) { d = nearest(e->r0, e->c0, e->r1, e->c1, &at); if (d == 0xFFFF) d = nearest(e->r0 - 1, e->c0 - 1, e->r1 + 1, e->c1 + 1, &at); }
            else {
                if (edge < 0) {                             // the game's edge, but not where another exit is listed
                    edge = me;
                    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) {
                        if (!EDGE(r, c)) { if (c == 1 && r > 2 && r < rows - 1) c = cols - 3; continue; }
                        if (field[r * cols + c] >= edge_d) continue;
                        int in = 0; for (int j = 0; j < W->nex && !in; j++) { const GuideExit *x = &W->ex[j]; in = x->r0 >= 0 && W->map[x->from] == map && r >= x->r0 && r <= x->r1 && c >= x->c0 && c <= x->c1; }
                        if (!in) { edge_d = field[r * cols + c]; edge = r * cols + c; }
                    }
                }
                d = edge_d; at = edge;
            }
            if (d == 0xFFFF) k += BARRIER;
            if (k > best || (k == best && d >= bd)) continue;
            best = k; bd = d; cell = at; g.how = GUIDE_LEAVE; g.trail = d < 0xFFFF; g.to = W->map[e->to]; g.side = -1;
            if (e->r0 >= 0) { g.row = (e->r0 + e->r1) / 2; g.col = (e->c0 + e->c1) / 2; }
            else { g.row = at / cols; g.col = at % cols; if (d < 0xFFFF) g.side = g.row >= rows - 1 ? 0 : g.row <= 2 ? 2 : g.col < 1 ? 1 : 3; else { g.row = rows - 1; g.col = cols / 2; g.side = 0; } }
        }
    }
    goal_cell = g.trail ? cell : -1; cells = blocked;
    return g;
}
GuideWay guide_way(int map, const uint8_t *blocked, int rows, int cols, int row, int col, int goal_map, int gr, int gc) {
    GuideWay g = find(map, blocked, rows, cols, row, col, goal_map, gr, gc, 1);
    return g.trail ? g : find(map, blocked, rows, cols, row, col, goal_map, gr, gc, 0);    // a door that is really shut may lie in the way
}
int guide_lost(int row, int col) { return row < 0 || col < 0 || row >= frows || col >= fcols || field[row * fcols + col] == 0xFFFF; }
int guide_trail(int row, int col, int step, int16_t (*out)[2], int max) {
    if (row < 0 || col < 0 || row >= frows || col >= fcols || goal_cell < 0) return 0;
    int p = row * fcols + col, n = 0, last = 0;
    flood(cells, goal_cell, p);
    if (field[p] == 0xFFFF) return 0;
    for (int k = 1; field[p] && n < max; k++) {
        int c = p % fcols, q = -1, o[4] = { c ? p - 1 : -1, c < fcols - 1 ? p + 1 : -1, p >= fcols ? p - fcols : -1, p < (frows - 1) * fcols ? p + fcols : -1 };
        for (int i = 0; i < 4; i++) { int j = (k & 1 ? i : i ^ 2); if (o[j] >= 0 && field[o[j]] < field[p] && !(field[o[j]] && door[o[j] >> 3] >> (o[j] & 7) & 1) && (q < 0 || j != last)) q = o[j], last = j; }
        if (q < 0) break;
        p = q;
        if (k % step == 0) { out[n][0] = (int16_t)(p / fcols); out[n++][1] = (int16_t)(p % fcols); }
    }
    return n ? n : -1;                                      // -1: already there
}
