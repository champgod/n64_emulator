/* n64run's home menu and controls overlay; see ui.h. */
#include "ui.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct { Uint8 r, g, b, a; } Col;
static const Col BG = { 44, 45, 50, 255 }, FG = { 236, 236, 240, 255 }, DIM = { 150, 152, 162, 255 };
static const Col ACCENT = { 0, 196, 226, 255 }, PANEL = { 30, 31, 36, 244 }, PILL = { 62, 64, 72, 255 };
static const Col BUTTON = { 72, 74, 84, 255 }, BADGE = { 0, 0, 0, 150 };

/* ---- drawing helpers (logical coordinates) ---- */

static void color(SDL_Renderer *r, Col c) { SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a); }
static Col alpha(Col c, float a) { c.a = (Uint8)(a < 0 ? 0 : a > 255 ? 255 : a); return c; }

static float text_w(const char *s, float scale) { return (float)strlen(s) * 8.0f * scale; }
static void text(SDL_Renderer *r, float x, float y, float scale, Col c, const char *s) {
    float sx, sy;
    SDL_GetRenderScale(r, &sx, &sy);
    SDL_SetRenderScale(r, sx * scale, sy * scale);
    color(r, c);
    SDL_RenderDebugText(r, x / scale, y / scale, s);
    SDL_SetRenderScale(r, sx, sy);
}
static void text_c(SDL_Renderer *r, float cx, float y, float scale, Col c, const char *s) {
    text(r, cx - text_w(s, scale) / 2.0f, y, scale, c, s);
}
/* copy at most n characters, with ".." if cut */
static void clip(char *out, size_t cap, const char *s, size_t n) {
    size_t len = strlen(s);
    if (n + 1 > cap) n = cap - 1;
    if (len <= n) { snprintf(out, cap, "%s", s); return; }
    snprintf(out, cap, "%.*s..", (int)(n - 2), s);
}

/* half-width of a rounded rectangle's corner at row offset i (0 = top) */
static float corner_dx(float rad, float i) {
    float dy = rad - (i + 0.5f);
    if (dy <= 0) return 0;
    return rad - sqrtf(rad * rad - dy * dy);
}
static void fill_rrect(SDL_Renderer *r, float x, float y, float w, float h, float rad, Col c) {
    if (rad > w / 2) rad = w / 2;
    if (rad > h / 2) rad = h / 2;
    color(r, c);
    int ri = (int)ceilf(rad);
    for (int i = 0; i < ri; i++) {
        float dx = corner_dx(rad, (float)i);
        SDL_FRect top = { x + dx, y + (float)i, w - 2 * dx, 1 }, bot = { x + dx, y + h - 1 - (float)i, w - 2 * dx, 1 };
        SDL_RenderFillRect(r, &top);
        SDL_RenderFillRect(r, &bot);
    }
    SDL_FRect mid = { x, y + (float)ri, w, h - 2 * (float)ri };
    if (mid.h > 0) SDL_RenderFillRect(r, &mid);
}
static void fill_circle(SDL_Renderer *r, float cx, float cy, float rad, Col c) {
    fill_rrect(r, cx - rad, cy - rad, 2 * rad, 2 * rad, rad, c);
}
/* the span of a rounded rectangle on row y (integer rows from its top) */
static int rrect_span(float x, float y, float w, float h, float rad, float row, float *x0, float *x1) {
    if (row < y || row >= y + h) return 0;
    float i = row - y, dx = 0;
    if (i < rad) dx = corner_dx(rad, i);
    else if (i >= h - rad) dx = corner_dx(rad, h - 1 - i);
    *x0 = x + dx; *x1 = x + w - dx;
    return 1;
}
static void ring_rrect(SDL_Renderer *r, float x, float y, float w, float h, float rad, float t, Col c) {
    color(r, c);
    for (float row = y; row < y + h; row += 1) {
        float o0, o1, i0, i1;
        if (!rrect_span(x, y, w, h, rad, row, &o0, &o1)) continue;
        if (rrect_span(x + t, y + t, w - 2 * t, h - 2 * t, rad - t > 0 ? rad - t : 0, row, &i0, &i1)) {
            SDL_FRect a = { o0, row, i0 - o0, 1 }, b = { i1, row, o1 - i1, 1 };
            SDL_RenderFillRect(r, &a);
            SDL_RenderFillRect(r, &b);
        } else {
            SDL_FRect a = { o0, row, o1 - o0, 1 };
            SDL_RenderFillRect(r, &a);
        }
    }
}
/* paint the area outside a rounded rectangle's corners (over a square image) */
static void cut_corners(SDL_Renderer *r, float x, float y, float w, float h, float rad, Col bg) {
    color(r, bg);
    int ri = (int)ceilf(rad);
    for (int i = 0; i < ri; i++) {
        float dx = corner_dx(rad, (float)i);
        SDL_FRect q[4] = { { x, y + (float)i, dx, 1 }, { x + w - dx, y + (float)i, dx, 1 },
                           { x, y + h - 1 - (float)i, dx, 1 }, { x + w - dx, y + h - 1 - (float)i, dx, 1 } };
        SDL_RenderFillRects(r, q, 4);
    }
}
static void triangle(SDL_Renderer *r, float x0, float y0, float x1, float y1, float x2, float y2, Col c) {
    SDL_FColor fc = { (float)c.r / 255.0f, (float)c.g / 255.0f, (float)c.b / 255.0f, (float)c.a / 255.0f };
    SDL_Vertex v[3] = { { { x0, y0 }, fc, { 0, 0 } }, { { x1, y1 }, fc, { 0, 0 } }, { { x2, y2 }, fc, { 0, 0 } } };
    SDL_RenderGeometry(r, NULL, v, 3, NULL, 0);
}
static void fill_rect(SDL_Renderer *r, float x, float y, float w, float h, Col c) {
    SDL_FRect q = { x, y, w, h };
    color(r, c);
    SDL_RenderFillRect(r, &q);
}

