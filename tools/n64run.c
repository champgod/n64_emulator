/*
 * n64run: run a cartridge with a window (SDL3) showing the VI's picture.
 *
 *   n64run                               the home menu: the games in ./roms
 *   n64run --rom-dir DIR                 the home menu for the games in DIR
 *   n64run rom.z64                       one game; Esc or closing the window quits
 *   n64run rom.z64 --frames N --dump f.bmp [--headless]
 *                                        stop after N VI fields and save the
 *                                        last picture as a 24-bit BMP
 *   --save none|eeprom4k|eeprom16k|sram|flash   override the save type
 *   --rdp-threads N    draw on N threads (default: the CPU count, at most
 *                      8; 1: one thread); the picture is the same
 *   --rdp-min-pixels N smaller primitives are drawn on one thread (tuning)
 *   --rdp-async 0|1    RDP commands on a thread of their own, overlapping
 *                      the CPU and RSP (default 1); the picture is the same
 *   --rdp-check-bounds (testing) check every RDP RDRAM access against the
 *                      bound --rdp-async relies on; counts printed at exit
 *   --frame-hashes     print a hash of each field's picture (FNV-1a) to
 *                      stdout, to compare runs
 *   --press F:BUTTON[:N]  hold BUTTON on controller 1 from field F for N
 *                      fields (default 6); repeatable. BUTTON: a b z start
 *                      l r cu cd cl cr du dd dl dr, or up down left right
 *                      (the stick, full)
 *   --dump-every N DIR save the picture every N fields as DIR/fFIELD.bmp
 *   --save-file PATH   keep the save in PATH instead of rom.z64.sav
 *   --keys PATH        keyboard bindings file (default n64run-keys.cfg)
 *
 * Home menu (tools/ui.c): a row of game tiles (the header's title; the last
 * picture once played, in rom.z64.png), buttons under it (Controls, ROM
 * folder, Refresh, Quit). Arrows/WASD or a gamepad move, Enter/A starts,
 * mouse clicks select and start. In a game started there, Esc returns home
 * (the save is written).
 *
 * F1 (in a game or the menu): the controls overlay, which rebinds the
 * keyboard for controller 1 (the game waits). Bindings go in --keys.
 *
 * Audio: the AI's samples play through the default SDL audio device.
 *
 * The save is kept in rom.z64.sav (raw bytes, the size of the save type):
 * loaded at start, written when it changes (checked once a second) and at
 * exit.
 *
 * .z64 (big-endian), .v64 (byte-swapped) and .n64 (little-endian words) are
 * detected from the header's first word. The boot is n64sys_hle_boot.
 * A picture is taken each time V_CURRENT wraps (the end of a field).
 *
 * Controller 1, keyboard defaults (F1 changes them) or the first SDL gamepad:
 *   stick: W A S D or arrow keys (Shift: half way)   A: X   B: C   Z: Z
 *   Start: Enter   L: Q   R: E   C buttons: I J K L   D-pad: T F G H
 */
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <SDL3/SDL.h>

#include "../src/n64sys.h"
#include "../src/stretch.h"
#include "../src/vi.h"
#include "../src/pif.h"
#include "frontend.h"
#include "ui.h"

static uint8_t *load(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = n > 0 ? malloc((size_t)n) : NULL;
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    *size = buf ? (size_t)n : 0;
    return buf;
}

/* Returns 0 if the byte order was recognised (and fixed), -1 otherwise */
static int to_z64(uint8_t *rom, size_t size) {
    uint32_t w = (uint32_t)rom[0] << 24 | (uint32_t)rom[1] << 16 | (uint32_t)rom[2] << 8 | rom[3];
    if (w == 0x80371240u) return 0;
    if (w == 0x37804012u) { /* .v64: halfwords byte-swapped */
        for (size_t i = 0; i + 1 < size; i += 2) { uint8_t t = rom[i]; rom[i] = rom[i + 1]; rom[i + 1] = t; }
        return 0;
    }
    if (w == 0x40123780u) { /* .n64: little-endian words */
        for (size_t i = 0; i + 3 < size; i += 4) {
            uint8_t a = rom[i], b = rom[i + 1];
            rom[i] = rom[i + 3]; rom[i + 1] = rom[i + 2]; rom[i + 2] = b; rom[i + 3] = a;
        }
        return 0;
    }
    return -1;
}

