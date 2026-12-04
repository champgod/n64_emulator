/* Front-end logic (tools/frontend.c): keyboard bindings, the home menu's ROM
   list and navigation. Not emulation, but what the user drives the
   emulator with. Files go under build/ (tests run from the project root). */
#include "../tools/frontend.h"
#include "../src/pif.h"
#include "test.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool keys[KEY_MAX];

static void press_only(int a, int b) {
    memset(keys, 0, sizeof keys);
    if (a) keys[a] = 1;
    if (b) keys[b] = 1;
}

/* Defaults as documented in n64run: X A, C B, Z Z, Return Start, Q L, E R,
   I K J L C buttons, T G F H D-pad, W S A D (and arrows) stick, Shift half */
static void test_keymap_defaults_read(void) {
    Keymap km;
    keymap_defaults(&km);
    uint32_t b;
    int x, y;
    static const struct { int sc; uint32_t bit; } one[] = {
        { 27, PAD_A }, { 6, PAD_B }, { 29, PAD_Z }, { 40, PAD_START }, { 20, PAD_L }, { 8, PAD_R },
        { 12, PAD_CUP }, { 14, PAD_CDOWN }, { 13, PAD_CLEFT }, { 15, PAD_CRIGHT },
        { 23, PAD_UP }, { 10, PAD_DOWN }, { 9, PAD_LEFT }, { 11, PAD_RIGHT } };
    for (unsigned i = 0; i < sizeof one / sizeof one[0]; i++) {
        press_only(one[i].sc, 0);
        keymap_read(&km, keys, KEY_MAX, &b, &x, &y);
        CHECK_EQ(b, one[i].bit);
        CHECK_EQ(x, 0); CHECK_EQ(y, 0);
    }
    press_only(26, 0); keymap_read(&km, keys, KEY_MAX, &b, &x, &y); CHECK_EQ(y, 80); CHECK_EQ(x, 0); CHECK_EQ(b, 0);
    press_only(81, 0); keymap_read(&km, keys, KEY_MAX, &b, &x, &y); CHECK_EQ(y, -80);   /* Down arrow */
    press_only(7, 225); keymap_read(&km, keys, KEY_MAX, &b, &x, &y); CHECK_EQ(x, 40);   /* D + Left Shift */
    press_only(4, 7); keymap_read(&km, keys, KEY_MAX, &b, &x, &y); CHECK_EQ(x, 0);      /* A + D cancel */
    press_only(26, 0); keymap_read(&km, keys, 20, &b, &x, &y); CHECK_EQ(y, 0);          /* outside nkeys */
}

static void test_keymap_bind_swap(void) {
    Keymap km;
    keymap_defaults(&km);
    int other = -1;
    CHECK_EQ(keymap_bind(&km, KA_A, 0, 6, &other), 1);    /* C belonged to B: B gets X */
    CHECK_EQ(other, KA_B);
    CHECK_EQ(km.key[KA_A][0], 6); CHECK_EQ(km.key[KA_B][0], 27);
    CHECK_EQ(keymap_bind(&km, KA_A, 0, 6, NULL), 0);      /* already */
    CHECK_EQ(keymap_bind(&km, KA_A, 1, 44, NULL), 0);     /* Space as A's second key */
    uint32_t b; int x, y;
    press_only(44, 0); keymap_read(&km, keys, KEY_MAX, &b, &x, &y); CHECK_EQ(b, PAD_A);
    CHECK_EQ(keymap_bind(&km, KA_A, 1, 6, NULL), 1);      /* own other slot: they swap */
    CHECK_EQ(km.key[KA_A][1], 6); CHECK_EQ(km.key[KA_A][0], 44);
    CHECK_EQ(keymap_bind(&km, KA_A, 1, KEY_NONE, NULL), 0);
    CHECK_EQ(km.key[KA_A][1], 0);
    Keymap before = km;
    CHECK_EQ(keymap_bind(&km, KA_A, 0, KEY_ESCAPE, NULL), -1);   /* reserved */
    CHECK_EQ(keymap_bind(&km, KA_A, 0, KEY_F1, NULL), -1);
    CHECK_EQ(keymap_bind(&km, KA_A, 0, KEY_MAX, NULL), -1);
    CHECK_EQ(keymap_bind(&km, KA_COUNT, 0, 30, NULL), -1);
    CHECK_EQ(keymap_bind(&km, KA_A, 2, 30, NULL), -1);
    CHECK_EQ(memcmp(&before, &km, sizeof km), 0);
    /* every key drives one input at most */
    for (int sc = 1; sc < 120; sc++) keymap_bind(&km, (sc * 7) % KA_COUNT, sc & 1, sc, NULL);
    int count[KEY_MAX] = { 0 }, dup = 0;
    for (int a = 0; a < KA_COUNT; a++) for (int s = 0; s < KEYMAP_SLOTS; s++) if (km.key[a][s]) dup += ++count[km.key[a][s]] > 1;
    CHECK_EQ(dup, 0);
}