/* ---- home menu ---- */

#define TILE 256.0f
#define GAP 22.0f
#define ROW_X 80.0f
#define ROW_Y 196.0f
#define BAND 158.0f /* the title band's top within a tile */
#define BTN_Y 548.0f
#define BTN_R 34.0f
#define BTN_STEP 124.0f

static const char *button_label[HOME_NBTN] = { "Controls", "ROM folder", "Refresh", "Quit" };

static float tile_x(const HomeView *v, int i) { return ROW_X + (float)i * (TILE + GAP) - v->scroll; }
static float button_x(int i) { return (float)UI_W / 2.0f + ((float)i - (float)(HOME_NBTN - 1) / 2.0f) * BTN_STEP; }

static void initials(const char *title, char out[3]) {
    int n = 0, start = 1;
    for (const char *p = title; *p && n < 2; p++) {
        if (isalnum((unsigned char)*p)) {
            if (start) out[n++] = (char)toupper((unsigned char)*p);
            start = 0;
        } else start = 1;
    }
    if (!n) out[n++] = '?';
    out[n] = 0;
}

static void draw_icon(SDL_Renderer *r, int which, float cx, float cy) {
    Col w = FG;
    switch (which) {
    case HOME_BTN_CONTROLS: /* a controller: body, grips, d-pad, buttons */
        fill_rrect(r, cx - 19, cy - 9, 38, 18, 9, w);
        fill_rrect(r, cx - 19, cy - 4, 11, 16, 5, w);
        fill_rrect(r, cx + 8, cy - 4, 11, 16, 5, w);
        fill_rect(r, cx - 14, cy - 2, 8, 2, BUTTON);
        fill_rect(r, cx - 11, cy - 5, 2, 8, BUTTON);
        fill_circle(r, cx + 9, cy - 2, 2.2f, BUTTON);
        fill_circle(r, cx + 13, cy + 1, 2.2f, BUTTON);
        break;
    case HOME_BTN_FOLDER:
        fill_rrect(r, cx - 17, cy - 12, 14, 8, 2, w);
        fill_rrect(r, cx - 17, cy - 8, 34, 21, 3, w);
        fill_rect(r, cx - 14, cy - 4, 28, 2, BUTTON);
        break;
    case HOME_BTN_REFRESH: /* a ring with a gap and an arrow head */
        ring_rrect(r, cx - 14, cy - 14, 28, 28, 14, 4, w);
        fill_rect(r, cx + 2, cy - 15, 14, 12, BUTTON);
        triangle(r, cx + 1, cy - 19, cx + 1, cy - 5, cx + 10, cy - 12, w);
        break;
    default: /* power: a ring open at the top and a bar */
        ring_rrect(r, cx - 14, cy - 13, 28, 28, 14, 4, w);
        fill_rect(r, cx - 6, cy - 16, 12, 12, BUTTON);
        fill_rrect(r, cx - 2, cy - 18, 4, 16, 2, w);
        break;
    }
}

