/* Front-end logic without SDL; see frontend.h. */
#include "frontend.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "../src/pif.h"

/* ---- keyboard bindings ---- */

static const struct { const char *name, *id; } actions[KA_COUNT] = {
    { "A", "a" }, { "B", "b" }, { "Z", "z" }, { "Start", "start" }, { "L", "l" }, { "R", "r" },
    { "C-Up", "cu" }, { "C-Down", "cd" }, { "C-Left", "cl" }, { "C-Right", "cr" },
    { "D-Up", "du" }, { "D-Down", "dd" }, { "D-Left", "dl" }, { "D-Right", "dr" },
    { "Stick Up", "su" }, { "Stick Down", "sd" }, { "Stick Left", "sl" }, { "Stick Right", "sr" },
    { "Half tilt", "half" },
};

const char *keymap_action_name(int a) { return a >= 0 && a < KA_COUNT ? actions[a].name : "?"; }
const char *keymap_action_id(int a) { return a >= 0 && a < KA_COUNT ? actions[a].id : "?"; }

void keymap_defaults(Keymap *km) {
    /* USB HID usage numbers = SDL scancodes */
    static const int def[KA_COUNT][KEYMAP_SLOTS] = {
        { 27, 0 },   /* A: X */
        { 6, 0 },    /* B: C */
        { 29, 0 },   /* Z: Z */
        { 40, 0 },   /* Start: Return */
        { 20, 0 },   /* L: Q */
        { 8, 0 },    /* R: E */
        { 12, 0 }, { 14, 0 }, { 13, 0 }, { 15, 0 },       /* C: I K J L */
        { 23, 0 }, { 10, 0 }, { 9, 0 }, { 11, 0 },        /* D-pad: T G F H */
        { 26, 82 }, { 22, 81 }, { 4, 80 }, { 7, 79 },     /* stick: W S A D, arrows */
        { 225, 229 },                                      /* half tilt: left/right Shift */
    };
    memcpy(km->key, def, sizeof def);
}

int keymap_reserved(int sc) { return sc == KEY_ESCAPE || sc == KEY_F1; }

int keymap_bind(Keymap *km, int a, int s, int sc, int *swapped_action) {
    if (a < 0 || a >= KA_COUNT || s < 0 || s >= KEYMAP_SLOTS || sc < 0 || sc >= KEY_MAX || keymap_reserved(sc))
        return -1;
    int old = km->key[a][s], swapped = 0;
    if (sc == old) return 0;
    if (sc != KEY_NONE)
        for (int o = 0; o < KA_COUNT; o++)
            for (int t = 0; t < KEYMAP_SLOTS; t++)
                if ((o != a || t != s) && km->key[o][t] == sc) {
                    km->key[o][t] = old;
                    swapped = 1;
                    if (swapped_action) *swapped_action = o;
                }
    km->key[a][s] = sc;
    return swapped;
}

int keymap_save(const Keymap *km, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "# n64run keyboard bindings for controller 1: input, then two SDL scancodes (0: none)\n");
    for (int a = 0; a < KA_COUNT; a++) fprintf(f, "%s %d %d\n", actions[a].id, km->key[a][0], km->key[a][1]);
    return fclose(f) == 0 ? 0 : -1;
}

int keymap_load(Keymap *km, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256], id[32];
    int applied = 0, seen[KEY_MAX] = { 0 };
    while (fgets(line, sizeof line, f)) {
        int k[KEYMAP_SLOTS];
        if (line[0] == '#' || sscanf(line, "%31s %d %d", id, &k[0], &k[1]) != 3) continue;
        int a = -1;
        for (int i = 0; i < KA_COUNT; i++) if (!strcmp(id, actions[i].id)) a = i;
        if (a < 0) continue;
        int ok = 1;
        for (int s = 0; s < KEYMAP_SLOTS; s++)
            if (k[s] < 0 || k[s] >= KEY_MAX || keymap_reserved(k[s]) || (k[s] && seen[k[s]])) ok = 0;
        if (!ok || (k[0] && k[0] == k[1])) continue;
        for (int s = 0; s < KEYMAP_SLOTS; s++) {
            /* a key loaded here leaves any default it had */
            for (int o = 0; o < KA_COUNT; o++)
                for (int t = 0; t < KEYMAP_SLOTS; t++)
                    if (k[s] && km->key[o][t] == k[s]) km->key[o][t] = KEY_NONE;
            km->key[a][s] = k[s];
            if (k[s]) seen[k[s]] = 1;
        }
        applied++;
    }
    fclose(f);
    return applied;
}

void keymap_read(const Keymap *km, const bool *keys, int nkeys, uint32_t *buttons, int *x, int *y) {
    static const uint32_t bits[14] = { PAD_A, PAD_B, PAD_Z, PAD_START, PAD_L, PAD_R, PAD_CUP, PAD_CDOWN,
                                       PAD_CLEFT, PAD_CRIGHT, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT };
    int held[KA_COUNT] = { 0 };
    for (int a = 0; a < KA_COUNT; a++)
        for (int s = 0; s < KEYMAP_SLOTS; s++) {
            int sc = km->key[a][s];
            if (sc > 0 && sc < nkeys && keys[sc]) held[a] = 1;
        }
    uint32_t b = 0;
    for (int a = 0; a < 14; a++) if (held[a]) b |= bits[a];
    int mag = held[KA_HALF] ? 40 : 80;
    *buttons = b;
    *x = (held[KA_SRIGHT] ? mag : 0) - (held[KA_SLEFT] ? mag : 0);
    *y = (held[KA_SUP] ? mag : 0) - (held[KA_SDOWN] ? mag : 0);
}

