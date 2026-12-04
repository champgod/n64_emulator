#include "rdp.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void rdp_init(Rdp *rdp, const RdpBus *bus) {
    memset(rdp, 0, sizeof *rdp);
    rdp->bus = bus;
    rdp->spans = rdp->span;
}

/* ---- commands ------------------------------------------------------------- */

/* Command length in 64-bit words (wiki "Commands"): triangles 0x08-0x0F are
   4 words plus 8 for shade (bit 2), 8 for texture (bit 1) and 2 for depth
   (bit 0); texture rectangles 0x24/0x25 are 2 words; all others 1. */
static unsigned cmd_words(unsigned id) {
    if (id >= 0x08 && id <= 0x0F)
        return 4u + ((id & 4u) ? 8u : 0u) + ((id & 2u) ? 8u : 0u) + ((id & 1u) ? 2u : 0u);
    if (id == 0x24 || id == 0x25)
        return 2;
    return 1;
}

static void bound_check(uint32_t a, unsigned n);
static _Atomic int chk_on;
static void wr8(Rdp *rdp, uint32_t a, uint8_t v) {
    a &= 0xFFFFFFu;
    if (atomic_load_explicit(&chk_on, memory_order_relaxed)) bound_check(a, 1);
    if (a < rdp->bus->rdram_size)
        rdp->bus->rdram[a] = v;
}
static void hidden_wr(Rdp *rdp, uint32_t a, uint8_t v);
static void rect_primitive(Rdp *rdp, uint64_t w);

/*
 * FILL_RECTANGLE in FILL mode (wiki): upper-left rounded down, lower-right
 * rounded up, both edges inclusive; the scissor is inclusive on the right
 * and exclusive on the lower edge in FILL mode. The fill color is repeated
 * verbatim: 32-bit images take all of it; 16-bit pixels the upper half for
 * even pixels and the lower half for odd ones; 8-bit images repeat its four
 * bytes. "Even/odd pixel" is taken as the pixel's position in memory (address
 * bit 1 for 16-bit, bits 1:0 for 8-bit), since FILL mode writes the 32-bit
 * value to memory (NOT FROM THE WIKI where the image width is odd). 4-bit
 * images "crash" the RDP (wiki): nothing is written (NOT FROM THE WIKI).
 * Scissor field/odd (interlace) is not applied yet.
 */
static void fill_pixel(Rdp *rdp, uint32_t x, uint32_t y) {
    unsigned bytes = rdp->ci_size == 1 ? 1u : rdp->ci_size == 2 ? 2u : 4u;
    uint32_t a = rdp->ci_addr + (y * rdp->ci_width + x) * bytes;
    uint32_t c = rdp->fill_color;
    if (bytes == 4) {
        for (unsigned i = 0; i < 4; i++) wr8(rdp, a + i, (uint8_t)(c >> (24 - 8 * i)));
        hidden_wr(rdp, a, (c & 0x10000u) ? 3 : 0);
        hidden_wr(rdp, a + 2, (c & 1u) ? 3 : 0);
    } else if (bytes == 2) {
        uint16_t h = (a & 2u) ? (uint16_t)c : (uint16_t)(c >> 16);
        wr8(rdp, a, (uint8_t)(h >> 8));
        wr8(rdp, a + 1, (uint8_t)h);
        hidden_wr(rdp, a, (h & 1u) ? 3 : 0); /* hidden bits copy bit 0 (angrylion) */
    } else {
        wr8(rdp, a, (uint8_t)(c >> (24 - 8 * (a & 3u))));
    }
}

static void fill_rectangle(Rdp *rdp, uint64_t w) {
    uint32_t lrx = (uint32_t)(w >> 44) & 0xFFFu, lry = (uint32_t)(w >> 32) & 0xFFFu;
    uint32_t ulx = (uint32_t)(w >> 12) & 0xFFFu, uly = (uint32_t)w & 0xFFFu;
    unsigned cycle = (unsigned)(rdp->other_modes >> 52) & 3u;
    if (cycle != 3) {
        rect_primitive(rdp, w); /* 1/2-cycle, COPY */
        return;
    }
    if (rdp->ci_size == 0) {
        rdp->not_drawn++; /* 4-bit image: the RDP "crashes" (wiki) */
        return;
    }
    uint32_t x0 = ulx >> 2, y0 = uly >> 2, x1 = (lrx + 3) >> 2, y1 = (lry + 3) >> 2;
    uint32_t sx0 = rdp->sc_ulx >> 2, sy0 = rdp->sc_uly >> 2, sx1 = rdp->sc_lrx >> 2, sy1 = rdp->sc_lry >> 2;
    if (x0 < sx0) x0 = sx0;
    if (y0 < sy0) y0 = sy0;
    if (x1 > sx1) x1 = sx1;          /* scissor right: inclusive */
    if (y1 >= sy1) y1 = sy1 - 1;     /* scissor bottom: exclusive */
    if (sy1 == 0) return;
    for (uint32_t y = y0; y <= y1 && y1 != UINT32_MAX; y++)
        for (uint32_t x = x0; x <= x1; x++)
            fill_pixel(rdp, x, y);
}

/*
 * Triangles (wiki "Fill Triangle" encoding; edge walker per angrylion, see
 * rdp.h). Edges are walked in quarter-scanline steps (subscanlines) from
 * floor(yh): the major edge from xh with dxhdy, the minor edge from xm with
 * dxmdy, switching to xl/dxldy at subscanline ym (wiki: "rasterization swaps
 * dxmdy for dxldy"). Slopes are per scanline, so each subscanline adds a
 * quarter of them; x values keep 16 fraction bits with bit 0 dropped.
 * A subscanline is valid between yh (inclusive) and yl (exclusive), both
 * clipped to the scissor, and when the edges do not cross. x is clamped to
 * the scissor in 1/8 pixels (13 bits, the 14th marking overflow). A line is
 * drawn when some subscanline is valid, not every edge sample of the line is
 * left of (or every one right of) the scissor, and (scissor field mode) the
 * line's parity matches keep-odd. Its pixels run from the major edge's
 * leftmost (left-major) integer x to the minor edge's rightmost over the
 * valid subscanlines, mirrored for right-major.
 */
static int32_t sext(uint32_t v, unsigned bits) {
    uint32_t m = 1u << (bits - 1);
    v &= (m << 1) - 1u;
    return (int32_t)(v ^ m) - (int32_t)m;
}
static void clip_x(int32_t x, int32_t clipxh, int32_t clipxl, int32_t *sc, int *over, int *under) {
    uint32_t ux = (uint32_t)x;
    int32_t sticky = ((ux >> 1) & 0x1FFFu) != 0;
    int32_t xs = (int32_t)((ux >> 13) & 0x1FFEu) | sticky;
    *under = (ux & 0x8000000u) || (xs < clipxh && !(ux & 0x4000000u));
    xs = *under ? clipxh : ((int32_t)((ux >> 13) & 0x3FFEu) | sticky);
    *over = (xs & 0x2000) || (xs & 0x1FFF) >= clipxl;
    *sc = *over ? clipxl : xs;
}

/* Per-pixel steps for the span renderer (angrylion edgewalker_for_prims) */
typedef struct Derivs {
    int32_t dr, dg, db, da, dz;       /* d/dx along a span */
    int32_t cdr, cdg, cdb, cda;       /* d/dx for coverage correction */
    int32_t drdy, dgdy, dbdy, dady;   /* d/dy for coverage correction */
    int32_t dzpix;
    int32_t cdz, dzdy;                /* z d/dx and d/dy for coverage correction (angrylion: >> 10, 22 bits) */
    int32_t ds, dt, dw;               /* texture coordinates d/dx along a span */
    int32_t dsdy, dtdy, dwdy;         /* texture coordinates d/dy (2-cycle LOD; low 15 bits dropped, angrylion) */
} Derivs;

static int32_t normalize_dzpix(int32_t sum) {
    if (sum & 0xC000) return 0x8000;
    if (!(sum & 0xFFFF)) return 1;
    if (sum == 1) return 3;
    for (int32_t c = 0x2000; c > 0; c >>= 1)
        if (sum & c) return c << 1;
    return 0;
}

/* Joins a 16-bit integer half (from word i) and fraction half (word f):
   the wiki splits every s15.16 attribute that way. hi selects the upper
   or lower 16 bits of the 32-bit halves. */
static int32_t join(const int32_t *e, int i, int f, int hi) {
    uint32_t a = (uint32_t)e[i], b = (uint32_t)e[f];
    return hi ? (int32_t)((a & 0xFFFF0000u) | (b >> 16)) : (int32_t)((a << 16) | (b & 0xFFFFu));
}

/* e: the primitive as 32-bit halves, angrylion's layout: base 0-7, shade
   8-23, texture 24-39, depth 40-43 (absent parts zero). */
static void walk_triangle(Rdp *rdp, const int32_t *e, Derivs *dv) {
    uint32_t e0 = (uint32_t)e[0];
    int flip = (int)((e0 >> 23) & 1u); /* lmajor: major edge on the left */
    int32_t yl = sext(e0, 14), ym = sext((uint32_t)e[1] >> 16, 14), yh = sext((uint32_t)e[1], 14);
    int32_t xl = sext((uint32_t)e[2], 28), dxldy = sext((uint32_t)e[3], 30);
    int32_t xh = sext((uint32_t)e[4], 28), dxhdy = sext((uint32_t)e[5], 30);
    int32_t xm = sext((uint32_t)e[6], 28), dxmdy = sext((uint32_t)e[7], 30);

    /* shade (wiki "Optional Shading Properties"): r g b a at (xh, floor(yh)),
       d/dx, d/de (along the major edge), d/dy */
    int32_t r = join(e, 8, 12, 1), g = join(e, 8, 12, 0), b = join(e, 9, 13, 1), a = join(e, 9, 13, 0);
    int32_t drdx = join(e, 10, 14, 1), dgdx = join(e, 10, 14, 0), dbdx = join(e, 11, 15, 1), dadx = join(e, 11, 15, 0);
    int32_t drde = join(e, 16, 20, 1), dgde = join(e, 16, 20, 0), dbde = join(e, 17, 21, 1), dade = join(e, 17, 21, 0);
    int32_t drdy = join(e, 18, 22, 1), dgdy = join(e, 18, 22, 0), dbdy = join(e, 19, 23, 1), dady = join(e, 19, 23, 0);
    int32_t z = e[40], dzdx = e[41], dzde = e[42], dzdy = e[43];
    /* texture (wiki "Optional Texturing Properties"): s t w, same layout */
    int32_t ts = join(e, 24, 28, 1), tt = join(e, 24, 28, 0), tw = join(e, 25, 29, 1);
    int32_t dsdx = join(e, 26, 30, 1), dtdx = join(e, 26, 30, 0), dwdx = join(e, 27, 31, 1);
    int32_t dsde = join(e, 32, 36, 1), dtde = join(e, 32, 36, 0), dwde = join(e, 33, 37, 1);
    int32_t dsdy = join(e, 34, 38, 1), dtdy = join(e, 34, 38, 0), dwdy = join(e, 35, 39, 1);
    dv->ds = dsdx & ~0x1F; dv->dt = dtdx & ~0x1F; dv->dw = dwdx & ~0x1F;
    dv->dsdy = dsdy & ~0x7FFF; dv->dtdy = dtdy & ~0x7FFF; dv->dwdy = dwdy & ~0x7FFF;

    dv->dr = drdx & ~0x1F; dv->dg = dgdx & ~0x1F; dv->db = dbdx & ~0x1F; dv->da = dadx & ~0x1F; dv->dz = dzdx;
    dv->drdy = sext((uint32_t)(drdy >> 14), 13); dv->dgdy = sext((uint32_t)(dgdy >> 14), 13);
    dv->dbdy = sext((uint32_t)(dbdy >> 14), 13); dv->dady = sext((uint32_t)(dady >> 14), 13);
    dv->cdr = sext((uint32_t)(dv->dr >> 14), 13); dv->cdg = sext((uint32_t)(dv->dg >> 14), 13);
    dv->cdb = sext((uint32_t)(dv->db >> 14), 13); dv->cda = sext((uint32_t)(dv->da >> 14), 13);
    {
        int32_t zy = (int32_t)(((uint32_t)dzdy >> 16) & 0xFFFFu), zx = (int32_t)(((uint32_t)dzdx >> 16) & 0xFFFFu);
        int32_t sum = ((zy & 0x8000) ? (~zy & 0x7FFF) : zy) + ((zx & 0x8000) ? (~zx & 0x7FFF) : zx);
        dv->dzpix = normalize_dzpix(sum & 0xFFFF) & 0xFFFF;
    }
    dv->cdz = sext((uint32_t)(dzdx >> 10), 22); dv->dzdy = sext((uint32_t)(dzdy >> 10), 22);
    /* Attributes are sampled at the start of each line on the subscanline
       where the major edge's start is (ldflag), offset towards the pixel
       grid (do_offset) and back along x by the major edge's fraction. */
    int sign_dxhdy = (uint32_t)e[5] >> 31;
    int do_offset = !(sign_dxhdy ^ flip);
    int32_t drdiff = 0, dgdiff = 0, dbdiff = 0, dadiff = 0, dzdiff = 0, dsdiff = 0, dtdiff = 0, dwdiff = 0;
    if (do_offset) {
#define DIFF(de, dy) (int32_t)((uint32_t)((de) & ~0x1FF) - (uint32_t)(((de) & ~0x1FF) >> 2) - (uint32_t)((dy) & ~0x1FF) + \
                              (uint32_t)(((dy) & ~0x1FF) >> 2))
        drdiff = DIFF(drde, drdy); dgdiff = DIFF(dgde, dgdy); dbdiff = DIFF(dbde, dbdy);
        dadiff = DIFF(dade, dady); dzdiff = DIFF(dzde, dzdy);
        dsdiff = DIFF(dsde, dsdy); dtdiff = DIFF(dtde, dtdy); dwdiff = DIFF(dwde, dwdy);
#undef DIFF
    }
    int32_t drdxh = (drdx >> 8) & ~1, dgdxh = (dgdx >> 8) & ~1, dbdxh = (dbdx >> 8) & ~1,
            dadxh = (dadx >> 8) & ~1, dzdxh = (dzdx >> 8) & ~1;
    int32_t dsdxh = (dsdx >> 8) & ~1, dtdxh = (dtdx >> 8) & ~1, dwdxh = (dwdx >> 8) & ~1;
    if (((rdp->other_modes >> 52) & 3u) == 2) /* COPY: no x-fraction correction (angrylion) */
        drdxh = dgdxh = dbdxh = dadxh = dzdxh = dsdxh = dtdxh = dwdxh = 0;
    int ldflag = (sign_dxhdy ^ flip) ? 0 : 3;
    int32_t clyl = (int32_t)rdp->sc_lry, clyh = (int32_t)rdp->sc_uly;
    int32_t clipxl = (int32_t)rdp->sc_lrx << 1, clipxh = (int32_t)rdp->sc_ulx << 1;

    int32_t xleft_inc = (dxmdy >> 2) & ~1, xright_inc = (dxhdy >> 2) & ~1;
    int32_t xright = xh & ~1, xleft = xm & ~1;

    /* y limits: the primitive clipped to the scissor; bit 13 (negative) and
       bit 12 (>= 1024) of yl/yh decide without comparing */
    uint32_t uyl = (uint32_t)yl, uyh = (uint32_t)yh;
    int yl_in = (uyl & 0x2000u) ? 1 : (uyl & 0x1000u) ? 0 : (int32_t)(uyl & 0xFFFu) < clyl;
    int32_t yllimit = yl_in ? yl : clyl;
    int32_t ylfar = yllimit | 3;
    if ((yl >> 2) > (ylfar >> 2))
        ylfar += 4;
    int yh_in = (uyh & 0x2000u) ? 0 : (uyh & 0x1000u) ? 1 : yh >= clyh;
    int32_t yhlimit = yh_in ? yh : clyh;
    int32_t yhclose = yhlimit & ~3;

    for (int32_t j = 0; j < RDP_SPANS; j++) rdp->span[j].valid = 0;
    int32_t lo = 0, hi = 0;
    int allover = 1, allunder = 1, allinval = 1;
    for (int32_t k = yh & ~3; k <= ylfar; k++) {
        if (k == ym) {
            xleft = xl & ~1;
            xleft_inc = (dxldy >> 2) & ~1;
        }
        int spix = k & 3;
        if (k >= yhclose) {
            int invaly = k < yhlimit || k >= yllimit;
            int32_t j = k >> 2;
            if (spix == 0) {
                lo = 0xFFF; hi = 0;
                allover = allunder = allinval = 1;
            }
            int32_t xrsc, xlsc;
            int over, under;
            clip_x(xright, clipxh, clipxl, &xrsc, &over, &under);
            allover &= over; allunder &= under;
            clip_x(xleft, clipxh, clipxl, &xlsc, &over, &under);
            allover &= over; allunder &= under;
            /* edges crossed: compare at quarter-pixel precision, signed */
            uint32_t ql = ((uint32_t)xleft ^ (1u << 27)) & (0x3FFFu << 14);
            uint32_t qr = ((uint32_t)xright ^ (1u << 27)) & (0x3FFFu << 14);
            invaly |= flip ? ql < qr : qr < ql;
            allinval &= invaly;
            if (!invaly) {
                int32_t pl = (xlsc >> 3) & 0xFFF, pr = (xrsc >> 3) & 0xFFF;
                /* lo..hi: from the major edge to the minor edge */
                if (flip) { if (pr < lo) lo = pr; if (pl > hi) hi = pl; }
                else      { if (pl < lo) lo = pl; if (pr > hi) hi = pr; }
            }
            if (j >= 0 && j < RDP_SPANS && spix == ldflag) {
                RdpSpan *sp = &rdp->span[j];
                int32_t xfrac = (xright >> 8) & 0xFF;
                sp->unscrx = sext((uint32_t)(xright >> 16), 12);
                /* two's-complement wrap as in hardware (unsigned in C) */
#define ATTR0(v, diff, dxh) (int32_t)(((uint32_t)((v) & ~0x1FF) + (uint32_t)(diff) - (uint32_t)xfrac * (uint32_t)(dxh)) & ~0x3FFu)
                sp->r = ATTR0(r, drdiff, drdxh); sp->g = ATTR0(g, dgdiff, dgdxh);
                sp->b = ATTR0(b, dbdiff, dbdxh); sp->a = ATTR0(a, dadiff, dadxh);
                sp->z = ATTR0(z, dzdiff, dzdxh);
                sp->s = ATTR0(ts, dsdiff, dsdxh); sp->t = ATTR0(tt, dtdiff, dtdxh); sp->w = ATTR0(tw, dwdiff, dwdxh);
#undef ATTR0
            }
            if (j >= 0 && j < RDP_SPANS) {
                RdpSpan *sp = &rdp->span[j];
                sp->majorx[spix] = xrsc & 0x1FFF;
                sp->minorx[spix] = xlsc & 0x1FFF;
                sp->invalid[spix] = invaly;
                if (spix == 3) {
                    /* angrylion's names: lx is the minor edge's end for
                       left-major, the start otherwise */
                    sp->lx = flip ? hi : lo;
                    sp->rx = flip ? lo : hi;
                    sp->valid = !allinval && !allover && !allunder &&
                                (!rdp->sc_field || !(rdp->sc_odd ^ (unsigned)(j & 1)));
                }
            }
        }
        if (spix == 3) { /* next line: step the attributes along the major edge */
            r = (int32_t)((uint32_t)r + (uint32_t)drde); g = (int32_t)((uint32_t)g + (uint32_t)dgde);
            b = (int32_t)((uint32_t)b + (uint32_t)dbde); a = (int32_t)((uint32_t)a + (uint32_t)dade);
            z = (int32_t)((uint32_t)z + (uint32_t)dzde);
            ts = (int32_t)((uint32_t)ts + (uint32_t)dsde); tt = (int32_t)((uint32_t)tt + (uint32_t)dtde);
            tw = (int32_t)((uint32_t)tw + (uint32_t)dwde);
        }
        xleft = (int32_t)((uint32_t)xleft + (uint32_t)xleft_inc);
        xright = (int32_t)((uint32_t)xright + (uint32_t)xright_inc);
    }
    rdp->span_y0 = yhlimit >> 2;
    rdp->span_y1 = yllimit >> 2;
}

/* ---- 1-cycle pixel pipeline (step 3c-1) ----------------------------------
 *
 * Structure and arithmetic follow angrylion (render_spans_1cycle_notex,
 * combiner_1cycle, blender_1cycle, coverage.c, dither.c, fbuffer.c, and
 * z_compare's Z-disabled path); what the wiki documents is cited where it
 * applies: the combiner's (A - B) * C + D with its input tables, "1" being
 * 256 and the 9-bit overflow rule (256-383 saturate to 255, 384-511 wrap to
 * 0); the blender's p*a + m*b, divided by a + b for edge pixels when
 * anti-aliasing without force_blend; the dither matrices and modes; the
 * coverage destination modes.
 */

/* RDRAM with hidden bits (halfword index h) */
static uint8_t rd8(const Rdp *rdp, uint32_t a) {
    a &= 0xFFFFFFu;
    if (atomic_load_explicit(&chk_on, memory_order_relaxed)) bound_check(a, 1);
    return a < rdp->bus->rdram_size ? rdp->bus->rdram[a] : 0;
}
static uint16_t rd16(const Rdp *rdp, uint32_t a) {
    a &= 0xFFFFFEu;
    if (atomic_load_explicit(&chk_on, memory_order_relaxed)) bound_check(a, 2);
    if (a + 1 >= rdp->bus->rdram_size) return 0;
    return (uint16_t)(rdp->bus->rdram[a] << 8 | rdp->bus->rdram[a + 1]);
}
static uint8_t hidden_rd(const Rdp *rdp, uint32_t a, uint16_t word) {
    uint32_t h = (a & 0xFFFFFEu) >> 1;
    uint8_t v = (rdp->bus->hidden && h < rdp->bus->rdram_size / 2) ? rdp->bus->hidden[h] : RDP_HIDDEN_CLEAN;
    return (v & RDP_HIDDEN_CLEAN) ? ((word & 1u) ? 3u : 0u) : v;
}
static void hidden_wr(Rdp *rdp, uint32_t a, uint8_t v) {
    uint32_t h = (a & 0xFFFFFEu) >> 1;
    if (rdp->bus->hidden && h < rdp->bus->rdram_size / 2) rdp->bus->hidden[h] = v & 3u;
}

static int32_t ext9(int32_t v) { /* combiner A/B/D inputs: 0x180-0x1FF are negative */
    v &= 0x1FF;
    return ((v & 0x180) == 0x180) ? v - 0x200 : v;
}
static int32_t clamp9(int32_t v) { /* wiki: 256-383 -> 255, 384-511 -> 0 */
    v &= 0x1FF;
    return (v & 0x100) ? ((v & 0x80) ? 0 : 0xFF) : v;
}

/* Combiner inputs (wiki tables). ch: 0-2 r/g/b, 3 alpha. */
/* Speed: the inputs resolved to pointers once per primitive (angrylion
   does the same). History: these were cc_rgb/cc_alpha returning values
   through a switch per pixel; the cases are unchanged. */
