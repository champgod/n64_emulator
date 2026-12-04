/*
 * RDP (Reality Display Processor): command interface (DPC registers, the
 * command DMA from RDRAM or DMEM/XBUS) and command processing.
 *
 * Step 3a: the interface, command parsing for every command (lengths per the
 * wiki), SYNC_FULL, and FILL-mode rectangles (SET_COLOR_IMAGE, SET_SCISSOR,
 * SET_OTHER_MODES cycle type, SET_FILL_COLOR, FILL_RECTANGLE).
 * Step 3b: the triangle edge walker (all eight triangle commands; the
 * shade/texture/depth words are parsed but not used yet), drawn in FILL mode.
 * Step 3c-1: the 1-cycle pixel pipeline for triangles and rectangles
 * without textures or Z: shade interpolation, coverage, the color combiner
 * (second-cycle configuration, chroma key), the blender (first-cycle
 * configuration), alpha compare, dithering, and 16/32-bit color image reads
 * and writes with coverage (including RDRAM's hidden bits).
 * Step 3c-2: 2-cycle mode on the same stages (both combiner and blender
 * cycles, no clamping between combiner cycles), with the pipeline overlap
 * behind the wiki's 2-cycle bugs (memory color from the previous pixel;
 * shade alpha and the alpha compare value from the next pixel).
 * Step 3d-1: texture loading into TMEM (SET_TEXTURE_IMAGE, SET_TILE,
 * SET_TILE_SIZE, LOAD_BLOCK, LOAD_TILE, LOAD_TLUT).
 * Step 3d-2a: point-sampled textures without TLUT in 1-cycle mode (texture
 * coordinates, shift/clamp/mirror/mask, every texel format, the YUV
 * conversion), TEXTURE_RECTANGLE(_FLIP); no perspective, LOD, bilinear
 * filtering or TLUT yet (counted in not_drawn).
 * Step 3d-2b: TLUT (palette) sampling for point-sampled textures.
 * Step 3d-3a: bilinear filtering (with and without TLUT, mid_texel) in 1-cycle.
 * Step 3d-3b: perspective correction (persp_tex_en), textured triangles.
 * Step 3d-3c: texture LOD in 1-cycle (tile selection, detail, sharpen, LOD fraction).
 * Step 3d-4a: textures in 2-cycle mode without LOD (per-cycle tiles and filters,
 * convert_one, the cycle-2 TEX0/TEX1 overlap).
 * Step 3d-4b: texture LOD in 2-cycle (d/dx and d/dy, per-cycle tiles).
 * Step 3e-1: 4- and 8-bit color images in 1/2-cycle.
 * Step 3e-2: COPY mode (16-bit, 4/8-bit and TLUT textures; alpha compare).
 * Step 3f: the Z buffer in 1/2-cycle (SET_DEPTH_IMAGE, per-pixel and
 * primitive depth, compression, the four Z modes, update, the blender's dz
 * shifts); COPY mode ignores Z.
 * Still counted in not_drawn and not drawn: COPY to a 32-bit image
 * (unavailable, wiki); for triangles the edge walker still runs, so its
 * spans can be inspected.
 *
 * Sources, in order: n64brew wiki "Reality Display Processor/Interface" and
 * "Reality Display Processor/Commands"; nemu64-test's RDP tests (hardware)
 * where the wiki is silent. The wiki gives the triangle encoding but not the
 * edge walker's exact rules: those follow angrylion-rdp-plus
 * (rdp/rasterizer.c, edgewalker_for_prims), the hardware-derived reference,
 * as ares was for the RSP vector unit. Choices the sources do not settle are
 * marked NOT FROM THE WIKI and listed in docs/overnight.md ("RDP").
 */
#ifndef RDP_H
#define RDP_H

#include <stdint.h>

/* DPC_STATUS read bits (wiki) */
enum {
    RDP_ST_XBUS = 1u << 0, RDP_ST_FREEZE = 1u << 1, RDP_ST_FLUSH = 1u << 2, RDP_ST_GCLK = 1u << 3,
    RDP_ST_TMEM_BUSY = 1u << 4, RDP_ST_PIPE_BUSY = 1u << 5, RDP_ST_CMD_BUSY = 1u << 6,
    RDP_ST_CBUF_READY = 1u << 7, RDP_ST_DMA_BUSY = 1u << 8, RDP_ST_END_PENDING = 1u << 9,
    RDP_ST_START_PENDING = 1u << 10
};

#define RDP_HIDDEN_CLEAN 0x80u

typedef struct RdpBus {
    void *ctx;
    uint8_t *rdram;       /* big-endian bytes */
    uint32_t rdram_size;
    uint8_t *dmem;        /* 0x1000 bytes */
    void (*interrupt)(void *ctx); /* SYNC_FULL: raise the MI DP interrupt */
    /* RDRAM's hidden ninth bits, as the RDP sees them: one entry per 16-bit
       halfword holding its two hidden bits (bits 1:0), or RDP_HIDDEN_CLEAN
       if the RDP never wrote it (it then reads as bit 0 of the halfword
       repeated, angrylion). rdram_size / 2 entries; NULL: always clean. */
    uint8_t *hidden;
} RdpBus;

/* One scanline as produced by the edge walker (angrylion's span): the pixel
   range lx..rx (left-major: rx..lx), whether the line is drawn, and per
   subscanline the major/minor edge in 1/8 pixels (bit 0 sticky: the edge
   has a fraction below 1/8) and whether the subscanline is outside the
   primitive. */