/* a key cap and its label; returns the width used */
static float hint(SDL_Renderer *r, float x, float y, const char *key, const char *label, int draw) {
    float kw = text_w(key, 1.5f) + 16, lw = text_w(label, 2);
    if (draw) {
        fill_rrect(r, x, y - 3, kw, 24, 12, PILL);
        text(r, x + 8, y + 3, 1.5f, FG, key);
        text(r, x + kw + 8, y + 1, 2, DIM, label);
    }
    return kw + 8 + lw + 28;
}

void ui_home_draw(SDL_Renderer *r, HomeView *v, double t) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    color(r, BG);
    SDL_RenderClear(r);
    float pulse = 0.5f + 0.5f * (float)sin(t * 4.0);
    char buf[256];

    /* top bar: player, name; clock on the right */
    fill_circle(r, 72, 58, 26, ACCENT);
    text_c(r, 72, 50, 2, BG, "P1");
    text(r, 114, 50, 2, FG, "n64emulator");
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    strftime(buf, sizeof buf, "%H:%M", &lt);
    text(r, (float)UI_W - 64 - text_w(buf, 3), 46, 3, FG, buf);
    if (v->pad_connected) {
        float x = (float)UI_W - 64 - text_w(buf, 3) - 96;
        fill_rrect(r, x, 46, 72, 26, 13, PILL);
        text_c(r, x + 36, 52, 1.5f, FG, "PAD");
    }

    /* the tile row: keep the selected tile in view (animated) */
    if (v->nroms > 0) {
        float sel = ROW_X + (float)v->nav.tile * (TILE + GAP), target = v->scroll;
        float right = (float)UI_W - ROW_X - TILE;
        if (sel - target > right) target = sel - right;
        if (sel - target < ROW_X) target = sel - ROW_X;
        v->scroll += (target - v->scroll) * 0.3f;
        if (fabsf(target - v->scroll) < 0.5f) v->scroll = target;
        const RomEntry *e = &v->roms[v->nav.tile];
        if (v->nav.row == 0) {
            clip(buf, sizeof buf, e->title, 44);
            text(r, ROW_X, 136, 3, ACCENT, buf);
        }
        for (int i = 0; i < v->nroms; i++) {
            float x = tile_x(v, i);
            if (x > (float)UI_W || x + TILE < 0) continue;
            const RomEntry *re = &v->roms[i];
            if (v->nav.row == 0 && i == v->nav.tile)
                ring_rrect(r, x - 9, ROW_Y - 9, TILE + 18, TILE + 18, 26, 5, alpha(ACCENT, 140 + 115 * pulse));
            SDL_Texture *th = v->thumbs ? v->thumbs[i] : NULL;
            if (th) {
                float w, h;
                SDL_GetTextureSize(th, &w, &h);
                float side = w < h ? w : h;
                SDL_FRect src = { (w - side) / 2, (h - side) / 2, side, side }, dst = { x, ROW_Y, TILE, TILE };
                SDL_RenderTexture(r, th, &src, &dst);
                cut_corners(r, x, ROW_Y, TILE, TILE, 16, BG);
            } else {
                uint8_t rgb[3];
                tile_color(re->title, rgb);
                Col c = { rgb[0], rgb[1], rgb[2], 255 }, dark = { (Uint8)(rgb[0] * 3 / 4), (Uint8)(rgb[1] * 3 / 4), (Uint8)(rgb[2] * 3 / 4), 255 };
                fill_rrect(r, x, ROW_Y, TILE, TILE, 16, c);
                fill_rrect(r, x, ROW_Y + BAND, TILE, TILE - BAND, 16, dark); /* whole pixels: no seams */
                fill_rect(r, x, ROW_Y + BAND, TILE, 16, dark);
                char in[3];
                initials(re->title, in);
                text_c(r, x + TILE / 2, ROW_Y + 50, 8, FG, in);
                clip(buf, sizeof buf, re->title, 14);
                text_c(r, x + TILE / 2, ROW_Y + BAND + 22, 2, FG, buf);
                if (re->region[0]) text_c(r, x + TILE / 2, ROW_Y + BAND + 50, 1.5f, alpha(FG, 200), re->region);
            }
            if (re->has_save) {
                fill_rrect(r, x + TILE - 64, ROW_Y + 10, 54, 22, 11, BADGE);
                text_c(r, x + TILE - 37, ROW_Y + 15, 1.5f, FG, "SAVE");
            }
        }
    } else {
        fill_rrect(r, ROW_X, ROW_Y, (float)UI_W - 2 * ROW_X, TILE, 18, (Col){ 54, 56, 62, 255 });
        text_c(r, (float)UI_W / 2, ROW_Y + 56, 3, FG, "No games found");
        text_c(r, (float)UI_W / 2, ROW_Y + 112, 2, DIM, "Put .z64 / .v64 / .n64 files in:");
        clip(buf, sizeof buf, v->rom_dir ? v->rom_dir : "roms", 60);
        text_c(r, (float)UI_W / 2, ROW_Y + 142, 2, ACCENT, buf);
        text_c(r, (float)UI_W / 2, ROW_Y + 186, 2, DIM, "then choose Refresh below.");
    }

    /* round buttons */
    for (int i = 0; i < HOME_NBTN; i++) {
        float cx = button_x(i);
        int sel = v->nav.row == 1 && v->nav.button == i;
        if (sel) ring_rrect(r, cx - BTN_R - 8, BTN_Y - BTN_R - 8, 2 * BTN_R + 16, 2 * BTN_R + 16, BTN_R + 8, 4, alpha(ACCENT, 140 + 115 * pulse));
        fill_circle(r, cx, BTN_Y, BTN_R, BUTTON);
        draw_icon(r, i, cx, BTN_Y);
        if (sel) text_c(r, cx, BTN_Y + BTN_R + 18, 2, ACCENT, button_label[i]);
    }

    /* hint bar */
    fill_rect(r, 48, 650, (float)UI_W - 96, 1, (Col){ 80, 82, 90, 255 });
    snprintf(buf, sizeof buf, "%d game%s", v->nroms, v->nroms == 1 ? "" : "s");
    text(r, 64, 674, 2, DIM, buf);
    float total = hint(r, 0, 0, "ENTER", "Start", 0) + hint(r, 0, 0, "F1", "Controls", 0) + hint(r, 0, 0, "ESC", "Back", 0);
    float x = (float)UI_W - 64 - total + 28;
    x += hint(r, x, 673, "ENTER", "Start", 1);
    x += hint(r, x, 673, "F1", "Controls", 1);
    hint(r, x, 673, "ESC", "Back", 1);

    if (v->toast[0] && SDL_GetTicks() < v->toast_until) {
        float w = text_w(v->toast, 2) + 40;
        fill_rrect(r, ((float)UI_W - w) / 2, 604, w, 34, 17, (Col){ 20, 20, 24, 230 });
        text_c(r, (float)UI_W / 2, 613, 2, FG, v->toast);
    }
}