static const int32_t cc_k0 = 0, cc_k256 = 0x100;
static const int32_t *chanp(const RdpColor *c, int ch) { return ch == 0 ? &c->r : ch == 1 ? &c->g : ch == 2 ? &c->b : &c->a; }
static const int32_t *cc_rgb_ptr(const Rdp *rdp, int slot, unsigned code, int ch) {
    /* slot 0 A, 1 B, 2 C, 3 D */
    if (slot == 2) {
        switch (code & 0x1Fu) {
        case 0: return chanp(&rdp->combined, ch);
        case 3: return chanp(&rdp->prim, ch);
        case 4: return chanp(&rdp->shade, ch);
        case 5: return chanp(&rdp->env, ch);
        case 6: return &rdp->key_scale[ch];
        case 7: return &rdp->combined.a;
        case 10: return &rdp->prim.a;
        case 11: return &rdp->shade.a;
        case 12: return &rdp->env.a;
        case 14: return (const int32_t *)&rdp->prim_lod_frac;
        case 15: return &rdp->k5;
        case 1: return chanp(&rdp->texel0, ch);
        case 2: return chanp(&rdp->texel1, ch);
        case 8: return &rdp->texel0.a;
        case 9: return &rdp->texel1.a;
        case 13: return &rdp->lod_frac;
        default: return &cc_k0; /* 16+ zero */
        }
    }
    unsigned c = slot == 3 ? (code & 7u) : (code & 0xFu);
    switch (c) {
    case 0: return chanp(&rdp->combined, ch);
    case 3: return chanp(&rdp->prim, ch);
    case 4: return chanp(&rdp->shade, ch);
    case 5: return chanp(&rdp->env, ch);
    case 6: return slot == 1 ? &rdp->key_center[ch] : &cc_k256; /* B: key center; A, D: 1 (= 256) */
    case 7: return slot == 0 ? &rdp->noise : slot == 1 ? &rdp->k4 : &cc_k0;
    case 1: return chanp(&rdp->texel0, ch);
    case 2: return chanp(&rdp->texel1, ch);
    default: return &cc_k0;
    }
}
static const int32_t *cc_alpha_ptr(const Rdp *rdp, int slot, unsigned code) {
    code &= 7u;
    if (slot == 2) {
        switch (code) {
        case 3: return &rdp->prim.a;
        case 4: return &rdp->shade.a;
        case 5: return &rdp->env.a;
        case 6: return (const int32_t *)&rdp->prim_lod_frac;
        case 1: return &rdp->texel0.a;
        case 2: return &rdp->texel1.a;
        case 0: return &rdp->lod_frac;
        default: return &cc_k0; /* 7 zero */
        }
    }
    switch (code) {
    case 0: return &rdp->combined.a;
    case 1: return &rdp->texel0.a;
    case 2: return &rdp->texel1.a;
    case 3: return &rdp->prim.a;
    case 4: return &rdp->shade.a;
    case 5: return &rdp->env.a;
    case 6: return &cc_k256;
    default: return &cc_k0;
    }
}
typedef struct CcPtrs { const int32_t *rgb[4][3], *a[4]; } CcPtrs;
/* (A - B) * C + D with a rounding 0x80; C sign-extends from bit 8 (wiki:
   "C is more prone to overflow"). The color result keeps 8 more fraction
   bits (17 bits) for the chroma key. */
static int32_t cc_eq(int32_t a, int32_t b, int32_t c, int32_t d) {
    c &= 0x1FF;
    if (c & 0x100) c -= 0x200;
    return ((ext9(a) - ext9(b)) * c + ext9(d) * 256 + 0x80) & 0x1FFFF;
}

typedef struct CcFields { unsigned a, b, c, d, aa, ab, ac, ad; } CcFields;
static CcFields cc_fields(uint64_t w, int cycle) {
    uint32_t hi = (uint32_t)(w >> 32), lo = (uint32_t)w;
    CcFields f;
    if (cycle == 0) {
        f.a = (hi >> 20) & 0xFu; f.c = (hi >> 15) & 0x1Fu; f.aa = (hi >> 12) & 7u; f.ac = (hi >> 9) & 7u;
        f.b = (lo >> 28) & 0xFu; f.d = (lo >> 15) & 7u; f.ab = (lo >> 12) & 7u; f.ad = (lo >> 9) & 7u;
    } else {
        f.a = (hi >> 5) & 0xFu; f.c = hi & 0x1Fu; f.b = (lo >> 24) & 0xFu; f.aa = (lo >> 21) & 7u;
        f.ac = (lo >> 18) & 7u; f.d = (lo >> 6) & 7u; f.ab = (lo >> 3) & 7u; f.ad = lo & 7u;
    }
    return f;
}
/* Does the combiner read a texture input or the LOD fraction? An input
   only counts if it can affect the result: C does not when A and B are the
   same input, A and B do not when C is the zero input. */
/* An input counts only where it can affect the result (C = 0 hides A, B;
   A = B hides C) */
static CcPtrs cc_ptrs(const Rdp *rdp, CcFields f) {
    CcPtrs q;
    const unsigned rgbc[4] = { f.a, f.b, f.c, f.d }, ac[4] = { f.aa, f.ab, f.ac, f.ad };
    for (int sl = 0; sl < 4; sl++) {
        for (int ch = 0; ch < 3; ch++) q.rgb[sl][ch] = cc_rgb_ptr(rdp, sl, rgbc[sl], ch);
        q.a[sl] = cc_alpha_ptr(rdp, sl, ac[sl]);
    }
    return q;
}
static int cc_uses_tex(CcFields f) {
    int rgb_c_zero = f.c >= 16, a_c_zero = f.ac == 7;
    int t = f.d == 1 || f.d == 2 || f.ad == 1 || f.ad == 2;
    if (!rgb_c_zero) t |= (f.a == 1 || f.a == 2 || f.b == 1 || f.b == 2);
    if (f.a != f.b) t |= f.c == 1 || f.c == 2 || f.c == 8 || f.c == 9;
    if (!a_c_zero) t |= (f.aa == 1 || f.aa == 2 || f.ab == 1 || f.ab == 2);
    if (f.aa != f.ab) t |= f.ac == 1 || f.ac == 2;
    return t;
}
static int cc_uses_lod(CcFields f) {
    return (f.a != f.b && f.c == 13) || (f.aa != f.ab && f.ac == 0);
}

/* Chroma key (wiki "Set Key R/GB"): alpha from the distance to the key */
static int32_t chroma_key_alpha(const Rdp *rdp, const int32_t col[3]) {
    int32_t m = 0x7FFFFFFF;
    for (int i = 0; i < 3; i++) {
        int32_t k = sext((uint32_t)col[i], 17);
        if (k > 0) k = ((k & 0xF) == 8) ? (-k + 0x10) : -k;
        k += rdp->key_width[i] << 4;
        if (k < m) m = k;
    }
    return m < 0 ? 0 : m > 0xFF ? 0xFF : m;
}

static uint32_t irand(uint32_t *st) { /* angrylion's generator: NOT FROM HARDWARE */
    *st = *st * 0x343FDu + 0x269EC3u;
    return (*st >> 16) & 0x7FFFu;
}

static const uint8_t bayer[16] = { 0, 4, 1, 5, 4, 0, 5, 1, 3, 7, 2, 6, 7, 3, 6, 2 }; /* wiki */
static const uint8_t magic[16] = { 0, 6, 1, 7, 4, 2, 5, 3, 3, 5, 2, 4, 7, 1, 6, 0 }; /* wiki */

/* Dither values for pixel (x, y) (angrylion get_dither_noise; wiki modes) */
static void dither_values(Rdp *rdp, int32_t x, int32_t y, int noise_needed, int32_t *cdith, int32_t *adith) {
    if (noise_needed)
        rdp->noise = (int32_t)(((irand(&rdp->rseed) & 7u) << 6) | 0x20u); /* wiki: top 3 bits random, 0x20 */
    y >>= rdp->sc_field;
    unsigned i = ((unsigned)(y & 3) << 2) | (unsigned)(x & 3);
    unsigned rgb = (unsigned)(rdp->other_modes >> 38) & 3u, al = (unsigned)(rdp->other_modes >> 36) & 3u;
    int32_t m;
    switch (rgb) {
    case 0: *cdith = magic[i]; m = magic[i]; break;
    case 1: *cdith = bayer[i]; m = bayer[i]; break;
    case 2: *cdith = (int32_t)irand(&rdp->rseed); m = magic[i]; break;  /* alpha: magic (wiki) */
    default: *cdith = 7; m = bayer[i]; break;                          /* alpha: bayer (wiki) */
    }
    switch (al) {
    case 0: *adith = m; break;
    case 1: *adith = ~m & 7; break;
    case 2: *adith = (rdp->noise >> 6) & 7; break;
    default: *adith = 0; break;
    }
}

/* Dither (angrylion rgb_dither): a channel is rounded up to the next
   multiple of 8 (255 at most) when its low 3 bits exceed the dither value */
static int32_t dither1(int32_t c, int32_t d) {
    int32_t up = c > 247 ? 255 : (c & 0xF8) + 8;
    return (d < (c & 7)) ? up : c;
}

/* Coverage: a pixel holds 8 samples, two per subscanline at alternating
   positions; a span's edges at 1/8-pixel precision decide them. */
static uint32_t cvg_hex(uint32_t x, uint32_t fmask, int right) {
    uint32_t covered = ((x & 7u) + 1u) >> 1;
    return (right ? (0xF0u >> covered) : (0xFu >> covered)) & fmask;
}
static void compute_cvg(Rdp *rdp, int32_t line, int flip) {
    const RdpSpan *sp = &rdp->spans[line];
    int32_t ps = flip ? sp->rx : sp->lx, pe = flip ? sp->lx : sp->rx;
    if (pe < ps) return;
    for (int32_t k = ps; k <= pe; k++) rdp->cvgbuf[k & 1023] = 0xFF;
    for (int i = 0; i < 4; i++) {
        uint32_t fmask = 0xAu >> (i & 1), shift = (uint32_t)((i - 2) & 4), fms = fmask << shift;
        if (sp->invalid[i]) {
            for (int32_t k = ps; k <= pe; k++) rdp->cvgbuf[k & 1023] &= (uint8_t)~fms;
            continue;
        }
        int32_t mi = sp->minorx[i], ma = sp->majorx[i], mii = mi >> 3, mai = ma >> 3;
        if (flip) {
            for (int32_t k = ps; k <= mai; k++) rdp->cvgbuf[k & 1023] &= (uint8_t)~fms;
            for (int32_t k = mii; k <= pe; k++) rdp->cvgbuf[k & 1023] &= (uint8_t)~fms;
            if (mii > mai) {
                rdp->cvgbuf[mii & 1023] |= (uint8_t)(cvg_hex((uint32_t)mi, fmask, 1) << shift);
                rdp->cvgbuf[mai & 1023] |= (uint8_t)(cvg_hex((uint32_t)ma, fmask, 0) << shift);
            } else if (mii == mai) {
                rdp->cvgbuf[mai & 1023] |= (uint8_t)((cvg_hex((uint32_t)mi, fmask, 1) & cvg_hex((uint32_t)ma, fmask, 0)) << shift);
            }
        } else {
            for (int32_t k = ps; k <= mii; k++) rdp->cvgbuf[k & 1023] &= (uint8_t)~fms;
            for (int32_t k = mai; k <= pe; k++) rdp->cvgbuf[k & 1023] &= (uint8_t)~fms;
            if (mai > mii) {
                rdp->cvgbuf[mii & 1023] |= (uint8_t)(cvg_hex((uint32_t)mi, fmask, 0) << shift);
                rdp->cvgbuf[mai & 1023] |= (uint8_t)(cvg_hex((uint32_t)ma, fmask, 1) << shift);
            } else if (mii == mai) {
                rdp->cvgbuf[mai & 1023] |= (uint8_t)((cvg_hex((uint32_t)mi, fmask, 0) & cvg_hex((uint32_t)ma, fmask, 1)) << shift);
            }
        }
    }
}
/* From a coverage mask: sample count, the "cvbit" sample (bit 7), and the
   offset (in quarter pixels) of the first covered sample for shade
   correction (angrylion coverage_init_lut) */
