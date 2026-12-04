/*
 * n64run: run a cartridge with a window (SDL3) showing the VI's picture.
 *
 *   n64run rom.z64                       window; Esc or closing it quits
 *   n64run rom.z64 --frames N --dump f.bmp [--headless]
 *                                        stop after N VI fields and save the
 *                                        last picture as a 24-bit BMP
 *
 * .z64 (big-endian), .v64 (byte-swapped) and .n64 (little-endian words) are
 * detected from the header's first word. The boot is n64sys_hle_boot.
 * A picture is taken each time V_CURRENT wraps (the end of a field).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "../src/n64sys.h"
#include "../src/vi.h"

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

int main(int argc, char **argv) {
    const char *rom_path = NULL, *dump = NULL;
    long frames = -1;
    int headless = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--headless")) headless = 1;
        else rom_path = argv[i];
    }
    if (!rom_path) {
        fprintf(stderr, "usage: %s rom.z64 [--frames N] [--dump out.bmp] [--headless]\n", argv[0]);
        return 2;
    }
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

    SDL_Window *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_Texture *tex = NULL;
    int tw = 0, th = 0;
    if (!headless) {
        if (!SDL_Init(SDL_INIT_VIDEO) || !SDL_CreateWindowAndRenderer("n64emulator", 640, 480, SDL_WINDOW_RESIZABLE, &win, &ren)) {
            fprintf(stderr, "SDL: %s\n", SDL_GetError());
            return 2;
        }
        SDL_SetRenderVSync(ren, 0);
    }

    ViFrame fr = { 0, 0, pixels };
    uint32_t prev_v = sys.vi[4];
    long field = 0;
    int quit = 0, status = 0;
    uint64_t t0 = SDL_GetTicksNS(), fields_since = 0;
    while (!quit && (frames < 0 || field < frames)) {
        Vr4300Result r = n64sys_step(&sys);
        if (r == VR4300_UNIMPLEMENTED) {
            fprintf(stderr, "unimplemented instruction at pc 0x%016llx\n", (unsigned long long)sys.cpu.pc);
            status = 1;
            break;
        }
        uint32_t v = sys.vi[4];
        if (v >= prev_v) { prev_v = v; continue; }
        prev_v = v;
        field++;
        fields_since++;
        vi_scanout(sys.vi, sys.rdram, N64_RDRAM_SIZE, &fr);
        if (headless) continue;
        SDL_Event e;
        while (SDL_PollEvent(&e))
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE)) quit = 1;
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
    double secs = (double)(SDL_GetTicksNS()) / 1e9;
    fprintf(stderr, "%ld VI fields, %.2f s, pc 0x%016llx\n", field, secs, (unsigned long long)sys.cpu.pc);
    if (tex) SDL_DestroyTexture(tex);
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    if (!headless) SDL_Quit();
    n64sys_free(&sys);
    free(rom);
    return status;
}
