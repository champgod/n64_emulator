/*
 * n64run's menus (SDL3): the home menu (a row of game tiles over a row of
 * round buttons, a clock, a hint bar) and the controls overlay (rebinding
 * the keyboard for controller 1). Drawn in a 1280 x 720 logical space with
 * SDL's built-in 8 x 8 font. Logic that needs no SDL is in frontend.c.
 */
#ifndef N64RUN_UI_H
#define N64RUN_UI_H

#include <SDL3/SDL.h>

#include "frontend.h"

#define UI_W 1280
#define UI_H 720

enum { HOME_BTN_CONTROLS, HOME_BTN_FOLDER, HOME_BTN_REFRESH, HOME_BTN_POWER, HOME_NBTN };

typedef struct HomeView {
    RomEntry *roms;
    int nroms;
    SDL_Texture **thumbs;   /* per ROM: last screen or box art, or NULL */
    HomeNav nav;
    float scroll;           /* x offset of the tile row (animated) */
    const char *rom_dir;
    int pad_connected;
    char toast[160];        /* a message shown for a few seconds */
    uint64_t toast_until;   /* SDL_GetTicks() */
} HomeView;

typedef struct KeysView {
    int action, slot;       /* the selected key */
    int waiting;            /* waiting for the new key */
    char msg[96];
    uint64_t msg_until;
} KeysView;

void ui_home_draw(SDL_Renderer *r, HomeView *v, double t);
void ui_keys_draw(SDL_Renderer *r, const Keymap *km, const KeysView *kv, SDL_Texture *bg, double t);

/* Callbacks the home menu uses */
typedef struct HomeHooks {
    void (*rescan)(HomeView *v, void *ctx);  /* refill roms / thumbs */
    void *ctx;
    Keymap *km;
    const char *keys_path;                    /* where bindings are saved */
    SDL_Gamepad **gp;
} HomeHooks;

/* Runs the home menu until a game is chosen (returns its index) or the
   user quits (-1). */
int ui_home_run(SDL_Renderer *r, HomeView *v, const HomeHooks *h);
/* Runs the controls overlay over bg (the game's picture, or NULL) until it
   is closed (0) or the window is closed (1). Changes are saved to path. */
int ui_keys_run(SDL_Renderer *r, Keymap *km, const char *path, SDL_Texture *bg, SDL_Gamepad **gp);

#endif