static void cvmask_info(uint8_t m, uint32_t *cvg, uint32_t *cvbit, int32_t *offx, int32_t *offy) {
    static const uint8_t ya[16] = { 0, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0 };
    static const uint8_t xa[16] = { 0, 3, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint32_t n = 0;
    for (int k = 0; k < 8; k++) n += (m >> k) & 1u;
    *cvg = n;
    *cvbit = (m >> 7) & 1u;
    uint32_t mask = (m & 0x5u) | ((m & 0x5Au) << 4) | ((m & 0xA0u) << 8), my = 0;
    for (int k = 0; k < 4; k++) my |= (uint32_t)((mask & (0xF000u >> (k << 2))) != 0) << k;
    *offy = ya[my];
    uint32_t mx = (mask & (0xF000u >> ((uint32_t)*offy << 2))) >> (((uint32_t)*offy ^ 3u) << 2);
    *offx = xa[mx & 0xF];
}

/* 8-bit division used when blending edge pixels (angrylion's hardware
   divider model): table indexed by (divisor << 11) | dividend */
static uint8_t bldiv[0x8000];
static int bldiv_ready;
static void bldiv_init(void) {
    for (int i = 0; i < 0x8000; i++) {
        int d = (i >> 11) & 0xF, n = i & 0x7FF, invd = ~d & 0xF, res = 0, ps[9];
        int temp = invd + (n >> 8) + 1;
        ps[0] = temp & 7;
        for (int k = 0; k < 8; k++) {
            int nbit = (n >> (7 - k)) & 1;
            temp = (res & (0x100 >> k)) ? invd + (ps[k] << 1) + nbit + 1 : d + (ps[k] << 1) + nbit;
            ps[k + 1] = temp & 7;
            if (temp & 0x10) res |= 1 << (7 - k);
        }
        bldiv[i] = (uint8_t)res;
    }
    bldiv_ready = 1;
}

static int32_t dz_compress(int32_t v) {
    int32_t j = 0;
    if (v & 0xFF00) j |= 8;
    if (v & 0xF0F0) j |= 4;
    if (v & 0xCCCC) j |= 2;
    if (v & 0xAAAA) j |= 1;
    return j;
}

/* Coverage written back with the pixel (wiki "Coverage destination") */
static uint32_t final_cvg(unsigned mode, int blend_en, uint32_t cvg, uint32_t memcvg) {
    switch (mode) {
    case 0: { uint32_t f = blend_en ? cvg + memcvg : cvg - 1u; return (f & 8u) ? 7u : (f & 7u); }
    case 1: return (cvg + memcvg) & 7u;
    case 2: return 7u;
    default: return memcvg;
    }
}

/* ---- Z buffer (step 3f) ------------------------------------------------------
 * Wiki: SET_DEPTH_IMAGE gives the address; the depth image has the color
 * image's width, 18 bits per pixel whatever the color format; z_compare_en
 * reads and compares, z_update_en writes; z_source_sel picks the
 * primitive depth (SET_PRIM_DEPTH: the integer part of an s15.3 value, so
 * the maximum depth cannot be written) over per-pixel depth; z_mode picks
 * the comparator (opaque, interpenetrating, transparent, decal); the
 * hardware takes log2 of dz with a method exact for powers of 2. The rest
 * follows angrylion (rdp/zbuffer.c z_compare, z_store, z_build_com_table,
 * z_init_lut; rasterizer.c z_correct, normalize_dzpix), NOT FROM THE WIKI:
 * a pixel's 18-bit z is stored as a 3-bit exponent and 11-bit mantissa in
 * the halfword's upper 14 bits, the 4-bit log2(dz) in its low 2 bits and
 * the 2 hidden bits; the comparisons, the coverage scaling in
 * interpenetrating mode, and the memory-alpha shifts the blender applies
 * from the two dz values.
 */
static uint32_t z_compress(uint32_t z) { /* 18 bits -> the upper 14 bits of the stored halfword */
    z &= 0x3FFFFu;
    uint32_t top = (z >> 11) & 0x7Fu, e = 0;
    while (e < 7 && (top & (0x40u >> e))) e++;            /* leading ones: the exponent */
    static const int sh[8] = { 4, 3, 2, 1, 0, -1, -2, -2 };
    uint32_t m = sh[e] >= 0 ? z >> sh[e] : z << -sh[e];
    return (m & 0x1FFCu) | e << 13;
}
static uint32_t z_decompress(uint32_t zval) {
    static const uint32_t shift[8] = { 6, 5, 4, 3, 2, 1, 0, 0 };
    static const uint32_t add[8] = { 0, 0x20000, 0x30000, 0x38000, 0x3C000, 0x3E000, 0x3F000, 0x3F800 };
    uint32_t i = (zval >> 2) & 0x3FFFu, e = (i >> 11) & 7u;
    return (((i & 0x7FFu) << shift[e]) + add[e]) & 0x3FFFFu;
}
static uint32_t top_bit16(uint32_t v) { /* angrylion deltaz_comparator_lut */
    for (int k = 15; k >= 0; k--) if (v & (1u << k)) return 1u << k;
    return 0;
}
static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
/* The pixel's z from its span value: at the first covered sample on partly
   covered pixels; outside 0..0x3FFFF clamped (angrylion z_correct) */
static uint32_t z_correct(const Derivs *dv, int32_t z, uint32_t cvg, int32_t offx, int32_t offy, int prim) {
    int32_t sz = (z >> 10) & 0x3FFFFF;
    if (cvg == 8) sz >>= 3;
    else sz = ((sz << 2) + offx * (prim ? 0 : dv->cdz) + offy * (prim ? 0 : dv->dzdy)) >> 5;
    switch ((sz & 0x60000) >> 17) {
    case 2: return 0x3FFFF;
    case 3: return 0;
    default: return (uint32_t)sz & 0x3FFFFu;
    }
}
static void z_store(Rdp *rdp, uint32_t px, uint32_t z, int32_t dzpixenc) {
    uint32_t a = (rdp->z_addr & ~1u) + px * 2;
    uint32_t v = z_compress(z) | (uint32_t)(dzpixenc >> 2);
    wr8(rdp, a, (uint8_t)(v >> 8)); wr8(rdp, a + 1, (uint8_t)v);
    hidden_wr(rdp, a, (uint8_t)(dzpixenc & 3));
}
typedef struct Zst {
    int32_t blshifta, blshiftb, pastblshifta, pastblshiftb;
} Zst;
/* Returns whether the pixel passes; sets blend_en and the overflow flag;
   may scale cvg (interpenetrating) */
static int z_compare(Rdp *rdp, uint32_t px, uint32_t sz, uint32_t dzpix, int32_t dzpixenc, int force_blend, int aa_en,
                     uint32_t *cvg, uint32_t memcvg, int *blend_en, int *overflow, Zst *zs) {
    uint64_t om = rdp->other_modes;
    *overflow = ((memcvg + *cvg) & 8u) != 0;
    if (!((om >> 4) & 1u)) { /* z_compare_en off */
        zs->blshifta = zs->pastblshifta = 0;
        zs->blshiftb = zs->pastblshiftb = dzpixenc < 0xB ? 4 : 0xF - dzpixenc;
        rdp->past_rawdzmem = 0xF;
        *blend_en = force_blend || (!*overflow && aa_en);
        return 1;
    }
    uint32_t a = (rdp->z_addr & ~1u) + px * 2;
    uint16_t zval = rd16(rdp, a);
    uint8_t hval = hidden_rd(rdp, a, zval);
    uint32_t oz = z_decompress(zval);
    int32_t rawdzmem = (int32_t)(((zval & 3u) << 2) | hval);
    uint32_t dzmem = 1u << rawdzmem;
    zs->blshifta = clampi(dzpixenc - rawdzmem, 0, 4); zs->blshiftb = clampi(rawdzmem - dzpixenc, 0, 4);
    zs->pastblshifta = clampi(dzpixenc - rdp->past_rawdzmem, 0, 4); zs->pastblshiftb = clampi(rdp->past_rawdzmem - dzpixenc, 0, 4);
    rdp->past_rawdzmem = rawdzmem;
    int force_coplanar = 0;
    uint32_t precision = (zval >> 13) & 0xFu;
    if (precision < 3) {
        if (dzmem != 0x8000) {
            uint32_t mod = 16u >> precision;
            dzmem <<= 1;
            if (dzmem < mod) dzmem = mod;
        } else {
            force_coplanar = 1;
            dzmem = 0xFFFF;
        }
    }
    uint32_t dznotshift = top_bit16((dzpix | dzmem) & 0xFFFFu), dznew = dznotshift << 3;
    sz &= 0x3FFFFu;
    int farther = force_coplanar || (sz + dznew) >= oz;
    *blend_en = force_blend || (!*overflow && aa_en && farther);
    int infront = sz < oz, max = oz == 0x3FFFF;
    int nearer = force_coplanar || ((int32_t)sz - (int32_t)dznew) <= (int32_t)oz;
    switch ((om >> 10) & 3u) {
    case 0: /* opaque */
        return max || (*overflow ? infront : nearer);
    case 1: /* interpenetrating */
        if (!infront || !farther || !*overflow) return max || (*overflow ? infront : nearer);
        {
            int32_t dzenc = dz_compress((int32_t)(dznotshift & 0xFFFFu));
            uint32_t cvgcoeff = ((oz >> dzenc) - (sz >> dzenc)) & 0xFu;
            *cvg = ((cvgcoeff * *cvg) >> 3) & 0xFu;
            return 1;
        }
    case 2: /* transparent */
        return infront || max;
    default: /* decal */
        return farther && nearer && !max;
    }
}

static void fb_read(Rdp *rdp, uint32_t px, RdpColor *mem, uint32_t *memcvg) {
    if (rdp->ci_size == 0) { /* 4-bit: reads as black, full coverage (angrylion fbread_4) */
        mem->r = mem->g = mem->b = 0; *memcvg = 7; mem->a = 0xE0;
        return;
    }
    if (!((rdp->other_modes >> 6) & 1u)) { /* image_read_en off */
        *memcvg = 7; mem->a = 0xE0;
        return;
    }
    if (rdp->ci_size == 1) { /* 8-bit: the byte as r, g, b; full coverage (angrylion fbread_8) */
        mem->r = mem->g = mem->b = rd8(rdp, rdp->ci_addr + px);
        *memcvg = 7; mem->a = 0xE0;
    } else if (rdp->ci_size == 2) {
        uint32_t a = rdp->ci_addr + px * 2;
        uint16_t w = rd16(rdp, a);
        uint32_t low;
        if (rdp->ci_format == 0) { /* RGBA 5551 */
            mem->r = (w >> 8) & 0xF8; mem->g = (w & 0x7C0) >> 3; mem->b = (w & 0x3E) << 2;
            low = ((w & 1u) << 2) | hidden_rd(rdp, a, w);
        } else { /* intensity + coverage */
            mem->r = mem->g = mem->b = w >> 8;
            low = (w >> 5) & 7u;
        }
        *memcvg = low; mem->a = (int32_t)(low << 5);
    } else {
        uint32_t a = rdp->ci_addr + px * 4;
        uint32_t w = (uint32_t)rd16(rdp, a) << 16 | rd16(rdp, a + 2);
        mem->r = (int32_t)(w >> 24); mem->g = (int32_t)((w >> 16) & 0xFF);
        mem->b = (int32_t)((w >> 8) & 0xFF);
        *memcvg = (w >> 5) & 7u; mem->a = (int32_t)(w & 0xE0u);
    }
}
static void fb_write(Rdp *rdp, uint32_t px, int32_t r, int32_t g, int32_t b, int blend_en, uint32_t cvg, uint32_t memcvg) {
    if (rdp->ci_size < 2) {
        /* 4-bit: a zero byte at the pixel's byte address (wiki: "4-bit modes
           only write 0s as bytes"); 8-bit: red at even addresses, green at
           odd ones (angrylion fbwrite_8, NOT FROM THE WIKI; the wiki: "all
           8-bit modes behave identically"). Hidden bits are left alone
           (angrylion's 8-bit hidden-bit history is not modelled, like the
           rejected-pixel writes of 3c-1). */
        uint32_t a = rdp->ci_addr + px;
        wr8(rdp, a, rdp->ci_size == 0 ? 0 : (uint8_t)((a & 1u) ? g : r));
        return;
    }
    uint32_t fc = final_cvg((unsigned)(rdp->other_modes >> 8) & 3u, blend_en, cvg, memcvg);
    if (rdp->ci_size == 2) {
        uint32_t a = rdp->ci_addr + px * 2;
        uint16_t v;
        uint8_t h;
        if (rdp->ci_format == 0) {
            v = (uint16_t)(((uint32_t)(r & ~7) << 8) | ((uint32_t)(g & ~7) << 3) | ((uint32_t)(b & ~7) >> 2) | (fc >> 2));
            h = (uint8_t)(fc & 3u);
        } else {
            v = (uint16_t)(((uint32_t)r << 8) | (fc << 5));
            h = 0;
        }
        wr8(rdp, a, (uint8_t)(v >> 8)); wr8(rdp, a + 1, (uint8_t)v);
        hidden_wr(rdp, a, h);
    } else {
        uint32_t a = rdp->ci_addr + px * 4;
        uint32_t v = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | (fc << 5);
        for (unsigned i = 0; i < 4; i++) wr8(rdp, a + i, (uint8_t)(v >> (24 - 8 * i)));
        hidden_wr(rdp, a, (g & 1) ? 3 : 0);
        hidden_wr(rdp, a + 2, 0);
    }
}

/* ---- texture sampling (step 3d-2a) -----------------------------------------
 * Point sampling without TLUT (angrylion texture_pipeline_cycle's non-TLUT
 * point path, tcshift_cycle, tcclamp_cycle_light, tcmask, fetch_texel).
 * Wiki: shift 1-10 right, 11-15 left by 16 - shift; clamp to the tile's
 * extent; mirror; mask keeps that many integer bits (0: all); the tile's
 * upper-left (sl, tl) is texture coordinate 0. Wiki "Set Convert": the YUV
 * conversion R = Y + K0 V, G = Y + K1 U + K2 V, B = Y + K3 U, A = Y.
 */
static uint8_t tm8(const Rdp *rdp, uint32_t a) { return rdp->tmem[a & 0xFFFu]; }
static uint16_t tm16v(const Rdp *rdp, uint32_t h) { h &= 0x7FFu; return (uint16_t)(rdp->tmem[2 * h] << 8 | rdp->tmem[2 * h + 1]); }
static int32_t rep5(uint32_t v) { v &= 0x1Fu; return (int32_t)(v << 3 | v >> 2); }

/* One texel at column s of TMEM row `row` (the tile's line number, not
   masked here: the second row of a bilinear quad may be 256) */
static void fetch_texel_row(const Rdp *rdp, RdpColor *c, int32_t s, uint32_t row, const RdpTile *tile) {
    uint32_t tbase = tile->line * row + tile->tmem;
    uint32_t us = (uint32_t)s, odd = row & 1u;
    uint32_t bx = odd ? 4u : 0u, wx = odd ? 2u : 0u; /* odd lines: 32-bit halves swapped */
    unsigned fmt = tile->format < 5 ? tile->format : 4;
    unsigned sw = fmt << 2 | tile->size;
    switch (sw) {
    case 0x0: case 0x10: case 0x8: { /* RGBA4, I4: nibble repeated; CI4: palette | index */
        uint8_t b = tm8(rdp, (((tbase << 4) + us) >> 1) ^ bx);
        uint32_t n = (us & 1u) ? (b & 0xFu) : (uint32_t)(b >> 4);
        int32_t v = sw == 0x8 ? (int32_t)(((tile->palette << 4) | n) & 0xFFu) : (int32_t)(n | n << 4);
        c->r = c->g = c->b = c->a = v;
        break;
    }
    case 0x1: case 0x9: case 0x11: { /* RGBA8, CI8, I8 */
        int32_t v = tm8(rdp, ((tbase << 3) + us) ^ bx);
        c->r = c->g = c->b = c->a = v;
        break;
    }
    case 0x2: { /* RGBA16 5551 */
        uint16_t v = tm16v(rdp, ((tbase << 2) + us) ^ wx);
        c->r = rep5((uint32_t)v >> 11); c->g = rep5((uint32_t)v >> 6); c->b = rep5((uint32_t)v >> 1);
        c->a = (v & 1u) ? 0xFF : 0;
        break;
    }
    case 0x3: { /* RGBA32: RG lower half, BA upper half */
        uint32_t h = (((tbase << 2) + us) ^ wx) & 0x3FFu;
        uint16_t lo = tm16v(rdp, h), hi = tm16v(rdp, h | 0x400u);
        c->r = lo >> 8; c->g = lo & 0xFF; c->b = hi >> 8; c->a = hi & 0xFF;
        break;
    }
    case 0x4: case 0x5: { /* YUV4, YUV8 */
        int32_t v = tm8(rdp, (((tbase << 3) + us) ^ bx) & 0x7FFu);
        if (sw == 0x4) { v &= 0xF0; v |= v >> 4; }
        c->r = c->g = v - 0x80; c->b = c->a = v;
        break;
    }
    case 0x6: { /* YUV16: UV lower half (one halfword per 2 texels), Y upper */
        uint32_t ta = (tbase << 3) + us;
        uint32_t lo = ((ta >> 1) ^ wx) & 0x3FFu;
        uint16_t uv = tm16v(rdp, lo);
        int32_t y = tm8(rdp, ((ta ^ bx) & 0x7FFu) | 0x800u);
        c->r = (uv >> 8) - 0x80; c->g = (uv & 0xFF) - 0x80; c->b = c->a = y;
        break;
    }
    case 0x7: { /* YUV32 */
        uint32_t ta = (tbase << 3) + us;
        uint32_t lo = ((ta >> 1) ^ wx) & 0x3FFu;
        uint16_t uv = tm16v(rdp, lo);
        c->r = (uv >> 8) - 0x80; c->g = (uv & 0xFF) - 0x80;
        if (us & 1u) {
            int32_t y = tm8(rdp, ((ta ^ bx) & 0x7FFu) | 0x800u);
            c->b = c->a = y;
        } else {
            uint16_t y = tm16v(rdp, lo | 0x400u);
            c->b = y >> 8; c->a = ((y >> 8) & 0xF) | (y & 0xF0);
        }
        break;
    }
    case 0xC: { /* IA4: 3-bit intensity, 1-bit alpha */
        uint8_t b = tm8(rdp, (((tbase << 4) + us) >> 1) ^ bx);
        uint32_t n = (us & 1u) ? (b & 0xFu) : (uint32_t)(b >> 4), i = n & 0xEu;
        c->r = c->g = c->b = (int32_t)((i << 4 | i << 1 | i >> 2) & 0xFFu);
        c->a = (n & 1u) ? 0xFF : 0;
        break;
    }
    case 0xD: { /* IA8: 4-bit intensity, 4-bit alpha */
        uint8_t b = tm8(rdp, ((tbase << 3) + us) ^ bx);
        uint32_t i = b & 0xF0u, a = b & 0xFu;
        c->r = c->g = c->b = (int32_t)(i | i >> 4);
        c->a = (int32_t)(a << 4 | a);
        break;
    }
    case 0xE: { /* IA16 */
        uint16_t v = tm16v(rdp, ((tbase << 2) + us) ^ wx);
        c->r = c->g = c->b = v >> 8; c->a = v & 0xFF;
        break;
    }
    default: { /* CI16/32, IA32, I16/32 and other sizes: a halfword as two bytes */
        uint16_t v = tm16v(rdp, ((tbase << 2) + us) ^ wx);
        c->r = c->b = v >> 8; c->g = c->a = v & 0xFF;
        break;
    }
    }
}

static void fetch_texel(const Rdp *rdp, RdpColor *c, int32_t s, int32_t t, const RdpTile *tile) {
    fetch_texel_row(rdp, c, s, (uint32_t)t & 0xFFu, tile);
}
static int tile_is_yuv(const RdpTile *tile) { return tile->format == 1; }
/* The four texels of a bilinear sample (angrylion fetch_texel_quadro):
   t[0] (s0, t0), t[1] (s0 + sdiff, t0), t[2] (s0, t0 + tdiff), t[3] (s0 +
   sdiff, t0 + tdiff), rows t0 & 0xFF and that plus tdiff. YUV tiles: the
   chroma of t[1]/t[3] comes from s0 + 2 sdiff (one UV pair per two
   texels), and for YUV4/8 the B/A values are exchanged t[0] <-> t[3],
   t[1] <-> t[2] when upper and upperrg differ. */
static void fetch_quad(const Rdp *rdp, RdpColor t[4], int32_t s0, int32_t sdiff, int32_t t0, int32_t tdiff, const RdpTile *tile, int unequal) {
    uint32_t r0 = (uint32_t)t0 & 0xFFu, r1 = (uint32_t)((int32_t)r0 + tdiff);
    int32_t s1 = s0 + sdiff;
    if (!tile_is_yuv(tile)) {
        fetch_texel_row(rdp, &t[0], s0, r0, tile); fetch_texel_row(rdp, &t[1], s1, r0, tile);
        fetch_texel_row(rdp, &t[2], s0, r1, tile); fetch_texel_row(rdp, &t[3], s1, r1, tile);
        return;
    }
    int32_t s2 = s0 + 2 * sdiff;
    if (tile->size < 2) { /* YUV4/8: the byte at s0 + 2 sdiff */
        fetch_texel_row(rdp, &t[0], s0, r0, tile); fetch_texel_row(rdp, &t[1], s2, r0, tile);
        fetch_texel_row(rdp, &t[2], s0, r1, tile); fetch_texel_row(rdp, &t[3], s2, r1, tile);
        if (unequal) {
            int32_t b0 = t[0].b, b1 = t[1].b;
            t[0].b = t[0].a = t[3].b; t[3].b = t[3].a = b0;
            t[1].b = t[1].a = t[2].b; t[2].b = t[2].a = b1;
        }
        return;
    }
    /* YUV16/32: Y at s0 + sdiff, UV at s0 + 2 sdiff */
    RdpColor uv;
    fetch_texel_row(rdp, &t[0], s0, r0, tile); fetch_texel_row(rdp, &t[2], s0, r1, tile);
    fetch_texel_row(rdp, &t[1], s1, r0, tile); fetch_texel_row(rdp, &uv, s2, r0, tile); t[1].r = uv.r; t[1].g = uv.g;
    fetch_texel_row(rdp, &t[3], s1, r1, tile); fetch_texel_row(rdp, &uv, s2, r1, tile); t[3].r = uv.r; t[3].g = uv.g;
}

/* Perspective correction (step 3d-3b). Wiki: persp_tex_en (other modes bit
   51) "enables perspective correction of texture coordinates"; triangles
   carry w (s10.21) with its derivatives. The divide itself is NOT FROM THE
   WIKI: angrylion tcdiv_persp with its reciprocal table (a 64-entry
   point/slope approximation of 1/w after normalizing w to 15 bits). The
   result is 17 bits plus an over/underflow flag (bit 17 below, bit 18
   above, also for w <= 0), which tclod_tcclamp turns into the 16-bit
   coordinate, saturated to 0x8000 / 0x7FFF. */
static const int32_t norm_point_table[64] = {
    0x4000, 0x3f04, 0x3e10, 0x3d22, 0x3c3c, 0x3b5d, 0x3a83, 0x39b1, 0x38e4, 0x381c, 0x375a, 0x369d, 0x35e5, 0x3532, 0x3483, 0x33d9,
    0x3333, 0x3291, 0x31f4, 0x3159, 0x30c3, 0x3030, 0x2fa1, 0x2f15, 0x2e8c, 0x2e06, 0x2d83, 0x2d03, 0x2c86, 0x2c0b, 0x2b93, 0x2b1e,
    0x2aab, 0x2a3a, 0x29cc, 0x2960, 0x28f6, 0x288e, 0x2828, 0x27c4, 0x2762, 0x2702, 0x26a4, 0x2648, 0x25ed, 0x2594, 0x253d, 0x24e7,
    0x2492, 0x243f, 0x23ee, 0x239e, 0x234f, 0x2302, 0x22b6, 0x226c, 0x2222, 0x21da, 0x2193, 0x214d, 0x2108, 0x20c5, 0x2082, 0x2041 };
static const int32_t norm_slope_table[64] = {
    0xf03, 0xf0b, 0xf11, 0xf19, 0xf20, 0xf25, 0xf2d, 0xf32, 0xf37, 0xf3d, 0xf42, 0xf47, 0xf4c, 0xf50, 0xf55, 0xf59,
    0xf5d, 0xf62, 0xf64, 0xf69, 0xf6c, 0xf70, 0xf73, 0xf76, 0xf79, 0xf7c, 0xf7f, 0xf82, 0xf84, 0xf87, 0xf8a, 0xf8c,
    0xf8e, 0xf91, 0xf93, 0xf95, 0xf97, 0xf99, 0xf9b, 0xf9d, 0xf9f, 0xfa1, 0xfa3, 0xfa4, 0xfa6, 0xfa8, 0xfa9, 0xfaa,
    0xfac, 0xfae, 0xfaf, 0xfb0, 0xfb2, 0xfb3, 0xfb5, 0xfb5, 0xfb7, 0xfb8, 0xfb9, 0xfba, 0xfbc, 0xfbc, 0xfbe, 0xfbe };
static int32_t tcdiv_table[0x8000];
static int tcdiv_ready;
static void tcdiv_init(void) {
    for (int32_t i = 0; i < 0x8000; i++) {
        int32_t k;
        for (k = 1; k <= 14 && !((i << k) & 0x8000); k++) {}
        int32_t shift = k - 1;
        int32_t normout = (i << shift) & 0x3FFF;
        int32_t wnorm = (normout & 0xFF) << 2;
        normout >>= 8;
        int32_t point = norm_point_table[normout], slope = (norm_slope_table[normout] | ~0x3FF) + 1;
        int32_t rcp = (((slope * wnorm) >> 10) + point) & 0x7FFF;
        tcdiv_table[i] = shift | rcp << 4;
    }
    tcdiv_ready = 1;
}
static int32_t sign16(int32_t v) { return (int32_t)(int16_t)(uint16_t)((uint32_t)v & 0xFFFFu); }
/* one coordinate of tcdiv_persp: the product with the reciprocal */
static int32_t tcdiv_one(int32_t c, int32_t rcp, int32_t shift, int w_carry) {
    int32_t prod = sign16(c) * rcp;
    int32_t tempmask = ((1 << 30) - 1) & -((1 << 29) >> shift);
    int32_t oob = prod & tempmask, temp, ou = 0;
    if (shift != 0xE) temp = prod = prod >> (13 - shift);
    else temp = prod * 2;
    if (oob != tempmask && oob != 0) ou = (prod & (1 << 29)) ? 1 << 17 : 2 << 17;
    if (w_carry) ou |= 2 << 17;
    return (temp & 0x1FFFF) | ou;
}
/* angrylion tclod_tcclamp: 17 bits plus flags -> the 16-bit coordinate */
static int32_t tc_sat(int32_t v) {
    if (v & 0x40000) return 0x7FFF;
    if (v & 0x20000) return 0x8000;
    if ((v & 0x18000) == 0x8000) return 0x7FFF;
    if ((v & 0x18000) == 0x10000) return 0x8000;
    return v & 0xFFFF;
}
/* s, t, w: the interpolated values' upper halves (s10.5 / w s10.5). Raw:
   17 bits plus the over/underflow flags (LOD uses these) */
static void tc_div_raw(const Rdp *rdp, int32_t s, int32_t t, int32_t w, int32_t *os, int32_t *ot) {
    if (!((rdp->other_modes >> 51) & 1u)) { /* tcdiv_nopersp */
        *os = sign16(s) & 0x1FFFF; *ot = sign16(t) & 0x1FFFF;
        return;
    }
    if (!tcdiv_ready) tcdiv_init();
    int w_carry = sign16(w) <= 0;
    int32_t e = tcdiv_table[w & 0x7FFF], shift = e & 0xF, rcp = e >> 4;
    *os = tcdiv_one(s, rcp, shift, w_carry);
    *ot = tcdiv_one(t, rcp, shift, w_carry);
}

/* Texture LOD (step 3d-3c). Wiki: tex_lod_en (bit 48) enables texture
   LOD; the LOD selecting tile N is 32 * 2^(N - base tile) (base: the
   triangle's tile; rectangles tile 0... and their max level is 0, so they
   always use the base tile, angrylion); below min_level (SET_PRIM_COLOR)
   the base tile; the maximum level from the triangle (word 0 53:51);
   detail (bit 50) and sharpen (bit 49) modes; LOD_FRACTION is a combiner
   input. NOT FROM THE WIKI (angrylion tclod_4x17_to_15,
   lodfrac_lodtile_signals, tclod_1cycle_current/next): the LOD is the
   larger of |ds|, |dt| between two later pixels of the span (1-cycle: no
   vertical term), negative differences one less (~d), 0x4000 and up
   "distant"; which pixels depends on the position in the span (near the
   end: one behind, or the next line's start); the fraction and tile rules
   below. */
static int32_t lod_4x17(int32_t scurr, int32_t snext, int32_t tcurr, int32_t tnext, int32_t previous) {
    int32_t ds = ((snext & 0x1FFFF) ^ 0x10000) - 0x10000 - (((scurr & 0x1FFFF) ^ 0x10000) - 0x10000);
    if (ds & 0x20000) ds = ~ds & 0x1FFFF;
    int32_t dt = ((tnext & 0x1FFFF) ^ 0x10000) - 0x10000 - (((tcurr & 0x1FFFF) ^ 0x10000) - 0x10000);
    if (dt & 0x20000) dt = ~dt & 0x1FFFF;
    int32_t d = ds > dt ? ds : dt;
    if (previous > d) d = previous; /* 2-cycle: the larger of two pairs */
    int32_t lod = d & 0x7FFF;
    if (d & 0x1C000) lod |= 0x4000;
    return lod;
}
static unsigned log2_8(uint32_t v) { unsigned k = 0; for (unsigned b = 1; b < 8; b++) if ((v >> b) & 1u) k = b; return k; }
static void lod_signals(const Rdp *rdp, int lodclamp, int32_t lod, unsigned *l_tile, int *magnify, int *distant, int32_t *lf) {
    uint64_t om = rdp->other_modes;
    int sharpen = (int)((om >> 49) & 1u), detail = (int)((om >> 50) & 1u);
    if ((lod & 0x4000) || lodclamp) {
        *magnify = 0; *l_tile = 0; *distant = 1; *lf = 0xFF;
    } else if (lod < (int32_t)rdp->prim_min_level || lod < 32) {
        int32_t base = lod < (int32_t)rdp->prim_min_level ? (int32_t)rdp->prim_min_level : lod;
        *magnify = 1; *l_tile = 0; *distant = rdp->max_level == 0;
        if (!sharpen && !detail) *lf = *distant ? 0xFF : 0;
        else *lf = base << 3 | (sharpen ? 0x100 : 0);
    } else {
        *magnify = 0;
        *l_tile = log2_8(((uint32_t)lod >> 5) & 0xFFu);
        *distant = rdp->max_level ? ((lod & 0x6000) || *l_tile >= rdp->max_level) : 1;
        if (!sharpen && !detail && *distant) *lf = 0xFF;
        else *lf = ((lod << 3) >> *l_tile) & 0xFF;
    }
}
/* The LOD of a sample from its "next" and "far" raw coordinates: sets *lf
   and, with tex_lod_en, the tile */
static void lod_apply(const Rdp *rdp, int32_t ns, int32_t nt, int32_t fs, int32_t ft, unsigned prim_tile, unsigned *tile, int32_t *lf) {
    int lodclamp = ((fs | ft | ns | nt) & 0x60000) != 0;
    int32_t lod = lodclamp ? 0 : lod_4x17(ns, fs, nt, ft, 0);
    unsigned l_tile; int magnify, distant;
    lod_signals(rdp, lodclamp, lod, &l_tile, &magnify, &distant, lf);
    if ((rdp->other_modes >> 48) & 1u) {
        if (distant) l_tile = rdp->max_level;
        unsigned detail = (unsigned)((rdp->other_modes >> 50) & 1u);
        *tile = (prim_tile + l_tile + (detail && !magnify ? 1u : 0u)) & 7u;
    }
}
/* 2-cycle LOD (angrylion tclod_2cycle, NOT FROM THE WIKI): from the
   pixel's coordinate against the next pixel's (+d/dx) and the next line's
   (+d/dy), the larger difference; tiles: without detail, TEX0 base + level
   and TEX1 one further unless distant or magnified (without sharpen);
   with detail, TEX0 one further when not magnified and TEX1 one beyond
   that when neither distant nor magnified. (s, t, w): the pixel's full
   coordinates; (rs, rt) its raw divided ones. */
static void lod2_tiles(const Rdp *rdp, unsigned l_tile, int magnify, int distant, unsigned prim_tile, unsigned *t1, unsigned *t2) {
    uint64_t om = rdp->other_modes;
    if (distant) l_tile = rdp->max_level;
    if (!((om >> 50) & 1u)) {
        *t1 = (prim_tile + l_tile) & 7u;
        *t2 = (distant || (!((om >> 49) & 1u) && magnify)) ? *t1 : (*t1 + 1u) & 7u;
    } else {
        *t1 = (prim_tile + l_tile + (magnify ? 0u : 1u)) & 7u;
        *t2 = (prim_tile + l_tile + (!distant && !magnify ? 2u : 1u)) & 7u;
    }
}
static void lod2_pixel(Rdp *rdp, const Derivs *dv, int32_t s, int32_t t, int32_t w, int32_t rs, int32_t rt, int32_t dsinc, int32_t dtinc,
                       int32_t dwinc, unsigned prim_tile, unsigned *t1, unsigned *t2, int32_t *lf) {
    int32_t ns, nt, ys, yt;
    tc_div_raw(rdp, (int32_t)((uint32_t)s + (uint32_t)dsinc) >> 16, (int32_t)((uint32_t)t + (uint32_t)dtinc) >> 16,
               (int32_t)((uint32_t)w + (uint32_t)dwinc) >> 16, &ns, &nt);
    tc_div_raw(rdp, (int32_t)((uint32_t)s + (uint32_t)dv->dsdy) >> 16, (int32_t)((uint32_t)t + (uint32_t)dv->dtdy) >> 16,
               (int32_t)((uint32_t)w + (uint32_t)dv->dwdy) >> 16, &ys, &yt);
    int lodclamp = ((rs | rt | ns | nt | ys | yt) & 0x60000) != 0;
    int32_t lod = 0;
    if (!lodclamp) lod = lod_4x17(rs, ys, rt, yt, lod_4x17(rs, ns, rt, nt, 0));
    unsigned l_tile; int magnify, distant;
    lod_signals(rdp, lodclamp, lod, &l_tile, &magnify, &distant, lf);
    if ((rdp->other_modes >> 48) & 1u) lod2_tiles(rdp, l_tile, magnify, distant, prim_tile, t1, t2);
}
/* 2-cycle LOD at a span's end when the next line's start is sampled
   (angrylion tclod_2cycle_next): the LOD fraction and TEX0's tile from
   the next line's start against its +d/dy; the next-line sample's tile
   from the larger of that and its +d/dx. (rs2, rt2): the next line's start
   divided. */
static void lod2_next(Rdp *rdp, const Derivs *dv, const RdpSpan *nl, int32_t rs2, int32_t rt2, int32_t dsinc, int32_t dtinc, int32_t dwinc,
                      unsigned prim_tile, unsigned *t1, unsigned *t3, int32_t *lf) {
    uint64_t om = rdp->other_modes;
    int32_t ys, yt;
    tc_div_raw(rdp, (int32_t)((uint32_t)nl->s + (uint32_t)dv->dsdy) >> 16, (int32_t)((uint32_t)nl->t + (uint32_t)dv->dtdy) >> 16,
               (int32_t)((uint32_t)nl->w + (uint32_t)dv->dwdy) >> 16, &ys, &yt);
    int lodclamp = ((rs2 | rt2 | ys | yt) & 0x60000) != 0;
    int32_t lod = lodclamp ? 0 : lod_4x17(rs2, ys, rt2, yt, 0);
    unsigned l_tile; int magnify, distant;
    lod_signals(rdp, lodclamp, lod, &l_tile, &magnify, &distant, lf);
    if (!((om >> 48) & 1u)) return;
    unsigned detail = (unsigned)((om >> 50) & 1u);
    if (distant) l_tile = rdp->max_level;
    *t1 = (prim_tile + l_tile + (detail && !magnify ? 1u : 0u)) & 7u;
    int32_t ns, nt, dummy;
    tc_div_raw(rdp, (int32_t)((uint32_t)nl->s + (uint32_t)dsinc) >> 16, (int32_t)((uint32_t)nl->t + (uint32_t)dtinc) >> 16,
               (int32_t)((uint32_t)nl->w + (uint32_t)dwinc) >> 16, &ns, &nt);
    lodclamp = lodclamp || ((ns | nt) & 0x60000);
    if (!lodclamp) lod = lod_4x17(rs2, ns, rt2, nt, lod);
    lod_signals(rdp, lodclamp, lod, &l_tile, &magnify, &distant, &dummy);
    if (distant) l_tile = rdp->max_level;
    *t3 = (prim_tile + l_tile + (detail && !magnify ? 1u : 0u)) & 7u;
}
static void tc_coord(const Rdp *rdp, int32_t s, int32_t t, int32_t w, int32_t *os, int32_t *ot) {
    tc_div_raw(rdp, s, t, w, os, ot);
    *os = tc_sat(*os); *ot = tc_sat(*ot);
}
static int32_t tc_shift(int32_t coord, unsigned shifter) {
    if (shifter < 11) return (int32_t)(int16_t)(uint16_t)((uint32_t)coord & 0xFFFFu) >> shifter;
    return (int32_t)(int16_t)(uint16_t)(((uint32_t)coord << (16 - shifter)) & 0xFFFFu);
}
static int32_t tc_clamp_mask(int32_t c, int max, int clamp_en, uint32_t clampdiff, unsigned mask, unsigned mirror) {
    if (clamp_en) c = max ? (int32_t)clampdiff : !(c & 0x10000) ? c >> 5 : 0;
    else c >>= 5;
    if (mask) {
        if (mirror) {
            int32_t wrap = (c >> (mask <= 10 ? mask : 10)) & 1;
            c ^= -wrap;
        }
        c &= (int32_t)(mask >= 10 ? 0x3FFu : ((1u << mask) - 1u));
    }
    return c;
}
/* Wrap/mirror of an already clamped coordinate and the step to the
   bilinear neighbour (angrylion tcmask_coupled): +1, or across the wrap
   point back to 0 (mask), or -1 / 0 in a mirrored repeat. For t without
   mirroring the step back is -(t & 0xFF) (angrylion). */
static int32_t tc_mask_coupled(int32_t *c, unsigned mask, unsigned mirror, int is_t) {
    if (!mask) return 1;
    int32_t bits = (int32_t)(mask >= 10 ? 0x3FFu : ((1u << mask) - 1u));
    if (mirror) {
        int32_t wrap = (*c >> (mask <= 10 ? mask : 10)) & 1;
        *c ^= -wrap;
        *c &= bits;
        return (((*c - wrap) & bits) == bits) ? 0 : 1 - 2 * wrap;
    }
    *c &= bits;
    if (*c == bits) return is_t ? -(*c & 0xFF) : -*c;
    return 1;
}
/* TLUT sampling (steps 3d-2b, 3d-3a; angrylion texture_pipeline_cycle's
   TLUT branch, fetch_texel_entlut_quadro(_nearest)). Wiki: with tlut_en, the
   texel from low TMEM indexes a palette in high TMEM (entries RGBA16 or
   IA16, tlut_type); CI4 uses the tile's palette as the upper index bits;
   Load TLUT stores each entry four times. NOT FROM THE WIKI (angrylion):
   8-bit tiles index with the byte, 16/32-bit with the halfword's upper
   byte, 4-bit IA/I/RGBA tiles like CI4; texel k of the four reads copy k
   of its entry, in reverse order (index ^ 3) on the "upper" half of the
   sample; a point sample is the four copies of one entry, still filtered
   with the coordinate's fraction (equal copies come out exactly). */
static uint32_t tlut_index(const Rdp *rdp, int32_t s, uint32_t row, const RdpTile *tile, unsigned sw) {
    uint32_t tbase = tile->line * row + tile->tmem, us = (uint32_t)s;
    uint32_t bx = (row & 1u) ? 4u : 0u, wx = (row & 1u) ? 2u : 0u;
    switch (sw) {
    case 0: case 1: case 2: { /* 4-bit: palette | nibble */
        uint8_t b = rdp->tmem[((((tbase << 4) + us) >> 1) ^ bx) & 0x7FFu];
        uint32_t n = (us & 1u) ? (b & 0xFu) : (uint32_t)(b >> 4);
        return (tile->palette << 4 | n) & 0xFFu;
    }
    case 3: /* 4-bit YUV: the byte's upper nibble, no palette */
        return (uint32_t)rdp->tmem[(((tbase << 3) + us) ^ bx) & 0x7FFu] >> 4;
    case 8: case 9: case 10: case 12: case 13: case 14: /* 16/32-bit: upper byte */
        return (uint32_t)tm16v(rdp, (((tbase << 2) + us) ^ wx) & 0x3FFu) >> 8;
    default: /* 8-bit, and YUV 8/16/32: the byte */
        return rdp->tmem[(((tbase << 3) + us) ^ bx) & 0x7FFu];
    }
}
static void fetch_tlut_quad(const Rdp *rdp, RdpColor t[4], int32_t s0, int32_t sdiff, int32_t t0, int32_t tdiff,
                            const RdpTile *tile, int nearest, int isupper, int isupperrg) {
    unsigned sw = (tile->size << 2) | (tile->format < 5 ? ((tile->format + 2) & 3u) : 2u);
    uint32_t idx[4];
    if (nearest) {
        idx[0] = idx[1] = idx[2] = idx[3] = tlut_index(rdp, s0, (uint32_t)t0, tile, sw);
    } else {
        uint32_t r0 = (uint32_t)t0 & 0xFFu, r1 = (uint32_t)((int32_t)r0 + tdiff);
        int32_t s1 = s0 + ((sw & 3u) == 3u ? 2 * sdiff : sdiff); /* YUV kinds step two texels */
        idx[0] = tlut_index(rdp, s0, r0, tile, sw); idx[1] = tlut_index(rdp, s1, r0, tile, sw);
        idx[2] = tlut_index(rdp, s0, r1, tile, sw); idx[3] = tlut_index(rdp, s1, r1, tile, sw);
    }
    uint32_t x = isupperrg ? 3u : 0u;
    uint16_t c[4];
    for (uint32_t k = 0; k < 4; k++) c[k] = tm16v(rdp, 0x400u + (((idx[k] << 2 | k) ^ x) & 0x3FFu));
    int ia = (int)((rdp->other_modes >> 46) & 1u);
    for (int k = 0; k < 4; k++) {
        uint16_t v = c[k], vb = (isupper == isupperrg) ? c[k] : c[3 - k];
        if (!ia) {
            t[k].r = rep5((uint32_t)v >> 11); t[k].g = rep5((uint32_t)v >> 6);
            t[k].b = rep5((uint32_t)vb >> 1); t[k].a = (vb & 1u) ? 0xFF : 0;
        } else {
            t[k].r = t[k].g = v >> 8;
            t[k].b = vb >> 8; t[k].a = vb & 0xFF;
        }
    }
}
/* The 3-texel interpolation (angrylion), on one channel */
static int32_t tf_lerp(int32_t c0, int32_t c1, int32_t c2, int32_t c3, int32_t frac_s, int32_t frac_t, int upper, int center) {
    if (center)
        return c3 + (((c1 + c2) * 64 - c3 * 128 + (~c3 + c0) * 64 + 0xC0) >> 8);
    if (upper)
        return c3 + (((0x20 - frac_s) * (c2 - c3) + (0x20 - frac_t) * (c1 - c3) + 0x10) >> 5);
    return c0 + ((frac_s * (c1 - c0) + frac_t * (c2 - c0) + 0x10) >> 5);
}
/* Bilinear (sample_type, bit 45) or TLUT sampling (angrylion
   texture_pipeline_cycle, sample_type || en_tlut branch): the fraction,
   clamping (which drops the fraction), wrap/mirror with the neighbour
   step, the 3-texel interpolation on the triangle the fraction falls in
   (wiki: sample_type "2x2 bilinear", mid_texel "3-point (0) or average
   mode (1)"), average mode applying only at the exact centre (16, 16)
   (angrylion, NOT FROM THE WIKI); without bi_lerp_0 the YUV conversion of
   the nearer of t0 / t3 instead. */
/* the texture filter with the first cycle's texel as weights (convert_one,
   angrylion texture_pipeline_cycle): base prev.b, weights prev.r, prev.g
   (each 9-bit signed), 1/256 */
static int32_t tf_conv(int32_t t0, int32_t t1, int32_t t2, int32_t t3, const RdpColor *prev, int upper, int center) {
    int32_t pr = sext((uint32_t)prev->r, 9), pg = sext((uint32_t)prev->g, 9), pb = sext((uint32_t)prev->b, 9);
    if (center) return pb + ((pr * (t2 - t3) + pg * (t1 - t3) + (~t3 + t0) * 64 + 0xC0) >> 8);
    if (upper) return pb + ((pr * (t2 - t3) + pg * (t1 - t3) + 0x80) >> 8);
    return pb + ((pr * (t1 - t0) + pg * (t2 - t0) + 0x80) >> 8);
}
static void tex_sample_filtered(Rdp *rdp, RdpColor *out, int32_t ss, int32_t st, int maxs, int maxt, const RdpTile *tile, int bilerp,
                                const RdpColor *prev) {
    int sample = (int)((rdp->other_modes >> 45) & 1u), tlut = (int)((rdp->other_modes >> 47) & 1u);
    int32_t sfrac = ss & 0x1F, tfrac = st & 0x1F;
    uint32_t cds = ((tile->sh >> 2) - (tile->sl >> 2)) & 0x3FFu, cdt = ((tile->th >> 2) - (tile->tl >> 2)) & 0x3FFu;
    /* clamping also drops the fraction (angrylion tcclamp_cycle) */
    if ((tile->cs || !tile->mask_s) && (maxs || (ss & 0x10000))) sfrac = 0;
    if ((tile->ct || !tile->mask_t) && (maxt || (st & 0x10000))) tfrac = 0;
    ss = tc_clamp_mask(ss, maxs, tile->cs || !tile->mask_s, cds, 0, 0);
    st = tc_clamp_mask(st, maxt, tile->ct || !tile->mask_t, cdt, 0, 0);
    int32_t sdiff = tc_mask_coupled(&ss, tile->mask_s, tile->ms, 0);
    int32_t tdiff = tc_mask_coupled(&st, tile->mask_t, tile->mt, 1);
    int upper = ((sfrac + tfrac) & 0x20) != 0, upperrg = upper;
    int32_t sfracrg = sfrac;
    if (tile_is_yuv(tile)) {
        sfracrg = (sfrac >> 1) | ((ss & 1) << 4);
        upperrg = ((sfracrg + tfrac) & 0x20) != 0;
    }
    RdpColor t[4];
    if (prev && !bilerp) t[0] = t[3] = (RdpColor){ sext((uint32_t)prev->r, 9), sext((uint32_t)prev->g, 9), sext((uint32_t)prev->b, 9), prev->a };
    else if (!sample) fetch_tlut_quad(rdp, t, ss, sdiff, st, tdiff, tile, 1, upper, upperrg);
    else if (tlut) fetch_tlut_quad(rdp, t, ss, sdiff, st, tdiff, tile, 0, upper, upperrg);
    else fetch_quad(rdp, t, ss, sdiff, st, tdiff, tile, upper != upperrg);
    if (bilerp && prev) {
        /* convert_one, second cycle: the 3-point filter weighted by the
           first cycle's texel (r, g as weights, b as the base; angrylion
           texture_pipeline_cycle, NOT FROM THE WIKI) */
        int mid = (int)((rdp->other_modes >> 44) & 1u);
        int center = mid && sfrac == 0x10 && tfrac == 0x10, centerrg = mid && sfracrg == 0x10 && tfrac == 0x10;
        out->r = tf_conv(t[0].r, t[1].r, t[2].r, t[3].r, prev, upperrg, centerrg);
        out->g = tf_conv(t[0].g, t[1].g, t[2].g, t[3].g, prev, upperrg, centerrg);
        out->b = tf_conv(t[0].b, t[1].b, t[2].b, t[3].b, prev, upper, center);
        out->a = tf_conv(t[0].a, t[1].a, t[2].a, t[3].a, prev, upper, center);
    } else if (bilerp) {
        int mid = (int)((rdp->other_modes >> 44) & 1u);
        int center = mid && sfrac == 0x10 && tfrac == 0x10, centerrg = mid && sfracrg == 0x10 && tfrac == 0x10;
        out->r = tf_lerp(t[0].r, t[1].r, t[2].r, t[3].r, sfracrg, tfrac, upperrg, centerrg);
        out->g = tf_lerp(t[0].g, t[1].g, t[2].g, t[3].g, sfracrg, tfrac, upperrg, centerrg);
        out->b = tf_lerp(t[0].b, t[1].b, t[2].b, t[3].b, sfrac, tfrac, upper, center);
        out->a = tf_lerp(t[0].a, t[1].a, t[2].a, t[3].a, sfrac, tfrac, upper, center);
    } else { /* YUV conversion of the nearest of t0 / t3 */
        const RdpColor *yb = upper ? &t[3] : &t[0], *uv = upperrg ? &t[3] : &t[0];
        int32_t k0 = rdp->k0 * 2 + 1, k1 = rdp->k1 * 2 + 1, k2 = rdp->k2 * 2 + 1, k3 = rdp->k3 * 2 + 1;
        out->r = yb->b + ((k0 * uv->g + 0x80) >> 8);
        out->g = yb->b + ((k1 * uv->r + k2 * uv->g + 0x80) >> 8);
        out->b = yb->b + ((k3 * uv->r + 0x80) >> 8);
        out->a = yb->b;
    }
    out->r &= 0x1FF; out->g &= 0x1FF; out->b &= 0x1FF; out->a &= 0x1FF;
}
/* One texture sample: s, t the interpolated s10.5 coordinates (16 bits
   used, no perspective) */
static void tex_sample(Rdp *rdp, RdpColor *out, int32_t s, int32_t t, unsigned tn, int bilerp, const RdpColor *prev) {
    const RdpTile *tile = &rdp->tile[tn & 7u];
    /* tcdiv without perspective, then angrylion tclod_tcclamp: keeps 16 bits */
    int32_t ss = (int32_t)(int16_t)(uint16_t)((uint32_t)s & 0xFFFFu), st = (int32_t)(int16_t)(uint16_t)((uint32_t)t & 0xFFFFu);
    ss = tc_shift(ss, tile->shift_s); st = tc_shift(st, tile->shift_t);
    int maxs = (ss >> 3) >= (int32_t)tile->sh, maxt = (st >> 3) >= (int32_t)tile->th;
    ss -= (int32_t)(tile->sl << 3); st -= (int32_t)(tile->tl << 3);
    if ((rdp->other_modes >> 47) & 1u || (rdp->other_modes >> 45) & 1u) { tex_sample_filtered(rdp, out, ss, st, maxs, maxt, tile, bilerp, prev); return; }
    uint32_t cds = ((tile->sh >> 2) - (tile->sl >> 2)) & 0x3FFu, cdt = ((tile->th >> 2) - (tile->tl >> 2)) & 0x3FFu;
    ss = tc_clamp_mask(ss, maxs, tile->cs || !tile->mask_s, cds, tile->mask_s, tile->ms);
    st = tc_clamp_mask(st, maxt, tile->ct || !tile->mask_t, cdt, tile->mask_t, tile->mt);
    RdpColor t0;
    if (bilerp && prev) { /* convert_one with bilerp, point sampled: the first cycle's b (angrylion) */
        out->r = out->g = out->b = out->a = prev->b;
        return;
    }
    if (prev) t0 = (RdpColor){ sext((uint32_t)prev->r, 9), sext((uint32_t)prev->g, 9), sext((uint32_t)prev->b, 9), prev->a };
    else fetch_texel(rdp, &t0, ss, st, tile);
    if (bilerp) { /* no conversion: the texel */
        out->r = t0.r & 0x1FF; out->g = t0.g & 0x1FF; out->b = t0.b; out->a = t0.a;
    } else {      /* YUV conversion (K values scaled 2K + 1, / 256) */
        int32_t k0 = rdp->k0 * 2 + 1, k1 = rdp->k1 * 2 + 1, k2 = rdp->k2 * 2 + 1, k3 = rdp->k3 * 2 + 1;
        out->r = (t0.b + ((k0 * t0.g + 0x80) >> 8)) & 0x1FF;
        out->g = (t0.b + ((k1 * t0.r + k2 * t0.g + 0x80) >> 8)) & 0x1FF;
        out->b = (t0.b + ((k3 * t0.r + 0x80) >> 8)) & 0x1FF;
        out->a = t0.b & 0x1FF;
    }
}

/* Other-mode flags the pixel pipeline uses (wiki "Set Other Modes") */
typedef struct Px {
    unsigned m1a[2], m1b[2], m2a[2], m2b[2]; /* blender P, A, M, B per cycle */
    int key_en, force_blend, alpha_cvg_sel, cvg_x_alpha, color_on_cvg, aa_en;
    int dither_alpha_en, alpha_compare_en;
    unsigned rgb_dither, alpha_dither;
    int32_t blshifta, blshiftb; /* memory-alpha weight shifts (Z disabled) */
} Px;
static Px px_modes(const Rdp *rdp, const Derivs *dv) {
    uint64_t om = rdp->other_modes;
    Px p;
    p.m1a[0] = (unsigned)(om >> 30) & 3u; p.m1a[1] = (unsigned)(om >> 28) & 3u;
    p.m1b[0] = (unsigned)(om >> 26) & 3u; p.m1b[1] = (unsigned)(om >> 24) & 3u;
    p.m2a[0] = (unsigned)(om >> 22) & 3u; p.m2a[1] = (unsigned)(om >> 20) & 3u;
    p.m2b[0] = (unsigned)(om >> 18) & 3u; p.m2b[1] = (unsigned)(om >> 16) & 3u;
    p.key_en = (int)((om >> 40) & 1u); p.force_blend = (int)((om >> 14) & 1u);
    p.alpha_cvg_sel = (int)((om >> 13) & 1u); p.cvg_x_alpha = (int)((om >> 12) & 1u);
    p.color_on_cvg = (int)((om >> 7) & 1u); p.aa_en = (int)((om >> 3) & 1u);
    p.dither_alpha_en = (int)((om >> 1) & 1u); p.alpha_compare_en = (int)(om & 1u);
    p.rgb_dither = (unsigned)(om >> 38) & 3u; p.alpha_dither = (unsigned)(om >> 36) & 3u;
    int32_t dzpixenc = dz_compress(((om >> 2) & 1u) ? (int32_t)rdp->prim_dz : dv->dzpix);
    p.blshifta = 0;
    p.blshiftb = dzpixenc < 0xB ? 4 : 0xF - dzpixenc;
    return p;
}

/* Shade for one pixel, corrected towards the first covered sample on
   partly covered pixels (angrylion rgba_correct) */
static void shade_pixel(Rdp *rdp, const Derivs *dv, const int32_t rgba[4], uint32_t cvg, int32_t offx, int32_t offy) {
    const int32_t cd[4] = { dv->cdr, dv->cdg, dv->cdb, dv->cda }, dy[4] = { dv->drdy, dv->dgdy, dv->dbdy, dv->dady };
    int32_t v[4];
    for (int c = 0; c < 4; c++) {
        int32_t sv = rgba[c] >> 14;
        v[c] = clamp9(cvg == 8 ? sv >> 2 : (sv * 4 + offx * cd[c] + offy * dy[c]) >> 4);
    }
    rdp->shade.r = v[0]; rdp->shade.g = v[1]; rdp->shade.b = v[2]; rdp->shade.a = v[3];
}

/* One combiner cycle's equations: color results (17 bits) in col, alpha
   into combined.a. Inputs read the state before this cycle (COMBINED is the
   previous result). */
static void cc_eval(Rdp *rdp, const CcPtrs *q, int32_t col[3]) {
    for (int c = 0; c < 3; c++)
        col[c] = cc_eq(*q->rgb[0][c], *q->rgb[1][c], *q->rgb[2][c], *q->rgb[3][c]);
    int32_t ca = *q->a[2] & 0x1FF;
    if (ca & 0x100) ca -= 0x200;
    rdp->combined.a = (((ext9(*q->a[0]) - ext9(*q->a[1])) * ca + ext9(*q->a[3]) * 256 + 0x80) >> 8) & 0x1FF;
}

/* The final combiner cycle (1-cycle mode, or 2-cycle's second): pixel
   color with clamping, chroma key, coverage as alpha, alpha dither
   (angrylion combiner_1cycle / combiner_2cycle_cycle1) */
static void cc_final(Rdp *rdp, const CcPtrs *q, const Px *p, int32_t adith, uint32_t *cvg) {
    int32_t bypass[3], col[3], keyalpha = 0, temp = 0;
    for (int c = 0; c < 3; c++) bypass[c] = *q->rgb[0][c];
    cc_eval(rdp, q, col);
    rdp->pixel.a = clamp9(rdp->combined.a);
    if (rdp->pixel.a == 0xFF) rdp->pixel.a = 0x100;
    if (p->key_en) keyalpha = chroma_key_alpha(rdp, col);
    rdp->combined.r = col[0] >> 8; rdp->combined.g = col[1] >> 8; rdp->combined.b = col[2] >> 8;
    if (!p->key_en) {
        rdp->pixel.r = clamp9(rdp->combined.r); rdp->pixel.g = clamp9(rdp->combined.g); rdp->pixel.b = clamp9(rdp->combined.b);
    } else { /* keying passes input A through (angrylion) */
        rdp->pixel.r = clamp9(bypass[0]); rdp->pixel.g = clamp9(bypass[1]); rdp->pixel.b = clamp9(bypass[2]);
    }
    if (p->cvg_x_alpha) {
        temp = (rdp->pixel.a * (int32_t)*cvg + 4) >> 3;
        *cvg = (uint32_t)(temp >> 5) & 0xFu;
    }
    if (!p->alpha_cvg_sel) {
        if (!p->key_en) {
            rdp->pixel.a += adith;
            if (rdp->pixel.a & 0x100) rdp->pixel.a = 0xFF;
        } else
            rdp->pixel.a = keyalpha;
    } else {
        rdp->pixel.a = p->cvg_x_alpha ? temp : (int32_t)(*cvg << 5);
        if (rdp->pixel.a > 0xFF) rdp->pixel.a = 0xFF;
    }
    rdp->blender_shade_alpha = rdp->shade.a + adith;
    if (rdp->blender_shade_alpha & 0x100) rdp->blender_shade_alpha = 0xFF;
}

/* 2-cycle's first combiner cycle: no clamping (wiki: "no clamping occurring
   between combiner cycles"); the alpha compare value is formed here
   (angrylion combiner_2cycle_cycle0) */
static void cc_cycle0(Rdp *rdp, const CcPtrs *q, const Px *p, int32_t adith, uint32_t cvg, int32_t *acalpha) {
    int32_t col[3];
    cc_eval(rdp, q, col);
    if (p->alpha_compare_en) {
        int32_t pre = clamp9(rdp->combined.a);
        if (pre == 0xFF) pre = 0x100;
        if (!p->alpha_cvg_sel) {
            pre += adith;
            if (pre & 0x100) pre = 0xFF;
        } else {
            pre = p->cvg_x_alpha ? (pre * (int32_t)cvg + 4) >> 3 : (int32_t)(cvg << 5);
            if (pre > 0xFF) pre = 0xFF;
        }
        *acalpha = pre;
    }
    rdp->combined.r = col[0] >> 8; rdp->combined.g = col[1] >> 8; rdp->combined.b = col[2] >> 8;
    rdp->blender_shade_alpha = rdp->shade.a + adith;
    if (rdp->blender_shade_alpha & 0x100) rdp->blender_shade_alpha = 0xFF;
}

/* Blender inputs (wiki tables); code 0 of P/M is the combiner's pixel in
   the first cycle and the first cycle's result in the second */
static const RdpColor *bl_pm(const Rdp *rdp, unsigned code, const RdpColor *first) {
    switch (code & 3u) {
    case 0: return first;
    case 1: return &rdp->memory;
    case 2: return &rdp->blend;
    default: return &rdp->fog;
    }
}
static int32_t bl_a(const Rdp *rdp, unsigned code) {
    return code == 0 ? rdp->pixel.a : code == 1 ? rdp->fog.a : code == 2 ? rdp->blender_shade_alpha : 0;
}
static int32_t bl_b(const Rdp *rdp, unsigned code, int32_t a) {
    return code == 0 ? (~a & 0xFF) : code == 1 ? rdp->memory.a : code == 2 ? 0xFF : 0;
}
/* P*A + M*(B+1) with 5-bit weights, either >> 5 or through the divider */
static void bl_eq(const RdpColor *P, const RdpColor *M, int32_t A, int32_t B, int mem_b, int32_t sha, int32_t shb,
                  int divide, int32_t out[3]) {
    int32_t b1 = A >> 3, b2 = B >> 3;
    if (mem_b) { b1 = (b1 >> sha) & 0x3C; b2 = (b2 >> shb) | 3; }
    int32_t mulb = b2 + 1;
    const int32_t pc[3] = { P->r, P->g, P->b }, mc[3] = { M->r, M->g, M->b };
    for (int c = 0; c < 3; c++) {
        int32_t v = pc[c] * b1 + mc[c] * mulb;
        if (divide) {
            int32_t sum = ((b1 & ~3) + (b2 & ~3) + 4) << 9;
            out[c] = bldiv[(sum | ((v >> 2) & 0x7FF)) & 0x7FFF];
        } else
            out[c] = (v >> 5) & 0xFF;
    }
}
/* The final blender cycle: blend, pass P, or (color_on_cvg without
   overflow) M; then RGB dither (angrylion blender_1cycle tail /
   blender_2cycle_cycle1) */
static void bl_final(Rdp *rdp, const Px *p, int cyc, const RdpColor *first, int blend_en, int overflow,
                     int32_t cdith, int32_t out[3]) {
    const RdpColor *P = bl_pm(rdp, p->m1a[cyc], first), *M = bl_pm(rdp, p->m2a[cyc], first);
    int partial_reject = p->m2b[cyc] == 0 && p->m1b[cyc] == 0;
    if (!p->color_on_cvg || overflow) {
        if (!blend_en || (partial_reject && rdp->pixel.a >= 0xFF)) {
            out[0] = P->r; out[1] = P->g; out[2] = P->b;
        } else {
            int32_t A = bl_a(rdp, p->m1b[cyc]);
            bl_eq(P, M, A, bl_b(rdp, p->m2b[cyc], A), p->m2b[cyc] == 1, p->blshifta, p->blshiftb, !p->force_blend, out);
        }
    } else { /* color_on_cvg without overflow: M verbatim (wiki "2B input") */
        out[0] = M->r; out[1] = M->g; out[2] = M->b;
    }
    if (p->rgb_dither != 3) {
        int32_t dr = cdith, dg = cdith, db = cdith;
        if (p->rgb_dither == 2) { dr = cdith & 7; dg = (cdith >> 3) & 7; db = (cdith >> 6) & 7; }
        out[0] = dither1(out[0], dr); out[1] = dither1(out[1], dg); out[2] = dither1(out[2], db);
    }
}
static int alpha_compare(Rdp *rdp, const Px *p, int32_t alpha) {
    if (!p->alpha_compare_en) return 1;
    int32_t th = p->dither_alpha_en ? (int32_t)(irand(&rdp->rseed) & 0xFFu) : rdp->blend.a;
    return alpha >= th;
}

/* a texture coordinate's upper half k pixels on */
static int32_t tc_at(int32_t base, int32_t inc, int32_t k) { return (int32_t)((uint32_t)base + (uint32_t)inc * (uint32_t)k) >> 16; }
/* The scanlines a renderer draws: y0..y1 in order on one thread, or
   chunks taken from a shared counter in increasing order (rdp_set_threads) */
typedef struct RowSrc {
    int32_t cur, end, y1, chunk;
    _Atomic int32_t *next;
    int32_t last_valid;     /* the last valid line drawn (INT32_MIN: none) */
    const uint32_t *seeds;  /* threads: the noise generator at each line's start (NULL: carried) */
    int32_t wskip, lastrow; /* threads: a pixel at x >= wskip on a line other than lastrow is
                               uncovered and its memory/Z reads are dead: skipped */
} RowSrc;
static RowSrc rows_all(const Rdp *rdp) {
    RowSrc r = { rdp->span_y0, rdp->span_y1, rdp->span_y1, 0, NULL, INT32_MIN, NULL, INT32_MAX, 0 };
    return r;
}
static int row_take(RowSrc *r, int32_t *i) {
    if (r->cur > r->end) {
        if (!r->next) return 0;
        int32_t st = atomic_fetch_add_explicit(r->next, r->chunk, memory_order_relaxed);
        if (st > r->y1) return 0;
        r->cur = st;
        r->end = st > r->y1 - r->chunk + 1 ? r->y1 : st + r->chunk - 1;
    }
    *i = r->cur++;
    return 1;
}

static void render_1cycle(Rdp *rdp, const Derivs *dv, int flip, RowSrc *rows) {
    if (!bldiv_ready) bldiv_init();
    CcFields f = cc_fields(rdp->combine, 1);
    const CcPtrs fq = cc_ptrs(rdp, f);
    int tex = cc_uses_tex(f);
    Px p = px_modes(rdp, dv);
    int noise_needed = f.a == 7 || p.alpha_dither == 2;
    int dither_needed = noise_needed || ((p.rgb_dither << 2) | p.alpha_dither) != 0xF;
    int32_t xinc = flip ? 1 : -1;
    int32_t inc[4] = { flip ? dv->dr : (int32_t)(0u - (uint32_t)dv->dr), flip ? dv->dg : (int32_t)(0u - (uint32_t)dv->dg),
                       flip ? dv->db : (int32_t)(0u - (uint32_t)dv->db), flip ? dv->da : (int32_t)(0u - (uint32_t)dv->da) };
    int32_t cdith = 7, adith = 0;
    int bilerp0 = (int)((rdp->other_modes >> 43) & 1u);
    int32_t dsinc = flip ? dv->ds : (int32_t)(0u - (uint32_t)dv->ds), dtinc = flip ? dv->dt : (int32_t)(0u - (uint32_t)dv->dt), dwinc = flip ? dv->dw : (int32_t)(0u - (uint32_t)dv->dw);
    int dolod = ((rdp->other_modes >> 48) & 1u) || cc_uses_lod(f);
    unsigned tile1 = rdp->prim_tile, newtile = rdp->prim_tile; /* per primitive (angrylion) */
    int32_t prelodfrac = 0;
    int zprim = (int)((rdp->other_modes >> 2) & 1u); /* z_source_sel: primitive depth, no slope */
    uint32_t dzpix = zprim ? rdp->prim_dz : (uint32_t)dv->dzpix;
    int32_t dzpixenc = dz_compress((int32_t)dzpix), dzinc = zprim ? 0 : flip ? dv->dz : (int32_t)(0u - (uint32_t)dv->dz);
    Zst zs;

    for (int32_t i; row_take(rows, &i);) {
        if (i < 0 || i >= RDP_SPANS || !rdp->spans[i].valid) continue;
        rows->last_valid = i;
        if (rows->seeds) rdp->rseed = rows->seeds[i];
        const RdpSpan *sp = &rdp->spans[i];
        int32_t rgba[4] = { sp->r, sp->g, sp->b, sp->a }, x = sp->rx;
        int32_t ts = sp->s, tt = sp->t, tw = sp->w, z = zprim ? (int32_t)rdp->prim_z : sp->z;
        int32_t length = flip ? sp->lx - sp->rx : sp->rx - sp->lx;
        int32_t scdiff = flip ? sp->rx - sp->unscrx : sp->unscrx - sp->rx;
        compute_cvg(rdp, i, flip);
        if (scdiff) {
            scdiff &= 0xFFF;
            for (int c = 0; c < 4; c++) rgba[c] = (int32_t)((uint32_t)rgba[c] + (uint32_t)inc[c] * (uint32_t)scdiff); /* wraps */
            z = (int32_t)((uint32_t)z + (uint32_t)dzinc * (uint32_t)scdiff);
            ts = (int32_t)((uint32_t)ts + (uint32_t)dsinc * (uint32_t)scdiff);
            tt = (int32_t)((uint32_t)tt + (uint32_t)dtinc * (uint32_t)scdiff);
            tw = (int32_t)((uint32_t)tw + (uint32_t)dwinc * (uint32_t)scdiff);
        }
        int longspan = length + scdiff > 7, midspan = length + scdiff == 7, onelessthanmid = length + scdiff == 6;
        const RdpSpan *nl = (i + 1 < RDP_SPANS && rdp->spans[i + 1].valid) ? &rdp->spans[i + 1] : NULL;
        /* shade steps every pixel, drawn or rejected */
        for (int32_t j = 0; j <= length; j++, x += xinc) {
            uint32_t cvg, cvbit, memcvg;
            int32_t offx, offy, out[3];
            cvmask_info(rdp->cvgbuf[x & 1023], &cvg, &cvbit, &offx, &offy);
            if (tex || dolod) {
                /* TEX0: this pixel's sample (the previous pixel's TEX1 after
                   the first); TEX1: the next pixel's (wiki RH#001), from the
                   next line's start at the end of a long span when that
                   line is drawn (angrylion get_texel1_1cycle). With LOD,
                   each sample's tile and LOD fraction come from two later
                   positions (angrylion tclod_1cycle_current / _next). */
                int endspan = j == length, preendspan = j == length - 1;
                int32_t ns, nt, nw;
                if (!endspan || !longspan || !nl) { ns = tc_at(ts, dsinc, 1); nt = tc_at(tt, dtinc, 1); nw = tc_at(tw, dwinc, 1); }
                else { ns = nl->s >> 16; nt = nl->t >> 16; nw = nl->w >> 16; }
                int32_t rns, rnt;
                tc_div_raw(rdp, ns, nt, nw, &rns, &rnt);
                if (j) { rdp->texel0 = rdp->texel1; rdp->lod_frac = prelodfrac; }
                else {
                    int32_t cs0, ct0;
                    tc_coord(rdp, ts >> 16, tt >> 16, tw >> 16, &cs0, &ct0);
                    if (dolod) {
                        int32_t fs, ft, fw, rfs, rft;
                        if (nl && endspan && longspan) { fs = tc_at(nl->s, dsinc, 1); ft = tc_at(nl->t, dtinc, 1); fw = tc_at(nl->w, dwinc, 1); }
                        else if (nl && ((preendspan && longspan) || (endspan && midspan))) { fs = tc_at(ts, dsinc, -1); ft = tc_at(tt, dtinc, -1); fw = tc_at(tw, dwinc, -1); }
                        else { fs = tc_at(ts, dsinc, 2); ft = tc_at(tt, dtinc, 2); fw = tc_at(tw, dwinc, 2); }
                        tc_div_raw(rdp, fs, ft, fw, &rfs, &rft);
                        lod_apply(rdp, rns, rnt, rfs, rft, rdp->prim_tile, &tile1, &rdp->lod_frac);
                    }
                    tex_sample(rdp, &rdp->texel0, cs0, ct0, tile1, bilerp0, NULL);
                }
                int nextspan = endspan;
                endspan = preendspan; preendspan = j == length - 2;
                ts = (int32_t)((uint32_t)ts + (uint32_t)dsinc); tt = (int32_t)((uint32_t)tt + (uint32_t)dtinc);
                tw = (int32_t)((uint32_t)tw + (uint32_t)dwinc);
                if (dolod) { /* the TEX1 pixel's LOD: positions relative to it (ts) or the next line */
                    const int32_t *bs = NULL; /* base: NULL = this line (ts), else the next line's start */
                    int kn = 1, kf = 2;
                    if (nl) {
                        if (!nextspan) {
                            if (!endspan || !longspan) { if ((preendspan && longspan) || (endspan && midspan)) kf = -1; }
                            else { bs = &nl->s; kn = 0; kf = 1; }
                        } else if (longspan) { bs = &nl->s; kn = 1; kf = 2; }
                        else if (midspan) { bs = &nl->s; kn = 0; kf = 1; }
                        else if (onelessthanmid) kf = -1;
                    }
                    int32_t b_s = bs ? nl->s : ts, b_t = bs ? nl->t : tt, b_w = bs ? nl->w : tw;
                    int32_t rxs, rxt, rfs, rft;
                    tc_div_raw(rdp, tc_at(b_s, dsinc, kn), tc_at(b_t, dtinc, kn), tc_at(b_w, dwinc, kn), &rxs, &rxt);
                    tc_div_raw(rdp, tc_at(b_s, dsinc, kf), tc_at(b_t, dtinc, kf), tc_at(b_w, dwinc, kf), &rfs, &rft);
                    lod_apply(rdp, rxs, rxt, rfs, rft, rdp->prim_tile, &newtile, &prelodfrac);
                }
                tex_sample(rdp, &rdp->texel1, tc_sat(rns), tc_sat(rnt), newtile, bilerp0, NULL);
            }
            shade_pixel(rdp, dv, rgba, cvg, offx, offy);
            for (int c = 0; c < 4; c++) rgba[c] = (int32_t)((uint32_t)rgba[c] + (uint32_t)inc[c]); /* wraps */
            uint32_t sz = z_correct(dv, z, cvg, offx, offy, zprim);
            z = (int32_t)((uint32_t)z + (uint32_t)dzinc);
            if (dither_needed) dither_values(rdp, x, i, noise_needed, &cdith, &adith);
            cc_final(rdp, &fq, &p, adith, &cvg);
            if (x >= rows->wskip && i != rows->lastrow) continue; /* threads: see par_suitable */
            uint32_t px = (uint32_t)(i * (int32_t)rdp->ci_width + x);
            fb_read(rdp, px, &rdp->memory, &memcvg);
            /* Z (angrylion z_compare; with Z off: blend on edge pixels when
               anti-aliasing, or always with force_blend), then the blender's
               alpha compare and coverage test */
            int overflow, blend_en;
            if (!z_compare(rdp, px, sz, dzpix, dzpixenc, p.force_blend, p.aa_en, &cvg, memcvg, &blend_en, &overflow, &zs)) continue;
            p.blshifta = zs.blshifta; p.blshiftb = zs.blshiftb;
            if (!alpha_compare(rdp, &p, rdp->pixel.a)) continue;
            if (!(p.aa_en ? cvg : cvbit)) continue;
            bl_final(rdp, &p, 0, &rdp->pixel, blend_en, overflow, cdith, out);
            fb_write(rdp, px, out[0], out[1], out[2], blend_en, cvg, memcvg);
            if ((rdp->other_modes >> 5) & 1u) z_store(rdp, px, sz, dzpixenc); /* z_update_en */
        }
    }
}

/*
 * 2-cycle mode (angrylion render_spans_2cycle_notex). The pipeline overlaps
 * pixels; the order below gives the wiki's 2-cycle hazards:
 *  - the first blender cycle reads the previous pixel's memory color and
 *    coverage (the memory read for this pixel lands after it);
 *  - the next pixel's first combiner cycle runs before this pixel's second
 *    blender cycle, so that cycle sees the next pixel's shade alpha, and
 *    alpha compare the next pixel's first-cycle alpha.
 */
static void render_2cycle(Rdp *rdp, const Derivs *dv, int flip, RowSrc *rows) {
    if (!bldiv_ready) bldiv_init();
    CcFields f0 = cc_fields(rdp->combine, 0), f1 = cc_fields(rdp->combine, 1);
    const CcPtrs f0q = cc_ptrs(rdp, f0), f1q = cc_ptrs(rdp, f1);
    Px p = px_modes(rdp, dv);
    int noise_needed = f0.a == 7 || f1.a == 7 || p.alpha_dither == 2;
    int dither_needed = noise_needed || ((p.rgb_dither << 2) | p.alpha_dither) != 0xF;
    int32_t xinc = flip ? 1 : -1;
    int32_t inc[4] = { flip ? dv->dr : (int32_t)(0u - (uint32_t)dv->dr), flip ? dv->dg : (int32_t)(0u - (uint32_t)dv->dg),
                       flip ? dv->db : (int32_t)(0u - (uint32_t)dv->db), flip ? dv->da : (int32_t)(0u - (uint32_t)dv->da) };
    int32_t cdith = 7, adith = 0, acalpha = 0;
    uint32_t cvg = 0, cvbit = 0, memcvg = 0;
    int32_t offx = 0, offy = 0;
    /* Textures (wiki: cycle 1 TEX0 the primitive's tile, TEX1 the next
       tile; cycle 2 TEX0 reads cycle 1's TEX1 and TEX1 the next pixel's
       TEX0, RH#002). Per pixel both samples are taken at the pixel's
       coordinate, the second through the second texture filter (bi_lerp_1,
       convert_one: the first sample as its input). At a span's end, when
       the next line is drawn and the span has 3+ pixels with the scissor
       offset, the next pixel's TEX1 (read only by the overlapped cycle 1 of
       the pixel past the end: alpha compare, shade alpha) comes from the
       next line's start, tile prim_tile (with LOD: from lod2_next),
       first-filter settings (angrylion render_spans_2cycle_complete, NOT
       FROM THE WIKI). The LOD fraction moves with the samples: cycle 2 of
       a pixel reads its own (3d-4b). */
    int tex = cc_uses_tex(f0) || cc_uses_tex(f1);
    int bl0 = (int)((rdp->other_modes >> 43) & 1u), bl1 = (int)((rdp->other_modes >> 42) & 1u);
    int conv = (int)((rdp->other_modes >> 41) & 1u);
    unsigned tile1 = rdp->prim_tile, tile2 = (rdp->prim_tile + 1u) & 7u, tile3 = rdp->prim_tile;
    int32_t dsinc = flip ? dv->ds : (int32_t)(0u - (uint32_t)dv->ds), dtinc = flip ? dv->dt : (int32_t)(0u - (uint32_t)dv->dt), dwinc = flip ? dv->dw : (int32_t)(0u - (uint32_t)dv->dw);
    RdpColor next0 = { 0, 0, 0, 0 }, next1 = { 0, 0, 0, 0 };
    int dolod = ((rdp->other_modes >> 48) & 1u) || cc_uses_lod(f0) || cc_uses_lod(f1);
    int32_t prelodfrac = 0;
    int zprim = (int)((rdp->other_modes >> 2) & 1u);
    uint32_t dzpix = zprim ? rdp->prim_dz : (uint32_t)dv->dzpix;
    int32_t dzpixenc = dz_compress((int32_t)dzpix), dzinc = zprim ? 0 : flip ? dv->dz : (int32_t)(0u - (uint32_t)dv->dz);
    Zst zs;

    for (int32_t i; row_take(rows, &i);) {
        if (i < 0 || i >= RDP_SPANS || !rdp->spans[i].valid) continue;
        rows->last_valid = i;
        if (rows->seeds) rdp->rseed = rows->seeds[i];
        const RdpSpan *sp = &rdp->spans[i];
        int32_t rgba[4] = { sp->r, sp->g, sp->b, sp->a }, x = sp->rx;
        int32_t ts = sp->s, tt = sp->t, tw = sp->w, z = zprim ? (int32_t)rdp->prim_z : sp->z;
        int32_t length = flip ? sp->lx - sp->rx : sp->rx - sp->lx;
        int32_t scdiff = flip ? sp->rx - sp->unscrx : sp->unscrx - sp->rx;
        compute_cvg(rdp, i, flip);
        if (scdiff) {
            scdiff &= 0xFFF;
            for (int c = 0; c < 4; c++) rgba[c] = (int32_t)((uint32_t)rgba[c] + (uint32_t)inc[c] * (uint32_t)scdiff); /* wraps */
            z = (int32_t)((uint32_t)z + (uint32_t)dzinc * (uint32_t)scdiff);
            ts = (int32_t)((uint32_t)ts + (uint32_t)dsinc * (uint32_t)scdiff);
            tt = (int32_t)((uint32_t)tt + (uint32_t)dtinc * (uint32_t)scdiff);
            tw = (int32_t)((uint32_t)tw + (uint32_t)dwinc * (uint32_t)scdiff);
        }
        int32_t lodlength = length + scdiff;
        const RdpSpan *nl = (i + 1 < RDP_SPANS && rdp->spans[i + 1].valid) ? &rdp->spans[i + 1] : NULL;
        for (int32_t j = 0; j <= length; j++) {
            if (j == 0) { /* the first pixel's first cycle */
                if (tex || dolod) {
                    int32_t rs, rt;
                    tc_div_raw(rdp, ts >> 16, tt >> 16, tw >> 16, &rs, &rt);
                    if (dolod) lod2_pixel(rdp, dv, ts, tt, tw, rs, rt, dsinc, dtinc, dwinc, rdp->prim_tile, &tile1, &tile2, &rdp->lod_frac);
                    int32_t cs = tc_sat(rs), ct = tc_sat(rt);
                    tex_sample(rdp, &rdp->texel0, cs, ct, tile1, bl0, NULL);
                    tex_sample(rdp, &rdp->texel1, cs, ct, tile2, bl1, conv ? &rdp->texel0 : NULL);
                }
                cvmask_info(rdp->cvgbuf[x & 1023], &cvg, &cvbit, &offx, &offy);
                shade_pixel(rdp, dv, rgba, cvg, offx, offy);
                if (dither_needed) dither_values(rdp, x, i, noise_needed, &cdith, &adith);
                cc_cycle0(rdp, &f0q, &p, adith, cvg, &acalpha);
            }
            ts = (int32_t)((uint32_t)ts + (uint32_t)dsinc); tt = (int32_t)((uint32_t)tt + (uint32_t)dtinc);
            tw = (int32_t)((uint32_t)tw + (uint32_t)dwinc);
            if (tex || dolod) { /* the next pixel's samples */
                int32_t rs, rt;
                tc_div_raw(rdp, ts >> 16, tt >> 16, tw >> 16, &rs, &rt);
                if (j < length || !nl || lodlength < 3) {
                    if (dolod) lod2_pixel(rdp, dv, ts, tt, tw, rs, rt, dsinc, dtinc, dwinc, rdp->prim_tile, &tile1, &tile2, &prelodfrac);
                    tex_sample(rdp, &next0, tc_sat(rs), tc_sat(rt), tile1, bl0, NULL);
                    tex_sample(rdp, &next1, tc_sat(rs), tc_sat(rt), tile2, bl1, conv ? &next0 : NULL);
                } else {
                    int32_t rs2, rt2;
                    tc_div_raw(rdp, nl->s >> 16, nl->t >> 16, nl->w >> 16, &rs2, &rt2);
                    if (dolod) lod2_next(rdp, dv, nl, rs2, rt2, dsinc, dtinc, dwinc, rdp->prim_tile, &tile1, &tile3, &prelodfrac);
                    tex_sample(rdp, &next0, tc_sat(rs), tc_sat(rt), tile1, bl0, NULL);
                    tex_sample(rdp, &next1, tc_sat(rs2), tc_sat(rt2), tile3, bl0, NULL);
                }
                /* second cycle: TEX0 is this pixel's TEX1, TEX1 the next pixel's TEX0 */
                rdp->texel0 = rdp->texel1; rdp->texel1 = next0;
            }
            uint32_t sz = z_correct(dv, z, cvg, offx, offy, zprim);
            cc_final(rdp, &f1q, &p, adith, &cvg);
            uint32_t px = (uint32_t)(i * (int32_t)rdp->ci_width + x);
            RdpColor pre = rdp->memory;
            int overflow = 0, blend_en = 0, wen = 0;
            if (x < rows->wskip || i == rows->lastrow) { /* threads: see par_suitable */
                fb_read(rdp, px, &pre, &memcvg);
                wen = z_compare(rdp, px, sz, dzpix, dzpixenc, p.force_blend, p.aa_en, &cvg, memcvg, &blend_en, &overflow, &zs);
                p.blshifta = zs.blshifta; p.blshiftb = zs.blshiftb;
            }
            /* first blender cycle: memory is still the previous pixel's, and
               so is the memory dz behind its shifts; never divides
               (angrylion blender_equation_cycle0_2) */
            if (wen) wen = (p.aa_en ? cvg : cvbit) != 0;
            if (wen) {
                int32_t A = bl_a(rdp, p.m1b[0]), o[3];
                bl_eq(bl_pm(rdp, p.m1a[0], &rdp->pixel), bl_pm(rdp, p.m2a[0], &rdp->pixel), A, bl_b(rdp, p.m2b[0], A),
                      p.m2b[0] == 1, zs.pastblshifta, zs.pastblshiftb, 0, o);
                rdp->blended.r = o[0]; rdp->blended.g = o[1]; rdp->blended.b = o[2];
            }
            rdp->memory = pre;
            /* the next pixel's first cycle */
            x += xinc;
            for (int c = 0; c < 4; c++) rgba[c] = (int32_t)((uint32_t)rgba[c] + (uint32_t)inc[c]); /* wraps */
            uint32_t ncvg;
            cvmask_info(j < length ? rdp->cvgbuf[x & 1023] : 0, &ncvg, &cvbit, &offx, &offy);
            shade_pixel(rdp, dv, rgba, ncvg, offx, offy);
            if (tex || dolod) { rdp->texel0 = next0; rdp->texel1 = next1; rdp->lod_frac = prelodfrac; }
            cc_cycle0(rdp, &f0q, &p, adith, ncvg, &acalpha);
            if (wen) wen = alpha_compare(rdp, &p, acalpha);
            if (wen) {
                int32_t out[3];
                bl_final(rdp, &p, 1, &rdp->blended, blend_en, overflow, cdith, out);
                fb_write(rdp, px, out[0], out[1], out[2], blend_en, cvg, memcvg);
                if ((rdp->other_modes >> 5) & 1u) z_store(rdp, px, sz, dzpixenc); /* z_update_en */
            }
            if (dither_needed) dither_values(rdp, x, i, noise_needed, &cdith, &adith);
            cvg = ncvg;
            z = (int32_t)((uint32_t)z + (uint32_t)dzinc);
        }
    }
}

/* FILL-mode spans: each valid line, x from the major edge's end to the
   minor edge's, inclusive (angrylion render_spans_fill). */
static void render_fill(Rdp *rdp, int flip) {
    for (int32_t i = rdp->span_y0; i <= rdp->span_y1; i++) {
        if (i < 0 || i >= RDP_SPANS || !rdp->span[i].valid)
            continue;
        const RdpSpan *sp = &rdp->span[i];
        int32_t lo = flip ? sp->rx : sp->lx, hi = flip ? sp->lx : sp->rx;
        for (int32_t x = lo; x <= hi; x++)
            fill_pixel(rdp, (uint32_t)x, (uint32_t)i);
    }
}



/* ---- COPY mode (step 3e-2) -------------------------------------------------
 * Wiki: COPY writes several pixels per cycle, "64-bits worth of texels at a
 * time" (dsdx 4.0 for 16-bit images); rectangles are inclusive on the right
 * and bottom; 4/8-bit textures only to 8-bit images, 16-bit (and CI through
 * the 16-bit TLUT) only to 16-bit images; unavailable with a 32-bit image
 * (counted in not_drawn); "Alpha compare in COPY mode targeting 16-bit
 * framebuffers ... only considers the least-significant bit". The rest
 * follows angrylion (render_spans_copy, fetch_qword_copy, read_tmem_copy,
 * replicate_for_copy, tclod_copy), NOT FROM THE WIKI: per step one 64-bit
 * fetch of four texels s..s+3 (bank-sorted TMEM reads, no clamping, mask
 * and mirror per texel), whose bytes are written from the span's start in
 * the drawing direction, at most to the span's end; 4- and 8-bit texels are
 * replicated to bytes in the upper word; hidden bits are left alone (as
 * 3e-1). */
static uint32_t tmem16(const Rdp *rdp, uint32_t idx) {
    idx &= 0x7FFu;
    return (uint32_t)rdp->tmem[2 * idx] << 8 | rdp->tmem[2 * idx + 1];
}
static uint32_t copy_sort_idx(const uint32_t idx[4], uint32_t bank) {
    for (int k = 0; k < 4; k++)
        if ((idx[k] & 3u) == bank) return idx[k] & 0x3FFu;
    return 0;
}
static uint32_t copy_color_index(const RdpTile *tile, uint32_t readshort, uint32_t nyb) {
    uint32_t lo, hi;
    if (tile->size == 0) { lo = (nyb ^ 3u) << 2; hi = tile->palette; }
    else { lo = ((nyb & 2u) ^ 2u) << 2; hi = lo ? (readshort >> 12) & 0xFu : (readshort >> 4) & 0xFu; }
    return hi << 4 | ((readshort >> lo) & 0xFu);
}
static uint32_t copy_replicate(const RdpTile *tile, uint32_t in, uint32_t nyb, unsigned fmt, unsigned size) {
    if (size == 0) {
        uint32_t n = (in >> ((nyb ^ 3u) << 2)) & 0xFu;
        if (fmt == 2) return tile->palette << 4 | n;                          /* CI */
        if (fmt == 3) { n = n << 4 | n; return (n & 0xE0u) | ((n & 0xE0u) >> 3) | ((n & 0xC0u) >> 6); } /* IA */
        return n << 4 | n;
    }
    if (size == 1) {
        uint32_t hs = ((nyb ^ 3u) | 1u) << 2;
        if (fmt == 3) { uint32_t n = (in >> hs) & 0xFu; return n << 4 | n; }
        return ((in >> hs) & 0xFu) << 4 | ((in >> (hs & ~4u)) & 0xFu);
    }
    return (in >> 8) & 0xFFu;
}
static int32_t copy_mask(int32_t c, unsigned mask, unsigned mirror) {
    if (!mask) return c;
    if (mirror) c ^= -((c >> (mask <= 10 ? mask : 10)) & 1);
    return c & (int32_t)(mask >= 10 ? 0x3FFu : ((1u << mask) - 1u));
}
static uint64_t copy_fetch(const Rdp *rdp, int32_t sss, int32_t sst, unsigned tn) {
    const RdpTile *tile = &rdp->tile[tn & 7u];
    uint64_t om = rdp->other_modes;
    int tlut = (int)((om >> 47) & 1u);
    unsigned tsize = tlut ? 2u : tile->size, tfmt = tlut ? (((om >> 46) & 1u) ? 3u : 0u) : tile->format;
    int32_t ss = (tc_shift(sss, tile->shift_s) - (int32_t)(tile->sl << 3)) >> 5;
    int32_t st = (tc_shift(sst, tile->shift_t) - (int32_t)(tile->tl << 3)) >> 5;
    int32_t sk[4];
    for (int k = 0; k < 4; k++) sk[k] = copy_mask(ss + k, tile->mask_s, tile->ms);
    st = copy_mask(st, tile->mask_t, tile->mt);
    /* read_tmem_copy: indices in nibbles */
    uint32_t tbase = (((uint32_t)tile->line * (uint32_t)st) & 0x1FFu) + tile->tmem;
    uint32_t sh[4];
    for (int k = 0; k < 4; k++) {
        uint32_t v = (uint32_t)sk[k];
        sh[k] = (tile->size == 1 || tile->format == 1 ? v << 1 : tile->size >= 2 ? v << 2 : v) & 0x1FFFu;
    }
    tbase <<= 4;
    uint32_t ia = (tbase + sh[0]) & 0x1FFFu, ibhi = (tbase + sh[1]) & 0x1FFFu, ic = (tbase + sh[2]) & 0x1FFFu, idhi = (tbase + sh[3]) & 0x1FFFu;
    uint32_t iblo = ibhi, idlo = idhi;
    if (tile->format == 1) { /* YUV */
        iblo = (ia + ((sh[1] - sh[0]) << 1)) & 0x1FFFu;
        idlo = (iblo + sh[3] - sh[0]) & 0x1FFFu;
    }
    uint32_t ix[6] = { ia, iblo, ibhi, ic, idlo, idhi };
    if (st & 1) for (int k = 0; k < 6; k++) ix[k] ^= 8u;
    int hib[6]; uint32_t lob[6];
    for (int k = 0; k < 6; k++) { hib[k] = (ix[k] & 0x1000u) != 0; lob[k] = ix[k] & 0xFu; ix[k] >>= 2; }
    uint32_t q0[4] = { ix[0], ix[1], ix[3], ix[4] }, sw[4], srt[8];
    for (uint32_t b = 0; b < 4; b++) sw[b] = tmem16(rdp, copy_sort_idx(q0, b));
    srt[0] = sw[lob[0] >> 2]; srt[1] = sw[lob[1] >> 2]; srt[2] = sw[lob[3] >> 2]; srt[3] = sw[lob[4] >> 2];
    uint32_t hidx[4];
    if (tlut) {
        const uint32_t nyb[4] = { lob[0] & 3u, lob[1] & 3u, lob[3] & 3u, lob[4] & 3u };
        for (uint32_t k = 0; k < 4; k++) hidx[k] = copy_color_index(tile, srt[k], nyb[k]) << 2 | k;
    } else {
        uint32_t q1[4] = { ix[0], ix[2], ix[3], ix[5] };
        for (uint32_t b = 0; b < 4; b++) hidx[b] = copy_sort_idx(q1, b);
    }
    for (uint32_t b = 0; b < 4; b++) sw[b] = tmem16(rdp, hidx[b] | 0x400u);
    if (tlut) for (int k = 0; k < 4; k++) srt[4 + k] = sw[k];
    else { srt[4] = sw[lob[0] >> 2]; srt[5] = sw[lob[2] >> 2]; srt[6] = sw[lob[3] >> 2]; srt[7] = sw[lob[5] >> 2]; }
    /* fetch_qword_copy */
    int large = tfmt == 1 || (tfmt == 0 && tsize == 3);
    uint32_t a, b, c, d;
    if (tlut) { a = srt[4]; b = srt[5]; c = srt[6]; d = srt[7]; }
    else if (large) { a = srt[0]; b = srt[1]; c = srt[2]; d = srt[3]; }
    else { a = hib[0] ? srt[4] : srt[0]; b = hib[1] ? srt[5] : srt[1]; c = hib[3] ? srt[6] : srt[2]; d = hib[4] ? srt[7] : srt[3]; }
    uint32_t lo = c << 16 | d, hi;
    if (tsize == 2) hi = a << 16 | b;
    else hi = copy_replicate(tile, a, lob[0] & 3u, tfmt, tsize) << 24 | copy_replicate(tile, b, lob[1] & 3u, tfmt, tsize) << 16 |
              copy_replicate(tile, c, lob[3] & 3u, tfmt, tsize) << 8 | copy_replicate(tile, d, lob[4] & 3u, tfmt, tsize);
    return (uint64_t)hi << 32 | lo;
}
/* tclod_copy: the tile with tex_lod_en, from the next two positions (no
   minimum level, no LOD fraction) */
static unsigned copy_tile(const Rdp *rdp, int32_t s, int32_t t, int32_t w, int32_t dsinc, int32_t dtinc, int32_t dwinc) {
    uint64_t om = rdp->other_modes;
    unsigned prim = rdp->prim_tile;
    if (!((om >> 48) & 1u)) return prim;
    int32_t ns, nt, fs, ft;
    tc_div_raw(rdp, (int32_t)((uint32_t)s + (uint32_t)dsinc) >> 16, (int32_t)((uint32_t)t + (uint32_t)dtinc) >> 16,
               (int32_t)((uint32_t)w + (uint32_t)dwinc) >> 16, &ns, &nt);
    tc_div_raw(rdp, (int32_t)((uint32_t)s + (uint32_t)dsinc * 2u) >> 16, (int32_t)((uint32_t)t + (uint32_t)dtinc * 2u) >> 16,
               (int32_t)((uint32_t)w + (uint32_t)dwinc * 2u) >> 16, &fs, &ft);
    int lodclamp = ((ns | nt | fs | ft) & 0x60000) != 0;
    int32_t lod = lodclamp ? 0 : lod_4x17(ns, fs, nt, ft, 0);
    unsigned l = 0; int magnify = 0;
    if ((lod & 0x4000) || lodclamp) l = rdp->max_level;
    else if (lod < 32) magnify = 1;
    else {
        l = log2_8(((uint32_t)lod >> 5) & 0xFFu);
        int distant = rdp->max_level ? ((lod & 0x6000) || l >= rdp->max_level) : 1;
        if (distant) l = rdp->max_level;
    }
    return (prim + l + (((om >> 50) & 1u) && !magnify ? 1u : 0u)) & 7u;
}
static void render_copy(Rdp *rdp, const Derivs *dv, int flip) {
    unsigned size = rdp->ci_size;
    uint64_t om = rdp->other_modes;
    int32_t dsinc = flip ? dv->ds : (int32_t)(0u - (uint32_t)dv->ds), dtinc = flip ? dv->dt : (int32_t)(0u - (uint32_t)dv->dt), dwinc = flip ? dv->dw : (int32_t)(0u - (uint32_t)dv->dw);
    int32_t xinc = flip ? 1 : -1;
    uint32_t adv = size == 0 ? 8u : 16u >> size, bpp = size == 2 ? 2u : 1u;
    for (int32_t i = rdp->span_y0; i <= rdp->span_y1; i++) {
        if (i < 0 || i >= RDP_SPANS || !rdp->span[i].valid) continue;
        const RdpSpan *sp = &rdp->span[i];
        int32_t s = sp->s, t = sp->t, w = sp->w;
        uint32_t row = (uint32_t)i * rdp->ci_width;
        uint32_t fbptr = rdp->ci_addr + (row + (uint32_t)sp->rx) * bpp, fbend = rdp->ci_addr + (row + (uint32_t)sp->lx) * bpp;
        int32_t length = flip ? sp->lx - sp->rx : sp->rx - sp->lx;
        for (int32_t j = 0; j <= length; j += (int32_t)adv) {
            int32_t rs, rt;
            tc_div_raw(rdp, s >> 16, t >> 16, w >> 16, &rs, &rt);
            unsigned tn = copy_tile(rdp, s, t, w, dsinc, dtinc, dwinc);
            uint64_t q = size >= 1 ? copy_fetch(rdp, tc_sat(rs), tc_sat(rt), tn) : 0;
            unsigned amask = 0xFF;
            if ((om >> 0) & 1u) { /* alpha_compare_en */
                amask = 0;
                if (size == 2) {
                    for (int k = 0; k < 4; k++) if ((q >> (16 * k)) & 1u) amask |= 3u << (2 * k);
                } else if (size == 1) {
                    int dith = (int)((om >> 1) & 1u);
                    uint32_t th = dith ? (irand(&rdp->rseed) & 0xFFu) : (uint32_t)rdp->blend.a;
                    for (int k = 0; k < 4; k++) {
                        /* dithered: the threshold rotated right 2 bits per byte below the top (angrylion) */
                        uint32_t r = 2u * (3u - (uint32_t)k);
                        uint32_t cur = dith ? ((th >> r) | (th << (8u - r))) & 0xFFu : th;
                        if (((q >> (8 * k)) & 0xFFu) >= cur) amask |= 3u << (2 * k);
                    }
                }
            }
            int32_t wm = flip ? (int32_t)(fbend - fbptr + bpp) : (int32_t)(fbptr - fbend + bpp);
            if (wm > 8) wm = 8;
            uint32_t a = fbptr;
            for (int k = 7; wm > 0; k--, wm--, a += (uint32_t)xinc)
                if (amask & (1u << k)) wr8(rdp, a, (uint8_t)(q >> (8 * k)));
            s = (int32_t)((uint32_t)s + (uint32_t)dsinc); t = (int32_t)((uint32_t)t + (uint32_t)dtinc);
            w = (int32_t)((uint32_t)w + (uint32_t)dwinc);
            fbptr += flip ? 8u : (uint32_t)-8;
        }
    }
}

/* ---- speed: scanlines on several threads (rdp_set_threads) ------------------
 *
 * A primitive's scanlines touch disjoint pixels when every drawn x is
 * inside the color image's width and the Z buffer does not overlap the
 * color image. The pixel at x = width (under a rectangle's exclusive right
 * edge) addresses the next line's first pixel: allowed when uncovered on
 * every line (never written; its memory/Z reads are dead except on the
 * last line, so other lines skip them). Pixel-to-pixel state then carries
 * from one line to the next only through: the noise generator (noise,
 * random RGB/alpha dither: a fixed number of draws per pixel, so each
 * line's starting state is computed ahead, rand_skip; the random alpha
 * compare threshold draws only for pixels that reach it: one thread);
 * COMBINED read by the first combiner cycle (the previous pixel's result);
 * and, in 2-cycle mode, the first blender cycle's memory color/alpha (the
 * previous pixel's read, with the dz shifts that only apply to memory
 * alpha). Every other carried value is
 * set before it is read on each line (texels, LOD fraction and tiles,
 * shade, coverage, dither, the alpha compare value, the blender's dz
 * shifts, memory color in 1-cycle mode) or stays constant over the
 * primitive. Without those, each line is drawn the same on any thread from
 * a copy of the state at the primitive's start; the state after the
 * primitive is the copy that drew the last valid line (its later values do
 * not depend on the earlier lines).
 */

/* Spinning waits use the CPU's spin hint, not sched_yield (a system call
   each time: thousands per primitive, which took more time than the drawing) */
static inline void cpu_relax(void) {
#if defined(__aarch64__)
    __asm__ volatile("yield");
#elif defined(__x86_64__)
    __asm__ volatile("pause");
#endif
}

#define PAR_MAX 16
static uint32_t par_seeds[RDP_SPANS];
static int par_seeded;
static int32_t par_wskip, par_lastrow;
static unsigned par_n = 1;
static uint32_t par_min_pixels = 4096;
typedef struct ParWorker {
    Rdp r;           /* everything above span */
    RowSrc rows;
} ParWorker;
/* A job is open while its scanlines are being handed out. A worker joins
   (active + 1) and then checks the job is still open and the one it woke
   for; the caller closes it after taking its last scanline and waits for
   the workers that joined. Joining and closing are sequentially consistent,
   so a worker either is waited for or sees the job closed and touches
   nothing. Workers copy the primitive's starting state from snap. */
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned started;           /* worker threads running */
    _Atomic unsigned gen;       /* job generation */
    _Atomic int open;           /* the current job hands out scanlines */
    _Atomic unsigned active;    /* workers inside the current job */
    _Atomic unsigned sleeping;  /* workers waiting on cv */
    _Atomic int32_t next;       /* next scanline chunk */
    const Derivs *dv;
    int flip;
    unsigned cycle;
    int32_t y1, chunk;
    Rdp *snap;                  /* the state at the primitive's start (above span) */
    ParWorker *w[PAR_MAX];
    ParWorker *joined[PAR_MAX]; /* workers that drew in the current job */
    _Atomic unsigned njoined;
} par = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0, 0, 0, 0, NULL, 0, 0, 0, 0, NULL, { NULL }, { NULL }, 0 };

