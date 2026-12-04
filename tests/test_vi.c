/*
 * VI scan-out (src/vi.c). Expected values from the n64brew wiki "Video
 * Interface": the active area is H_END - H_START screen pixels by
 * (V_END - V_START) / 2 lines; the framebuffer pixel is picked by the
 * integer part of X_OFFSET + x * X_SCALE and Y_OFFSET + y * Y_SCALE (2.10);
 * TYPE 2 = 16-bit, 3 = 32-bit, 0/1 no picture. 16-bit components keep 5
 * bits with zero low bits (angrylion RGBA16_R/G/B, NOT FROM THE WIKI).
 */
#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "../src/vi.h"

#define VRAM 0x100000u
static uint8_t vram[VRAM];
static uint32_t vpx[VI_MAX_W * VI_MAX_H];

static void put16(uint32_t a, uint32_t v) { vram[a] = (uint8_t)(v >> 8); vram[a + 1] = (uint8_t)v; }
static void put32v(uint32_t a, uint32_t v) { put16(a, v >> 16); put16(a + 2, v & 0xFFFFu); }
static uint32_t c16(uint32_t c) { return (c >> 11 & 31u) << 19 | (c >> 6 & 31u) << 11 | (c >> 1 & 31u) << 3; }
static uint32_t vrnd(void) { return (uint32_t)rand(); }

/* libultra/libdragon NTSC values from the wiki's typical register table */
static void ntsc(uint32_t vi[14], unsigned type, uint32_t origin, uint32_t width, uint32_t xs, uint32_t ys) {
    memset(vi, 0, 14 * sizeof vi[0]);
    vi[0] = type | 3u << 8; /* AA_MODE REPLICATE */
    vi[1] = origin; vi[2] = width;
    vi[6] = 525; vi[7] = 3093;
    vi[9] = 108u << 16 | 748u;   /* H_VIDEO */
    vi[10] = 0x025u << 16 | 0x1FFu; /* V_VIDEO */
    vi[12] = xs; vi[13] = ys;
}

static void test_vi_size_and_mapping(void) {
    uint32_t vi[14];
    ViFrame f = { 0, 0, vpx };
    for (uint32_t i = 0; i < 320 * 240; i++) put16(0x1000 + i * 2, vrnd() & 0xFFFFu);
    ntsc(vi, 2, 0x1000, 320, 0x200, 0x400);
    vi_scanout(vi, vram, VRAM, &f);
    CHECK_EQ(f.w, 640);
    CHECK_EQ(f.h, (0x1FF - 0x25) / 2);
    unsigned bad = 0;
    for (int y = 0; y < f.h; y++)
        for (int x = 0; x < f.w; x++) {
            uint32_t a = 0x1000 + (uint32_t)(y * 320 + x / 2) * 2;
            bad += vpx[y * f.w + x] != c16((uint32_t)vram[a] << 8 | vram[a + 1]);
        }
    CHECK_EQ(bad, 0);
}

/* Random scales and offsets, both depths, a framebuffer wider than shown */
static void test_vi_random(void) {
    uint32_t vi[14];
    ViFrame f = { 0, 0, vpx };
    unsigned bad = 0;
    for (unsigned t = 0; t < 40; t++) {
        unsigned type = 2 + (t & 1u);
        uint32_t width = 64 + (vrnd() % 600) * 2, origin = (vrnd() % 0x1000) * 8;
        uint32_t xs = 0x100 + vrnd() % 0x700, ys = 0x100 + vrnd() % 0x700;
        uint32_t xo = vrnd() % 0x1000, yo = vrnd() % 0x400;
        uint32_t hs = vrnd() % 300, he = hs + 1 + vrnd() % 500, vs = vrnd() % 100, ve = vs + 2 + vrnd() % 400;
        for (uint32_t i = 0; i < VRAM; i += 4) put32v(i, vrnd() ^ vrnd() << 16);
        ntsc(vi, type, origin, width, xo << 16 | xs, yo << 16 | ys);
        vi[9] = hs << 16 | he; vi[10] = vs << 16 | ve;
        vi_scanout(vi, vram, VRAM, &f);
        int ew = (int)(he - hs), eh = (int)(ve - vs) / 2;
        if (ew > VI_MAX_W) ew = VI_MAX_W;
        bad += f.w != ew || f.h != (eh > 0 ? eh : 0);
        for (int y = 0; y < f.h; y++)
            for (int x = 0; x < f.w; x++) {
                uint32_t row = (yo + (uint32_t)y * ys) >> 10, col = (xo + (uint32_t)x * xs) >> 10;
                uint32_t a = (origin + (row * width + col) * (type == 3 ? 4u : 2u)) & 0xFFFFFFu, want = 0;
                if (type == 2) want = a + 2 <= VRAM ? c16((uint32_t)vram[a] << 8 | vram[a + 1]) : 0;
                else if (a + 4 <= VRAM) want = (uint32_t)vram[a] << 16 | (uint32_t)vram[a + 1] << 8 | vram[a + 2];
                if (vpx[y * f.w + x] != want && bad < 4)
                    printf("    vi t %u (%d,%d): %06x want %06x\n", t, x, y, vpx[y * f.w + x], want);
                bad += vpx[y * f.w + x] != want;
            }
    }
    CHECK_EQ(bad, 0);
}

/* 16-bit components, and no picture for TYPE 0/1 or an empty area */
static void test_vi_formats_and_blank(void) {
    uint32_t vi[14];
    ViFrame f = { 0, 0, vpx };
    put16(0x2000, 0xF801); put16(0x2002, 0x07C0); put16(0x2004, 0x003E); put16(0x2006, 0x0843);
    ntsc(vi, 2, 0x2000, 4, 0x400, 0x400);
    vi_scanout(vi, vram, VRAM, &f);
    CHECK_EQ(vpx[0], 0xF80000); CHECK_EQ(vpx[1], 0x00F800); CHECK_EQ(vpx[2], 0x0000F8); CHECK_EQ(vpx[3], 0x080808);
    put32v(0x3000, 0x12345678u);
    ntsc(vi, 3, 0x3000, 4, 0x400, 0x400);
    vi_scanout(vi, vram, VRAM, &f);
    CHECK_EQ(vpx[0], 0x123456);
    for (unsigned type = 0; type < 2; type++) {
        ntsc(vi, type, 0x2000, 4, 0x400, 0x400);
        vi_scanout(vi, vram, VRAM, &f);
        CHECK_EQ(f.w | f.h, 0);
    }
    ntsc(vi, 2, 0x2000, 4, 0x400, 0x400);
    vi[9] = 0; /* H_START = H_END = 0: blanked (wiki) */
    vi_scanout(vi, vram, VRAM, &f);
    CHECK_EQ(f.w | f.h, 0);
}

void run_vi_tests(void) {
    RUN(test_vi_size_and_mapping);
    RUN(test_vi_random);
    RUN(test_vi_formats_and_blank);
}
