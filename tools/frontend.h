/*
 * Front-end logic for n64run that does not need SDL (tested in
 * tests/test_frontend.c): keyboard bindings for controller 1, the ROM list
 * for the home menu, and the menu's navigation. Not part of the emulated
 * system.
 *
 * Keys are SDL scancodes, which are USB HID usage numbers (stable values;
 * n64run checks the ones named here against SDL's at compile time).
 */
#ifndef FRONTEND_H
#define FRONTEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- keyboard bindings ---- */

/* N64 inputs a key can drive. The stick directions give a full tilt (80),
   or half (40) while KA_HALF is held. */
enum {
    KA_A, KA_B, KA_Z, KA_START, KA_L, KA_R,
    KA_CUP, KA_CDOWN, KA_CLEFT, KA_CRIGHT,
    KA_DUP, KA_DDOWN, KA_DLEFT, KA_DRIGHT,
    KA_SUP, KA_SDOWN, KA_SLEFT, KA_SRIGHT, KA_HALF,
    KA_COUNT
};
#define KEYMAP_SLOTS 2   /* two keys per input */
#define KEY_NONE 0
#define KEY_MAX 512      /* scancodes are below this */
#define KEY_ESCAPE 41    /* reserved: home menu / close */
#define KEY_F1 58        /* reserved: the controls overlay */

typedef struct Keymap {
    int key[KA_COUNT][KEYMAP_SLOTS]; /* scancode, KEY_NONE for none */
} Keymap;

const char *keymap_action_name(int action); /* for display: "C-Up" */
const char *keymap_action_id(int action);   /* in the file: "cu" */
/* W A S D stick (arrows second), X A, C B, Z Z, Enter Start, Q L, E R,
   I J K L C buttons, T F G H D-pad, Shift half tilt */
void keymap_defaults(Keymap *km);
int keymap_reserved(int sc);
/* Bind input `action`'s key `slot` to scancode sc (KEY_NONE clears it). A
   key drives one input only: if sc was bound elsewhere, that binding takes
   this slot's old key (a swap). Returns 1 after a swap (*swapped_action set
   if not NULL), 0 otherwise, -1 if sc is reserved or out of range or the
   action/slot is (nothing changes). */
int keymap_bind(Keymap *km, int action, int slot, int sc, int *swapped_action);
/* Text file, one line per input: "<id> <scancode> <scancode>"; # comments.
   load: unknown ids, bad or reserved values and duplicates of keys already
   loaded are skipped; inputs not in the file keep their keys. Returns the
   lines applied, or -1 if the file cannot be read. save: 0 or -1. */
int keymap_save(const Keymap *km, const char *path);
int keymap_load(Keymap *km, const char *path);
/* The N64 buttons (PAD_* bits, src/pif.h) and stick from the keyboard
   state (keys[sc] for sc < nkeys) */
void keymap_read(const Keymap *km, const bool *keys, int nkeys, uint32_t *buttons, int *x, int *y);

/* ---- ROMs for the home menu ---- */

typedef struct RomEntry {
    char path[1024];
    char file[256];
    char title[24];    /* header 0x20-0x33, trimmed; the file name if unreadable */
    char code[5];      /* header 0x3B-0x3E: category, game ID, region ("NZSE") */
    char region[12];   /* from the region letter */
    int has_save;      /* path.sav exists */
    int64_t played;    /* when last played (unix time), 0 never; set by the caller */
} RomEntry;

/* From the first 64 bytes of a ROM in any of the three byte orders (.z64,
   .v64, .n64): fills title (empty if it has no printable ASCII), code and
   region. Returns 0, or -1 if the first word is not an N64 ROM's. */
int rom_header_info(const uint8_t *raw, size_t n, RomEntry *e);
/* The .z64/.v64/.n64 files (any case) in dir with an N64 header, at most
   max. Returns the number found, -1 if dir cannot be opened. */
int rom_scan(const char *dir, RomEntry *out, int max);
/* Most recently played first, then by title, then file name */
void rom_sort(RomEntry *e, int n);
/* A tile color for a title (stable) */
void tile_color(const char *title, uint8_t rgb[3]);

/* ---- home menu navigation: a row of tiles, under it a row of buttons ---- */

typedef struct HomeNav {
    int row;    /* 0 tiles, 1 buttons */
    int tile, button;
} HomeNav;
void home_nav(HomeNav *h, int dx, int dy, int ntiles, int nbuttons);

#endif
