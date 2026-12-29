// START skips dialogue, for every game that tells what is on screen (info_talk() in games/<game>/info.c).
// While a skip runs, "go on" is pressed only where a page waits for it, so an answer is never picked:
// the skip ends as soon as the player has to choose something or can walk again.
#include "md.h"
#include "ui.h"
#include "game.h"
#ifndef SKIP_BUTTON
#define SKIP_BUTTON PAD_C               // a button that turns the page and does nothing else; game.h can name another
#endif
int g_skipping;
#define IDLE_END 12                    // the player has to be in control this many frames: conversations have short gaps
uint8_t skip_pad(uint8_t pad) {
    static int armed, idle, eat, tick;
    int start = pad & PAD_START;
    if (!start) { armed = 1; eat = 0; }
    int t = g_skipping || (start && armed) ? info_talk() : TALK_NONE;
    if (start && armed) {
        armed = 0;
        if (g_skipping) { g_skipping = 0; eat = 1; }               // pressed again: stop
        else if (t == TALK_BUSY || t == TALK_WAIT || t == TALK_SCENE) { g_skipping = 1; idle = 0; eat = 1; }
    }
    if (g_skipping) {
        idle = t == TALK_NONE ? idle + 1 : 0;
        if (t == TALK_CHOICE || idle > IDLE_END) g_skipping = 0;
    }
    if (eat) pad &= (uint8_t)~PAD_START;                           // the press that started the skip is not for the game
    if (!g_skipping) return pad;
    return t == TALK_WAIT && (tick++ & 2) ? SKIP_BUTTON : 0;
}
