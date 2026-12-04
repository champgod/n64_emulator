/*
 * VI scan-out: the picture the Video Interface sends to the TV, from its
 * registers and RDRAM.
 *
 * Source: n64brew wiki "Video Interface". H_VIDEO/V_VIDEO give the active
 * area in screen pixels and half-lines; X_SCALE/Y_SCALE are 2.10 steps and
 * the integer part of the accumulated offset (starting at X_OFFSET/Y_OFFSET)
 * picks the framebuffer pixel. TYPE 0 (blank) and 1 (reserved) give no
 * picture. The 16- and 32-bit pixel layouts are the RDP's color image
 * formats; 5-bit components become 8 bits with zero low bits (angrylion,
 * NOT FROM THE WIKI: the VI's dither filter/gamma dither fill them).
 *
 * Not modelled yet: resampling between pixels (AA_MODE other than
 * REPLICATE is sampled as REPLICATE), anti-aliasing, divot, dedither and
 * gamma filters, the REPLICATE fetch erratum, mid-frame register changes.
 */
#ifndef VI_H
#define VI_H

#include <stdint.h>

#define VI_MAX_W 1024
#define VI_MAX_H 640

typedef struct ViFrame {
    int w, h;        /* active area: screen pixels x lines (0 x 0: no picture) */
    uint32_t *px;    /* w*h pixels 0xRRGGBB, row-major (caller's buffer, VI_MAX_W*VI_MAX_H) */
} ViFrame;

/* vi: the 14 VI registers (CTRL .. Y_SCALE); rdram big-endian bytes. */
void vi_scanout(const uint32_t vi[14], const uint8_t *rdram, uint32_t rdram_size, ViFrame *out);
/* The RDRAM bytes vi_scanout reads: [*a, *a + *len) mod 16 MiB (len 0: none) */
void vi_read_range(const uint32_t vi[14], uint32_t *a, uint32_t *len);

#endif