/* ---- controls overlay ---- */

#define KCOL0 160.0f
#define KCOL1 660.0f
#define KROW0 176.0f
#define KROW_H 44.0f
#define KROWS 10

static void key_name(int sc, char *out, size_t cap) {
    if (sc == KEY_NONE) { snprintf(out, cap, "-"); return; }
    const char *n = SDL_GetScancodeName((SDL_Scancode)sc);
    char tmp[64];
    if (!n || !n[0]) snprintf(tmp, sizeof tmp, "#%d", sc);
    else snprintf(tmp, sizeof tmp, "%s", n);
    for (char *p = tmp; *p; p++) *p = (char)toupper((unsigned char)*p);
    if (strlen(tmp) >= 10 && (!strncmp(tmp, "LEFT ", 5) || !strncmp(tmp, "RIGHT ", 6))) { /* "RIGHT SHIFT": "R SHIFT" */
        char *sp = strchr(tmp, ' ');
        memmove(tmp + 1, sp, strlen(sp) + 1);
    }
    clip(out, cap, tmp, 10);
}

static void key_pos(int a, float *x, float *y) {
    *x = a < KROWS ? KCOL0 : KCOL1;
    *y = KROW0 + (float)(a < KROWS ? a : a - KROWS) * KROW_H;
}