static void le(uint8_t *p, uint32_t v, unsigned n) { for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static int save_bmp(const char *path, const ViFrame *f) {
    FILE *o = fopen(path, "wb");
    if (!o) return -1;
    uint32_t row = ((uint32_t)f->w * 3u + 3u) & ~3u, img = row * (uint32_t)f->h;
    uint8_t h[54] = { 'B', 'M' };
    le(h + 2, 54 + img, 4); le(h + 10, 54, 4); le(h + 14, 40, 4);
    le(h + 18, (uint32_t)f->w, 4); le(h + 22, (uint32_t)f->h, 4); le(h + 26, 1, 2); le(h + 28, 24, 2);
    le(h + 34, img, 4);
    fwrite(h, 1, 54, o);
    uint8_t *line = calloc(row, 1);
    for (int y = f->h - 1; y >= 0; y--) {
        for (int x = 0; x < f->w; x++) {
            uint32_t p = f->px[y * f->w + x];
            line[x * 3] = (uint8_t)p; line[x * 3 + 1] = (uint8_t)(p >> 8); line[x * 3 + 2] = (uint8_t)(p >> 16);
        }
        fwrite(line, 1, row, o);
    }
    free(line);
    return fclose(o);
}

static uint32_t pixels[VI_MAX_W * VI_MAX_H];
static uint8_t save_shadow[SAVE_FLASH_SIZE];

/* Audio: samples from the AI collect here and go to an SDL audio stream
   once per VI field, at the AI's current rate.
   Pacing: the emulator waits while more than AUDIO_HIGH_MS of sound is
   queued, so running faster than real time no longer piles up audio.
   Slowdown: when emulation runs behind real time (samples made per real
   second), the sound is time-stretched by that ratio (src/stretch.c,
   audio_ctl_tempo: same pitch, longer), a little more while the queue is
   short so it refills; at full speed it passes through unchanged.
   Underruns: if the device drains anyway, it is paused until
   AUDIO_CUSHION_MS has queued again (a last resort). */
#define AUDIO_HIGH_MS    80u
#define AUDIO_CUSHION_MS 50u
#define AUDIO_TARGET_MS  40u /* queue level stretching aims to keep */
static Stretch stretch;
static int16_t sbuf[2 * 65536];
static AudioCtl actl = { 1.0, 0 };
static uint64_t speed_t0;
static int16_t abuf[2 * 16384];
static unsigned an;
static int audio_paused;
static void on_sample(void *ctx, int16_t l, int16_t r) {
    (void)ctx;
    if (an + 2 <= sizeof abuf / sizeof abuf[0]) { abuf[an++] = l; abuf[an++] = r; }
}

static void audio_flush(SDL_AudioStream **st, uint32_t rate, uint32_t *cur_rate) {
    if (!an) return;
    SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, (int)rate };
    if (!*st) {
        *st = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (!*st) fprintf(stderr, "audio: %s\n", SDL_GetError());
        audio_paused = 1; /* starts once the cushion is queued */
        *cur_rate = rate;
        stretch_init(&stretch, rate);
    } else if (rate != *cur_rate) {
        SDL_SetAudioStreamFormat(*st, &spec, NULL);
        *cur_rate = rate;
        stretch_init(&stretch, rate);
    }
    /* emulation speed: these samples against the real time they took */
    uint64_t now = SDL_GetTicksNS();
    double speed = 1.0; /* first chunk, or after a long stop: assume full speed */
    if (speed_t0 && now > speed_t0 && now - speed_t0 < 500000000ull)
        speed = (double)(an / 2u) / ((double)rate * (double)(now - speed_t0) * 1e-9);
    speed_t0 = now;
    if (*st) {
        uint64_t bytes_per_ms = (uint64_t)rate * 4u / 1000u;
        int queued = SDL_GetAudioStreamQueued(*st);
        if (queued > (int)(rate * 4u)) SDL_ClearAudioStream(*st), queued = 0; /* over 1 s behind */
        if (!audio_paused && queued == 0) { SDL_PauseAudioStreamDevice(*st); audio_paused = 1; }
        double tempo = audio_ctl_tempo(&actl, speed, (double)queued / (double)bytes_per_ms, AUDIO_TARGET_MS);
        size_t frames = stretch_process(&stretch, abuf, an / 2u, tempo, sbuf, sizeof sbuf / sizeof sbuf[0] / 2u);
        SDL_PutAudioStreamData(*st, sbuf, (int)(frames * 4u));
        queued += (int)(frames * 4u);
        if (audio_paused && (uint64_t)queued >= bytes_per_ms * AUDIO_CUSHION_MS) {
            SDL_ResumeAudioStreamDevice(*st);
            audio_paused = 0;
        }
        /* pacing: wait for the device while it has plenty queued */
        while (!audio_paused && (uint64_t)SDL_GetAudioStreamQueued(*st) > bytes_per_ms * AUDIO_HIGH_MS)
            SDL_DelayNS(1000000);
    }
    an = 0;
}

