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
    unsigned bytes = rdp->ci_size == 1 ? 1u : rdp->ci_size == 2 ? 2u : 4u;
    for (uint32_t y = y0; y <= y1 && y1 != UINT32_MAX; y++)
        for (uint32_t x = x0; x <= x1; x++) {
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