void ui_keys_draw(SDL_Renderer *r, const Keymap *km, const KeysView *kv, SDL_Texture *bg, double t) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    color(r, (Col){ 0, 0, 0, 255 });
    SDL_RenderClear(r);
    if (bg) {
        SDL_FRect dst = { (float)(UI_W - UI_H * 4 / 3) / 2, 0, (float)UI_H * 4 / 3, (float)UI_H };
        SDL_RenderTexture(r, bg, NULL, &dst);
        fill_rect(r, 0, 0, UI_W, UI_H, (Col){ 0, 0, 0, 150 });
    } else {
        color(r, BG);
        SDL_RenderClear(r);
    }
    fill_rrect(r, 120, 48, 1040, 624, 24, PANEL);
    text(r, KCOL0, 80, 3, FG, "CONTROLS");
    text(r, KCOL0, 118, 2, DIM, "Keyboard - controller 1");
    text(r, 1120 - text_w("Gamepads: fixed layout", 1.5f), 88, 1.5f, DIM, "Gamepads: fixed layout");
    char name[32];
    int blink = ((int)(t * 3.0)) & 1;
    for (int a = 0; a < KA_COUNT; a++) {
        float x, y;
        key_pos(a, &x, &y);
        text(r, x, y + 9, 2, FG, keymap_action_name(a));
        for (int s = 0; s < KEYMAP_SLOTS; s++) {
            float px = x + 196 + (float)s * 140;
            int sel = kv->action == a && kv->slot == s;
            Col pc = sel ? (kv->waiting ? alpha(ACCENT, blink ? 255 : 150) : ACCENT) : PILL;
            fill_rrect(r, px, y, 128, 32, 16, pc);
            if (sel && kv->waiting) snprintf(name, sizeof name, "PRESS KEY");
            else key_name(km->key[a][s], name, sizeof name);
            text_c(r, px + 64, y + 10, 1.5f, sel ? BG : FG, name);
        }
    }
    if (kv->msg[0] && SDL_GetTicks() < kv->msg_until) text_c(r, (float)UI_W / 2, 616, 2, ACCENT, kv->msg);
    const char *h = kv->waiting ? "Press the new key   -   ESC cancels"
                                : "ARROWS move   ENTER change   BACKSPACE clear   F5 defaults   F1/ESC close";
    text_c(r, (float)UI_W / 2, 646, 1.5f, DIM, h);
}

/* ---- loops ---- */

static void keys_move(KeysView *kv, int dx, int dy) {
    int col = kv->action >= KROWS, row = col ? kv->action - KROWS : kv->action;
    if (dy < 0 && row > 0) kv->action--;
    if (dy > 0 && ((!col && row < KROWS - 1) || (col && kv->action < KA_COUNT - 1))) kv->action++;
    if (dx > 0) {
        if (kv->slot == 0) kv->slot = 1;
        else if (!col) { kv->action = KROWS + row < KA_COUNT ? KROWS + row : KA_COUNT - 1; kv->slot = 0; }
    }
    if (dx < 0) {
        if (kv->slot == 1) kv->slot = 0;
        else if (col) { kv->action = row; kv->slot = 1; }
    }
}

static void keys_msg(KeysView *kv, const char *m) {
    snprintf(kv->msg, sizeof kv->msg, "%s", m);
    kv->msg_until = SDL_GetTicks() + 2500;
}