void rdp_set_threads(unsigned n, uint32_t min_pixels) {
    par_n = n < 1 ? 1 : n > PAR_MAX ? PAR_MAX : n;
    par_min_pixels = min_pixels;
}

static void *par_main(void *arg) {
    ParWorker *w = arg;
    unsigned seen = atomic_load(&par.gen);
    for (;;) {
        unsigned g;
        int spins = 0;
        while ((g = atomic_load(&par.gen)) == seen) {
            if (++spins < 50000) { cpu_relax(); continue; } /* stays responsive for a while */
            pthread_mutex_lock(&par.mu);
            atomic_fetch_add(&par.sleeping, 1);
            while (atomic_load(&par.gen) == seen) pthread_cond_wait(&par.cv, &par.mu);
            atomic_fetch_sub(&par.sleeping, 1);
            pthread_mutex_unlock(&par.mu);
            spins = 0;
        }
        seen = g;
        atomic_fetch_add(&par.active, 1);
        if (atomic_load(&par.open) && atomic_load(&par.gen) == g) {
            memcpy(&w->r, par.snap, offsetof(Rdp, span));
            RowSrc r = { 1, 0, par.y1, par.chunk, &par.next, INT32_MIN, par_seeded ? par_seeds : NULL, par_wskip, par_lastrow };
            w->rows = r;
            if (par.cycle == 0) render_1cycle(&w->r, par.dv, par.flip, &w->rows);
            else render_2cycle(&w->r, par.dv, par.flip, &w->rows);
            par.joined[atomic_fetch_add(&par.njoined, 1)] = w;
        }
        atomic_fetch_sub(&par.active, 1);
    }
    return NULL;
}