static void test_keymap_save_load(void) {
    Keymap km, back;
    keymap_defaults(&km);
    keymap_bind(&km, KA_A, 0, 44, NULL);
    keymap_bind(&km, KA_START, 1, 6, NULL);    /* takes B's C (B gets nothing: slot 1 was empty) */
    mkdir("build", 0755);
    CHECK_EQ(keymap_save(&km, "build/test_keys.cfg"), 0);
    keymap_defaults(&back);
    CHECK_EQ(keymap_load(&back, "build/test_keys.cfg"), KA_COUNT);
    CHECK_EQ(memcmp(&back, &km, sizeof km), 0);
    /* bad lines are skipped; a partial file keeps the other defaults and
       takes a loaded key away from the default that had it */
    FILE *f = fopen("build/test_keys.cfg", "w");
    fprintf(f, "# comment\nnonsense 1 2\na 41 0\nb 600 0\nz 30 30\nl 27 0\nr\n");
    fclose(f);
    keymap_defaults(&back);
    CHECK_EQ(keymap_load(&back, "build/test_keys.cfg"), 1);   /* only "l 27 0" */
    CHECK_EQ(back.key[KA_L][0], 27);
    CHECK_EQ(back.key[KA_A][0], 0);                            /* X left A */
    CHECK_EQ(back.key[KA_Z][0], 29);
    CHECK_EQ(keymap_load(&back, "build/no_such_file.cfg"), -1);
    remove("build/test_keys.cfg");
}

/* A 64-byte header: magic, title at 0x20, code at 0x3B */
static void make_header(uint8_t *h, const char *title, const char *code) {
    memset(h, 0, 64);
    h[0] = 0x80; h[1] = 0x37; h[2] = 0x12; h[3] = 0x40;
    memset(h + 0x20, ' ', 20);
    memcpy(h + 0x20, title, strlen(title));
    memcpy(h + 0x3B, code, 4);
}

static void test_rom_header_orders(void) {
    uint8_t z[64], v[64], n[64];
    make_header(z, "ZELDA MAJORA'S MASK", "NZSE");
    for (unsigned i = 0; i < 64; i++) { v[i] = z[i ^ 1u]; n[i] = z[i ^ 3u]; }
    RomEntry e;
    const uint8_t *all[3] = { z, v, n };
    for (unsigned k = 0; k < 3; k++) {
        memset(&e, 0x55, sizeof e);
        CHECK_EQ(rom_header_info(all[k], 64, &e), 0);
        CHECK_EQ(strcmp(e.title, "ZELDA MAJORA'S MASK"), 0);
        CHECK_EQ(strcmp(e.code, "NZSE"), 0);
        CHECK_EQ(strcmp(e.region, "USA"), 0);
    }
    z[0] = 0x12;
    CHECK_EQ(rom_header_info(z, 64, &e), -1);
    make_header(z, "ABC", "NXXJ");
    CHECK_EQ(rom_header_info(z, 63, &e), -1);
    CHECK_EQ(rom_header_info(z, 64, &e), 0);
    CHECK_EQ(strcmp(e.title, "ABC"), 0); CHECK_EQ(strcmp(e.region, "Japan"), 0);
    /* Shift-JIS titles: no printable ASCII -> empty (the caller uses the file name) */
    make_header(z, "", "NXXJ");
    for (unsigned i = 0; i < 20; i++) z[0x20 + i] = (uint8_t)(0xA0 + i);
    CHECK_EQ(rom_header_info(z, 64, &e), 0);
    CHECK_EQ(e.title[0], 0);
    make_header(z, "MIX\x81 ED", "NXXP");                  /* non-ASCII inside: '?' */
    CHECK_EQ(rom_header_info(z, 64, &e), 0);
    CHECK_EQ(strcmp(e.title, "MIX? ED"), 0); CHECK_EQ(strcmp(e.region, "Europe"), 0);
}

static void write_file(const char *path, const uint8_t *d, size_t n) {
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(d, 1, n, f); fclose(f); }
}

