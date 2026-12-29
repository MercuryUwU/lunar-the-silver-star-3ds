// Bottom screen, drawn into a plain 320 x 240 picture so the PC build can show it too.
#pragma once
#include <stdint.h>
#include "font.h"
#ifdef __cplusplus
extern "C" {
#endif
extern uint16_t ui_fb[240][320];
#define RGB(r, g, b) ((uint16_t)(((r) >> 3) << 11 | ((g) >> 2) << 5 | (b) >> 3))
// The colours of the bottom screen come from the game: THEME_BACK, THEME_FRAME and THEME_KEY in its game.h, each "red, green, blue".
#include "game.h"
#ifndef THEME_BACK
#define THEME_BACK  20, 26, 62             // panels
#define THEME_FRAME 142, 160, 230          // their edges, small words
#define THEME_KEY   205, 140, 35           // the chosen button; the others are between this and THEME_BACK
#endif
#define UI_MIX_(r, g, b, r2, g2, b2, p) RGB(((r) * (100 - (p)) + (r2) * (p)) / 100, ((g) * (100 - (p)) + (g2) * (p)) / 100, ((b) * (100 - (p)) + (b2) * (p)) / 100)
#define UI_MIX(...) UI_MIX_(__VA_ARGS__)
#define UI_BACK  UI_MIX(THEME_BACK, 0, 0, 0, 0)
#define UI_DARK  UI_MIX(THEME_BACK, 0, 0, 0, 65)       // behind the map and the buttons
#define UI_LINE  UI_MIX(THEME_FRAME, THEME_BACK, 40)   // edges of boxes
#define UI_FRAME UI_MIX(THEME_FRAME, THEME_BACK, 0)    // the edge of the NEXT box
#define UI_GREY  UI_MIX(THEME_FRAME, 200, 200, 200, 50)     // small words
#define UI_PICK  UI_MIX(THEME_BACK, THEME_KEY, 55)     // the chosen line of a list
void ui_rect(int x, int y, int w, int h, uint16_t c);
void ui_frame(int x, int y, int w, int h, uint16_t c);            // outline
void ui_text(const Font *f, int x, int y, const char *s, uint16_t c);
void ui_text_r(const Font *f, int x, int y, const char *s, uint16_t c);   // right aligned
void ui_text_c(const Font *f, int cx, int cy, const char *s, uint16_t c); // centred, with shadow
int  ui_text_w(const Font *f, const char *s);
void ui_button(int x, int y, int w, int h, int r, int g, int b, const Font *f, const char *label, int down);
void ui_bar(int x, int y, int w, int h, int v, int max, uint16_t c);
void ui_background(void);
void ui_pix(int x, int y, uint16_t c);
void ui_box(int x, int y, int w, int h);                         // a plain box to put things in

// ------------------------------------------------------------------ pages: the game's own ones, then the menu
typedef struct {
    int page, pressed;                 // pressed: control under the finger, -1 none
    int slot, size, speed, battery, charging;
    unsigned char used[3];
    char status[64];
} UiState;
extern UiState U;
enum { UA_NONE, UA_SAVE, UA_LOAD, UA_SLOT, UA_SIZE, UA_SPEED, UA_REDRAW };
int  ui_touch(int x, int y);           // finger down: returns the action; also changes slot, size, speed and page
void ui_draw(void);

// ------------------------------------------------------------------ given by the game (games/<game>/info.c)
#define UI_RPG_H 206                   // with GAME_RPG in game.h (see rpg.h) the pages have 206 lines, no speed on the Save page
#define UI_PAGE_H 200                  // the pages have the lines 0..199, the tabs the rest
extern const int info_pages;
extern const char *const info_tab[];
extern int info_soon;                  // info_poll sets it while a map is being read in small parts: call it again at the next frame
int  info_poll(void);                  // on the emulation thread, between frames: copies what the pages show; 1 = changed
void info_draw(int page);              // may run on another thread; only uses the copy
int  info_touch(int page, int x, int y);   // 1 = draw again

// ------------------------------------------------------------------ START skips dialogue (skip.c)
// What the game is doing, told by the game's info_talk(). Called between frames; must be cheap.
enum { TALK_NONE,                      // the player is in control, or something without text (START is the game's own)
       TALK_BUSY,                      // text is being printed, or a conversation goes on between two pages
       TALK_WAIT,                      // a page waits for "go on": any button is right here
       TALK_SCENE,                     // a story scene that runs by itself
       TALK_EVENT,                     // people move by themselves; START does nothing here, but a running skip goes on
       TALK_CHOICE };                  // the player has to pick something: never touched
int  info_talk(void);
extern int g_skipping;                 // 1 while a skip runs: the caller should run the game as fast as it can
uint8_t skip_pad(uint8_t pad);         // call before each game frame with the real buttons; returns those for the game
#ifdef __cplusplus
}
#endif