static int cc_reads_combined(CcFields f) {
    return (f.a & 0xFu) == 0 || (f.b & 0xFu) == 0 || (f.c & 0x1Fu) == 0 || (f.c & 0x1Fu) == 7 || (f.d & 7u) == 0 ||
           (f.aa & 7u) == 0 || (f.ab & 7u) == 0 || (f.ad & 7u) == 0;
}

/* Whether lines of this primitive are independent (see above) and it is
   large enough; the color image's and Z buffer's byte ranges must not overlap */
/* The generator after n draws (irand's LCG jumped ahead) */
static uint32_t rand_skip(uint32_t st, uint64_t n) {
    uint32_t mul = 0x343FDu, add = 0x269EC3u; /* one draw: st * mul + add */
    while (n) {
        if (n & 1u) st = st * mul + add;
        add = add * mul + add; mul *= mul;    /* two steps of the current size */
        n >>= 1;
    }
    return st;
}

static int par_suitable(Rdp *rdp, unsigned cycle, int flip) {
    uint64_t om = rdp->other_modes;
    unsigned rgb_dither = (unsigned)(om >> 38) & 3u, alpha_dither = (unsigned)(om >> 36) & 3u;
    if ((om & 1u) && ((om >> 1) & 1u)) return 0; /* random alpha compare: as many draws as pixels reaching it */
    CcFields f1 = cc_fields(rdp->combine, 1), f0 = cc_fields(rdp->combine, 0);
    int noise_needed = f1.a == 7 || (cycle == 1 && f0.a == 7) || alpha_dither == 2;
    uint32_t draws = (noise_needed ? 1u : 0u) + (rgb_dither == 2 ? 1u : 0u); /* per dither_values call */
    if (cc_reads_combined(cycle == 0 ? f1 : f0)) return 0;
    if (cycle == 1) {
        unsigned m1a0 = (unsigned)(om >> 30) & 3u, m2a0 = (unsigned)(om >> 22) & 3u, m2b0 = (unsigned)(om >> 18) & 3u;
        if (m1a0 == 1 || m2a0 == 1 || m2b0 == 1) return 0;
    }
    if (rdp->ci_width == 0 || rdp->ci_width >= 1024) return 0;
    uint64_t pixels = 0;
    int32_t ylo = INT32_MAX, yhi = INT32_MIN, w = (int32_t)rdp->ci_width;
    uint32_t seed = rdp->rseed;
    for (int32_t i = rdp->span_y0; i <= rdp->span_y1; i++) {
        if (i < 0 || i >= RDP_SPANS || !rdp->span[i].valid) continue;
        const RdpSpan *sp = &rdp->span[i];
        int32_t lo = sp->lx < sp->rx ? sp->lx : sp->rx, hi = sp->lx < sp->rx ? sp->rx : sp->lx;
        if (lo < 0 || hi > w) return 0;
        /* x = width addresses the next line's first pixel: allowed only
           uncovered (never written; its reads are dead except on the last
           line, which keeps them) */
        if (hi == w) {
            compute_cvg(rdp, i, flip);
            if (rdp->cvgbuf[w & 1023]) return 0;
        }
        pixels += (uint64_t)(hi - lo + 1);
        if (draws) { /* dither_values per pixel: 1-cycle once per pixel, 2-cycle once more */
            par_seeds[i] = seed;
            int32_t length = flip ? sp->lx - sp->rx : sp->rx - sp->lx;
            if (length >= 0) seed = rand_skip(seed, (uint64_t)draws * (uint64_t)(length + 1 + (cycle == 1)));
        }
        if (i < ylo) ylo = i;
        yhi = i;
    }
    if (yhi < ylo || pixels < par_min_pixels || yhi == ylo) return 0;
    par_seeded = draws != 0;
    par_wskip = w;
    par_lastrow = yhi;
    uint64_t bpp = rdp->ci_size == 3 ? 4u : rdp->ci_size == 2 ? 2u : 1u;
    uint64_t c0 = (uint64_t)rdp->ci_addr + (uint64_t)ylo * rdp->ci_width * bpp;
    uint64_t c1 = (uint64_t)rdp->ci_addr + ((uint64_t)yhi + 1u) * rdp->ci_width * bpp;
    if (c1 > 0x1000000u) return 0; /* would wrap */
    if (((om >> 4) & 1u) || ((om >> 5) & 1u)) {
        uint64_t z0 = (uint64_t)(rdp->z_addr & ~1u) + (uint64_t)ylo * rdp->ci_width * 2u;
        uint64_t z1 = (uint64_t)(rdp->z_addr & ~1u) + ((uint64_t)yhi + 1u) * rdp->ci_width * 2u;
        if (z1 > 0x1000000u || (z0 < c1 && c0 < z1)) return 0;
    }
    return 1;
}

