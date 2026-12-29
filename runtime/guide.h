// Finds the way for the "NEXT" guide (rpg.h draws it). Knows nothing about a certain game.
//
// A game gives a table of all its exits (made once on a PC from the game's maps, numbers only). A "node" is a part of a map one
// can walk around in; a map cut in two by a wall is two nodes. guide_goal() counts, for every node, the exits up to the goal;
// guide_way() looks at the real map around the player and picks the exit to take, or the goal itself when it is on this map;
// Call guide_way() again only when the map or the goal changes: it looks at every
// cell of the map (a few ms on the console, so do it in info_draw, not in info_poll). guide_lost() is quick; guide_trail() is for tests: it uses up what guide_lost() needs.
#pragma once
#include <stdint.h>
typedef struct { uint16_t from, to; int16_t r0, c0, r1, c1; } GuideExit;    // nodes; the cells of the exit, r0 < 0: any edge of the map
typedef struct { const GuideExit *ex; int nex; const uint16_t *map; int nnode;
    int strict;                        // 1: never show an exit that leads away from the goal (when the exits know all pieces of a map; without it such an exit may come first)
} GuideWorld;   // map[node] = the game's number of its map
enum { GUIDE_NONE,                     // no way known: show only the text
       GUIDE_HERE,                     // the goal is on this map
       GUIDE_LEAVE };                  // another map comes first
typedef struct { int how, row, col, side, to, trail; } GuideWay;            // where to go now; side: 0 down 1 left 2 up 3 right for the
                                       // edge of the map, -1 for a door or stairs; to: the map behind it; trail: a walk was found
#ifndef GUIDE_TOP
#define GUIDE_TOP 3                    // rows at the top of a map that already lead over its edge (Lunar: The Silver Star: 3)
#endif
#define GUIDE_CELLS 140000             // biggest map
#define GUIDE_NODES 2048
void guide_goal(const GuideWorld *w, int node);                              // -1: none
// blocked: one byte a cell, row by row, 0 = free. map: the player's; goal_map -1 = only the exits matter
GuideWay guide_way(int map, const uint8_t *blocked, int rows, int cols, int row, int col, int goal_map, int goal_row, int goal_col);
int guide_lost(int row, int col);                                            // the player is somewhere else than before (a jump, a door): call guide_way again
int guide_trail(int row, int col, int step, int16_t (*out)[2], int max);     // a point every step cells; 0 = the player left the way, call guide_way again