static void save_write(const Save *sv, const char *path) {
    if (sv->type == SAVE_NONE || !memcmp(save_shadow, sv->data, sv->size)) return;
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(sv->data, 1, sv->size, f) != sv->size) fprintf(stderr, "cannot write %s\n", path);
    if (f) fclose(f);
    memcpy(save_shadow, sv->data, sv->size);
}

static int8_t axis8(int16_t v) { /* SDL -32768..32767 to the N64's about +-80 */
    int r = v * 80 / 32767;
    if (r > -8 && r < 8) r = 0; /* dead zone */
    return (int8_t)(r < -80 ? -80 : r);
}

/* frontend.c names keys by their USB HID numbers; they are SDL's scancodes */
_Static_assert(SDL_SCANCODE_X == 27 && SDL_SCANCODE_C == 6 && SDL_SCANCODE_Z == 29 && SDL_SCANCODE_RETURN == 40, "scancodes");
_Static_assert(SDL_SCANCODE_Q == 20 && SDL_SCANCODE_E == 8 && SDL_SCANCODE_I == 12 && SDL_SCANCODE_K == 14, "scancodes");
_Static_assert(SDL_SCANCODE_J == 13 && SDL_SCANCODE_L == 15 && SDL_SCANCODE_T == 23 && SDL_SCANCODE_G == 10, "scancodes");
_Static_assert(SDL_SCANCODE_F == 9 && SDL_SCANCODE_H == 11 && SDL_SCANCODE_W == 26 && SDL_SCANCODE_S == 22, "scancodes");
_Static_assert(SDL_SCANCODE_A == 4 && SDL_SCANCODE_D == 7 && SDL_SCANCODE_UP == 82 && SDL_SCANCODE_DOWN == 81, "scancodes");
_Static_assert(SDL_SCANCODE_LEFT == 80 && SDL_SCANCODE_RIGHT == 79 && SDL_SCANCODE_LSHIFT == 225, "scancodes");
_Static_assert(SDL_SCANCODE_RSHIFT == 229 && SDL_SCANCODE_ESCAPE == KEY_ESCAPE && SDL_SCANCODE_F1 == KEY_F1, "scancodes");
_Static_assert(SDL_SCANCODE_COUNT <= KEY_MAX, "scancodes");

static Keymap keymap;