static uint64_t par_count;
uint64_t rdp_parallel_primitives(void) { return par_count; }
static int par_render(Rdp *rdp, const Derivs *dv, int flip, unsigned cycle) {
    if (par_n < 2 || !par_suitable(rdp, cycle, flip)) return 0;
    par_count++;
    if (!bldiv_ready) bldiv_init();
    if (!par.snap && !(par.snap = malloc(sizeof(Rdp)))) return 0;
    while (par.started < par_n - 1) {
        unsigned k = par.started;
        if (!par.w[k] && !(par.w[k] = malloc(sizeof(ParWorker)))) return 0;
        pthread_t t;
        if (pthread_create(&t, NULL, par_main, par.w[k]) != 0) return 0;
        pthread_detach(t);
        par.started++;
    }
    int32_t rowsn = rdp->span_y1 - rdp->span_y0 + 1;
    int32_t chunk = rowsn / (int32_t)(4 * par_n);
    if (chunk < 1) chunk = 1;
    if (chunk > 8) chunk = 8;
    memcpy(par.snap, rdp, offsetof(Rdp, span));
    par.dv = dv; par.flip = flip; par.cycle = cycle; par.y1 = rdp->span_y1; par.chunk = chunk;
    atomic_store(&par.next, rdp->span_y0);
    atomic_store(&par.njoined, 0);
    atomic_store(&par.open, 1);
    atomic_fetch_add(&par.gen, 1);
    if (atomic_load(&par.sleeping)) {
        pthread_mutex_lock(&par.mu);
        pthread_cond_broadcast(&par.cv);
        pthread_mutex_unlock(&par.mu);
    }
    RowSrc mine = { 1, 0, rdp->span_y1, chunk, &par.next, INT32_MIN, par_seeded ? par_seeds : NULL, par_wskip, par_lastrow };
    if (cycle == 0) render_1cycle(rdp, dv, flip, &mine);
    else render_2cycle(rdp, dv, flip, &mine);
    atomic_store(&par.open, 0); /* every scanline is taken */
    while (atomic_load(&par.active)) { }
    /* the state after the primitive: the copy that drew the last valid line */
    int32_t best = mine.last_valid;
    ParWorker *from = NULL;
    unsigned nj = atomic_load(&par.njoined);
    for (unsigned k = 0; k < nj; k++)
        if (par.joined[k]->rows.last_valid > best) { best = par.joined[k]->rows.last_valid; from = par.joined[k]; }
    if (from) memcpy(rdp, &from->r, offsetof(Rdp, span));
    rdp->spans = rdp->span;
    return 1;
}