/* ---- ROMs ---- */

int rom_header_info(const uint8_t *raw, size_t n, RomEntry *e) {
    if (n < 64) return -1;
    uint8_t h[64];
    uint32_t w = (uint32_t)raw[0] << 24 | (uint32_t)raw[1] << 16 | (uint32_t)raw[2] << 8 | raw[3];
    for (unsigned i = 0; i < 64; i++) {
        if (w == 0x80371240u) h[i] = raw[i];            /* .z64 */
        else if (w == 0x37804012u) h[i] = raw[i ^ 1u];  /* .v64: halfwords swapped */
        else if (w == 0x40123780u) h[i] = raw[i ^ 3u];  /* .n64: little-endian words */
        else return -1;
    }
    size_t len = 20;
    while (len > 0 && (h[0x20 + len - 1] == ' ' || h[0x20 + len - 1] == 0)) len--;
    int printable = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = h[0x20 + i];
        int ok = c >= 0x20 && c < 0x7F;
        e->title[i] = ok ? (char)c : '?';
        printable += ok && c != ' ';
    }
    e->title[printable ? len : 0] = 0;
    for (unsigned i = 0; i < 4; i++) {
        uint8_t c = h[0x3B + i];
        e->code[i] = c >= 0x20 && c < 0x7F ? (char)c : '?';
    }
    e->code[4] = 0;
    static const struct { char c; const char *name; } regions[] = {
        { 'E', "USA" }, { 'J', "Japan" }, { 'P', "Europe" }, { 'D', "Germany" }, { 'F', "France" },
        { 'I', "Italy" }, { 'S', "Spain" }, { 'U', "Australia" }, { 'A', "Asia" }, { 'N', "Canada" },
        { 'X', "Europe" }, { 'Y', "Europe" }, { 'B', "Brazil" }, { 'C', "China" }, { 'K', "Korea" },
    };
    e->region[0] = 0;
    for (unsigned i = 0; i < sizeof regions / sizeof regions[0]; i++)
        if (h[0x3E] == (uint8_t)regions[i].c) snprintf(e->region, sizeof e->region, "%s", regions[i].name);
    return 0;
}

static int has_rom_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".z64") || !strcasecmp(dot, ".v64") || !strcasecmp(dot, ".n64"));
}

int rom_scan(const char *dir, RomEntry *out, int max) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    int n = 0;
    struct dirent *de;
    while (n < max && (de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || !has_rom_ext(de->d_name)) continue;
        RomEntry *e = &out[n];
        memset(e, 0, sizeof *e);
        if ((size_t)snprintf(e->path, sizeof e->path, "%s/%s", dir, de->d_name) >= sizeof e->path) continue;
        struct stat st;
        if (stat(e->path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        uint8_t raw[64];
        FILE *f = fopen(e->path, "rb");
        if (!f) continue;
        size_t got = fread(raw, 1, sizeof raw, f);
        fclose(f);
        if (rom_header_info(raw, got, e) != 0) continue;
        snprintf(e->file, sizeof e->file, "%s", de->d_name);
        if (!e->title[0]) { /* the file name without its extension */
            snprintf(e->title, sizeof e->title, "%s", de->d_name);
            char *dot = strrchr(e->title, '.');
            if (dot && dot != e->title) *dot = 0;
        }
        char sav[1100];
        snprintf(sav, sizeof sav, "%s.sav", e->path);
        e->has_save = stat(sav, &st) == 0;
        n++;
    }
    closedir(d);
    return n;
}

static int rom_cmp(const void *pa, const void *pb) {
    const RomEntry *a = pa, *b = pb;
    if (a->played != b->played) return a->played > b->played ? -1 : 1;
    int c = strcasecmp(a->title, b->title);
    return c ? c : strcmp(a->file, b->file);
}
void rom_sort(RomEntry *e, int n) {
    if (n > 1) qsort(e, (size_t)n, sizeof *e, rom_cmp);
}

void tile_color(const char *title, uint8_t rgb[3]) {
    uint32_t h = 2166136261u;
    for (const char *p = title; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    /* hue from the hash; saturation 0.55, value 0.70 (HSV) */
    unsigned hue = h % 360u, sector = hue / 60u, f = hue % 60u;
    unsigned v = 178, p = v * 45u / 100u, q = v - (v - p) * f / 60u, t = p + (v - p) * f / 60u;
    unsigned r, g, b;
    switch (sector) {
    case 0: r = v; g = t; b = p; break;
    case 1: r = q; g = v; b = p; break;
    case 2: r = p; g = v; b = t; break;
    case 3: r = p; g = q; b = v; break;
    case 4: r = t; g = p; b = v; break;
    default: r = v; g = p; b = q; break;
    }
    rgb[0] = (uint8_t)r; rgb[1] = (uint8_t)g; rgb[2] = (uint8_t)b;
}

/* ---- home navigation ---- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void home_nav(HomeNav *h, int dx, int dy, int ntiles, int nbuttons) {
    if (ntiles <= 0) h->row = 1;
    else if (dy > 0) h->row = 1;
    else if (dy < 0) h->row = 0;
    if (h->row == 0) h->tile = clampi(h->tile + (dy ? 0 : dx), 0, ntiles - 1);
    else h->button = clampi(h->button + (dy ? 0 : dx), 0, nbuttons > 0 ? nbuttons - 1 : 0);
    if (ntiles > 0) h->tile = clampi(h->tile, 0, ntiles - 1);
}