static uint32_t read_pad(SDL_Gamepad *gp) {
    int nkeys = 0;
    const bool *k = SDL_GetKeyboardState(&nkeys);
    uint32_t b = 0;
    int x = 0, y = 0;
    keymap_read(&keymap, k, nkeys, &b, &x, &y);
    if (gp) {
        static const struct { SDL_GamepadButton btn; uint32_t bit; } gm[] = {
            { SDL_GAMEPAD_BUTTON_SOUTH, PAD_A }, { SDL_GAMEPAD_BUTTON_WEST, PAD_B },
            { SDL_GAMEPAD_BUTTON_START, PAD_START }, { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, PAD_L },
            { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, PAD_R }, { SDL_GAMEPAD_BUTTON_DPAD_UP, PAD_UP },
            { SDL_GAMEPAD_BUTTON_DPAD_DOWN, PAD_DOWN }, { SDL_GAMEPAD_BUTTON_DPAD_LEFT, PAD_LEFT },
            { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, PAD_RIGHT },
        };
        for (unsigned i = 0; i < sizeof gm / sizeof gm[0]; i++)
            if (SDL_GetGamepadButton(gp, gm[i].btn)) b |= gm[i].bit;
        if (SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) b |= PAD_Z;
        /* right stick as C buttons */
        int16_t rx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX), ry = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY);
        if (rx < -16000) b |= PAD_CLEFT;
        if (rx > 16000) b |= PAD_CRIGHT;
        if (ry < -16000) b |= PAD_CUP;
        if (ry > 16000) b |= PAD_CDOWN;
        int gx = axis8(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX));
        int gy = -axis8(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY)); /* SDL: down positive */
        if (gx || gy) { x = gx; y = gy; }
    }
    if ((b & PAD_START) && (b & PAD_L) && (b & PAD_R)) /* L+R+Start: reset the stick, RST (ares) */
        return (b & ~PAD_START) | PAD_RST;
    return b | PAD_STICK(x, y);
}

/* Options from the command line, shared by every game started */
typedef struct Opts {
    const char *dump, *save_arg, *dump_dir, *save_file, *keys_path;
    long frames, dump_every;
    int headless, frame_hashes, rdp_async, check_bounds, from_menu;
    struct { long from, len; uint32_t bits; } press[256];
    unsigned npress;
} Opts;

/* The SDL side: NULL ren when headless */
typedef struct Screen {
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    int tw, th;
    SDL_Gamepad *gp;
} Screen;

enum { GAME_HOME, GAME_QUIT, GAME_ERROR };

/* the game's picture in the window's middle at 4:3 */
static void draw_game(Screen *s) {
    int ww, wh;
    SDL_GetCurrentRenderOutputSize(s->ren, &ww, &wh);
    float w = (float)ww, h = (float)wh;
    if (w * 3.0f > h * 4.0f) w = h * 4.0f / 3.0f; else h = w * 3.0f / 4.0f;
    SDL_FRect dst = { ((float)ww - w) / 2.0f, ((float)wh - h) / 2.0f, w, h };
    SDL_SetRenderDrawColor(s->ren, 0, 0, 0, 255);
    SDL_RenderClear(s->ren);
    if (s->tex) SDL_RenderTexture(s->ren, s->tex, NULL, &dst);
}

static void save_thumb(const ViFrame *fr, const char *rom_path) {
    if (fr->w <= 0) return;
    SDL_Surface *sf = SDL_CreateSurfaceFrom(fr->w, fr->h, SDL_PIXELFORMAT_XRGB8888, fr->px, fr->w * 4);
    if (!sf) return;
    char p[4200];
    snprintf(p, sizeof p, "%s.png", rom_path);
    if (!SDL_SavePNG(sf, p)) fprintf(stderr, "cannot write %s: %s\n", p, SDL_GetError());
    SDL_DestroySurface(sf);
}