static void draw_primitive(Rdp *rdp, const int32_t *e) {
    Derivs dv;
    walk_triangle(rdp, e, &dv);
    unsigned cycle = (unsigned)(rdp->other_modes >> 52) & 3u;
    int flip = (int)(((uint32_t)e[0] >> 23) & 1u);
    rdp->prim_tile = ((uint32_t)e[0] >> 16) & 7u;
    rdp->max_level = ((uint32_t)e[0] >> 19) & 7u;
    rdp->spans = rdp->span;
    if (cycle == 3 && rdp->ci_size != 0)
        render_fill(rdp, flip);
    else if (cycle <= 1) {
        if (!par_render(rdp, &dv, flip, cycle)) {
            RowSrc rows = rows_all(rdp);
            if (cycle == 0) render_1cycle(rdp, &dv, flip, &rows);
            else render_2cycle(rdp, &dv, flip, &rows);
        }
    }
    else if (cycle == 2 && rdp->ci_size != 3)
        render_copy(rdp, &dv, flip);
    else
        rdp->not_drawn++;
}

static void triangle(Rdp *rdp) {
    int32_t e[44] = { 0 };
    unsigned id = (unsigned)(rdp->cmd[0] >> 56) & 0x3Fu, n = 4;
    for (unsigned i = 0; i < 4; i++) { e[2 * i] = (int32_t)(uint32_t)(rdp->cmd[i] >> 32); e[2 * i + 1] = (int32_t)(uint32_t)rdp->cmd[i]; }
    const unsigned at[3] = { 8, 24, 40 }, words[3] = { 8, 8, 2 }, bit[3] = { 4, 2, 1 };
    for (int k = 0; k < 3; k++) {
        if (!(id & bit[k])) continue;
        for (unsigned i = 0; i < words[k]; i++, n++) {
            e[at[k] + 2 * i] = (int32_t)(uint32_t)(rdp->cmd[n] >> 32);
            e[at[k] + 2 * i + 1] = (int32_t)(uint32_t)rdp->cmd[n];
        }
    }
    draw_primitive(rdp, e);
}

/* FILL_RECTANGLE outside FILL mode: the equivalent left-major triangle
   (wiki), coordinates exclusive on the right and bottom (wiki; angrylion
   rdp_fill_rect). Shade is invalid for rectangles (wiki RH#004): zero. */
/* TEXTURE_RECTANGLE (flip): wiki "equivalent to a left-major triangle"
   with s, t at (ulx, uly) and d/dx, d/dy from dsdx, dtdy (flip exchanges
   s and t's directions); attribute layout as angrylion rdp_tex_rect. FILL
   mode: as FILL_RECTANGLE (wiki); COPY mode: render_copy (3e-2). */
static void tex_rect(Rdp *rdp, uint64_t w0, uint64_t w1, int flip) {
    unsigned cycle = (unsigned)(rdp->other_modes >> 52) & 3u;
    if (cycle == 3) { fill_rectangle(rdp, w0 & ~(0x3Full << 56)); return; }
    uint32_t xl = (uint32_t)(w0 >> 44) & 0xFFFu, yl = (uint32_t)(w0 >> 32) & 0xFFFu;
    if (cycle == 2) yl |= 3; /* COPY: the bottom edge inclusive (wiki; angrylion yl |= 3) */
    uint32_t xh = (uint32_t)(w0 >> 12) & 0xFFFu, yh = (uint32_t)w0 & 0xFFFu;
    unsigned tn = (unsigned)(w0 >> 24) & 7u;
    uint32_t s = (uint32_t)(w1 >> 48) & 0xFFFFu, t = (uint32_t)(w1 >> 32) & 0xFFFFu;
    int32_t dsdx = (int16_t)(uint16_t)(w1 >> 16), dtdy = (int16_t)(uint16_t)w1;
    int32_t e[44] = { 0 };
    e[0] = (int32_t)((0x24u << 24) | ((0x80u | tn) << 16) | yl);
    e[1] = (int32_t)((yl << 16) | yh);
    e[2] = (int32_t)((((xl >> 2) & 0x3FFu) << 16) | ((xl & 3u) << 14));
    e[4] = (int32_t)((((xh >> 2) & 0x3FFu) << 16) | ((xh & 3u) << 14));
    e[6] = e[2];
    e[24] = (int32_t)(s << 16 | t);
    int32_t dx = flip ? dtdy : dsdx, dy = flip ? dsdx : dtdy;
    /* d/dx in the s (flip: t) slot, d/de = d/dy in the t (flip: s) slot */
    uint32_t dxi = (uint32_t)(dx >> 5) & 0xFFFFu, dxf = (uint32_t)(dx & 0x1F) << 11;
    uint32_t dyi = (uint32_t)(dy >> 5) & 0xFFFFu, dyf = (uint32_t)(dy & 0x1F) << 11;
    if (!flip) {
        e[26] = (int32_t)(dxi << 16); e[30] = (int32_t)(dxf << 16);
        e[32] = e[34] = (int32_t)dyi; e[36] = e[38] = (int32_t)dyf;
    } else {
        e[26] = (int32_t)dxi; e[30] = (int32_t)dxf;
        e[32] = e[34] = (int32_t)(dyi << 16); e[36] = e[38] = (int32_t)(dyf << 16);
    }
    draw_primitive(rdp, e);
}
static void rect_primitive(Rdp *rdp, uint64_t w) {
    uint32_t xl = (uint32_t)(w >> 44) & 0xFFFu, yl = (uint32_t)(w >> 32) & 0xFFFu;
    uint32_t xh = (uint32_t)(w >> 12) & 0xFFFu, yh = (uint32_t)w & 0xFFFu;
    if (((rdp->other_modes >> 52) & 3u) == 2) yl |= 3; /* COPY: the bottom edge inclusive */
    int32_t e[44] = { 0 };
    e[0] = (int32_t)((0x3680u << 16) | yl);
    e[1] = (int32_t)((yl << 16) | yh);
    e[2] = (int32_t)((((xl >> 2) & 0x3FFu) << 16) | ((xl & 3u) << 14));
    e[4] = (int32_t)((((xh >> 2) & 0x3FFu) << 16) | ((xh & 3u) << 14));
    e[6] = e[2];
    draw_primitive(rdp, e);
}

/* ---- texture loading (step 3d-1) ------------------------------------------
 * Wiki: the commands' fields; Load Block loads lower_right.s - upper_left.s
 * (+1) texels, at most 2048 ("loads configured to read more than 2048
 * texels will fail resulting in nothing being written"); one 64-bit TMEM
 * word per step, a u1.11 counter adding dxt per word deciding odd lines,
 * whose 32-bit halves are swapped; Load Tile maps the upper-left texel to
 * the tile's TMEM address, rows `line` words apart, padded; Load TLUT
 * quadruples each 16-bit entry; loads wrap at the end of TMEM; upper_left
 * offsets the RDRAM address. The exact walk (which texels per word, 32-bit
 * RGBA split into the two TMEM halves, YUV split, the crash cases) follows
 * angrylion (rdp/tex.c loading_pipeline, edgewalker_for_loads; rdp/tmem.c
 * get_tmem_idx).
 */
static uint32_t rdram_word(const Rdp *rdp, uint32_t idx) { /* 32-bit index */
    idx &= 0xFFFFFFu >> 2;
    uint32_t a = idx * 4;
    if (atomic_load_explicit(&chk_on, memory_order_relaxed)) bound_check(a, 4);
    if (a + 4 > rdp->bus->rdram_size) return 0;
    const uint8_t *m = rdp->bus->rdram + a;
    return (uint32_t)m[0] << 24 | (uint32_t)m[1] << 16 | (uint32_t)m[2] << 8 | m[3];
}
static void tmem16_wr(Rdp *rdp, uint32_t h, uint16_t v) {
    h &= 0x7FF;
    rdp->tmem[2 * h] = (uint8_t)(v >> 8);
    rdp->tmem[2 * h + 1] = (uint8_t)v;
}
static uint32_t sort_idx(const uint32_t ix[4], uint32_t bank) {
    for (int i = 0; i < 4; i++)
        if ((ix[i] & 3u) == bank) return ix[i] & 0x3FFu;
    return 0;
}

static void load_pipeline(Rdp *rdp, int32_t start, int32_t end, unsigned tn, int coord_quad, int ltlut, int32_t dsinc, int32_t dtinc) {
    const RdpTile *tile = &rdp->tile[tn];
    if (end > start && ltlut) { rdp->load_crash++; return; }
    int fmt = tile->format == 1 ? 0 : (tile->format == 0 && tile->size == 3) ? 1 : 2; /* YUV, RGBA32, other */
    int32_t tiadvance, spanadvance;
    switch (rdp->ti_size) {
    case 0: rdp->load_crash++; return; /* 4-bit texture image */
    case 1: tiadvance = 8; spanadvance = 8; break;
    case 2: tiadvance = ltlut ? 2 : 8; spanadvance = ltlut ? 1 : 4; break;
    default: tiadvance = 8; spanadvance = 2; break;
    }
    for (int32_t i = start; i <= end; i++) {
        if (i < 0 || i >= RDP_SPANS) continue;
        const RdpSpan *sp = &rdp->span[i];
        int32_t s = sp->s, t = sp->t;
        uint32_t tiptr = rdp->ti_addr + (((rdp->ti_width * (uint32_t)i + (uint32_t)sp->unscrx) << rdp->ti_size) >> 1);
        int32_t length = (sp->lx - sp->unscrx + 1) & 0xFFF;
        for (int32_t j = 0; j < length; j += spanadvance) {
            /* tile-relative coordinates (angrylion tc_pipeline_load) */
            int32_t ss = (int16_t)(uint16_t)((s >> 16) & 0xFFFF), st = (int16_t)(uint16_t)((t >> 16) & 0xFFFF);
            ss -= (int32_t)(tile->sl << 3); st -= (int32_t)(tile->tl << 3);
            ss >>= coord_quad ? 3 : 5; st >>= coord_quad ? 3 : 5;
            int dswap = st & 1;
            /* TMEM indices (angrylion get_tmem_idx) */
            uint32_t tbase = ((tile->line * (uint32_t)st) & 0x1FFu) + tile->tmem;
            int32_t ssh = (tile->size == 1 || tile->format == 1) ? ss >> 1 : tile->size >= 2 ? ss : ss >> 2;
            uint32_t sshorts = (uint32_t)ssh & 0x7FFu;
            int bit3fl = ((sshorts & 2u) != 0) ^ (st & 1);
            uint32_t ta = ((tbase << 2) + sshorts) & 0x7FDu;
            uint32_t ix[4] = { ta, (ta + 1) & 0x7FFu, (ta + 2) & 0x7FFu, (ta + 3) & 0x7FFu };
            int hibit = (ta & 0x400u) != 0;
            if (st & 1)
                for (int k = 0; k < 4; k++) ix[k] ^= 2;
            uint32_t idx[4] = { sort_idx(ix, 0), sort_idx(ix, 1), sort_idx(ix, 2), sort_idx(ix, 3) };
            /* 8 bytes from RDRAM at tiptr (any alignment); TLUT: one 16-bit entry, four times */
            uint32_t r32 = (tiptr >> 2) & ~1u;
            uint32_t rv[4] = { rdram_word(rdp, r32), rdram_word(rdp, r32 + 1), rdram_word(rdp, r32 + 2), rdram_word(rdp, r32 + 3) };
            uint64_t q;
            unsigned off = tiptr & 7u, w0 = off >> 2;
            if (ltlut && !(off & 1u)) {
                uint64_t e = (off & 2u) ? (rv[w0] & 0xFFFFu) : (rv[w0] >> 16);
                q = e << 48 | e << 32 | e << 16 | e;
            } else {
                unsigned b = off & 3u;
                uint64_t hi = (uint64_t)rv[w0] << 32 | rv[w0 + 1];
                q = b ? (hi << (8 * b)) | (rv[w0 + 2] >> (32 - 8 * b)) : hi;
            }
            if (fmt == 0 || fmt == 1) {
                uint32_t a0, a1;
                if (fmt == 0) { /* YUV: even bytes to the lower half, odd bytes to the upper */
                    a0 = (uint32_t)(((q >> 56) & 0xFF) << 24 | ((q >> 40) & 0xFF) << 16 | ((q >> 24) & 0xFF) << 8 | ((q >> 8) & 0xFF));
                    a1 = (uint32_t)(((q >> 48) & 0xFF) << 24 | ((q >> 32) & 0xFF) << 16 | ((q >> 16) & 0xFF) << 8 | (q & 0xFF));
                } else {        /* RGBA32: RG halves to the lower half, BA to the upper */
                    a0 = (uint32_t)((q >> 48) << 16 | ((q >> 16) & 0xFFFF));
                    a1 = (uint32_t)(((q >> 32) & 0xFFFF) << 16 | (q & 0xFFFF));
                }
                uint32_t x0 = bit3fl ? idx[2] : idx[0], x1 = bit3fl ? idx[3] : idx[1];
                tmem16_wr(rdp, x0, (uint16_t)(a0 >> 16)); tmem16_wr(rdp, x1, (uint16_t)a0);
                tmem16_wr(rdp, x0 | 0x400u, (uint16_t)(a1 >> 16)); tmem16_wr(rdp, x1 | 0x400u, (uint16_t)a1);
            } else {
                uint32_t hb = hibit ? 0x400u : 0;
                uint16_t h[4] = { (uint16_t)(q >> 48), (uint16_t)(q >> 32), (uint16_t)(q >> 16), (uint16_t)q };
                if (dswap) { uint16_t a = h[0], b = h[1]; h[0] = h[2]; h[1] = h[3]; h[2] = a; h[3] = b; }
                for (int k = 0; k < 4; k++) tmem16_wr(rdp, idx[k] | hb, h[k]);
            }
            s = (int32_t)(((uint32_t)s + (uint32_t)dsinc) & ~0x1Fu); /* wraps (angrylion's int arithmetic) */
            t = (int32_t)(((uint32_t)t + (uint32_t)dtinc) & ~0x1Fu);
            tiptr += (uint32_t)tiadvance;
        }
    }
}

/* The walk over a load's lines (angrylion edgewalker_for_loads): a
   left-major "rectangle" from x = xh..xm, lines yh..yl (quarter lines),
   spans with s, t at each line's start */
static void load_walk(Rdp *rdp, unsigned tn, int32_t yl, int32_t yh, int32_t xh, int32_t xm,
                      int32_t s, int32_t t, int32_t dsdx, int32_t dtdx, int32_t dtde, int coord_quad, int ltlut) {
    int32_t xright = xh & ~1, xleft = xm & ~1;
    int32_t maxxmx = 0, minxhx = 0;
    int32_t xend = xright >> 16;
    for (int32_t k = yh & ~3; k <= (yl | 3); k++) {
        int spix = k & 3;
        if (!(k & ~0xFFF)) {
            int32_t j = k >> 2;
            int valid_y = !(k < yh || k >= yl);
            if (spix == 0) { maxxmx = 0; minxhx = 0xFFF; }
            int32_t xrsc = (xright >> 13) & 0x7FFE, xlsc = (xleft >> 13) & 0x7FFE;
            if (valid_y) {
                if (((xlsc >> 3) & 0xFFF) > maxxmx) maxxmx = (xlsc >> 3) & 0xFFF;
                if (((xrsc >> 3) & 0xFFF) < minxhx) minxhx = (xrsc >> 3) & 0xFFF;
            }
            if (j < RDP_SPANS) {
                if (spix == 0) { rdp->span[j].unscrx = xend; rdp->span[j].s = s & ~0x3FF; rdp->span[j].t = t & ~0x3FF; }
                if (spix == 3) { rdp->span[j].lx = maxxmx; rdp->span[j].rx = minxhx; }
            }
        }
        if (spix == 3) t = (int32_t)((uint32_t)t + (uint32_t)dtde);
    }
    load_pipeline(rdp, yh >> 2, yl >> 2, tn, coord_quad, ltlut, dsdx & ~0x1F, dtdx & ~0x1F);
}

static void set_tile_size(RdpTile *tl, uint64_t w) {
    tl->sl = (uint32_t)(w >> 44) & 0xFFFu; tl->tl = (uint32_t)(w >> 32) & 0xFFFu;
    tl->sh = (uint32_t)(w >> 12) & 0xFFFu; tl->th = (uint32_t)w & 0xFFFu;
}
static void load_block(Rdp *rdp, uint64_t w) {
    unsigned tn = (unsigned)(w >> 24) & 7u;
    set_tile_size(&rdp->tile[tn], w); /* wiki: sets the tile size to (sl, tl, sh, dxt) */
    int32_t sl = (int32_t)rdp->tile[tn].sl, tl = (int32_t)rdp->tile[tn].tl, sh = (int32_t)rdp->tile[tn].sh;
    int32_t dxt = (int32_t)rdp->tile[tn].th;
    if (sh - sl + 1 > 2048) return; /* wiki: more than 2048 texels: nothing written */
    int32_t tlc = tl & 0x3FF;
    load_walk(rdp, tn, (tlc << 2) | 3, tlc << 2, sl << 16, sh << 16, (sl << 3) << 16, (tl << 3) << 16,
              (int32_t)((0x80u >> rdp->ti_size) << 16), dxt << 8, 0x20 << 16, 1, 0);
}
static void load_tile_tlut(Rdp *rdp, uint64_t w, int ltlut) {
    unsigned tn = (unsigned)(w >> 24) & 7u;
    set_tile_size(&rdp->tile[tn], w); /* wiki: both update the tile size */
    int32_t sl = (int32_t)rdp->tile[tn].sl, tl = (int32_t)rdp->tile[tn].tl, sh = (int32_t)rdp->tile[tn].sh;
    int32_t th = (int32_t)rdp->tile[tn].th;
    load_walk(rdp, tn, th | 3, tl, (sl >> 2) << 16 | (sl & 3) << 14, (sh >> 2) << 16 | (sh & 3) << 14,
              (sl << 3) << 16, (tl << 3) << 16, (int32_t)((0x200u >> rdp->ti_size) << 16), 0, 0x20 << 16, ltlut, ltlut);
}

static void execute(Rdp *rdp) {
    uint64_t w = rdp->cmd[0];
    unsigned id = (unsigned)(w >> 56) & 0x3Fu;
    rdp->commands++;
    switch (id) {
    case 0x29: /* SYNC_FULL: pipeline counter halted, DP interrupt (wiki);
                  with rdp_set_async, done when it was fetched (dispatch) */
        if (!rdp->async) {
            rdp->flags &= ~(uint32_t)(RDP_ST_PIPE_BUSY | RDP_ST_GCLK);
            if (rdp->bus->interrupt)
                rdp->bus->interrupt(rdp->bus->ctx);
        }
        break;
    case 0x2D: /* SET_SCISSOR */
        rdp->sc_ulx = (uint32_t)(w >> 44) & 0xFFFu;
        rdp->sc_uly = (uint32_t)(w >> 32) & 0xFFFu;
        rdp->sc_field = (unsigned)(w >> 25) & 1u;
        rdp->sc_odd = (unsigned)(w >> 24) & 1u;
        rdp->sc_lrx = (uint32_t)(w >> 12) & 0xFFFu;
        rdp->sc_lry = (uint32_t)w & 0xFFFu;
        break;
    case 0x2F: rdp->other_modes = w & 0x00FFFFFFFFFFFFFFull; break; /* SET_OTHER_MODES */
    case 0x2A: /* SET_KEY_GB (wiki) */
        rdp->key_width[1] = (int32_t)((w >> 44) & 0xFFFu); rdp->key_width[2] = (int32_t)((w >> 32) & 0xFFFu);
        rdp->key_center[1] = (int32_t)((w >> 24) & 0xFFu); rdp->key_scale[1] = (int32_t)((w >> 16) & 0xFFu);
        rdp->key_center[2] = (int32_t)((w >> 8) & 0xFFu); rdp->key_scale[2] = (int32_t)(w & 0xFFu);
        break;
    case 0x2B: /* SET_KEY_R (wiki) */
        rdp->key_width[0] = (int32_t)((w >> 16) & 0xFFFu);
        rdp->key_center[0] = (int32_t)((w >> 8) & 0xFFu); rdp->key_scale[0] = (int32_t)(w & 0xFFu);
        break;
    case 0x2C: /* SET_CONVERT (wiki): K4 17:9, K5 8:0 used by the combiner */
        rdp->k4 = (int32_t)((w >> 9) & 0x1FFu); rdp->k5 = (int32_t)(w & 0x1FFu);
        rdp->k0 = sext((uint32_t)(w >> 45), 9); rdp->k1 = sext((uint32_t)(w >> 36), 9);
        rdp->k2 = sext((uint32_t)(w >> 27), 9); rdp->k3 = sext((uint32_t)(w >> 18), 9);
        break;
    case 0x3E: rdp->z_addr = (uint32_t)w & 0xFFFFFFu; break; /* SET_DEPTH_IMAGE (wiki): 23:0 */
    case 0x2E: /* SET_PRIM_DEPTH (wiki): z 31:16, delta z 15:0 */
        rdp->prim_z = (uint32_t)w & (0x7FFFu << 16); rdp->prim_dz = (uint32_t)w & 0xFFFFu;
        break;
    case 0x38: case 0x39: case 0x3A: case 0x3B: { /* SET_FOG/BLEND/PRIM/ENV_COLOR */
        RdpColor c = { (int32_t)((w >> 24) & 0xFFu), (int32_t)((w >> 16) & 0xFFu), (int32_t)((w >> 8) & 0xFFu), (int32_t)(w & 0xFFu) };
        if (id == 0x38) rdp->fog = c;
        else if (id == 0x39) rdp->blend = c;
        else if (id == 0x3B) rdp->env = c;
        else {
            rdp->prim = c;
            /* min_level: the wiki gives 47:40 (8 bits); angrylion reads
               44:40 (5 bits). Kept at 5 bits (hardware-derived) pending
               the user's decision (docs/overnight.md, 3d-3c); only values
               of 32 and up differ. The comment here said "wiki: 44:40"
               until 3d-3c, which was wrong. */
            rdp->prim_min_level = (uint32_t)(w >> 40) & 0x1Fu;
            rdp->prim_lod_frac = (uint32_t)(w >> 32) & 0xFFu;  /* wiki: 39:32 */
        }
        break;
    }
    case 0x3C: rdp->combine = w & 0x00FFFFFFFFFFFFFFull; break; /* SET_COMBINE_MODE */
    case 0x36: fill_rectangle(rdp, w); break;
    case 0x37: rdp->fill_color = (uint32_t)w; break; /* SET_FILL_COLOR */
    case 0x3F: /* SET_COLOR_IMAGE */
        rdp->ci_format = (unsigned)(w >> 53) & 7u;
        rdp->ci_size = (unsigned)(w >> 51) & 3u;
        rdp->ci_width = ((uint32_t)(w >> 32) & 0x3FFu) + 1u;
        rdp->ci_addr = (uint32_t)w & 0xFFFFFFu;
        break;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
        triangle(rdp);
        break;
    case 0x3D: /* SET_TEXTURE_IMAGE (wiki) */
        rdp->ti_format = (unsigned)(w >> 53) & 7u;
        rdp->ti_size = (unsigned)(w >> 51) & 3u;
        rdp->ti_width = ((uint32_t)(w >> 32) & 0x3FFu) + 1u;
        rdp->ti_addr = (uint32_t)w & 0xFFFFFFu;
        break;
    case 0x35: { /* SET_TILE (wiki) */
        RdpTile *t = &rdp->tile[(w >> 24) & 7u];
        t->format = (unsigned)(w >> 53) & 7u; t->size = (unsigned)(w >> 51) & 3u;
        t->line = (unsigned)(w >> 41) & 0x1FFu; t->tmem = (unsigned)(w >> 32) & 0x1FFu;
        t->palette = (unsigned)(w >> 20) & 0xFu;
        t->ct = (unsigned)(w >> 19) & 1u; t->mt = (unsigned)(w >> 18) & 1u;
        t->mask_t = (unsigned)(w >> 14) & 0xFu; t->shift_t = (unsigned)(w >> 10) & 0xFu;
        t->cs = (unsigned)(w >> 9) & 1u; t->ms = (unsigned)(w >> 8) & 1u;
        t->mask_s = (unsigned)(w >> 4) & 0xFu; t->shift_s = (unsigned)w & 0xFu;
        break;
    }
    case 0x32: set_tile_size(&rdp->tile[(w >> 24) & 7u], w); break; /* SET_TILE_SIZE */
    case 0x33: load_block(rdp, w); break;
    case 0x34: load_tile_tlut(rdp, w, 0); break;
    case 0x30: load_tile_tlut(rdp, w, 1); break;
    case 0x24: case 0x25: tex_rect(rdp, w, rdp->cmd[1], id == 0x25); break;
    default:
        break; /* no-ops; state commands for later steps (parsed, ignored) */
    }
}