typedef struct RdpSpan {
    int32_t lx, rx;
    int32_t unscrx;           /* major edge x before scissoring (integer) */
    int32_t r, g, b, a, z;    /* shade/depth at the span's start (s15.16 etc.) */
    int32_t s, t, w;          /* texture coordinates at the span's start */
    int valid;
    int32_t majorx[4], minorx[4];
    int invalid[4];
} RdpSpan;

/* Tile descriptor (wiki "Set Tile", "Set Tile Size") */
typedef struct RdpTile {
    unsigned format, size, line, tmem, palette; /* line, tmem in 64-bit TMEM words */
    unsigned ct, mt, mask_t, shift_t, cs, ms, mask_s, shift_s;
    uint32_t sl, tl, sh, th; /* u10.2 (Load Block: sl, tl, sh, dxt) */
} RdpTile;

typedef struct RdpColor {
    int32_t r, g, b, a;
} RdpColor;

#define RDP_SPANS 1025 /* scanlines 0..1023, plus one the walker may touch */

typedef struct Rdp {
    const RdpBus *bus;
    /* Interface */
    uint32_t start;        /* DPC_START as read: the latched (pending) start */
    uint32_t end;          /* DPC_END as read: the last value written */
    uint32_t current;      /* DPC_CURRENT: fetch pointer of the running transfer */
    uint32_t run_end;      /* end of the running transfer */
    uint32_t flags;        /* XBUS, FREEZE, FLUSH, PIPE_BUSY, GCLK, START/END_PENDING */
    /* Command FIFO: words fetched but not yet forming a whole command */
    uint64_t cmd[22];
    unsigned ncmd;
    /* State set by commands */
    uint32_t ci_addr, ci_width; /* color image: address, width in pixels */
    unsigned ci_format, ci_size;
    uint32_t sc_ulx, sc_uly, sc_lrx, sc_lry; /* scissor, u10.2 */
    unsigned sc_field, sc_odd;
    uint64_t other_modes;
    uint32_t fill_color;
    uint64_t not_drawn;   /* drawing commands not emulated yet */
    RdpColor prim, env, blend, fog;   /* SET_*_COLOR */
    uint32_t prim_lod_frac, prim_min_level;
    uint32_t prim_z, prim_dz;         /* SET_PRIM_DEPTH */
    uint32_t z_addr;                  /* SET_DEPTH_IMAGE */
    int32_t past_rawdzmem;            /* the previous pixel's dz from the Z buffer (2-cycle blender, angrylion) */
    uint64_t combine;                 /* SET_COMBINE_MODE word */
    unsigned ti_format, ti_size;      /* SET_TEXTURE_IMAGE */
    uint32_t ti_width, ti_addr;
    RdpTile tile[8];
    uint8_t tmem[0x1000];             /* TMEM, big-endian bytes; 0x800+ is the upper half */
    uint64_t load_crash;              /* loads the hardware can't do (pipeline crash, NOT FROM THE WIKI) */
    int32_t key_width[3], key_center[3], key_scale[3]; /* SET_KEY_R/GB: r, g, b */
    int32_t k4, k5;                   /* SET_CONVERT (9 bits each) */
    /* Pipeline state that carries from pixel to pixel (hardware: COMBINED
       in 1-cycle mode reads the previous pixel's output, wiki RH#003) */
    RdpColor combined, pixel, shade, memory;
    RdpColor blended;                 /* 2-cycle: the first blender cycle's result */
    RdpColor texel0, texel1;          /* texture samples (TEX0, TEX1 combiner inputs) */
    int32_t k0, k1, k2, k3;           /* SET_CONVERT texture filter constants (9-bit signed) */
    unsigned prim_tile;               /* tile of the primitive being drawn */
    unsigned max_level;               /* the primitive's maximum LOD level (triangle word 0 53:51; rectangles 0) */
    int32_t lod_frac;                 /* LOD_FRACTION combiner input (9 bits) */
    int32_t noise, blender_shade_alpha;
    uint32_t rseed;                   /* noise generator (NOT FROM HARDWARE) */
    uint8_t cvgbuf[1024];             /* coverage masks of the current line */
    const RdpSpan *spans;             /* the spans the renderer reads (span, or the owner's for a worker copy) */
    int32_t span_y0, span_y1; /* scanlines handed to the span renderer */
    uint64_t commands;    /* commands executed */
    /* last: worker copies (speed, rdp_set_threads) take everything above */
    RdpSpan span[RDP_SPANS]; /* spans of the last triangle */
} Rdp;

void rdp_init(Rdp *rdp, const RdpBus *bus);

/* Speed only: draw a 1/2-cycle primitive's scanlines on up to n threads
   (default 1: all on the caller's thread). The result is the same as with
   one thread: primitives whose lines depend on each other (random alpha
   compare, a first combiner cycle reading COMBINED, a 2-cycle first
   blender cycle reading memory, lines that could share pixels) are drawn
   on one thread; noise and random dither start each line where one thread
   would have. min_pixels: smaller primitives stay on one thread
   (0: any size, for tests). Process-wide; call while no RDP is drawing. */
void rdp_set_threads(unsigned n, uint32_t min_pixels);
/* Primitives drawn on several threads so far (statistics) */
uint64_t rdp_parallel_primitives(void);
uint32_t rdp_read(Rdp *rdp, unsigned reg);              /* reg 0..7 */
void rdp_write(Rdp *rdp, unsigned reg, uint32_t value); /* reg 0..7 */

#endif