static void gamepad_event(const SDL_Event *e, SDL_Gamepad **gp) {
    if (!gp) return;
    if (e->type == SDL_EVENT_GAMEPAD_ADDED && !*gp) *gp = SDL_OpenGamepad(e->gdevice.which);
    if (e->type == SDL_EVENT_GAMEPAD_REMOVED && *gp && SDL_GetGamepadID(*gp) == e->gdevice.which) {
        SDL_CloseGamepad(*gp);
        *gp = NULL;
    }
}

int ui_keys_run(SDL_Renderer *r, Keymap *km, const char *path, SDL_Texture *bg, SDL_Gamepad **gp) {
    int lw, lh;
    SDL_RendererLogicalPresentation mode;
    SDL_GetRenderLogicalPresentation(r, &lw, &lh, &mode);
    SDL_SetRenderLogicalPresentation(r, UI_W, UI_H, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    KeysView kv = { 0, 0, 0, "", 0 };
    int result = -1;
    while (result < 0) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            gamepad_event(&e, gp);
            if (e.type == SDL_EVENT_QUIT) { result = 1; break; }
            if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !kv.waiting) {
                switch (e.gbutton.button) {
                case SDL_GAMEPAD_BUTTON_DPAD_UP: keys_move(&kv, 0, -1); break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: keys_move(&kv, 0, 1); break;
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT: keys_move(&kv, -1, 0); break;
                case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: keys_move(&kv, 1, 0); break;
                case SDL_GAMEPAD_BUTTON_EAST: case SDL_GAMEPAD_BUTTON_BACK: result = 0; break;
                default: break;
                }
            }
            if (e.type != SDL_EVENT_KEY_DOWN) continue;
            int sc = (int)e.key.scancode;
            if (kv.waiting) {
                if (e.key.repeat) continue;
                kv.waiting = 0;
                if (sc == KEY_ESCAPE || sc == KEY_F1) continue;
                int other = -1, res = keymap_bind(km, kv.action, kv.slot, sc, &other);
                char m[96];
                if (res < 0) keys_msg(&kv, "That key is reserved");
                else {
                    if (res == 1) { snprintf(m, sizeof m, "Swapped with %s", keymap_action_name(other)); keys_msg(&kv, m); }
                    if (path && keymap_save(km, path) != 0) keys_msg(&kv, "Could not save the bindings");
                }
                continue;
            }
            switch (sc) {
            case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_F1: result = 0; break;
            case SDL_SCANCODE_UP: keys_move(&kv, 0, -1); break;
            case SDL_SCANCODE_DOWN: keys_move(&kv, 0, 1); break;
            case SDL_SCANCODE_LEFT: keys_move(&kv, -1, 0); break;
            case SDL_SCANCODE_RIGHT: keys_move(&kv, 1, 0); break;
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
                if (!e.key.repeat) kv.waiting = 1;
                break;
            case SDL_SCANCODE_BACKSPACE: case SDL_SCANCODE_DELETE:
                keymap_bind(km, kv.action, kv.slot, KEY_NONE, NULL);
                if (path) keymap_save(km, path);
                break;
            case SDL_SCANCODE_F5:
                keymap_defaults(km);
                if (path) keymap_save(km, path);
                keys_msg(&kv, "Default keys restored");
                break;
            default: break;
            }
        }
        ui_keys_draw(r, km, &kv, bg, (double)SDL_GetTicks() / 1000.0);
        SDL_RenderPresent(r);
        SDL_Delay(15);
    }
    SDL_SetRenderLogicalPresentation(r, lw, lh, mode);
    return result;
}

static void toast(HomeView *v, const char *m) {
    snprintf(v->toast, sizeof v->toast, "%s", m);
    v->toast_until = SDL_GetTicks() + 2500;
}