static void test_rom_scan_sort(void) {
    const char *dir = "build/test_romdir";
    mkdir("build", 0755);
    mkdir(dir, 0755);
    uint8_t h[64], v[64];
    make_header(h, "BETA GAME", "NBGE"); write_file("build/test_romdir/b.z64", h, 64);
    make_header(h, "alpha game", "NAGP");
    for (unsigned i = 0; i < 64; i++) v[i] = h[i ^ 1u];
    write_file("build/test_romdir/a.V64", v, 64);
    make_header(h, "", "NJPJ");
    for (unsigned i = 0; i < 20; i++) h[0x20 + i] = 0xB0;
    write_file("build/test_romdir/jp game.n64", h, 64);  /* .n64 named, but z64 order: still read */
    write_file("build/test_romdir/notes.txt", h, 64);
    uint8_t junk[64];
    memset(junk, 'x', sizeof junk);
    write_file("build/test_romdir/bad.z64", junk, 64);
    write_file("build/test_romdir/b.z64.sav", h, 8);
    RomEntry e[8];
    int n = rom_scan(dir, e, 8);
    CHECK_EQ(n, 3);
    rom_sort(e, n);
    CHECK_EQ(strcmp(e[0].title, "alpha game"), 0);       /* case-insensitive order */
    CHECK_EQ(strcmp(e[1].title, "BETA GAME"), 0);
    CHECK_EQ(strcmp(e[2].title, "jp game"), 0);          /* file name without extension */
    CHECK_EQ(e[0].has_save, 0); CHECK_EQ(e[1].has_save, 1);
    CHECK_EQ(strcmp(e[1].path, "build/test_romdir/b.z64"), 0);
    e[2].played = 100; e[1].played = 50;
    rom_sort(e, n);
    CHECK_EQ(strcmp(e[0].title, "jp game"), 0);          /* most recent first */
    CHECK_EQ(strcmp(e[1].title, "BETA GAME"), 0);
    CHECK_EQ(rom_scan(dir, e, 1), 1);                    /* at most max */
    CHECK_EQ(rom_scan("build/no_such_dir", e, 8), -1);
    const char *files[] = { "b.z64", "a.V64", "jp game.n64", "notes.txt", "bad.z64", "b.z64.sav" };
    char p[256];
    for (unsigned i = 0; i < 6; i++) { snprintf(p, sizeof p, "%s/%s", dir, files[i]); remove(p); }
    rmdir(dir);
}

static void test_tile_color_and_nav(void) {
    uint8_t a[3], b[3], c[3];
    tile_color("ZELDA MAJORA'S MASK", a);
    tile_color("ZELDA MAJORA'S MASK", b);
    tile_color("SUPER MARIO 64", c);
    CHECK_EQ(memcmp(a, b, 3), 0);
    CHECK_EQ(memcmp(a, c, 3) != 0, 1);
    HomeNav h = { 0, 0, 0 };
    home_nav(&h, -1, 0, 5, 4); CHECK_EQ(h.tile, 0);
    home_nav(&h, 1, 0, 5, 4); home_nav(&h, 1, 0, 5, 4); CHECK_EQ(h.tile, 2);
    for (int i = 0; i < 9; i++) home_nav(&h, 1, 0, 5, 4);
    CHECK_EQ(h.tile, 4);
    home_nav(&h, 0, 1, 5, 4); CHECK_EQ(h.row, 1); CHECK_EQ(h.tile, 4);
    home_nav(&h, 1, 0, 5, 4); home_nav(&h, 1, 0, 5, 4); CHECK_EQ(h.button, 2);
    for (int i = 0; i < 9; i++) home_nav(&h, 1, 0, 5, 4);
    CHECK_EQ(h.button, 3);
    home_nav(&h, 0, -1, 5, 4); CHECK_EQ(h.row, 0); CHECK_EQ(h.tile, 4);
    home_nav(&h, 0, 0, 2, 4); CHECK_EQ(h.tile, 1);      /* the list shrank */
    home_nav(&h, 0, -1, 0, 4); CHECK_EQ(h.row, 1);      /* no tiles: buttons only */
}

void run_frontend_tests(void) {
    RUN(test_keymap_defaults_read);
    RUN(test_keymap_bind_swap);
    RUN(test_keymap_save_load);
    RUN(test_rom_header_orders);
    RUN(test_rom_scan_sort);
    RUN(test_tile_color_and_nav);
}
