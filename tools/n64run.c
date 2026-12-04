/*
 * n64run: run a cartridge with a window (SDL3) showing the VI's picture.
 *
 *   n64run rom.z64                       window; Esc or closing it quits
 *   n64run rom.z64 --frames N --dump f.bmp [--headless]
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
 *
 * Audio: the AI's samples play through the default SDL audio device.
 *
 * The save is kept in rom.z64.sav (raw bytes, the size of the save type):
 * loaded at start, written when it changes (checked once a second) and at
 * exit.
 *                                        stop after N VI fields and save the
 *                                        last picture as a 24-bit BMP
 *
 * .z64 (big-endian), .v64 (byte-swapped) and .n64 (little-endian words) are
 * detected from the header's first word. The boot is n64sys_hle_boot.
 * A picture is taken each time V_CURRENT wraps (the end of a field).
 *
 * Controller 1 (keyboard or the first SDL gamepad):
 *   stick: W A S D or arrow keys (Shift: half way)   A: X   B: C   Z: Z
 *   Start: Enter   L: Q   R: E   C buttons: I J K L   D-pad: T F G H
 */
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "../src/n64sys.h"
#include "../src/stretch.h"
#include "../src/vi.h"
#include "../src/pif.h"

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

static uint32_t read_pad(SDL_Gamepad *gp) {
    const bool *k = SDL_GetKeyboardState(NULL);
    uint32_t b = 0;
    static const struct { SDL_Scancode sc; uint32_t bit; } map[] = {
        { SDL_SCANCODE_X, PAD_A }, { SDL_SCANCODE_C, PAD_B }, { SDL_SCANCODE_Z, PAD_Z },
        { SDL_SCANCODE_RETURN, PAD_START }, { SDL_SCANCODE_Q, PAD_L }, { SDL_SCANCODE_E, PAD_R },
        { SDL_SCANCODE_I, PAD_CUP }, { SDL_SCANCODE_K, PAD_CDOWN }, { SDL_SCANCODE_J, PAD_CLEFT },
        { SDL_SCANCODE_L, PAD_CRIGHT }, { SDL_SCANCODE_T, PAD_UP }, { SDL_SCANCODE_G, PAD_DOWN },
        { SDL_SCANCODE_F, PAD_LEFT }, { SDL_SCANCODE_H, PAD_RIGHT },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (k[map[i].sc]) b |= map[i].bit;
    int mag = (k[SDL_SCANCODE_LSHIFT] || k[SDL_SCANCODE_RSHIFT]) ? 40 : 80;
    int right = k[SDL_SCANCODE_RIGHT] || k[SDL_SCANCODE_D], left = k[SDL_SCANCODE_LEFT] || k[SDL_SCANCODE_A];
    int up = k[SDL_SCANCODE_UP] || k[SDL_SCANCODE_W], down = k[SDL_SCANCODE_DOWN] || k[SDL_SCANCODE_S];
    int x = (right ? mag : 0) - (left ? mag : 0);
    int y = (up ? mag : 0) - (down ? mag : 0);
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

int main(int argc, char **argv) {
    const char *rom_path = NULL, *dump = NULL;
    long frames = -1;
    int headless = 0;
    const char *save_arg = NULL;
    long rdp_threads = sysconf(_SC_NPROCESSORS_ONLN);
    int frame_hashes = 0;
    long rdp_min_pixels = 1024;
    int rdp_async = 1, check_bounds = 0;
    static struct { long from, len; uint32_t bits; } press[256];
    unsigned npress = 0;
    long dump_every = 0;
    const char *dump_dir = NULL, *save_file = NULL;
    if (rdp_threads > 8) rdp_threads = 8;
    if (rdp_threads < 1) rdp_threads = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--headless")) headless = 1;
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) save_arg = argv[++i];
        else if (!strcmp(argv[i], "--rdp-threads") && i + 1 < argc) rdp_threads = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--frame-hashes")) frame_hashes = 1;
        else if (!strcmp(argv[i], "--rdp-min-pixels") && i + 1 < argc) rdp_min_pixels = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--dump-every") && i + 2 < argc) { dump_every = strtol(argv[++i], NULL, 0); dump_dir = argv[++i]; }
        else if (!strcmp(argv[i], "--save-file") && i + 1 < argc) save_file = argv[++i];
        else if (!strcmp(argv[i], "--rdp-async") && i + 1 < argc) rdp_async = atoi(argv[++i]) != 0;
        else if (!strcmp(argv[i], "--rdp-check-bounds")) check_bounds = 1;
        else if (!strcmp(argv[i], "--press") && i + 1 < argc && npress < 256) {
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
            press[npress].from = f; press[npress].len = n; press[npress].bits = bits; npress++;
        }
        else rom_path = argv[i];
    }
    if (!rom_path) {
        fprintf(stderr, "usage: %s rom.z64 [--frames N] [--dump out.bmp] [--headless] [--save TYPE] [--rdp-threads N] [--frame-hashes]\n", argv[0]);
        return 2;
    }
    rdp_set_threads(rdp_threads < 1 ? 1u : (unsigned)rdp_threads, rdp_min_pixels < 0 ? 0u : (uint32_t)rdp_min_pixels);
    size_t rom_size;
    uint8_t *rom = load(rom_path, &rom_size);
    if (!rom || rom_size < 0x1000 || to_z64(rom, rom_size) != 0) {
        fprintf(stderr, "cannot load %s (or not an N64 ROM)\n", rom_path);
        free(rom);
        return 2;
    }
    static N64Sys sys;
    if (n64sys_init(&sys, rom, rom_size) != 0) { free(rom); return 2; }
    n64sys_hle_boot(&sys);
    if (check_bounds) rdp_check_bounds(1), rdp_async = 0; /* checking runs commands at once */
    n64sys_set_rdp_async(&sys, rdp_async);
    if (save_arg) {
        int t = -1;
        for (int i = 0; i < 5; i++) if (!strcmp(save_arg, save_type_name((SaveType)i))) t = i;
        if (t < 0) { fprintf(stderr, "unknown save type %s\n", save_arg); return 2; }
        save_init(&sys.save, (SaveType)t);
    }
    char save_path[4096];
    if (save_file) snprintf(save_path, sizeof save_path, "%s", save_file);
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

    SDL_Window *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_Texture *tex = NULL;
    int tw = 0, th = 0;
    if (!headless) {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO) || !SDL_CreateWindowAndRenderer("n64emulator", 640, 480, SDL_WINDOW_RESIZABLE, &win, &ren)) {
            fprintf(stderr, "SDL: %s\n", SDL_GetError());
            return 2;
        }
        SDL_SetRenderVSync(ren, 0);
    }

    sys.joy.present = 1u; /* a controller in port 1 */
    SDL_Gamepad *gp = NULL;
    SDL_AudioStream *astream = NULL;
    uint32_t arate = 0;
    if (!headless) sys.audio_out = on_sample;
    ViFrame fr = { 0, 0, pixels };
    uint32_t prev_v = sys.vi[4];
    long field = 0;
    uint64_t idle_steps = 0;
    int quit = 0, status = 0;
    uint64_t t0 = SDL_GetTicksNS(), fields_since = 0;
    while (!quit && (frames < 0 || field < frames)) {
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
        if (dump_every > 0 && field % dump_every == 0 && fr.w > 0) {
            char fn[4200];
            n64sys_scanout(&sys, &fr);
            snprintf(fn, sizeof fn, "%s/f%05ld.bmp", dump_dir, field);
            if (save_bmp(fn, &fr) != 0) fprintf(stderr, "cannot write %s\n", fn);
        }
        if (npress) { /* scripted input: replaces the keyboard/gamepad on controller 1 */
            uint32_t b = 0;
            for (unsigned k = 0; k < npress; k++)
                if (field >= press[k].from && field < press[k].from + press[k].len) b |= press[k].bits;
            sys.joy.pad[0] = b;
        }
        fields_since++;
        n64sys_scanout(&sys, &fr);
        if (frame_hashes) {
            uint64_t h = 1469598103934665603ull;
            for (long k = 0; k < (long)fr.w * fr.h; k++) { h ^= pixels[k]; h *= 1099511628211ull; }
            printf("%ld %016llx\n", field, (unsigned long long)h);
        }
        if (headless) continue;
        SDL_Event e;
        while (SDL_PollEvent(&e))
        {
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE)) quit = 1;
            if (e.type == SDL_EVENT_GAMEPAD_ADDED && !gp) gp = SDL_OpenGamepad(e.gdevice.which);
            if (e.type == SDL_EVENT_GAMEPAD_REMOVED && gp && SDL_GetGamepadID(gp) == e.gdevice.which) { SDL_CloseGamepad(gp); gp = NULL; }
        }
        if (!npress) sys.joy.pad[0] = read_pad(gp);
        audio_flush(&astream, n64sys_ai_rate(&sys), &arate);
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        if (fr.w > 0) {
            if (fr.w != tw || fr.h != th) {
                if (tex) SDL_DestroyTexture(tex);
                tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, fr.w, fr.h);
                SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
                tw = fr.w; th = fr.h;
            }
            SDL_UpdateTexture(tex, NULL, pixels, fr.w * 4);
            SDL_RenderTexture(ren, tex, NULL, NULL); /* the active area stretched to the window (4:3) */
        }
        SDL_RenderPresent(ren);
        uint64_t now = SDL_GetTicksNS();
        if (now - t0 >= 1000000000ull) {
            char title[96];
            snprintf(title, sizeof title, "n64emulator - %.1f VI/s (%d x %d)", (double)fields_since * 1e9 / (double)(now - t0), fr.w, fr.h);
            SDL_SetWindowTitle(win, title);
            t0 = now; fields_since = 0;
        }
    }
    if (dump) {
        if (fr.w <= 0) fprintf(stderr, "no picture to dump (VI blank)\n"), status = 1;
        else if (save_bmp(dump, &fr) != 0) fprintf(stderr, "cannot write %s\n", dump), status = 1;
    }
    if (check_bounds)
        fprintf(stderr, "RDP accesses outside their command's bound: %llu, bound state mismatches: %llu\n",
                (unsigned long long)rdp_bound_misses(), (unsigned long long)rdp_bound_state_mismatches());
    double secs = (double)(SDL_GetTicksNS()) / 1e9;
    fprintf(stderr, "%ld VI fields, %.2f s, pc 0x%016llx, %llu idle steps skipped\n", field, secs,
            (unsigned long long)sys.cpu.pc, (unsigned long long)idle_steps);
    if (astream) SDL_DestroyAudioStream(astream);
    if (gp) SDL_CloseGamepad(gp);
    if (tex) SDL_DestroyTexture(tex);
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    if (!headless) SDL_Quit();
    save_write(&sys.save, save_path);
    n64sys_free(&sys);
    free(rom);
    return status;
}
