// The look all the role-playing games share: a title line, the map with the party beside it, the enemies in place of the
// map during a battle, and the guide ("NEXT") under the map. A game's info.c finds the data, these functions draw it.
//
//   y 0-17     rpg_title      where the party is, and the money on the right
//   x 0-200    the map (RPG_MW wide), or rpg_enemies during a battle; rpg_next takes the lower 44 lines of it
//   x 203-319  rpg_party
//
// The same names and sizes as in the Super Nintendo base, so both kinds of game look alike. #define GAME_RPG 1 in game.h turns it on;
// games/lunar/info.c is the example.
#pragma once
#include "ui.h"

#define RPG_YELLOW RGB(255, 214, 60)
#define RPG_WHITE  RGB(240, 242, 255)
#define RPG_GREY   UI_GREY
#define RPG_GREEN  RGB(90, 210, 100)
#define RPG_BLUE   RGB(90, 150, 250)
#define RPG_RED    RGB(240, 90, 80)

#define RPG_MY 18                           // the map starts at this line
#define RPG_MW 201                          // and is this wide
#define RPG_MH 142                          // height with the NEXT box under it
#define RPG_MH_FULL 188                     // height without

typedef struct {
    const char *name;
    int lv, hp, hpmax, mp, mpmax;           // mpmax < 0: a character without MP, no gauge
    const char *state;                      // "Poison" ... shown in place of the level; NULL or "" when well
    const uint16_t *face; int fw, fh;            // screen colours, fw * fh, row by row; any size (32 x 32 is best); NULL: none
} RpgMember;
typedef struct { const char *name; int hp, hpmax; } RpgEnemy;

void rpg_title(const char *place, const char *money);       // either may be ""
void rpg_party(const RpgMember *m, int n);                  // up to 5
int  rpg_party_at(int x, int y, int n);                     // which of n people is touched, -1 none
void rpg_enemies(const RpgEnemy *e, int n);                 // up to 8, in the place of the map
void rpg_next(const char *what, const char *where);         // "Go to the Misty Cave", "North-west of Baron"; what "" = nothing

// ---- the map. The game draws its picture, then the marks; everything here is cut off at the edges of the map.
// Either give a whole picture and let rpg_map put it, or draw into the area yourself and say so with rpg_area.
typedef struct { int x0, y0, num, den; } RpgView;           // map point p is at screen (p - x0) * num / den
RpgView rpg_map(const uint16_t *pix, int w, int h, int stride, int x, int y, int height);  // picture, and the point to keep in view
void rpg_area(int height);                                  // RPG_MH or RPG_MH_FULL; clears it and sets where the marks are cut
void rpg_mpix(int x, int y, uint16_t c);                         // a point, only inside the map area
int  rpg_vx(RpgView v, int x);                              // map point to screen
int  rpg_vy(RpgView v, int y);
void rpg_you(int x, int y);                                 // the player, a white dot (blinks)
void rpg_goal(int x, int y);                                // where to go now: ONE small red dot, on the person, the thing or the exit to
                                                            // take. No words beside it, no lines, no arrows (Mercury's wish). Outside the
                                                            // area it sits at the edge. Call it after rpg_you. Not sure where? Then do
                                                            // not call it: the NEXT text alone is better
void rpg_place(int x, int y);                               // a small yellow square: a town or a cave on the world map
void rpg_label(int x, int y, const char *s, uint16_t c);         // small text with a dark edge, moved to stay inside the map area

// ---- a list over the whole page: two columns of ten. Returns the number of pages; page wraps around
int rpg_list(const char *const *name, const char *const *kind, const int *count, int n, int page, const char *empty);
const char *rpg_compass(int dx, int dy);                    // "North-west" ... y grows downwards; "" when both are 0