static int run_game(const Opts *o, const char *rom_path, Screen *scr) {
    size_t rom_size;
    uint8_t *rom = load(rom_path, &rom_size);
    if (!rom || rom_size < 0x1000 || to_z64(rom, rom_size) != 0) {
        fprintf(stderr, "cannot load %s (or not an N64 ROM)\n", rom_path);
        free(rom);
        return GAME_ERROR;
    }
    static N64Sys sys;
    if (n64sys_init(&sys, rom, rom_size) != 0) { free(rom); return GAME_ERROR; }
    n64sys_hle_boot(&sys);
    int rdp_async = o->rdp_async;
    if (o->check_bounds) rdp_check_bounds(1), rdp_async = 0; /* checking runs commands at once */
    n64sys_set_rdp_async(&sys, rdp_async);
    if (o->save_arg) {
        int t = -1;
        for (int i = 0; i < 5; i++) if (!strcmp(o->save_arg, save_type_name((SaveType)i))) t = i;
        if (t < 0) { fprintf(stderr, "unknown save type %s\n", o->save_arg); n64sys_free(&sys); free(rom); return GAME_ERROR; }
        save_init(&sys.save, (SaveType)t);
    }
    char save_path[4096];
    if (o->save_file) snprintf(save_path, sizeof save_path, "%s", o->save_file);
    else snprintf(save_path, sizeof save_path, "%s.sav", rom_path);
    memcpy(save_shadow, sys.save.data, sys.save.size);
    if (sys.save.type != SAVE_NONE) {
        FILE *f = fopen(save_path, "rb");
        if (f) {
            size_t got = fread(sys.save.data, 1, sys.save.size, f);
            fclose(f);
            memcpy(save_shadow, sys.save.data, sys.save.size);
            fprintf(stderr, "loaded %s (%zu bytes)\n", save_path, got);
        }
    }
    fprintf(stderr, "CIC %u, save %s\n", sys.cic, save_type_name(sys.save.type));

    /* audio state starts afresh for each game */
    actl = (AudioCtl){ 1.0, 0 };
    speed_t0 = 0;
    an = 0;
    audio_paused = 0;
    SDL_Renderer *ren = o->headless ? NULL : scr->ren;
    if (ren) {
        SDL_SetRenderLogicalPresentation(ren, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
        char title[300];
        snprintf(title, sizeof title, "n64emulator - %s", rom_path);
        SDL_SetWindowTitle(scr->win, title);
    }

    sys.joy.present = 1u; /* a controller in port 1 */
    SDL_AudioStream *astream = NULL;
    uint32_t arate = 0;
    if (ren) sys.audio_out = on_sample;
    ViFrame fr = { 0, 0, pixels };
    uint32_t prev_v = sys.vi[4];
    long field = 0;
    uint64_t idle_steps = 0;
    int result = GAME_QUIT, stop = 0, status = 0;
    uint64_t t0 = SDL_GetTicksNS(), fields_since = 0, start = t0;
    while (!stop && (o->frames < 0 || field < o->frames)) {
        uint64_t skipped = n64sys_maybe_idle(&sys) ? n64sys_idle_skip(&sys, 1u << 20) : 0; /* speed: idle loops, same results */
        idle_steps += skipped;
        Vr4300Result r = skipped ? VR4300_OK : n64sys_step(&sys);
        if (r == VR4300_UNIMPLEMENTED) {
            fprintf(stderr, "unimplemented instruction at pc 0x%016llx\n", (unsigned long long)sys.cpu.pc);
            status = 1;
            break;
        }
        uint32_t v = sys.vi[4];
        if (v >= prev_v) { prev_v = v; continue; }
        prev_v = v;
        field++;
        if (field % 60 == 0) save_write(&sys.save, save_path);
        if (o->dump_every > 0 && field % o->dump_every == 0 && fr.w > 0) {
            char fn[4200];
            n64sys_scanout(&sys, &fr);
            snprintf(fn, sizeof fn, "%s/f%05ld.bmp", o->dump_dir, field);
            if (save_bmp(fn, &fr) != 0) fprintf(stderr, "cannot write %s\n", fn);
        }
        if (o->npress) { /* scripted input: replaces the keyboard/gamepad on controller 1 */
            uint32_t b = 0;
            for (unsigned k = 0; k < o->npress; k++)
                if (field >= o->press[k].from && field < o->press[k].from + o->press[k].len) b |= o->press[k].bits;
            sys.joy.pad[0] = b;
        }
        fields_since++;
        n64sys_scanout(&sys, &fr);
        if (o->frame_hashes) {
            uint64_t h = 1469598103934665603ull;
            for (long k = 0; k < (long)fr.w * fr.h; k++) { h ^= pixels[k]; h *= 1099511628211ull; }
            printf("%ld %016llx\n", field, (unsigned long long)h);
        }
        if (!ren) continue;
        int overlay = 0;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) { stop = 1; result = GAME_QUIT; }
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) {
                stop = 1;
                result = o->from_menu ? GAME_HOME : GAME_QUIT;
            }
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F1 && !e.key.repeat) overlay = 1;
            if (e.type == SDL_EVENT_GAMEPAD_ADDED && !scr->gp) scr->gp = SDL_OpenGamepad(e.gdevice.which);
            if (e.type == SDL_EVENT_GAMEPAD_REMOVED && scr->gp && SDL_GetGamepadID(scr->gp) == e.gdevice.which) { SDL_CloseGamepad(scr->gp); scr->gp = NULL; }
        }
        if (overlay && !stop) { /* the controls overlay: the game waits (and is silent) meanwhile */
            if (astream) SDL_PauseAudioStreamDevice(astream);
            if (ui_keys_run(ren, &keymap, o->keys_path, scr->tex, &scr->gp)) { stop = 1; result = GAME_QUIT; }
            if (astream) SDL_ClearAudioStream(astream);
            audio_paused = 1; /* resumes once the cushion is queued again */
            speed_t0 = 0;
            an = 0;
        }
        if (!o->npress) sys.joy.pad[0] = read_pad(scr->gp);
        audio_flush(&astream, n64sys_ai_rate(&sys), &arate);
        if (fr.w > 0) {
            if (fr.w != scr->tw || fr.h != scr->th) {
                if (scr->tex) SDL_DestroyTexture(scr->tex);
                scr->tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, fr.w, fr.h);
                SDL_SetTextureScaleMode(scr->tex, SDL_SCALEMODE_NEAREST);
                scr->tw = fr.w; scr->th = fr.h;
            }
            SDL_UpdateTexture(scr->tex, NULL, pixels, fr.w * 4);
        }
        draw_game(scr);
        SDL_RenderPresent(ren);
        uint64_t now = SDL_GetTicksNS();
        if (now - t0 >= 1000000000ull) {
            char title[96];
            snprintf(title, sizeof title, "n64emulator - %.1f VI/s (%d x %d)", (double)fields_since * 1e9 / (double)(now - t0), fr.w, fr.h);
            SDL_SetWindowTitle(scr->win, title);
            t0 = now; fields_since = 0;
        }
    }
    if (o->dump) {
        if (fr.w <= 0) fprintf(stderr, "no picture to dump (VI blank)\n"), status = 1;
        else if (save_bmp(o->dump, &fr) != 0) fprintf(stderr, "cannot write %s\n", o->dump), status = 1;
    }
    if (o->check_bounds)
        fprintf(stderr, "RDP accesses outside their command's bound: %llu, bound state mismatches: %llu\n",
                (unsigned long long)rdp_bound_misses(), (unsigned long long)rdp_bound_state_mismatches());
    double secs = (double)(SDL_GetTicksNS() - start) / 1e9;
    fprintf(stderr, "%ld VI fields, %.2f s, pc 0x%016llx, %llu idle steps skipped\n", field, secs,
            (unsigned long long)sys.cpu.pc, (unsigned long long)idle_steps);
    if (astream) SDL_DestroyAudioStream(astream);
    if (o->from_menu) save_thumb(&fr, rom_path); /* the home menu's tile */
    save_write(&sys.save, save_path);
    n64sys_free(&sys);
    free(rom);
    return status ? GAME_ERROR : result;
}