static uint64_t fetch64(Rdp *rdp, uint32_t a) {
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; i++) {
        uint8_t b;
        if (rdp->flags & RDP_ST_XBUS)
            b = rdp->bus->dmem[(a + i) & 0xFFFu]; /* DMEM wraps; CURRENT does not (hardware) */
        else {
            uint32_t p = (a + i) & 0xFFFFFFu;
            if (rdp->async) rdp_fence(rdp, p, 1, 0);
            b = p < rdp->bus->rdram_size ? rdp->bus->rdram[p] : 0;
        }
        v = v << 8 | b;
    }
    return v;
}

/* ---- speed: executing commands on a thread of their own (rdp_set_async) ----
 *
 * The emulation thread fetches commands as before and queues each whole
 * command; the RDP thread executes them in order. Exactness: the commands
 * affect the rest of the machine only through SYNC_FULL's interrupt and
 * flags (done at fetch, as the RDP is not timed) and RDRAM. For RDRAM,
 * page_bound gives each command a conservative bound of the bytes it may
 * read and write (color and Z rows inside the scissor and the primitive's
 * y range, texture rows of a load); the pages get the command's sequence
 * number, and any other RDRAM access first waits (rdp_fence) until the
 * commands that may touch those bytes have executed. rdp_check_bounds
 * verifies the bounds against every access an executing command makes.
 */
#define RDP_Q_WORDS (1u << 20)
#define RDP_NPAGES (0x1000000u >> RDP_PAGE_SHIFT) /* the RDP's 16 MiB address space */
typedef struct RdpAsync {
    uint64_t *q;                 /* ring: per command, a count then the words */
    _Atomic uint64_t head, tail; /* words written / consumed */
    uint64_t pushed;             /* commands queued (sequence numbers 1..pushed) */
    _Atomic uint64_t done;       /* commands executed */
    uint64_t guard_w[RDP_NPAGES], guard_rw[RDP_NPAGES];
    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t cv;           /* the worker waits for commands; the caller for done */
    _Atomic int worker_sleeping, caller_sleeping, stop;
    _Atomic int hold;            /* testing: execute nothing until someone waits */
} RdpAsync;

typedef struct { uint32_t a, len; int write; } RdpRange;
static RdpRange chk_r[2];
static unsigned chk_n;
static _Atomic uint64_t chk_miss, chk_state;
void rdp_check_bounds(int on) { atomic_store(&chk_on, on); }
uint64_t rdp_bound_misses(void) { return atomic_load(&chk_miss); }
uint64_t rdp_bound_state_mismatches(void) { return atomic_load(&chk_state); }
/* Checking (synchronous): page_bound's state against the RDP's own. They
   differ only when something set RDP state without a command (tests do);
   counted, then taken from the RDP so that misses measure the bound alone. */
static void bound_state_sync(Rdp *rdp) {
    uint32_t want[9] = { rdp->ci_addr, rdp->ci_width, rdp->ci_size, rdp->z_addr, rdp->sc_uly, rdp->sc_lry,
                         rdp->ti_addr, rdp->ti_width, rdp->ti_size };
    uint32_t *have[9] = { &rdp->b_ci_addr, &rdp->b_ci_width, &rdp->b_ci_size, &rdp->b_z_addr, &rdp->b_sc_uly,
                          &rdp->b_sc_lry, &rdp->b_ti_addr, &rdp->b_ti_width, &rdp->b_ti_size };
    int diff = (rdp->b_om & 0x00FFFFFFFFFFFFFFull) != rdp->other_modes;
    for (unsigned i = 0; i < 9; i++) diff |= *have[i] != want[i];
    if (!diff) return;
    atomic_fetch_add(&chk_state, 1);
    for (unsigned i = 0; i < 9; i++) *have[i] = want[i];
    rdp->b_om = rdp->other_modes;
}
static void bound_check(uint32_t a, unsigned n) {
    for (unsigned k = 0; k < n; k++) {
        uint32_t x = (a + k) & 0xFFFFFFu;
        int ok = 0;
        for (unsigned i = 0; i < chk_n && !ok; i++) ok = ((x - chk_r[i].a) & 0xFFFFFFu) < chk_r[i].len;
        if (!ok) atomic_fetch_add(&chk_miss, 1);
    }
}

static int32_t sext14(uint32_t v) { return (int32_t)(v << 18) >> 18; }
static RdpRange range_of(uint64_t start, uint64_t end) { /* [start, end), mod 16 MiB */
    RdpRange r;
    r.a = (uint32_t)(start & 0xFFFFFFu);
    r.len = end - start >= 0x1000000u ? 0x1000000u : (uint32_t)(end - start);
    r.write = 1;
    return r;
}
/* The RDRAM bytes command c may touch when executed (conservative; see
   above); keeps the state it needs from state commands. Returns the number
   of ranges (write: may also be written; loads only read). */
static unsigned page_bound(Rdp *rdp, const uint64_t *c, RdpRange r[2]) {
    uint64_t w = c[0];
    unsigned id = (unsigned)(w >> 56) & 0x3Fu;
    int32_t y0, y1;
    switch (id) {
    case 0x3F: rdp->b_ci_size = (uint32_t)(w >> 51) & 3u; rdp->b_ci_width = ((uint32_t)(w >> 32) & 0x3FFu) + 1u;
               rdp->b_ci_addr = (uint32_t)w & 0xFFFFFFu; return 0;
    case 0x3E: rdp->b_z_addr = (uint32_t)w & 0xFFFFFFu; return 0;
    case 0x2D: rdp->b_sc_uly = (uint32_t)(w >> 32) & 0xFFFu; rdp->b_sc_lry = (uint32_t)w & 0xFFFu; return 0;
    case 0x2F: rdp->b_om = w; return 0; /* SET_OTHER_MODES */
    case 0x3D: rdp->b_ti_size = (uint32_t)(w >> 51) & 3u; rdp->b_ti_width = ((uint32_t)(w >> 32) & 0x3FFu) + 1u;
               rdp->b_ti_addr = (uint32_t)w & 0xFFFFFFu; return 0;
    case 0x30: case 0x33: case 0x34: { /* LOAD_TLUT, LOAD_BLOCK, LOAD_TILE (load_walk, load_pipeline):
            rows r0..r1, each from unscrx u for `length` texels: ceil(length / spanadvance) reads of
            16 bytes from tiptr & ~7, tiptr advancing tiadvance */
        uint32_t sl = (uint32_t)(w >> 44) & 0xFFFu, tl = (uint32_t)(w >> 32) & 0xFFFu, sh = (uint32_t)(w >> 12) & 0xFFFu;
        uint32_t th = (uint32_t)w & 0xFFFu;
        uint32_t r0 = id == 0x33 ? (tl & 0x3FFu) : tl >> 2, r1 = id == 0x33 ? (tl & 0x3FFu) : th >> 2;
        uint32_t u = id == 0x33 ? sl : sl >> 2, lx = id == 0x33 ? sh : sh >> 2;
        if (r1 < r0) return 0;
        uint32_t length = (lx - u + 1u) & 0xFFFu, tiadv, spanadv;
        switch (rdp->b_ti_size) {
        case 0: return 0; /* 4-bit texture image: the load crashes, reads nothing */
        case 1: tiadv = 8; spanadv = 8; break;
        case 2: tiadv = id == 0x30 ? 2u : 8u; spanadv = id == 0x30 ? 1u : 4u; break;
        default: tiadv = 8; spanadv = 2; break;
        }
        uint64_t steps = (length + spanadv - 1u) / spanadv;
        uint64_t a0 = (uint64_t)rdp->b_ti_addr + ((((uint64_t)rdp->b_ti_width * r0 + u) << rdp->b_ti_size) >> 1);
        uint64_t a1 = (uint64_t)rdp->b_ti_addr + ((((uint64_t)rdp->b_ti_width * r1 + u) << rdp->b_ti_size) >> 1);
        if (!steps) return 0;
        r[0] = range_of(a0 & ~7ull, (a1 & ~7ull) + (steps - 1u) * tiadv + 16u + 8u);
        r[0].write = 0;
        return 1;
    }
    case 0x24: case 0x25: case 0x36: /* rectangles: lower y 43:32, upper y 11:0 (u10.2) */
        y0 = (int32_t)(w & 0xFFFu) >> 2; y1 = (int32_t)((w >> 32) & 0xFFFu) >> 2;
        break;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
        y0 = sext14((uint32_t)w & 0x3FFFu) >> 2; y1 = sext14((uint32_t)(w >> 32) & 0x3FFFu) >> 2; /* YH, YL */
        break;
    default:
        return 0;
    }
    /* drawing: rows y0 - 1 .. y1 + 1 inside the scissor's rows, each with
       up to 1024 pixels past the row start (x may pass the width) */
    int32_t sy0 = (int32_t)(rdp->b_sc_uly >> 2), sy1 = (int32_t)(rdp->b_sc_lry >> 2) + 1;
    y0 = y0 - 1 < sy0 ? sy0 : y0 - 1;
    y1 = y1 + 1 > sy1 ? sy1 : y1 + 1;
    if (y0 < 0) y0 = 0;
    if (y1 > 1024) y1 = 1024;
    if (y1 < y0) return 0;
    uint64_t bpp = rdp->b_ci_size == 3 ? 4u : rdp->b_ci_size == 2 ? 2u : 1u, wd = rdp->b_ci_width;
    r[0] = range_of((uint64_t)rdp->b_ci_addr + (uint64_t)y0 * wd * bpp, (uint64_t)rdp->b_ci_addr + ((uint64_t)y1 + 1u) * wd * bpp + 1024u * 4u + 8u);
    /* the Z buffer: only in 1/2-cycle mode with Z compare or update (wiki
       "Set Other Modes" bits 4, 5; FILL and COPY ignore Z) */
    unsigned cycle = (unsigned)(rdp->b_om >> 52) & 3u;
    if (cycle >= 2 || !(rdp->b_om & 0x30u)) return 1;
    r[1] = range_of((uint64_t)(rdp->b_z_addr & ~1u) + (uint64_t)y0 * wd * 2u, (uint64_t)(rdp->b_z_addr & ~1u) + ((uint64_t)y1 + 1u) * wd * 2u + 2048u + 8u);
    return 2;
}

static void mark(RdpAsync *as, RdpRange r, uint64_t seq, uint32_t npages) {
    if (!r.len) return;
    uint32_t p0 = r.a >> RDP_PAGE_SHIFT, n = ((r.a + r.len - 1u) >> RDP_PAGE_SHIFT) - p0 + 1u;
    if (n > RDP_NPAGES) n = RDP_NPAGES;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t p = (p0 + k) & (RDP_NPAGES - 1u);
        if (p < npages) {
            as->guard_rw[p] = seq;
            if (r.write) as->guard_w[p] = seq;
        }
    }
}

static void execute(Rdp *rdp);
static void wake(RdpAsync *as, _Atomic int *sleeping) {
    if (atomic_load(sleeping)) {
        pthread_mutex_lock(&as->mu);
        pthread_cond_broadcast(&as->cv);
        pthread_mutex_unlock(&as->mu);
    }
}
static void *rdp_thread(void *arg) {
    Rdp *rdp = arg;
    RdpAsync *as = rdp->async;
    uint64_t tail = atomic_load(&as->tail);
    for (;;) {
        unsigned spins = 0;
        while (atomic_load_explicit(&as->head, memory_order_acquire) == tail || atomic_load(&as->hold)) {
            if (atomic_load(&as->stop)) return NULL;
            if (++spins < 50000) { cpu_relax(); continue; }
            pthread_mutex_lock(&as->mu);
            atomic_store(&as->worker_sleeping, 1);
            while ((atomic_load(&as->head) == tail || atomic_load(&as->hold)) && !atomic_load(&as->stop))
                pthread_cond_wait(&as->cv, &as->mu);
            atomic_store(&as->worker_sleeping, 0);
            pthread_mutex_unlock(&as->mu);
        }
        uint64_t hdr = as->q[tail & (RDP_Q_WORDS - 1u)];
        unsigned n = (unsigned)(hdr & 0xFFu), nr = (unsigned)(hdr >> 8) & 3u;
        for (unsigned i = 0; i < n; i++) rdp->cmd[i] = as->q[(tail + 1u + i) & (RDP_Q_WORDS - 1u)];
        if (hdr >> 10) { /* checking: the command's bound came with it */
            chk_n = nr;
            for (unsigned i = 0; i < nr; i++) {
                uint64_t v = as->q[(tail + 1u + n + i) & (RDP_Q_WORDS - 1u)];
                chk_r[i].a = (uint32_t)(v >> 32); chk_r[i].len = (uint32_t)v & 0x1FFFFFFu; chk_r[i].write = (int)(v >> 25) & 1;
            }
        }
        execute(rdp);
        tail += n + 1u + nr;
        atomic_store_explicit(&as->tail, tail, memory_order_release);
        /* seq_cst, as the sleeping flags: either the waiter sees the new
           value or this sees its flag (a release store here lost wakeups) */
        atomic_fetch_add(&as->done, 1);
        wake(as, &as->caller_sleeping);
    }
}

static void wait_done(RdpAsync *as, uint64_t seq) {
    if (atomic_load(&as->hold) && atomic_load(&as->done) < seq) { /* testing: a wait releases the hold */
        pthread_mutex_lock(&as->mu);
        atomic_store(&as->hold, 0);
        pthread_cond_broadcast(&as->cv);
        pthread_mutex_unlock(&as->mu);
    }
    unsigned spins = 0;
    while (atomic_load_explicit(&as->done, memory_order_acquire) < seq) {
        if (++spins < 200000) { cpu_relax(); continue; }
        pthread_mutex_lock(&as->mu);
        atomic_store(&as->caller_sleeping, 1);
        while (atomic_load(&as->done) < seq)
            pthread_cond_wait(&as->cv, &as->mu);
        atomic_store(&as->caller_sleeping, 0);
        pthread_mutex_unlock(&as->mu);
    }
}

void rdp_fence(Rdp *rdp, uint32_t a, uint32_t len, int write) {
    RdpAsync *as = rdp->async;
    if (!as || !len) return;
    const uint64_t *g = write ? as->guard_rw : as->guard_w;
    uint64_t need = 0;
    a &= 0xFFFFFFu;
    uint32_t p0 = a >> RDP_PAGE_SHIFT;
    uint64_t n = (((uint64_t)a + len - 1u) >> RDP_PAGE_SHIFT) - p0 + 1u;
    if (n > RDP_NPAGES) n = RDP_NPAGES;
    for (uint32_t k = 0; k < n; k++) {
        uint64_t v = g[(p0 + k) & (RDP_NPAGES - 1u)];
        if (v > need) need = v;
    }
    if (need > atomic_load_explicit(&as->done, memory_order_acquire)) wait_done(as, need);
}

void rdp_async_hold(Rdp *rdp) {
    if (rdp->async) atomic_store(&rdp->async->hold, 1);
}

void rdp_drain(Rdp *rdp) {
    if (rdp->async) wait_done(rdp->async, rdp->async->pushed);
}

const uint64_t *rdp_guard_w(const Rdp *rdp) { return rdp->async ? rdp->async->guard_w : NULL; }
const uint64_t *rdp_guard_rw(const Rdp *rdp) { return rdp->async ? rdp->async->guard_rw : NULL; }
const uint64_t *rdp_guard_done(const Rdp *rdp) { return rdp->async ? (const uint64_t *)&rdp->async->done : NULL; }

void rdp_set_async(Rdp *rdp, int on) {
    if (!on == !rdp->async) return;
    if (!on) {
        RdpAsync *as = rdp->async;
        rdp_drain(rdp);
        atomic_store(&as->stop, 1);
        pthread_mutex_lock(&as->mu);
        pthread_cond_broadcast(&as->cv);
        pthread_mutex_unlock(&as->mu);
        pthread_join(as->thread, NULL);
        rdp->async = NULL;
        pthread_cond_destroy(&as->cv);
        pthread_mutex_destroy(&as->mu);
        free(as->q);
        free(as);
        return;
    }
    RdpAsync *as = calloc(1, sizeof *as);
    if (!as) return;
    if (!(as->q = malloc(RDP_Q_WORDS * sizeof *as->q))) { free(as); return; }
    pthread_mutex_init(&as->mu, NULL);
    pthread_cond_init(&as->cv, NULL);
    rdp->async = as;
    if (pthread_create(&as->thread, NULL, rdp_thread, rdp) != 0) {
        rdp->async = NULL;
        free(as->q);
        free(as);
    }
}

/* A whole command was fetched (fifo[0..n)): execute it now, or queue it */
static void dispatch(Rdp *rdp, unsigned n) {
    RdpRange r[2];
    unsigned nr = 0;
    if (!rdp->async && atomic_load_explicit(&chk_on, memory_order_relaxed))
        bound_state_sync(rdp);
    if (rdp->async || atomic_load_explicit(&chk_on, memory_order_relaxed))
        nr = page_bound(rdp, rdp->fifo, r);
    RdpAsync *as = rdp->async;
    if (!as) {
        if (atomic_load_explicit(&chk_on, memory_order_relaxed)) { chk_n = nr; for (unsigned i = 0; i < nr; i++) chk_r[i] = r[i]; }
        memcpy(rdp->cmd, rdp->fifo, n * sizeof rdp->cmd[0]);
        execute(rdp);
        return;
    }
    if (((unsigned)(rdp->fifo[0] >> 56) & 0x3Fu) == 0x29) { /* SYNC_FULL: see execute */
        rdp->flags &= ~(uint32_t)(RDP_ST_PIPE_BUSY | RDP_ST_GCLK);
        if (rdp->bus->interrupt)
            rdp->bus->interrupt(rdp->bus->ctx);
    }
    int chk = atomic_load_explicit(&chk_on, memory_order_relaxed);
    unsigned qr = chk ? nr : 0; /* checking: the bound goes with the command */
    uint64_t head = atomic_load_explicit(&as->head, memory_order_relaxed);
    while (head + n + 1u + qr - atomic_load_explicit(&as->tail, memory_order_acquire) > RDP_Q_WORDS)
        wait_done(as, atomic_load(&as->done) + 1u); /* full: wait for room */
    uint64_t seq = ++as->pushed;
    uint32_t npages = rdp->bus->rdram_size >> RDP_PAGE_SHIFT;
    for (unsigned i = 0; i < nr; i++) mark(as, r[i], seq, npages);
    as->q[head & (RDP_Q_WORDS - 1u)] = n | (uint64_t)qr << 8 | (uint64_t)(chk != 0) << 10;
    for (unsigned i = 0; i < n; i++) as->q[(head + 1u + i) & (RDP_Q_WORDS - 1u)] = rdp->fifo[i];
    for (unsigned i = 0; i < qr; i++)
        as->q[(head + 1u + n + i) & (RDP_Q_WORDS - 1u)] = (uint64_t)r[i].a << 32 | (uint64_t)(r[i].write != 0) << 25 | r[i].len;
    atomic_store(&as->head, head + n + 1u + qr); /* seq_cst: see rdp_thread */
    wake(as, &as->worker_sleeping);
}

/* Run the DMA and the command processor until the transfer is exhausted (or
   frozen/flushed); then start a pending transfer. Commands are processed as
   soon as they are fetched: the RDP is not timed (NOT FROM THE WIKI). */
static void run(Rdp *rdp) {
    for (;;) {
        if (rdp->flags & (RDP_ST_FREEZE | RDP_ST_FLUSH))
            return;
        while (rdp->current < rdp->run_end) {
            rdp->fifo[rdp->ncmd++] = fetch64(rdp, rdp->current);
            rdp->current += 8;
            unsigned id = (unsigned)(rdp->fifo[0] >> 56) & 0x3Fu;
            if (rdp->ncmd == cmd_words(id)) {
                dispatch(rdp, rdp->ncmd);
                rdp->ncmd = 0;
            }
        }
        if (!(rdp->flags & RDP_ST_END_PENDING))
            return;
        /* the pending transfer starts */
        rdp->current = rdp->start;
        rdp->run_end = rdp->end;
        rdp->flags &= ~(uint32_t)(RDP_ST_START_PENDING | RDP_ST_END_PENDING);
        rdp->flags |= RDP_ST_PIPE_BUSY | RDP_ST_GCLK;
    }
}

/* ---- registers --------------------------------------------------------------- */

uint32_t rdp_read(Rdp *rdp, unsigned reg) {
    switch (reg & 7u) {
    case 0: return rdp->start;
    case 1: return rdp->end;
    case 2: return rdp->current;
    case 3: /* CBUF_READY reads 1 (hardware: nemu64-test waits for it when
               idle; NOT FROM THE WIKI, which marks it "?"). The RDP is not
               timed, so CMD_BUSY, TMEM_BUSY and DMA_BUSY read 0. */
        return rdp->flags | RDP_ST_CBUF_READY;
    default:
        return 0; /* CLOCK and the busy counters: not modelled (NOT FROM THE WIKI) */
    }
}

static int transfer_running(const Rdp *rdp) {
    return rdp->current < rdp->run_end || rdp->ncmd != 0;
}

void rdp_write(Rdp *rdp, unsigned reg, uint32_t v) {
    switch (reg & 7u) {
    case 0: /* DPC_START: latched, START_PENDING set, no transfer started.
               A write while START_PENDING is set is IGNORED (hardware,
               nemu64-test "RSP STATUS: start-valid"); this CONTRADICTS the
               wiki ("will update the pending value"), see docs/overnight.md. */
        if (!(rdp->flags & RDP_ST_START_PENDING)) {
            rdp->start = v & 0xFFFFF8u;
            rdp->flags |= RDP_ST_START_PENDING;
        }
        break;
    case 1: /* DPC_END (wiki) */
        rdp->end = v & 0xFFFFF8u;
        if (!(rdp->flags & RDP_ST_START_PENDING)) {
            rdp->run_end = rdp->end; /* incremental transfer */
        } else if (!transfer_running(rdp)) {
            rdp->current = rdp->start;
            rdp->run_end = rdp->end;
            rdp->flags &= ~(uint32_t)RDP_ST_START_PENDING;
        } else {
            rdp->flags |= RDP_ST_END_PENDING;
            break;
        }
        /* "PIPE_BUSY: becomes 1 as soon as a DMA transfer starts" (wiki);
           GCLK likewise while the pipeline runs (hardware: nemu64-test
           "Flags during a run" expects CBUF_READY|PIPE_BUSY|GCLK). */
        rdp->flags |= RDP_ST_PIPE_BUSY | RDP_ST_GCLK;
        run(rdp);
        break;
    case 3: { /* DPC_STATUS write (wiki); a set and clear of the same bit
                 together: clear wins (NOT FROM THE WIKI, untested) */
        static const struct { uint32_t set, clr, bit; } b[3] = {
            { 1u << 1, 1u << 0, RDP_ST_XBUS }, { 1u << 3, 1u << 2, RDP_ST_FREEZE }, { 1u << 5, 1u << 4, RDP_ST_FLUSH } };
        for (unsigned i = 0; i < 3; i++) {
            if (v & b[i].set) rdp->flags |= b[i].bit;
            if (v & b[i].clr) rdp->flags &= ~b[i].bit;
        }
        /* FLUSH: "all transfers in progress are immediately terminated" */
        if (rdp->flags & RDP_ST_FLUSH) {
            rdp->current = rdp->run_end;
            rdp->ncmd = 0;
        }
        run(rdp);
        break;
    }
    default:
        break; /* CURRENT and the counters are read-only */
    }
}
