#include "rdp.h"

#include <string.h>

void rdp_init(Rdp *rdp, const RdpBus *bus) {
    memset(rdp, 0, sizeof *rdp);
    rdp->bus = bus;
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

static void wr8(Rdp *rdp, uint32_t a, uint8_t v) {
    a &= 0xFFFFFFu;
    if (a < rdp->bus->rdram_size)
        rdp->bus->rdram[a] = v;
}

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
    } else if (bytes == 2) {
        uint16_t h = (a & 2u) ? (uint16_t)c : (uint16_t)(c >> 16);
        wr8(rdp, a, (uint8_t)(h >> 8));
        wr8(rdp, a + 1, (uint8_t)h);
    } else {
        wr8(rdp, a, (uint8_t)(c >> (24 - 8 * (a & 3u))));
    }
}

static void fill_rectangle(Rdp *rdp, uint64_t w) {
    uint32_t lrx = (uint32_t)(w >> 44) & 0xFFFu, lry = (uint32_t)(w >> 32) & 0xFFFu;
    uint32_t ulx = (uint32_t)(w >> 12) & 0xFFFu, uly = (uint32_t)w & 0xFFFu;
    unsigned cycle = (unsigned)(rdp->other_modes >> 52) & 3u;
    if (cycle != 3 || rdp->ci_size == 0) {
        rdp->not_drawn++; /* 1/2-cycle and copy rectangles: later steps */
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

static void walk_triangle(Rdp *rdp, const uint64_t *c) {
    uint64_t w0 = c[0];
    int flip = (int)((w0 >> 55) & 1u); /* lmajor: major edge on the left */
    int32_t yl = sext((uint32_t)(w0 >> 32), 14), ym = sext((uint32_t)(w0 >> 16), 14),
            yh = sext((uint32_t)w0, 14);
    int32_t xl = sext((uint32_t)(c[1] >> 32), 28), dxldy = sext((uint32_t)c[1], 30);
    int32_t xh = sext((uint32_t)(c[2] >> 32), 28), dxhdy = sext((uint32_t)c[2], 30);
    int32_t xm = sext((uint32_t)(c[3] >> 32), 28), dxmdy = sext((uint32_t)c[3], 30);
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
        xleft = (int32_t)((uint32_t)xleft + (uint32_t)xleft_inc);
        xright = (int32_t)((uint32_t)xright + (uint32_t)xright_inc);
    }
    rdp->span_y0 = yhlimit >> 2;
    rdp->span_y1 = yllimit >> 2;
}

/* FILL-mode spans: each valid line, x from the major edge's end to the
   minor edge's, inclusive (angrylion render_spans_fill). */
static void triangle(Rdp *rdp) {
    walk_triangle(rdp, rdp->cmd);
    unsigned cycle = (unsigned)(rdp->other_modes >> 52) & 3u;
    if (cycle != 3 || rdp->ci_size == 0) {
        rdp->not_drawn++;
        return;
    }
    for (int32_t i = rdp->span_y0; i <= rdp->span_y1; i++) {
        if (i < 0 || i >= RDP_SPANS || !rdp->span[i].valid)
            continue;
        const RdpSpan *sp = &rdp->span[i];
        int flip = (int)((rdp->cmd[0] >> 55) & 1u);
        int32_t lo = flip ? sp->rx : sp->lx, hi = flip ? sp->lx : sp->rx;
        for (int32_t x = lo; x <= hi; x++)
            fill_pixel(rdp, (uint32_t)x, (uint32_t)i);
    }
}

static void execute(Rdp *rdp) {
    uint64_t w = rdp->cmd[0];
    unsigned id = (unsigned)(w >> 56) & 0x3Fu;
    rdp->commands++;
    switch (id) {
    case 0x29: /* SYNC_FULL: pipeline counter halted, DP interrupt (wiki) */
        rdp->flags &= ~(uint32_t)(RDP_ST_PIPE_BUSY | RDP_ST_GCLK);
        if (rdp->bus->interrupt)
            rdp->bus->interrupt(rdp->bus->ctx);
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
    case 0x24: case 0x25:
        rdp->not_drawn++; /* triangles, texture rectangles: later steps */
        break;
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
            b = p < rdp->bus->rdram_size ? rdp->bus->rdram[p] : 0;
        }
        v = v << 8 | b;
    }
    return v;
}

/* Run the DMA and the command processor until the transfer is exhausted (or
   frozen/flushed); then start a pending transfer. Commands are processed as
   soon as they are fetched: the RDP is not timed (NOT FROM THE WIKI). */
static void run(Rdp *rdp) {
    for (;;) {
        if (rdp->flags & (RDP_ST_FREEZE | RDP_ST_FLUSH))
            return;
        while (rdp->current < rdp->run_end) {
            rdp->cmd[rdp->ncmd++] = fetch64(rdp, rdp->current);
            rdp->current += 8;
            unsigned id = (unsigned)(rdp->cmd[0] >> 56) & 0x3Fu;
            if (rdp->ncmd == cmd_words(id)) {
                execute(rdp);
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