/* ---- home menu ---- */

#define MAX_ROMS 512
static RomEntry roms[MAX_ROMS];
static SDL_Texture *thumbs[MAX_ROMS];

static void menu_rescan(HomeView *v, void *ctx) {
    SDL_Renderer *ren = ctx;
    for (int i = 0; i < v->nroms; i++) if (thumbs[i]) SDL_DestroyTexture(thumbs[i]), thumbs[i] = NULL;
    int n = rom_scan(v->rom_dir, roms, MAX_ROMS);
    if (n < 0) n = 0;
    for (int i = 0; i < n; i++) { /* last played: the thumbnail's time */
        char p[1100];
        struct stat st;
        snprintf(p, sizeof p, "%s.png", roms[i].path);
        roms[i].played = stat(p, &st) == 0 ? (int64_t)st.st_mtime : 0;
    }
    rom_sort(roms, n);
    for (int i = 0; i < n; i++) {
        char p[1100];
        snprintf(p, sizeof p, "%s.png", roms[i].path);
        if (!roms[i].played) continue;
        SDL_Surface *sf = SDL_LoadPNG(p);
        if (!sf) continue;
        thumbs[i] = SDL_CreateTextureFromSurface(ren, sf);
        SDL_DestroySurface(sf);
    }
    v->roms = roms;
    v->thumbs = thumbs;
    v->nroms = n;
    if (v->nav.tile >= n) v->nav.tile = n > 0 ? n - 1 : 0;
    if (n == 0) v->nav.row = 1;
}

