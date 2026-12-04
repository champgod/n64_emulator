/* VI scan-out; see vi.h for sources and what is not modelled. */
#include "vi.h"

static uint32_t rd(const uint8_t *m, uint32_t size, uint32_t a, unsigned n) {
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) v = v << 8 | (a + i < size ? m[a + i] : 0u);
    return v;
}

void vi_read_range(const uint32_t vi[14], uint32_t *a, uint32_t *len) {
    unsigned type = vi[0] & 3u;
    int h_start = (int)(vi[9] >> 16 & 0x3FFu), h_end = (int)(vi[9] & 0x3FFu);
    int v_start = (int)(vi[10] >> 16 & 0x3FFu), v_end = (int)(vi[10] & 0x3FFu);
    int w = h_end - h_start, h = (v_end - v_start) >> 1;
    *a = vi[1] & 0xFFFFFFu;
    *len = 0;
    if (type < 2 || w <= 0 || h <= 0) return;
    if (w > VI_MAX_W) w = VI_MAX_W;
    if (h > VI_MAX_H) h = VI_MAX_H;
    uint64_t width = vi[2] & 0xFFFu, bpp = type == 3 ? 4u : 2u;
    uint64_t row = ((uint64_t)(vi[13] >> 16 & 0x3FFu) + (uint64_t)(h - 1) * (vi[13] & 0xFFFu)) >> 10;
    uint64_t col = ((uint64_t)(vi[12] >> 16 & 0xFFFu) + (uint64_t)(w - 1) * (vi[12] & 0xFFFu)) >> 10;
    uint64_t n = (row * width + col + 1u) * bpp; /* the largest offset read, plus its pixel */
    *len = n >= 0x1000000u ? 0x1000000u : (uint32_t)n;
}

void vi_scanout(const uint32_t vi[14], const uint8_t *rdram, uint32_t rdram_size, ViFrame *out) {
    unsigned type = vi[0] & 3u;
    int h_start = (int)(vi[9] >> 16 & 0x3FFu), h_end = (int)(vi[9] & 0x3FFu);
    int v_start = (int)(vi[10] >> 16 & 0x3FFu), v_end = (int)(vi[10] & 0x3FFu);
    int w = h_end - h_start, h = (v_end - v_start) >> 1; /* vertical in half-lines */
    out->w = out->h = 0;
    if (type < 2 || w <= 0 || h <= 0) return;
    if (w > VI_MAX_W) w = VI_MAX_W;
    if (h > VI_MAX_H) h = VI_MAX_H;
    uint32_t origin = vi[1] & 0xFFFFFFu, width = vi[2] & 0xFFFu;
    uint32_t x_add = vi[12] & 0xFFFu, x_off = vi[12] >> 16 & 0xFFFu;
    uint32_t y_add = vi[13] & 0xFFFu, y_off = vi[13] >> 16 & 0x3FFu;
    unsigned bpp = type == 3 ? 4u : 2u;
    for (int y = 0; y < h; y++) {
        uint32_t row = (y_off + (uint32_t)y * y_add) >> 10;
        uint32_t *dst = out->px + y * w;
        for (int x = 0; x < w; x++) {
            uint32_t col = (x_off + (uint32_t)x * x_add) >> 10;
            uint32_t a = origin + (row * width + col) * bpp, p;
            if (bpp == 2) {
                uint32_t c = rd(rdram, rdram_size, a & 0xFFFFFFu, 2);
                p = (c >> 8 & 0xF8u) << 16 | (c >> 3 & 0xF8u) << 8 | (c << 2 & 0xF8u);
            } else {
                p = rd(rdram, rdram_size, a & 0xFFFFFFu, 4) >> 8;
            }
            dst[x] = p;
        }
    }
    out->w = w; out->h = h;
}