/* returns >= 0: a game to start; -1: quit; -2: stay */
static int home_activate(SDL_Renderer *r, HomeView *v, const HomeHooks *h) {
    if (v->nav.row == 0 && v->nroms > 0) return v->nav.tile;
    char m[160];
    switch (v->nav.button) {
    case HOME_BTN_CONTROLS:
        if (ui_keys_run(r, h->km, h->keys_path, NULL, h->gp)) return -1;
        break;
    case HOME_BTN_FOLDER: {
        char abs[1024], url[1100];
        if (v->rom_dir && realpath(v->rom_dir, abs)) {
            snprintf(url, sizeof url, "file://%s", abs);
            if (!SDL_OpenURL(url)) toast(v, "Could not open the folder");
        } else toast(v, "The ROM folder does not exist yet");
        break;
    }
    case HOME_BTN_REFRESH:
        if (h->rescan) h->rescan(v, h->ctx);
        snprintf(m, sizeof m, "Found %d game%s", v->nroms, v->nroms == 1 ? "" : "s");
        toast(v, m);
        break;
    default:
        return -1;
    }
    return -2;
}

int ui_home_run(SDL_Renderer *r, HomeView *v, const HomeHooks *h) {
    SDL_SetRenderLogicalPresentation(r, UI_W, UI_H, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    uint64_t stick_t = 0;
    for (;;) {
        int act = 0, dx = 0, dy = 0;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            gamepad_event(&e, h->gp);
            if (e.type == SDL_EVENT_QUIT) return -1;
            if (e.type == SDL_EVENT_KEY_DOWN) {
                switch (e.key.scancode) {
                case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: dx = -1; break;
                case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: dx = 1; break;
                case SDL_SCANCODE_UP: case SDL_SCANCODE_W: dy = -1; break;
                case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: dy = 1; break;
                case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
                    if (!e.key.repeat) act = 1;
                    break;
                case SDL_SCANCODE_ESCAPE: /* back: to the Quit button (choosing it quits) */
                    v->nav.row = 1; v->nav.button = HOME_BTN_POWER;
                    break;
                case SDL_SCANCODE_F1:
                    if (ui_keys_run(r, h->km, h->keys_path, NULL, h->gp)) return -1;
                    break;
                default: break;
                }
            }
            if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                switch (e.gbutton.button) {
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT: dx = -1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: dx = 1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_UP: dy = -1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: dy = 1; break;
                case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_START: act = 1; break;
                case SDL_GAMEPAD_BUTTON_EAST: v->nav.row = 1; v->nav.button = HOME_BTN_POWER; break;
                case SDL_GAMEPAD_BUTTON_BACK:
                    if (ui_keys_run(r, h->km, h->keys_path, NULL, h->gp)) return -1;
                    break;
                default: break;
                }
            }
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                SDL_ConvertEventToRenderCoordinates(r, &e);
                float mx = e.button.x, my = e.button.y;
                for (int i = 0; i < v->nroms; i++) {
                    float x = tile_x(v, i);
                    if (mx >= x && mx < x + TILE && my >= ROW_Y && my < ROW_Y + TILE) {
                        if (v->nav.row == 0 && v->nav.tile == i) act = 1;
                        v->nav.row = 0; v->nav.tile = i;
                    }
                }
                for (int i = 0; i < HOME_NBTN; i++) {
                    float ddx = mx - button_x(i), ddy = my - BTN_Y;
                    if (ddx * ddx + ddy * ddy <= BTN_R * BTN_R) {
                        if (v->nav.row == 1 && v->nav.button == i) act = 1;
                        v->nav.row = 1; v->nav.button = i;
                    }
                }
            }
        }
        SDL_Gamepad *gp = h->gp ? *h->gp : NULL;
        v->pad_connected = gp != NULL;
        if (gp && SDL_GetTicks() - stick_t > 220) { /* left stick, repeating */
            int sx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX), sy = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY);
            int mx = sx > 20000 ? 1 : sx < -20000 ? -1 : 0, my = sy > 20000 ? 1 : sy < -20000 ? -1 : 0;
            if (mx || my) { dx = mx; dy = my; stick_t = SDL_GetTicks(); }
        }
        if (dx || dy) home_nav(&v->nav, dx, dy, v->nroms, HOME_NBTN);
        if (act) {
            int res = home_activate(r, v, h);
            if (res != -2) return res;
            SDL_SetRenderLogicalPresentation(r, UI_W, UI_H, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        }
        ui_home_draw(r, v, (double)SDL_GetTicks() / 1000.0);
        SDL_RenderPresent(r);
        SDL_Delay(15);
    }
}