int main(int argc, char **argv) {
    static Opts o;
    const char *rom_path = NULL, *rom_dir = "roms";
    long rdp_threads = sysconf(_SC_NPROCESSORS_ONLN);
    long rdp_min_pixels = 1024;
    o.frames = -1;
    o.rdp_async = 1;
    o.keys_path = "n64run-keys.cfg";
    if (rdp_threads > 8) rdp_threads = 8;
    if (rdp_threads < 1) rdp_threads = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) o.frames = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) o.dump = argv[++i];
        else if (!strcmp(argv[i], "--headless")) o.headless = 1;
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) o.save_arg = argv[++i];
        else if (!strcmp(argv[i], "--rdp-threads") && i + 1 < argc) rdp_threads = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--frame-hashes")) o.frame_hashes = 1;
        else if (!strcmp(argv[i], "--rdp-min-pixels") && i + 1 < argc) rdp_min_pixels = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--dump-every") && i + 2 < argc) { o.dump_every = strtol(argv[++i], NULL, 0); o.dump_dir = argv[++i]; }
        else if (!strcmp(argv[i], "--save-file") && i + 1 < argc) o.save_file = argv[++i];
        else if (!strcmp(argv[i], "--rdp-async") && i + 1 < argc) o.rdp_async = atoi(argv[++i]) != 0;
        else if (!strcmp(argv[i], "--rdp-check-bounds")) o.check_bounds = 1;
        else if (!strcmp(argv[i], "--rom-dir") && i + 1 < argc) rom_dir = argv[++i];
        else if (!strcmp(argv[i], "--keys") && i + 1 < argc) o.keys_path = argv[++i];
        else if (!strcmp(argv[i], "--press") && i + 1 < argc && o.npress < 256) {
            static const struct { const char *name; uint32_t bits; } names[] = {
                { "a", PAD_A }, { "b", PAD_B }, { "z", PAD_Z }, { "start", PAD_START }, { "l", PAD_L }, { "r", PAD_R },
                { "cu", PAD_CUP }, { "cd", PAD_CDOWN }, { "cl", PAD_CLEFT }, { "cr", PAD_CRIGHT },
                { "du", PAD_UP }, { "dd", PAD_DOWN }, { "dl", PAD_LEFT }, { "dr", PAD_RIGHT },
                { "up", PAD_STICK(0, 80) }, { "down", PAD_STICK(0, -80) },
                { "left", PAD_STICK(-80, 0) }, { "right", PAD_STICK(80, 0) } };
            char name[16] = "";
            long f = 0, n = 6;
            if (sscanf(argv[++i], "%ld:%15[a-z]:%ld", &f, name, &n) < 2) { fprintf(stderr, "bad --press %s\n", argv[i]); return 2; }
            uint32_t bits = 0;
            for (unsigned k = 0; k < sizeof names / sizeof names[0]; k++) if (!strcmp(name, names[k].name)) bits = names[k].bits;
            if (!bits) { fprintf(stderr, "unknown button %s\n", name); return 2; }
            o.press[o.npress].from = f; o.press[o.npress].len = n; o.press[o.npress].bits = bits; o.npress++;
        }
        else rom_path = argv[i];
    }
    if (!rom_path && o.headless) {
        fprintf(stderr, "usage: %s [rom.z64] [--frames N] [--dump out.bmp] [--headless] [--save TYPE] [--rdp-threads N] [--frame-hashes]\n"
                        "       (no ROM: the home menu, listing --rom-dir DIR, default roms)\n", argv[0]);
        return 2;
    }
    rdp_set_threads(rdp_threads < 1 ? 1u : (unsigned)rdp_threads, rdp_min_pixels < 0 ? 0u : (uint32_t)rdp_min_pixels);
    keymap_defaults(&keymap);
    if (keymap_load(&keymap, o.keys_path) >= 0) fprintf(stderr, "keys from %s\n", o.keys_path);

    static Screen scr;
    if (!o.headless) {
        int menu = rom_path == NULL;
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO) ||
            !SDL_CreateWindowAndRenderer("n64emulator", menu ? 1280 : 640, menu ? 720 : 480, SDL_WINDOW_RESIZABLE, &scr.win, &scr.ren)) {
            fprintf(stderr, "SDL: %s\n", SDL_GetError());
            return 2;
        }
        SDL_SetRenderVSync(scr.ren, 0);
    }
    int status = 0;
    if (rom_path) status = run_game(&o, rom_path, &scr) == GAME_ERROR;
    else { /* the home menu: pick a game; Esc in the game comes back here */
        o.from_menu = 1;
        static HomeView hv;
        hv.rom_dir = rom_dir;
        menu_rescan(&hv, scr.ren);
        HomeHooks hooks = { menu_rescan, scr.ren, &keymap, o.keys_path, &scr.gp };
        for (;;) {
            SDL_SetWindowTitle(scr.win, "n64emulator");
            int pick = ui_home_run(scr.ren, &hv, &hooks);
            if (pick < 0) break;
            char path[sizeof roms[0].path];
            snprintf(path, sizeof path, "%s", roms[pick].path);
            int res = run_game(&o, path, &scr);
            if (res == GAME_QUIT) break;
            menu_rescan(&hv, scr.ren);
            hv.nav.row = 0;
            hv.nav.tile = 0; /* the game just played is first now */
            for (int i = 0; i < hv.nroms; i++) if (!strcmp(roms[i].path, path)) hv.nav.tile = i;
            if (res == GAME_ERROR) {
                snprintf(hv.toast, sizeof hv.toast, "Could not start %s", path);
                hv.toast_until = SDL_GetTicks() + 3000;
            }
        }
        for (int i = 0; i < hv.nroms; i++) if (thumbs[i]) SDL_DestroyTexture(thumbs[i]);
    }
    if (scr.gp) SDL_CloseGamepad(scr.gp);
    if (scr.tex) SDL_DestroyTexture(scr.tex);
    if (scr.ren) SDL_DestroyRenderer(scr.ren);
    if (scr.win) SDL_DestroyWindow(scr.win);
    if (!o.headless) SDL_Quit();
    return status;
}
