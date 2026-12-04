/* RDP step 3a: command interface, parsing, SYNC_FULL, FILL-mode rectangles.
   Expected values from the n64brew wiki (Interface, Commands); hardware
   (nemu64-test rdp/mod.rs) where the wiki is silent, marked. */
#include <string.h>

#include "../src/rdp.h"
#include "test.h"

static uint8_t ram[0x10000], dm[0x1000], hid[0x8000];
static int irqs;
static void irq(void *ctx) { (void)ctx; irqs++; }
static const RdpBus bus = { NULL, ram, sizeof ram, dm, irq, hid };
static Rdp rdp;

enum { START, END, CURRENT, STATUS };
enum { CLR_XBUS = 1, SET_XBUS = 2, CLR_FREEZE = 4, SET_FREEZE = 8, CLR_FLUSH = 16, SET_FLUSH = 32 };

static void reset(void) {
    memset(ram, 0, sizeof ram); memset(dm, 0, sizeof dm); memset(hid, RDP_HIDDEN_CLEAN, sizeof hid);
    irqs = 0;
    rdp_init(&rdp, &bus);
}
static void put64(uint8_t *m, uint32_t a, uint64_t v) {
    for (unsigned i = 0; i < 8; i++) m[a + i] = (uint8_t)(v >> (56 - 8 * i));
}
static uint16_t ram16(uint32_t a) { return (uint16_t)(ram[a] << 8 | ram[a + 1]); }
static uint32_t ram32(uint32_t a) { return (uint32_t)ram16(a) << 16 | ram16(a + 2); }
static void put32(uint8_t *m, uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) m[a + (uint32_t)i] = (uint8_t)(v >> (24 - 8 * i)); }
static void run_list(uint32_t start, uint32_t end) { rdp_write(&rdp, START, start); rdp_write(&rdp, END, end); }

#define SYNC_FULL 0x2900000000000000ull
#define SYNC_PIPE 0x2700000000000000ull
static uint64_t c_image(unsigned fmt, unsigned size, unsigned width, uint32_t addr) {
    return 0x3Full << 56 | (uint64_t)fmt << 53 | (uint64_t)size << 51 | (uint64_t)(width - 1) << 32 | addr;
}
static uint64_t c_scissor(uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry) {
    return 0x2Dull << 56 | (uint64_t)ulx << 44 | (uint64_t)uly << 32 | (uint64_t)lrx << 12 | lry;
}
static uint64_t c_fillrect(uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry) {
    return 0x36ull << 56 | (uint64_t)lrx << 44 | (uint64_t)lry << 32 | (uint64_t)ulx << 12 | uly;
}
static uint64_t c_modes(unsigned cycle) { return 0x2Full << 56 | (uint64_t)cycle << 52; }
#define FILL_COLOR(c) (0x37ull << 56 | (uint32_t)(c))

/* Wiki: START/END bits 23:3 (bits 2:0 read 0); with START = END the
   transfer is 0 bytes and CURRENT = START (nemu64-test masking values). */
static void test_rdp_start_end_masking(void) {
    static const uint32_t v[] = { 0xFFF, 0xFFFFFF, 0x12FFFFFF, 0x12800000, 0xFFFFFFFF, 0 };
    reset();
    rdp_write(&rdp, STATUS, SET_FREEZE);
    for (unsigned i = 0; i < 6; i++) {
        run_list(v[i], v[i]);
        CHECK_EQ(rdp_read(&rdp, START), v[i] & 0xFFFFF8u);
        CHECK_EQ(rdp_read(&rdp, END), v[i] & 0xFFFFF8u);
        CHECK_EQ(rdp_read(&rdp, CURRENT), v[i] & 0xFFFFF8u);
    }
}

/* START_PENDING / END_PENDING (wiki), and the write to START while
   START_PENDING is set being ignored (hardware, nemu64-test "start-valid";
   CONTRADICTS the wiki: see docs/overnight.md). */
static void test_rdp_start_pending(void) {
    reset();
    rdp_write(&rdp, STATUS, SET_FREEZE);
    uint32_t cur = rdp_read(&rdp, CURRENT);
    CHECK_EQ(rdp_read(&rdp, STATUS) & (RDP_ST_START_PENDING | RDP_ST_END_PENDING), 0);
    rdp_write(&rdp, START, 0x1238);
    CHECK_EQ(rdp_read(&rdp, STATUS) & (RDP_ST_START_PENDING | RDP_ST_END_PENDING), RDP_ST_START_PENDING);
    CHECK_EQ(rdp_read(&rdp, START), 0x1238);
    CHECK_EQ(rdp_read(&rdp, CURRENT), cur); /* START alone starts nothing */
    rdp_write(&rdp, START, 0x123450);
    CHECK_EQ(rdp_read(&rdp, START), 0x1238); /* ignored (hardware) */
    CHECK_EQ(rdp_read(&rdp, CURRENT), cur);
    rdp_write(&rdp, END, 0x1238);
    CHECK_EQ(rdp_read(&rdp, STATUS) & (RDP_ST_START_PENDING | RDP_ST_END_PENDING), 0);
    CHECK_EQ(rdp_read(&rdp, CURRENT), 0x1238);
    CHECK_EQ(rdp_read(&rdp, END), 0x1238);
}

/* Status: CBUF_READY reads 1 (hardware); PIPE_BUSY and GCLK from the start
   of a transfer until SYNC_FULL (wiki; GCLK: hardware). nemu64-test "Flags
   during a run", step by step. SYNC_FULL raises the DP interrupt (wiki). */
static void test_rdp_status_flags_during_run(void) {
    reset();
    uint32_t a = 0x100;
    put64(ram, a, c_image(0, 2, 8, 0x2000)); put64(ram, a + 8, c_scissor(0, 0, 28, 28));
    put64(ram, a + 16, c_modes(3)); put64(ram, a + 24, FILL_COLOR(0x003E003Eu));
    put64(ram, a + 32, c_fillrect(0, 0, 28, 28)); put64(ram, a + 40, SYNC_PIPE);
    put64(ram, a + 48, SYNC_FULL); put64(ram, a + 56, SYNC_FULL);
    CHECK_EQ(rdp_read(&rdp, STATUS), RDP_ST_CBUF_READY);
    run_list(a, a);
    CHECK_EQ(rdp_read(&rdp, STATUS), RDP_ST_CBUF_READY | RDP_ST_PIPE_BUSY | RDP_ST_GCLK);
    CHECK_EQ(rdp_read(&rdp, CURRENT), a);
    rdp_write(&rdp, END, a + 8);
    CHECK_EQ(rdp_read(&rdp, STATUS), RDP_ST_CBUF_READY | RDP_ST_PIPE_BUSY | RDP_ST_GCLK);
    CHECK_EQ(rdp_read(&rdp, START), a);
    rdp_write(&rdp, END, a + 48);
    CHECK_EQ(rdp_read(&rdp, STATUS), RDP_ST_CBUF_READY | RDP_ST_PIPE_BUSY | RDP_ST_GCLK);
    CHECK_EQ(irqs, 0);
    rdp_write(&rdp, END, a + 56);
    CHECK_EQ(rdp_read(&rdp, STATUS), RDP_ST_CBUF_READY);
    CHECK_EQ(irqs, 1);
    CHECK_EQ(ram16(0x2000), 0x003E);
    rdp_write(&rdp, END, a + 64);
    CHECK_EQ(rdp_read(&rdp, STATUS), RDP_ST_CBUF_READY);
    CHECK_EQ(irqs, 2);
    CHECK_EQ(rdp_read(&rdp, START), a);
    CHECK_EQ(rdp_read(&rdp, CURRENT), a + 64);
}

/* Incremental transfers (wiki): a command is executed only once all its
   words are fetched, even across DPC_END writes.
   History: the rectangle's execution showed in not_drawn because the reset
   state's 4-bit color image was not drawn; 4-bit images draw from 3e-1 on,
   so Z compare (other modes bit 4, not drawn yet) was set first. Z draws
   from 3f on, so the marker is now COPY mode on a 32-bit image (wiki:
   unavailable, counted in not_drawn). */
static void test_rdp_incremental_partial_commands(void) {
    reset();
    rdp.other_modes = 2ull << 52; rdp.ci_size = 3;
    put64(ram, 0x100, 0x2400000000000000ull); /* texture rectangle: 2 words */
    put64(ram, 0x108, 0);
    put64(ram, 0x110, SYNC_FULL);
    run_list(0x100, 0x108);
    CHECK_EQ(rdp.commands, 0);
    CHECK_EQ(rdp_read(&rdp, CURRENT), 0x108);
    rdp_write(&rdp, END, 0x110);
    CHECK_EQ(rdp.commands, 1);
    CHECK_EQ(rdp.not_drawn, 1);
    rdp_write(&rdp, END, 0x118);
    CHECK_EQ(irqs, 1);
}

/* Command lengths (wiki): every id; triangles 4 (+8 shade, +8 texture,
   +2 depth) words, texture rectangles 2, everything else 1. A SYNC_FULL
   placed right after the command's last word must run exactly once. */
static void test_rdp_command_lengths(void) {
    for (unsigned id = 0; id < 64; id++) {
        unsigned n = 1;
        if (id >= 8 && id <= 15) n = 4 + ((id & 4) ? 8 : 0) + ((id & 2) ? 8 : 0) + ((id & 1) ? 2 : 0);
        if (id == 0x24 || id == 0x25) n = 2;
        if (id == 0x29) continue;
        reset();
        rdp_write(&rdp, STATUS, SET_XBUS);
        put64(dm, 0, (uint64_t)id << 56);
        for (unsigned k = 1; k < n; k++) put64(dm, 8 * k, SYNC_FULL); /* inside the command: data */
        put64(dm, 8 * n, SYNC_FULL);
        if (id == 0x36) put64(dm, 0, (uint64_t)id << 56); /* fill rect with no color image: harmless */
        run_list(0, 8 * n);
        CHECK_EQ(irqs, 0);
        CHECK_EQ(rdp.commands, 1);
        rdp_write(&rdp, END, 8 * n + 8);
        CHECK_EQ(irqs, 1);
        CHECK_EQ(rdp.commands, 2);
    }
}

/* XBUS: commands from DMEM; addresses wrap at 4 KiB while CURRENT does
   not (hardware: nemu64-test "Run from DMEM (xbus) (overflowing dmem)"). */
static void test_rdp_xbus(void) {
    static const uint32_t st[3] = { 0, 0x1000 - 24, 0xFF0 };
    for (unsigned k = 0; k < 3; k++) {
        reset();
        uint64_t prog[3] = { c_image(0, 3, 4, 0x3000), FILL_COLOR(0xAABBCCDDu), SYNC_FULL };
        for (unsigned i = 0; i < 3; i++) put64(dm, (st[k] + 8 * i) & 0xFFFu, prog[i]);
        rdp_write(&rdp, STATUS, SET_XBUS);
        CHECK_EQ(rdp_read(&rdp, STATUS) & RDP_ST_XBUS, RDP_ST_XBUS);
        run_list(st[k], st[k] + 24);
        CHECK_EQ(rdp_read(&rdp, CURRENT), st[k] + 24);
        CHECK_EQ(irqs, 1);
        CHECK_EQ(rdp.fill_color, 0xAABBCCDDu);
        CHECK_EQ(rdp.ci_addr, 0x3000);
        rdp_write(&rdp, STATUS, CLR_XBUS);
        CHECK_EQ(rdp_read(&rdp, STATUS) & RDP_ST_XBUS, 0);
    }
}

/* FREEZE (wiki): no command runs while set; START/END writes still update
   the pending bits; clearing it resumes. Double buffering (wiki): a
   transfer programmed while one is running stays pending (START_PENDING and
   END_PENDING), START/END read the pending values, CURRENT the running
   transfer; the pending one runs when the first finishes. */
static void test_rdp_freeze_and_double_buffer(void) {
    reset();
    put64(ram, 0x100, FILL_COLOR(0x11111111u)); put64(ram, 0x108, SYNC_FULL);
    put64(ram, 0x200, FILL_COLOR(0x22222222u)); put64(ram, 0x208, SYNC_FULL);
    rdp_write(&rdp, STATUS, SET_FREEZE);
    CHECK_EQ(rdp_read(&rdp, STATUS) & RDP_ST_FREEZE, RDP_ST_FREEZE);
    run_list(0x100, 0x110);
    CHECK_EQ(rdp.commands, 0);
    CHECK_EQ(rdp_read(&rdp, CURRENT), 0x100);
    run_list(0x200, 0x210);
    CHECK_EQ(rdp_read(&rdp, STATUS) & (RDP_ST_START_PENDING | RDP_ST_END_PENDING), RDP_ST_START_PENDING | RDP_ST_END_PENDING);
    CHECK_EQ(rdp_read(&rdp, START), 0x200);
    CHECK_EQ(rdp_read(&rdp, END), 0x210);
    CHECK_EQ(rdp_read(&rdp, CURRENT), 0x100);
    rdp_write(&rdp, END, 0x208); /* further END writes update the pending transfer */
    rdp_write(&rdp, STATUS, CLR_FREEZE);
    CHECK_EQ(rdp_read(&rdp, STATUS) & (RDP_ST_FREEZE | RDP_ST_START_PENDING | RDP_ST_END_PENDING), 0);
    CHECK_EQ(irqs, 1);                       /* first list's SYNC_FULL */
    CHECK_EQ(rdp.fill_color, 0x22222222u);   /* second list ran, to 0x208 */
    CHECK_EQ(rdp_read(&rdp, CURRENT), 0x208);
}

/* FLUSH (wiki): the transfer in progress is terminated; NOT FROM THE WIKI:
   CURRENT jumps to the transfer's end and half-fetched words are dropped. */
static void test_rdp_flush_not_from_wiki(void) {
    reset();
    put64(ram, 0x100, FILL_COLOR(0x33333333u)); put64(ram, 0x108, SYNC_FULL);
    rdp_write(&rdp, STATUS, SET_FREEZE);
    run_list(0x100, 0x110);
    rdp_write(&rdp, STATUS, SET_FLUSH);
    CHECK_EQ(rdp_read(&rdp, STATUS) & RDP_ST_FLUSH, RDP_ST_FLUSH);
    rdp_write(&rdp, STATUS, CLR_FREEZE | CLR_FLUSH);
    CHECK_EQ(rdp.commands, 0);
    CHECK_EQ(irqs, 0);
    CHECK_EQ(rdp_read(&rdp, CURRENT), 0x110);
}

/* FILL-mode rectangles (wiki "Fill Rectangle", "Set Fill Color", "Set
   Scissor", "Set Color Image"). Image at 0x4000, width 16, background 0. */
static void fill(unsigned size, uint32_t color, uint32_t sc[4], uint32_t r[4], unsigned cycle) {
    reset();
    uint64_t p[7] = { c_image(0, size, 16, 0x4000), c_scissor(sc[0], sc[1], sc[2], sc[3]), c_modes(cycle),
                      FILL_COLOR(color), c_fillrect(r[0], r[1], r[2], r[3]), SYNC_FULL };
    for (unsigned i = 0; i < 6; i++) put64(ram, 0x100 + 8 * i, p[i]);
    run_list(0x100, 0x130);
    CHECK_EQ(irqs, 1);
}
static uint32_t full_sc_fill[4] = { 0, 0, 16 << 2, 16 << 2 };
static void test_rdp_fill_rectangle(void) {
    uint32_t full[4] = { 0, 0, 16 << 2, 16 << 2 };
    /* 16-bit: inclusive right/lower edges in FILL mode; even pixels the
       upper half of the color, odd pixels the lower half */
    { uint32_t r[4] = { 2 << 2, 1 << 2, 5 << 2, 3 << 2 };
      fill(2, 0xAAAA5555u, full, r, 3);
      for (unsigned y = 0; y < 16; y++)
          for (unsigned x = 0; x < 16; x++) {
              int in = x >= 2 && x <= 5 && y >= 1 && y <= 3;
              CHECK_EQ(ram16(0x4000 + (y * 16 + x) * 2), in ? ((x & 1) ? 0x5555 : 0xAAAA) : 0);
          } }
    /* 32-bit: the whole color */
    { uint32_t r[4] = { 1 << 2, 0, 3 << 2, 0 };
      fill(3, 0x12345678u, full, r, 3);
      for (unsigned x = 0; x < 16; x++) CHECK_EQ(ram32(0x4000 + x * 4), (x >= 1 && x <= 3) ? 0x12345678u : 0);
      CHECK_EQ(ram32(0x4000 + 16 * 4), 0); }
    /* 8-bit: the four bytes repeat every four pixels */
    { uint32_t r[4] = { 0, 0, 7 << 2, 0 };
      fill(1, 0x01020304u, full, r, 3);
      for (unsigned x = 0; x < 8; x++) CHECK_EQ(ram[0x4000 + x], (x & 3) + 1);
      CHECK_EQ(ram[0x4008], 0); }
    /* fractional coordinates: upper-left rounded down, lower-right up */
    { uint32_t r[4] = { (2 << 2) | 3, (1 << 2) | 1, (4 << 2) | 1, (2 << 2) | 2 };
      fill(2, 0xFFFFFFFFu, full, r, 3);
      for (unsigned y = 0; y < 5; y++)
          for (unsigned x = 0; x < 8; x++) {
              int in = x >= 2 && x <= 5 && y >= 1 && y <= 3;
              CHECK_EQ(ram16(0x4000 + (y * 16 + x) * 2), in ? 0xFFFF : 0);
          } }
    /* scissor in FILL mode: right edge inclusive, lower edge exclusive */
    { uint32_t sc[4] = { 3 << 2, 2 << 2, 6 << 2, 5 << 2 }, r[4] = { 0, 0, 15 << 2, 15 << 2 };
      fill(2, 0xFFFFFFFFu, sc, r, 3);
      for (unsigned y = 0; y < 16; y++)
          for (unsigned x = 0; x < 16; x++) {
              int in = x >= 3 && x <= 6 && y >= 2 && y < 5;
              CHECK_EQ(ram16(0x4000 + (y * 16 + x) * 2), in ? 0xFFFF : 0);
          } }
    /* 4-bit image: "crash" - nothing written (NOT FROM THE WIKI); other
       cycle types: not drawn yet (counted).
       History: until step 3c-1 this also covered 1-cycle (cyc 0); 1-cycle
       rectangles are drawn from 3c-1 on (tests "test_rdp_1cycle_*"), so
       only 2-cycle and COPY remained here. From step 3c-2 2-cycle is drawn
       too (tests "test_rdp_2cycle_*"): only COPY remains. COPY draws from
       3e-2 on (tests "test_rdp_copy_*") except to a 32-bit image (wiki:
       "COPY mode is unavailable when a 32-bit color image is configured"),
       so the COPY case now uses a 32-bit image (it was 16-bit). */
    { uint32_t r[4] = { 0, 0, 15 << 2, 15 << 2 };
      fill(0, 0xFFFFFFFFu, full, r, 3);
      for (unsigned i = 0; i < 0x200; i++) CHECK_EQ(ram[0x4000 + i], 0);
      for (unsigned cyc = 2; cyc < 3; cyc++) {
          fill(3, 0xFFFFFFFFu, full, r, cyc);
          CHECK_EQ(rdp.not_drawn, 1);
          for (unsigned i = 0; i < 0x200; i++) CHECK_EQ(ram[0x4000 + i], 0);
      } }
}

/* SET_COLOR_IMAGE fields (wiki): format 55:53, size 52:51, width-1 41:32,
   address 23:0. */
static void test_rdp_set_color_image(void) {
    reset();
    put64(ram, 0, 0x3Full << 56 | 5ull << 53 | 2ull << 51 | 0x3FFull << 32 | 0xFFFFFFFFull);
    run_list(0, 8);
    CHECK_EQ(rdp.ci_format, 5); CHECK_EQ(rdp.ci_size, 2);
    CHECK_EQ(rdp.ci_width, 1024); CHECK_EQ(rdp.ci_addr, 0xFFFFFF);
}


/* ---- step 3b: triangles ------------------------------------------------- */

/* Triangle command words (wiki "Fill Triangle"): y in s11.2 (quarters), x
   in s11.16 and slopes in s13.16 (raw). */
static void tri_words(uint64_t *w, unsigned id, int lmajor, int32_t yl, int32_t ym, int32_t yh,
                      int32_t xl, int32_t dxldy, int32_t xh, int32_t dxhdy, int32_t xm, int32_t dxmdy) {
    w[0] = (uint64_t)id << 56 | (uint64_t)(lmajor & 1) << 55 | (uint64_t)((uint32_t)yl & 0x3FFFu) << 32 |
           (uint64_t)((uint32_t)ym & 0x3FFFu) << 16 | ((uint32_t)yh & 0x3FFFu);
    w[1] = (uint64_t)((uint32_t)xl & 0xFFFFFFFu) << 32 | ((uint32_t)dxldy & 0x3FFFFFFFu);
    w[2] = (uint64_t)((uint32_t)xh & 0xFFFFFFFu) << 32 | ((uint32_t)dxhdy & 0x3FFFFFFFu);
    w[3] = (uint64_t)((uint32_t)xm & 0xFFFFFFFu) << 32 | ((uint32_t)dxmdy & 0x3FFFFFFFu);
}
#define PX(n) ((int32_t)((n) * 65536))
enum { TW = 128, TH = 200, TIMG = 0x1000 }; /* 16-bit image: 128x200 at 0x1000 */

/* Runs set-up + one primitive (n words) + SYNC_FULL; image cleared first. */
static void tri_run(const uint64_t *prim, unsigned n, uint32_t sc[4], unsigned field, unsigned odd, unsigned cycle) {
    reset();
    uint32_t a = 0x100;
    put64(ram, a, c_image(0, 2, TW, TIMG)); a += 8;
    put64(ram, a, c_scissor(sc[0], sc[1], sc[2], sc[3]) | (uint64_t)field << 25 | (uint64_t)odd << 24); a += 8;
    put64(ram, a, c_modes(cycle)); a += 8;
    put64(ram, a, FILL_COLOR(0xFFFFFFFFu)); a += 8;
    for (unsigned i = 0; i < n; i++, a += 8) put64(ram, a, prim[i]);
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
    CHECK_EQ(irqs, 1);
}
static int tpix(unsigned x, unsigned y) { return ram16(TIMG + (y * TW + x) * 2) != 0; }
/* FILL mode's scissor right edge is inclusive: pixel TW-1 is the last */
static uint32_t full_sc[4] = { 0, 0, (TW - 1) << 2, TH << 2 };

/* Hand-derived: left-major (major edge on the left, x = 0), minor edge from
   x = 0 with slope +1 pixel/line, yh = 0, ym = yl = line 8. Line j's minor
   edge is at j + s/4 on subscanline s, so line j covers pixels 0..j. */
static void test_rdp_triangle_left_major_staircase(void) {
    uint64_t w[4];
    tri_words(w, 0x08, 1, 32, 32, 0, PX(8), 0, 0, 0, 0, PX(1));
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned y = 0; y < 10; y++)
        for (unsigned x = 0; x < 12; x++) CHECK_EQ(tpix(x, y), y < 8 && x <= y);
    CHECK_EQ(rdp.not_drawn, 0);
}

/* Hand-derived: right-major mirror, major edge x = 7, minor edge from x = 7
   with slope -1. On line j the minor edge is at 7 - j - s/4: its lowest
   pixel over the four subscanlines is 6 - j (s = 1..3), so the line covers
   6 - j .. 7 (line 0 already two pixels); on line 7 it goes below 0 and is
   clamped to the scissor (0). */
static void test_rdp_triangle_right_major_staircase(void) {
    uint64_t w[4];
    tri_words(w, 0x08, 0, 32, 32, 0, PX(0), 0, PX(7), 0, PX(7), -PX(1));
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned y = 0; y < 10; y++)
        for (unsigned x = 0; x < 12; x++) {
            int lo = y == 7 ? 0 : 6 - (int)y;
            CHECK_EQ(tpix(x, y), y < 8 && (int)x >= lo && x <= 7);
        }
}

/* Hand-derived: the minor edge switches from xm/dxmdy to xl/dxldy at
   subscanline ym (wiki). Lines 0-3: 0..j; from line 4 the minor edge starts
   at x = 4 with slope -1: line j covers 0 .. 8 - j (its highest pixel is at
   subscanline 0). */
static void test_rdp_triangle_ym_switch(void) {
    uint64_t w[4];
    tri_words(w, 0x08, 1, 32, 16, 0, PX(4), -PX(1), 0, 0, 0, PX(1));
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned y = 0; y < 10; y++)
        for (unsigned x = 0; x < 12; x++) {
            int hi = y < 4 ? (int)y : 8 - (int)y;
            CHECK_EQ(tpix(x, y), y < 8 && (int)x <= hi);
        }
}

/* Crossed edges (minor edge on the wrong side of the major): nothing. Same
   shape as the staircase but the left-major flag cleared. */
static void test_rdp_triangle_crossed_edges(void) {
    uint64_t w[4];
    tri_words(w, 0x08, 0, 32, 32, 0, PX(8), 0, 0, 0, PX(1), PX(1));
    tri_run(w, 4, full_sc, 0, 0, 3);
    unsigned n = 0;
    for (unsigned i = 0; i < TW * 20; i++) n += ram16(TIMG + i * 2) != 0;
    CHECK_EQ(n, 0);
    /* crossing is judged at quarter-pixel precision, even inside one pixel:
       major 5.5 / minor 5.0 (left-major) crossed, nothing drawn; major
       5.375 / minor 5.25 (same quarter) not crossed: pixel 5 drawn */
    tri_words(w, 0x08, 1, 8, 8, 0, PX(5), 0, PX(5) + 0x8000, 0, PX(5), 0);
    tri_run(w, 4, full_sc, 0, 0, 3);
    CHECK_EQ(tpix(5, 0) + tpix(5, 1) + tpix(4, 0) + tpix(6, 0), 0);
    tri_words(w, 0x08, 1, 8, 8, 0, PX(5) + 0x4000, 0, PX(5) + 0x6000, 0, PX(5) + 0x4000, 0);
    tri_run(w, 4, full_sc, 0, 0, 3);
    CHECK_EQ(tpix(5, 0), 1); CHECK_EQ(tpix(5, 1), 1);
    CHECK_EQ(tpix(4, 0) + tpix(6, 0) + tpix(5, 2), 0);
}

/* Edges outside the scissor: an edge left of it (negative x) is clamped to
   its left edge, one beyond 1024 pixels (bit 26 of x) to its right edge; a
   triangle reaching below line 1024 (yl bit 12) is cut at the scissor's
   bottom (angrylion; the wiki: x is s11.16, y s11.2). Hand-derived. */
static void test_rdp_triangle_far_edges(void) {
    uint64_t w[4];
    /* left-major, major edge at -5 px, minor at 10: lines 0..3 cover 0..10 */
    tri_words(w, 0x08, 1, 16, 16, 0, PX(10), 0, -PX(5), 0, PX(10), 0);
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned y = 0; y < 6; y++)
        for (unsigned x = 0; x < 14; x++) CHECK_EQ(tpix(x, y), y < 4 && x <= 10);
    /* right-major, major edge at 1500 px, minor at 120: 120..127 (scissor) */
    tri_words(w, 0x08, 0, 16, 16, 0, PX(120), 0, PX(1500), 0, PX(120), 0);
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned y = 0; y < 6; y++)
        for (unsigned x = 110; x < TW; x++) CHECK_EQ(tpix(x, y), y < 4 && x >= 120);
    /* yl at line 1100 (beyond 1024): drawn down to the scissor's bottom,
       line TH-1 (TH exclusive) */
    tri_words(w, 0x08, 1, 1100 << 2, 1100 << 2, (TH - 5) << 2, PX(3), 0, PX(1), 0, PX(3), 0);
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned y = TH - 7; y < TH; y++) CHECK_EQ(tpix(2, y), y >= TH - 5);
    /* a nearly horizontal minor edge: +5000 px/line (beyond 4096, the
       s13.16 slope's top bits), valid on subscanlines 0 and 1 of line 0:
       at subscanline 1 it is at 1260 px, clamped to the scissor's right */
    tri_words(w, 0x08, 1, 2, 2, 0, PX(10), 0, 0, 0, PX(10), PX(5000));
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned x = 0; x < TW; x++) CHECK_EQ(tpix(x, 0), 1);
    CHECK_EQ(tpix(0, 1), 0);
}

/* Wiki: FILL_RECTANGLE "is equivalent to a left-major triangle where
   dxhdy = dxmdy = dxldy = 0, yl = ym = lry, yh = uly, xl = xm = lrx,
   xh = ulx". In FILL mode the rectangle's lower edge is inclusive and a
   triangle's yl exclusive, so for integer coordinates the triangle with
   yl = ym = lry + 1 line draws exactly the rectangle; checked for random
   rectangles and scissors. Except (see the next test) when the rectangle's
   left edge, clamped to the scissor, is at or right of the scissor's right
   edge (including a zero-width scissor). */
static uint32_t rng = 12345;
static uint32_t rnd(uint32_t n) { rng = rng * 1103515245u + 12345u; return (rng >> 8) % n; }
static void test_rdp_triangle_equals_fill_rect_wiki(void) {
    static uint8_t img[TW * TH * 2];
    for (unsigned t = 0; t < 300; t++) {
        uint32_t ulx = rnd(TW), uly = rnd(TH), lrx = ulx + rnd(TW - ulx), lry = uly + rnd(TH - uly);
        uint32_t sx0 = rnd(TW), sy0 = rnd(TH), sc[4] = { sx0 << 2, sy0 << 2, (sx0 + rnd(TW - sx0)) << 2,
                                                       (sy0 + 1 + rnd(TH - sy0)) << 2 };
        if (t % 3 == 0) memcpy(sc, full_sc, sizeof sc);
        if ((ulx << 2) >= sc[2] || sc[0] >= sc[2]) { t--; continue; }
        uint64_t r = c_fillrect(ulx << 2, uly << 2, lrx << 2, lry << 2), w[4];
        tri_run(&r, 1, sc, 0, 0, 3);
        memcpy(img, ram + TIMG, sizeof img);
        tri_words(w, 0x08, 1, (int32_t)(lry + 1) << 2, (int32_t)(lry + 1) << 2, (int32_t)uly << 2,
                  PX(lrx), 0, PX(ulx), 0, PX(lrx), 0);
        tri_run(w, 4, sc, 0, 0, 3);
        CHECK_EQ(memcmp(img, ram + TIMG, sizeof img), 0);
    }
}

/* NOT FROM THE WIKI, sources disagree: a rectangle lying entirely in the
   scissor's last column (inclusive in FILL mode), or a zero-width scissor. FILL_RECTANGLE follows
   the wiki's rectangle rules and draws that column; the equivalent
   triangle, per the edge walker (angrylion), has both edges clamped "over"
   the scissor's right edge and draws nothing. Hardware unknown. */
static void test_rdp_rect_vs_triangle_last_column_not_from_wiki(void) {
    uint32_t sc[4] = { 0, 0, 20 << 2, 40 << 2 };
    uint64_t r = c_fillrect(20 << 2, 2 << 2, 25 << 2, 5 << 2), w[4];
    tri_run(&r, 1, sc, 0, 0, 3);
    for (unsigned y = 0; y < 8; y++) CHECK_EQ(tpix(20, y), y >= 2 && y <= 5);
    CHECK_EQ(tpix(19, 3), 0); CHECK_EQ(tpix(21, 3), 0);
    tri_words(w, 0x08, 1, 6 << 2, 6 << 2, 2 << 2, PX(25), 0, PX(20), 0, PX(25), 0);
    tri_run(w, 4, sc, 0, 0, 3);
    for (unsigned y = 0; y < 8; y++) CHECK_EQ(tpix(20, y), 0);
    /* one column further left, both draw it */
    tri_words(w, 0x08, 1, 6 << 2, 6 << 2, 2 << 2, PX(25), 0, PX(19), 0, PX(25), 0);
    tri_run(w, 4, sc, 0, 0, 3);
    for (unsigned y = 0; y < 8; y++) CHECK_EQ(tpix(19, y) + tpix(20, y), (y >= 2 && y <= 5) ? 2 : 0);
    /* zero-width scissor at column 22: the rectangle draws it, the
       triangle (left edge clamped up to the scissor, hence "over") not */
    uint32_t z[4] = { 22 << 2, 0, 22 << 2, 40 << 2 };
    tri_run(&r, 1, z, 0, 0, 3);
    for (unsigned y = 0; y < 8; y++) CHECK_EQ(tpix(22, y), y >= 2 && y <= 5);
    CHECK_EQ(tpix(21, 3) + tpix(23, 3), 0);
    tri_words(w, 0x08, 1, 6 << 2, 6 << 2, 2 << 2, PX(25), 0, PX(20), 0, PX(25), 0);
    tri_run(w, 4, z, 0, 0, 3);
    for (unsigned y = 0; y < 8; y++) CHECK_EQ(tpix(22, y), 0);
}

/* Independent model of the edge walker's rules (rdp.c comment; angrylion),
   in plain arithmetic on exact edge positions. Inputs keep slopes multiples
   of 8 raw (a quarter of them is exact) and x even, x within +-2048 pixels,
   so no hardware truncation or wrap is involved. Returns the image. */
static int64_t floordiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
static void model_triangle(uint8_t *out, int lmajor, int32_t yl, int32_t ym, int32_t yh, int32_t xl, int32_t dxldy,
                           int32_t xh, int32_t dxhdy, int32_t xm, int32_t dxmdy, const uint32_t sc[4],
                           unsigned field, unsigned odd) {
    memset(out, 0, TW * TH);
    int32_t k0 = yh & ~3;
    int32_t yhl = yh > (int32_t)sc[1] ? yh : (int32_t)sc[1];
    int32_t yll = yl < (int32_t)sc[3] ? yl : (int32_t)sc[3];
    for (int32_t j = yhl >> 2; j <= (yll >> 2); j++) {
        if (j < 0 || j >= TH) continue;
        int any = 0, allover = 1, allunder = 1;
        int32_t lo = 0xFFF, hi = 0;
        for (int32_t s = 0; s < 4; s++) {
            int32_t k = 4 * j + s;
            int64_t maj = xh + (int64_t)(k - k0) * (dxhdy / 4);
            int64_t mnr = k < ym ? xm + (int64_t)(k - k0) * (dxmdy / 4) : xl + (int64_t)(k - ym) * (dxldy / 4);
            int32_t px[2]; int64_t e[2] = { maj, mnr };
            for (int i = 0; i < 2; i++) {
                int64_t q = floordiv(e[i], 1 << 14);                       /* quarter pixels */
                int under = e[i] < 0 || (e[i] < PX(1024) && q < (int64_t)sc[0]);
                int64_t v = under ? (int64_t)sc[0] : q;
                int over = v >= (int64_t)sc[2];
                px[i] = (int32_t)((over ? (int64_t)sc[2] : v) >> 2);
                allover &= over; allunder &= under;
            }
            int64_t qmaj = floordiv(maj, 1 << 14), qmnr = floordiv(mnr, 1 << 14);
            int crossed = lmajor ? qmnr < qmaj : qmaj < qmnr;
            if (k < yhl || k >= yll || crossed) continue;
            any = 1;
            int32_t a = lmajor ? px[0] : px[1], b = lmajor ? px[1] : px[0];
            if (a < lo) lo = a;
            if (b > hi) hi = b;
        }
        if (!any || allover || allunder || (field && (unsigned)(j & 1) != odd)) continue;
        for (int32_t x = lo; x <= hi; x++)
            if (x >= 0 && x < TW) out[j * TW + x] = 1;
    }
}
static void test_rdp_triangle_vs_model(void) {
    static uint8_t want[TW * TH];
    unsigned drawn = 0, clipped = 0;
    for (unsigned t = 0; t < 3000; t++) {
        int lmajor = (int)rnd(2);
        int32_t yh = (int32_t)rnd(TH * 4 + 80) - 80, ym = yh + (int32_t)rnd(400), yl = ym + (int32_t)rnd(400);
        if (t % 10 == 0) ym = yl; /* flat bottom */
        if (t % 10 == 1) ym = yh; /* flat top */
        int32_t xs[3], ds[3];
        for (int i = 0; i < 3; i++) {
            xs[i] = (int32_t)(rnd(TW + 120) * 65536 + rnd(65536)) - PX(60);
            xs[i] &= ~1;
            ds[i] = ((int32_t)rnd(6 * 65536 / 8) - 3 * 65536 / 8) * 8; /* +-3 pixels/line */
        }
        if (t % 7 == 0) ds[0] = ds[1] = ds[2] = 0;
        if (t % 9 == 0) xs[rnd(3)] += PX(1100); /* beyond 1024 px; edges stay within +-2048 px: at most ~220 lines walked at 3 px/line */
        if (t % 11 == 0) { yl += 4096; if (t % 2) ym += 4096; } /* beyond line 1024 */
        uint32_t sc[4];
        if (t % 2) memcpy(sc, full_sc, sizeof sc);
        else { sc[0] = rnd((TW - 1) * 4 + 1); sc[1] = rnd(TH * 4); sc[2] = sc[0] + rnd((TW - 1) * 4 - sc[0] + 1);
               sc[3] = sc[1] + rnd(TH * 4 - sc[1] + 1); }
        unsigned field = t % 5 == 0, odd = rnd(2);
        uint64_t w[4];
        tri_words(w, 0x08, lmajor, yl, ym, yh, xs[0], ds[0], xs[1], ds[1], xs[2], ds[2]);
        tri_run(w, 4, sc, field, odd, 3);
        model_triangle(want, lmajor, yl, ym, yh, xs[0], ds[0], xs[1], ds[1], xs[2], ds[2], sc, field, odd);
        unsigned bad = 0, n = 0;
        for (unsigned y = 0; y < TH; y++)
            for (unsigned x = 0; x < TW; x++) {
                bad += (unsigned)(tpix(x, y) != want[y * TW + x]);
                n += want[y * TW + x];
            }
        if (bad) {
            printf("    triangle %u: %u pixels differ: lm %d y %d %d %d x %d/%d %d/%d %d/%d sc %u %u %u %u f%u o%u\n", t, bad, lmajor, yl, ym, yh,
                   xs[0], ds[0], xs[1], ds[1], xs[2], ds[2], sc[0], sc[1], sc[2], sc[3], field, odd);
            int shown = 0; /* print the first differing line only */
            for (unsigned y = 0; y < TH && !shown; y++) {
                unsigned d = 0, a = 0, m = 0;
                for (unsigned x = 0; x < TW; x++) { d += tpix(x, y) != want[y * TW + x]; a += (unsigned)tpix(x, y); m += want[y * TW + x]; }
                if (d) { printf("      line %u: impl %u model %u\n", y, a, m); shown = 1; }
            }
        }
        CHECK_EQ(bad, 0);
        drawn += n > 0; clipped += sc[2] < (TW - 1) * 4u && n > 0;
    }
    /* the random set must actually exercise drawing and clipping */
    CHECK_EQ(drawn > 1000, 1); /* measured: 1319 of 3000 */
    CHECK_EQ(clipped > 250, 1); /* measured: 331 */
}

/* Scissor field mode (wiki "Set Scissor": field, keep odd): only lines of
   the kept parity are drawn. A 10x10 square. */
static void test_rdp_triangle_scissor_field(void) {
    for (unsigned odd = 0; odd < 2; odd++) {
        uint64_t w[4];
        tri_words(w, 0x08, 1, 40, 40, 0, PX(9), 0, 0, 0, PX(9), 0);
        tri_run(w, 4, full_sc, 1, odd, 3);
        for (unsigned y = 0; y < 12; y++)
            for (unsigned x = 0; x < 12; x++) CHECK_EQ(tpix(x, y), y < 10 && x < 10 && (y & 1) == odd);
    }
}

/* Shade/texture/depth words (wiki: appended in that order) are skipped in
   FILL mode: 0x08-0x0F draw the same pixels. */
static void test_rdp_triangle_extra_words(void) {
    static uint8_t base[TW * 20 * 2];
    uint64_t w[22];
    for (unsigned id = 0x08; id <= 0x0F; id++) {
        for (unsigned i = 4; i < 22; i++) w[i] = 0xFFFFFFFFFFFFFFFFull;
        tri_words(w, id, 1, 40, 20, 2, PX(3), PX(1), PX(1), PX(1) / 2, PX(1), PX(2));
        unsigned n = 4 + ((id & 4) ? 8 : 0) + ((id & 2) ? 8 : 0) + ((id & 1) ? 2 : 0);
        tri_run(w, n, full_sc, 0, 0, 3);
        CHECK_EQ(rdp.commands, 6);
        if (id == 0x08) memcpy(base, ram + TIMG, sizeof base);
        else CHECK_EQ(memcmp(base, ram + TIMG, sizeof base), 0);
    }
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof base / 2; i++) n += ram16(TIMG + i * 2) != 0;
    CHECK_EQ(n > 20, 1);
}

/* Other cycle types: nothing drawn yet (counted), but the edge walker has
   run: the staircase's line 5 covers 0..5. A 4-bit image draws nothing.
   History: until step 3c-1 this also covered 1-cycle (cyc 0), drawn from
   3c-1 on; 2-cycle and COPY remain. */
static void test_rdp_triangle_not_fill_mode(void) {
    uint64_t w[4];
    tri_words(w, 0x08, 1, 32, 32, 0, PX(8), 0, 0, 0, 0, PX(1));
    /* History: covered cycles 1..2 until step 3c-2, which draws 2-cycle
       (tests "test_rdp_2cycle_*"); now COPY only. COPY draws from 3e-2 on
       (tests "test_rdp_copy_*"): the triangle copies tile 0 of the
       all-zero TMEM, so the image stays 0 (checked below); not_drawn was
       expected to be 1 until then and is now 0. */
    for (unsigned cyc = 2; cyc < 3; cyc++) {
        tri_run(w, 4, full_sc, 0, 0, cyc);
        CHECK_EQ(rdp.not_drawn, 0);
        CHECK_EQ(rdp.span[5].valid, 1);
        CHECK_EQ(rdp.span[5].rx, 0);
        CHECK_EQ(rdp.span[5].lx, 5);
        CHECK_EQ(rdp.span[8].valid, 0);
        unsigned n = 0;
        for (unsigned i = 0; i < TW * 10; i++) n += ram16(TIMG + i * 2) != 0;
        CHECK_EQ(n, 0);
    }
    reset();
    uint64_t p[7] = { c_image(0, 0, TW, TIMG), c_scissor(0, 0, TW << 2, TH << 2), c_modes(3), FILL_COLOR(0xFFFFFFFFu),
                      w[0], w[1], w[2] };
    for (unsigned i = 0; i < 7; i++) put64(ram, 0x100 + 8 * i, p[i]);
    put64(ram, 0x138, w[3]); put64(ram, 0x140, SYNC_FULL);
    run_list(0x100, 0x148);
    CHECK_EQ(irqs, 1);
    unsigned n = 0;
    for (unsigned i = 0; i < 0x400; i++) n += ram[TIMG + i] != 0;
    CHECK_EQ(n, 0);
}

/* Subscanline sample values recorded per span (angrylion): the staircase's
   line 2, subscanline s: major edge 0, minor edge (2 + s/4) pixels in 1/8
   units = 16 + 2s; sticky bit 0 clear (no fraction below 1/4). */
static void test_rdp_triangle_span_samples(void) {
    uint64_t w[4];
    tri_words(w, 0x08, 1, 32, 32, 0, PX(8), 0, 0, 0, 0, PX(1));
    tri_run(w, 4, full_sc, 0, 0, 3);
    for (unsigned s = 0; s < 4; s++) {
        CHECK_EQ(rdp.span[2].majorx[s], 0);
        CHECK_EQ(rdp.span[2].minorx[s], 16 + 2 * s);
        CHECK_EQ(rdp.span[2].invalid[s], 0);
    }
    /* an edge with a fraction below 1/4 pixel sets the sticky bit */
    tri_words(w, 0x08, 1, 32, 32, 0, PX(8), 0, 0, 0, PX(3) + 2, 0);
    tri_run(w, 4, full_sc, 0, 0, 3);
    CHECK_EQ(rdp.span[0].minorx[0], 3 * 8 + 1);
    /* subscanlines before yh are invalid: yh = line 1 + 2 quarters */
    tri_words(w, 0x08, 1, 32, 32, 6, PX(8), 0, 0, 0, PX(3), 0);
    tri_run(w, 4, full_sc, 0, 0, 3);
    CHECK_EQ(rdp.span[1].invalid[0], 1); CHECK_EQ(rdp.span[1].invalid[1], 1);
    CHECK_EQ(rdp.span[1].invalid[2], 0); CHECK_EQ(rdp.span[1].invalid[3], 0);
    CHECK_EQ(tpix(0, 0), 0); CHECK_EQ(tpix(0, 1), 1);
}

/* ---- step 3c-1: 1-cycle pipeline ------------------------------------------ */

/* SET_COMBINE_MODE with the second-cycle fields (the only ones 1-cycle uses,
   wiki); first-cycle fields 0 */
static uint64_t c_combine(unsigned a, unsigned b, unsigned c, unsigned d, unsigned aa, unsigned ab, unsigned ac, unsigned ad) {
    return 0x3Cull << 56 | (uint64_t)((a & 0xFu) << 5 | (c & 0x1Fu)) << 32 |
           ((b & 0xFu) << 24 | (aa & 7u) << 21 | (ac & 7u) << 18 | (d & 7u) << 6 | (ab & 7u) << 3 | (ad & 7u));
}
enum { OM_FORCE_BLEND = 1 << 14, OM_ALPHA_CVG_SEL = 1 << 13, OM_CVG_X_ALPHA = 1 << 12, OM_COLOR_ON_CVG = 1 << 7,
       OM_IMAGE_READ = 1 << 6, OM_AA = 1 << 3, OM_DITHER_ALPHA = 1 << 1, OM_ALPHA_COMPARE = 1 };
/* SET_OTHER_MODES, 1-cycle: blender P/A/M/B (first cycle), RGB/alpha dither,
   coverage destination, flags */
static uint64_t c_om1(unsigned p, unsigned a, unsigned m, unsigned b, unsigned rgbd, unsigned ad, unsigned cvgd, uint64_t flags) {
    return 0x2Full << 56 | (uint64_t)rgbd << 38 | (uint64_t)ad << 36 | (uint64_t)p << 30 | (uint64_t)a << 26 |
           (uint64_t)m << 22 | (uint64_t)b << 18 | (uint64_t)cvgd << 8 | flags;
}
#define PASS_OM c_om1(0, 0, 0, 0, 3, 3, 2, 0) /* blender passes the combiner color, no dither, coverage "full" */
static uint64_t c_rgba(unsigned id, uint32_t rgba) { return (uint64_t)id << 56 | rgba; }
static uint64_t c_prim(uint32_t rgba, unsigned lod_frac) { return 0x3Aull << 56 | (uint64_t)lod_frac << 32 | rgba; }

/* Image: 32-bit (size 3) or 16-bit (size 2), TW wide, at TIMG; cmds; then
   a rectangle (quarter-pixel coordinates); SYNC_FULL. reset() first unless
   keep. */
static void pipe_run(unsigned size, const uint64_t *cmds, unsigned n, uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry, int keep) {
    if (!keep) reset();
    irqs = 0;
    uint32_t a = 0x100;
    put64(ram, a, c_image(0, size, TW, TIMG)); a += 8;
    put64(ram, a, c_scissor(0, 0, (TW - 1) << 2, TH << 2)); a += 8;
    for (unsigned i = 0; i < n; i++, a += 8) put64(ram, a, cmds[i]);
    put64(ram, a, c_fillrect(ulx, uly, lrx, lry)); a += 8;
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
    CHECK_EQ(irqs, 1);
}
static uint32_t px32(unsigned x, unsigned y) { return ram32(TIMG + (y * TW + x) * 4); }
static uint16_t px16(unsigned x, unsigned y) { return ram16(TIMG + (y * TW + x) * 2); }

/* Rectangles in 1-cycle mode: coordinates exclusive on the right and lower
   edges (wiki "Fill Rectangle"); the color comes from the blender, here the
   combiner's D = PRIMITIVE. Coverage "full" (wiki) puts 7 in bits 7:5 of a
   32-bit pixel. */
static void test_rdp_1cycle_rect_edges(void) {
    uint64_t c[3] = { PASS_OM, c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x11223344u, 0) };
    pipe_run(3, c, 3, 2 << 2, 1 << 2, 6 << 2, 4 << 2, 0);
    for (unsigned y = 0; y < 6; y++)
        for (unsigned x = 0; x < 8; x++)
            CHECK_EQ(px32(x, y), (x >= 2 && x < 6 && y >= 1 && y < 4) ? 0x112233E0u : 0);
    CHECK_EQ(rdp.not_drawn, 0);
}

/* The color combiner, (A - B) * C + D (wiki "Set Combine Mode"), on random
   modes and register values, against a model written from the wiki:
   inputs per its tables ("1" is 256; COMBINED is the previous pixel's
   result in 1-cycle mode, RH#003); A, B, D are 9-bit values with
   0x180-0x1FF negative and C sign-extends from bit 8 (wiki: "C is more
   prone to overflow"; exact extension per angrylion); a rounding 0x80;
   the 9-bit result saturates 256-383 to 255 and wraps 384-511 to 0 (wiki).
   SHADE, texture, LOD fraction and NOISE inputs are not used here. Pixels
   in drawing order: left to right, top to bottom. */
static int32_t m_ext(int32_t v) { v &= 0x1FF; return v >= 0x180 ? v - 0x200 : v; }
static int32_t m_sc(int32_t v) { v &= 0x1FF; return v >= 0x100 ? v - 0x200 : v; }
static int32_t m_clamp(int32_t v) { v &= 0x1FF; return v < 256 ? v : v < 384 ? 255 : 0; }
typedef struct { int32_t prim[4], env[4], center[3], scale[3], k4, k5, lodf, comb[4]; } MState;
static int32_t m_in(const MState *m, int slot, unsigned code, int ch) { /* RGB, ch 0-2 */
    if (slot == 2) {
        switch (code) {
        case 0: return m->comb[ch]; case 3: return m->prim[ch]; case 5: return m->env[ch];
        case 6: return m->scale[ch]; case 7: return m->comb[3]; case 10: return m->prim[3];
        case 12: return m->env[3]; case 14: return m->lodf; case 15: return m->k5; default: return 0;
        }
    }
    switch (code) {
    case 0: return m->comb[ch]; case 3: return m->prim[ch]; case 5: return m->env[ch];
    case 6: return slot == 1 ? m->center[ch] : 256;
    case 7: return slot == 1 ? m->k4 : 0;
    default: return 0;
    }
}
static int32_t m_ain(const MState *m, int slot, unsigned code) {
    if (slot == 2) return code == 3 ? m->prim[3] : code == 5 ? m->env[3] : code == 6 ? m->lodf : 0;
    return code == 0 ? m->comb[3] : code == 3 ? m->prim[3] : code == 5 ? m->env[3] : code == 6 ? 256 : 0;
}
static void test_rdp_1cycle_combiner_vs_model(void) {
    static const unsigned abd[] = { 0, 3, 5, 6, 7, 8 }, cc[] = { 0, 3, 5, 6, 7, 10, 12, 14, 15, 16, 31 };
    static const unsigned aabd[] = { 0, 3, 5, 6, 7 }, ac[] = { 3, 5, 6, 7 };
    unsigned checked = 0, saturated = 0, wrapped = 0;
    for (unsigned t = 0; t < 400; t++) {
        unsigned a = abd[rnd(6)], b = abd[rnd(6)], c = cc[rnd(11)], d = abd[rnd(5)] & 7u;
        if (a == 7) a = 8; /* A = 7 is NOISE: test_rdp_1cycle_noise */
        unsigned aa = aabd[rnd(5)], ab = aabd[rnd(5)], acc = ac[rnd(4)], ad = aabd[rnd(5)];
        if (d == 7 && rnd(2)) d = 6;
        MState m;
        memset(&m, 0, sizeof m);
        uint32_t prim = rnd(0x10000) << 16 | rnd(0x10000), env = rnd(0x10000) << 16 | rnd(0x10000);
        for (int i = 0; i < 4; i++) { m.prim[i] = (int32_t)((prim >> (24 - 8 * i)) & 0xFF); m.env[i] = (int32_t)((env >> (24 - 8 * i)) & 0xFF); }
        for (int i = 0; i < 3; i++) { m.center[i] = (int32_t)rnd(256); m.scale[i] = (int32_t)rnd(256); }
        m.k4 = (int32_t)rnd(512); m.k5 = (int32_t)rnd(512); m.lodf = (int32_t)rnd(256);
        uint64_t cmds[8] = {
            PASS_OM, c_combine(a, b, c, d, aa, ab, acc, ad), c_prim(prim, (unsigned)m.lodf), c_rgba(0x3B, env),
            0x2Bull << 56 | (uint64_t)m.center[0] << 8 | (uint64_t)m.scale[0],
            0x2Aull << 56 | (uint64_t)m.center[1] << 24 | (uint64_t)m.scale[1] << 16 | (uint64_t)m.center[2] << 8 | (uint64_t)m.scale[2],
            0x2Cull << 56 | (uint64_t)m.k4 << 9 | (uint64_t)m.k5, SYNC_PIPE };
        pipe_run(3, cmds, 8, 0, 0, 4 << 2, 2 << 2, 0);
        unsigned bad = 0;
        for (unsigned y = 0; y < 2; y++)
            for (unsigned x = 0; x < 5; x++) { /* x = 4: see below */
                int32_t out[4];
                for (int ch = 0; ch < 3; ch++) {
                    int32_t v = ((m_ext(m_in(&m, 0, a, ch)) - m_ext(m_in(&m, 1, b, ch))) * m_sc(m_in(&m, 2, c, ch)) +
                                 m_ext(m_in(&m, 3, d, ch)) * 256 + 0x80) & 0x1FFFF;
                    out[ch] = m_clamp(v >> 8);
                    saturated += (v >> 8) >= 256 && (v >> 8) < 384;
                    wrapped += (v >> 8) >= 384;
                    m.comb[ch] = v >> 8;
                }
                m.comb[3] = (((m_ext(m_ain(&m, 0, aa)) - m_ext(m_ain(&m, 1, ab))) * m_sc(m_ain(&m, 2, acc)) +
                              m_ext(m_ain(&m, 3, ad)) * 256 + 0x80) >> 8) & 0x1FF;
                /* the pixel under the exclusive right edge (x = 4) belongs to
                   the span but has no coverage: it goes through the combiner
                   (so the next pixel's COMBINED is its result) and is not
                   written (angrylion: spans are processed whole) */
                uint32_t want = x == 4 ? 0 : (uint32_t)out[0] << 24 | (uint32_t)out[1] << 16 | (uint32_t)out[2] << 8 | 0xE0u;
                bad += px32(x, y) != want;
                checked++;
            }
        if (bad) printf("    combine %u: %u %u %u %u / %u %u %u %u: %u bad\n", t, a, b, c, d, aa, ab, acc, ad, bad);
        CHECK_EQ(bad, 0);
    }
    CHECK_EQ(checked, 4000);
    CHECK_EQ(saturated > 50, 1);
    CHECK_EQ(wrapped > 50, 1);
}

/* Wiki: "The 1 input is valued at 256, not 255", and the overflow rule,
   on hand values: D = 1 gives 256 -> 255; (1 - 0) * PRIM_ALPHA + 0 with
   alpha 0x80 gives 128; (1 - 0) * K5 with K5 = 0x100 (C sign-extends:
   -256) gives -256 -> 0x100 after wrap of the 9-bit value 256 - 512... */
static void test_rdp_1cycle_combiner_wiki_values(void) {
    /* D = 1 */
    uint64_t c1[2] = { PASS_OM, c_combine(15, 15, 31, 6, 7, 7, 7, 6) };
    pipe_run(3, c1, 2, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0), 0xFFFFFFE0u);
    /* (1 - 0) * PRIM_ALPHA(0x80) + 0 = 256 * 128 / 256 = 128 */
    uint64_t c2[3] = { PASS_OM, c_combine(6, 8, 10, 7, 7, 7, 7, 7), c_prim(0x00000080u, 0) };
    pipe_run(3, c2, 3, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0), 0x808080E0u);
    /* (PRIM - ENV) * 1.0-ish (PRIM_ALPHA 0xFF) + ENV: 255/256 of the way:
       r: (200 - 100) * 255 + 100 * 256 + 128 = 51228 -> 200 */
    uint64_t c3[4] = { PASS_OM, c_combine(3, 5, 10, 5, 7, 7, 7, 7), c_prim(0xC80000FFu, 0), c_rgba(0x3B, 0x64000000u) };
    pipe_run(3, c3, 4, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0) >> 24, 200);
    /* overflow (wiki): PRIM + PRIM: D = ENV 200, A = PRIM 200, B = 0, C =
       PRIM_ALPHA 0xFF: 200*255/256 + 200 = 399 (+round) -> 384-511 -> 0;
       with ENV 100: 299 -> 255 */
    uint64_t c4[4] = { PASS_OM, c_combine(3, 8, 10, 5, 7, 7, 7, 7), c_prim(0xC80000FFu, 0), c_rgba(0x3B, 0xC8000000u) };
    pipe_run(3, c4, 4, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0) >> 24, 0);
    c4[3] = c_rgba(0x3B, 0x64000000u);
    pipe_run(3, c4, 4, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0) >> 24, 255);
}

/* COMBINED in 1-cycle mode reads the previous pixel's result (wiki RH#003):
   after a rectangle with D = PRIM, one with D = COMBINED repeats it. Also
   the uncovered pixel under a span's exclusive right edge is combined (see
   the combiner test): a rectangle 0..2 run with D = PRIM leaves PRIM. */
static void test_rdp_1cycle_combined_previous_pixel(void) {
    uint64_t c1[3] = { PASS_OM, c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x5A6B7C80u, 0) };
    pipe_run(3, c1, 3, 0, 0, 2 << 2, 1 << 2, 0);
    uint64_t c2[3] = { SYNC_PIPE, c_combine(15, 15, 31, 0, 7, 7, 7, 0), c_prim(0, 0) };
    pipe_run(3, c2, 3, 0, 1 << 2, 4 << 2, 3 << 2, 1);
    for (unsigned y = 1; y < 3; y++)
        for (unsigned x = 0; x < 4; x++) CHECK_EQ(px32(x, y), 0x5A6B7CE0u);
}

/* Blender (wiki: P*A + M*B; inputs per its tables), force_blend so no
   division: random P/M (blend, fog colors) and A (fog alpha) with B = 1-A,
   1.0, 0, against the integer form (angrylion: A and B truncated to 5
   bits, B + 1 as weight, sum >> 5) and within 1/32 of full scale of the
   real-valued formula. */
static void test_rdp_1cycle_blender_force(void) {
    unsigned maxerr = 0;
    for (unsigned t = 0; t < 300; t++) {
        uint32_t bl = rnd(0x10000) << 16 | rnd(0x10000), fog = rnd(0x10000) << 16 | rnd(0x10000);
        unsigned bsel = t % 3 == 0 ? 0 : t % 3 == 1 ? 2 : 3; /* 1-A, 1.0, 0 */
        uint64_t c[4] = { c_om1(2, 1, 3, bsel, 3, 3, 2, OM_FORCE_BLEND), c_combine(15, 15, 31, 7, 7, 7, 7, 7),
                          c_rgba(0x39, bl), c_rgba(0x38, fog) };
        pipe_run(3, c, 4, 0, 0, 1 << 2, 1 << 2, 0);
        int32_t A = (int32_t)(fog & 0xFF), B = bsel == 0 ? (~A & 0xFF) : bsel == 2 ? 0xFF : 0;
        for (int ch = 0; ch < 3; ch++) {
            int32_t P = (int32_t)((bl >> (24 - 8 * ch)) & 0xFF), M = (int32_t)((fog >> (24 - 8 * ch)) & 0xFF);
            int32_t want = ((P * (A >> 3) + M * ((B >> 3) + 1)) >> 5) & 0xFF;
            int32_t got = (int32_t)((px32(0, 0) >> (24 - 8 * ch)) & 0xFF);
            CHECK_EQ(got, want);
            double real = P * (A / 255.0) + M * (B / 255.0);
            if (real <= 255) {
                double e = got - real; if (e < 0) e = -e;
                if ((unsigned)e > maxerr) maxerr = (unsigned)e;
            }
        }
    }
    CHECK_EQ(maxerr <= 16, 1); /* 5-bit weights: up to 2 * 255/32 */
}

/* Edge-pixel blending divides by A + B (wiki: (p*a + m*b) / (a + b) when
   anti-aliasing without force_blend). Through real edge pixels: a 1-cycle
   rectangle whose right edge is at x + 0.5 half-covers its last pixel
   (cvg 4, angrylion's coverage; checked by the coverage tests below);
   memory coverage 0 (image read on, low byte 0), so the coverage does not
   overflow and the pixel is blended with division. P = blend color, A = fog
   alpha, M = memory color, B = 1-A / 1.0 / 0. The divider (angrylion's
   hardware model) against exact division of the same 5-bit-weight sum:
   at most 1 apart where A + B <= 1 (divisor <= 32), the dividend fits 11
   bits after >> 2 and the quotient 8 bits. */
static void test_rdp_1cycle_blend_divider(void) {
    unsigned n = 0, worst = 0, skipped = 0;
    for (unsigned t = 0; t < 600; t++) {
        uint32_t bl = rnd(0x10000) << 16 | rnd(0x10000), fog = rnd(0x10000) << 16 | rnd(0x10000);
        uint32_t mem = (rnd(0x10000) << 16 | rnd(0x10000)) & 0xFFFFFF00u; /* coverage bits 0 */
        unsigned bsel = t % 3 == 0 ? 0 : t % 3 == 1 ? 2 : 3;
        reset();
        for (unsigned i = 0; i < 4; i++) ram[TIMG + 4 * 4 + i] = (uint8_t)(mem >> (24 - 8 * i));
        uint64_t c[4] = { c_om1(2, 1, 1, bsel, 3, 3, 0, OM_AA | OM_IMAGE_READ), c_combine(15, 15, 31, 7, 7, 7, 7, 7),
                          c_rgba(0x39, bl), c_rgba(0x38, fog) };
        pipe_run(3, c, 4, 4 << 2, 0, (4 << 2) | 2, 1 << 2, 1);
        int32_t A = (int32_t)(fog & 0xFF), B = bsel == 0 ? (~A & 0xFF) : bsel == 2 ? 0xFF : 0;
        int32_t b1 = A >> 3, b2 = B >> 3, den = (b1 & ~3) + (b2 & ~3) + 4;
        for (int ch = 0; ch < 3; ch++) {
            int32_t P = (int32_t)((bl >> (24 - 8 * ch)) & 0xFF), M = (int32_t)((mem >> (24 - 8 * ch)) & 0xFF);
            int32_t num = P * b1 + M * (b2 + 1);
            if (num >= 0x2000 || num / den > 255 || den > 32) { skipped++; continue; }
            int32_t got = (int32_t)((px32(4, 0) >> (24 - 8 * ch)) & 0xFF), want = num / den;
            unsigned e = (unsigned)(got > want ? got - want : want - got);
            if (e > worst) worst = e;
            n++;
        }
        CHECK_EQ((px32(4, 0) >> 5) & 7u, 4); /* written; clamp mode: 4 + 0 */
    }
    CHECK_EQ(worst <= 1, 1);
    CHECK_EQ(n > 500, 1);
    (void)skipped;
    /* Beyond A + B = 1 (divisor > 32) angrylion's divider model departs
       from division (NOT FROM THE WIKI, hardware unknown): one value pinned
       from that model, P 197 M 156, A >> 3 = 14, B = 1.0: 1937 / 11 -> 181
       (exact: 176). */
    reset();
    for (unsigned i = 0; i < 3; i++) ram[TIMG + 4 * 4 + i] = 156;
    uint64_t c[4] = { c_om1(2, 1, 1, 2, 3, 3, 0, OM_AA | OM_IMAGE_READ), c_combine(15, 15, 31, 7, 7, 7, 7, 7),
                      c_rgba(0x39, 0xC5C5C5FFu), c_rgba(0x38, 0x00000070u) };
    pipe_run(3, c, 4, 4 << 2, 0, (4 << 2) | 2, 1 << 2, 1);
    CHECK_EQ(px32(4, 0) >> 24, 181);
}

/* Shade (wiki "Optional Shading Properties"): r g b a at (xh, floor(yh)),
   d/dx per pixel, d/de per line along the major edge. A left-major
   triangle with vertical edges (major x = 2, minor x = 10, lines 1-5): its
   pixels 2..9 (the minor edge at exactly 10 covers no sample of pixel 10),
   interior so no coverage correction: shade = start + dx*(x-2) + de*(y-1),
   clamped like any 9-bit color (wiki). */
static void shade_words(uint64_t *w, const int32_t v[4], const int32_t dx[4], const int32_t de[4], const int32_t dy[4]) {
    const int32_t *src[4] = { v, dx, de, dy };
    uint64_t ints[4], fracs[4];
    for (int k = 0; k < 4; k++) {
        ints[k] = fracs[k] = 0;
        for (int c = 0; c < 4; c++) {
            ints[k] |= (uint64_t)(((uint32_t)src[k][c] >> 16) & 0xFFFFu) << (48 - 16 * c);
            fracs[k] |= (uint64_t)((uint32_t)src[k][c] & 0xFFFFu) << (48 - 16 * c);
        }
    }
    w[0] = ints[0]; w[1] = ints[1]; w[2] = fracs[0]; w[3] = fracs[1];
    w[4] = ints[2]; w[5] = ints[3]; w[6] = fracs[2]; w[7] = fracs[3];
}
static void test_rdp_1cycle_shade(void) {
    for (unsigned t = 0; t < 60; t++) {
        int32_t v[4], dx[4], de[4];
        for (int c = 0; c < 4; c++) {
            v[c] = (int32_t)rnd(256) << 16;
            dx[c] = ((int32_t)rnd(81) - 40) * 32768; /* +-20, halves */
            de[c] = ((int32_t)rnd(41) - 20) * 65536;
        }
        if (t == 0) { v[0] = 200 << 16; dx[0] = 30 << 16; de[0] = 0; } /* walks past 255 and 384 */
        uint64_t w[12];
        tri_words(w, 0x0C, 1, 6 << 2, 6 << 2, 1 << 2, PX(10), 0, PX(2), 0, PX(10), 0);
        shade_words(w + 4, v, dx, de, de);
        reset();
        uint32_t a = 0x100;
        uint64_t pre[4] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2), PASS_OM,
                            c_combine(15, 15, 31, 4, 7, 7, 7, 4) };
        for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 12; i++, a += 8) put64(ram, a, w[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        unsigned bad = 0;
        for (unsigned y = 0; y < 7; y++)
            for (unsigned x = 0; x < 12; x++) {
                uint32_t want = 0;
                if (y >= 1 && y <= 5 && x >= 2 && x <= 9) {
                    int32_t ch[3];
                    for (int c = 0; c < 3; c++) {
                        int64_t val = (int64_t)v[c] + (int64_t)dx[c] * (int32_t)(x - 2) + (int64_t)de[c] * (int32_t)(y - 1);
                        ch[c] = m_clamp((int32_t)(val >> 16));
                    }
                    want = (uint32_t)ch[0] << 24 | (uint32_t)ch[1] << 16 | (uint32_t)ch[2] << 8 | 0xE0u;
                }
                bad += px32(x, y) != want;
            }
        if (bad) printf("    shade %u: %u bad\n", t, bad);
        CHECK_EQ(bad, 0);
    }
}

/* Dither (wiki "Set Other Modes": RGB modes magic square 0, Bayer 1, the
   matrices indexed by x, y mod 4): a channel moves up to the next multiple
   of 8 where its low 3 bits exceed the matrix value (angrylion's rule),
   so for low bits l the pixel is rounded up exactly where matrix < l. */
static void test_rdp_1cycle_dither_matrices(void) {
    static const uint8_t mat[2][16] = { { 0, 6, 1, 7, 4, 2, 5, 3, 3, 5, 2, 4, 7, 1, 6, 0 },
                                        { 0, 4, 1, 5, 4, 0, 5, 1, 3, 7, 2, 6, 7, 3, 6, 2 } };
    static const int32_t col[3] = { 0x44, 0x41, 0x47 };
    for (unsigned mode = 0; mode < 2; mode++) {
        uint64_t c[3] = { c_om1(0, 0, 0, 0, mode, 3, 2, 0), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x444147FFu, 0) };
        pipe_run(3, c, 3, 0, 0, 8 << 2, 8 << 2, 0);
        for (unsigned y = 0; y < 8; y++)
            for (unsigned x = 0; x < 8; x++) {
                unsigned m = mat[mode][(y & 3) * 4 + (x & 3)];
                uint32_t want = 0xE0;
                for (int ch = 0; ch < 3; ch++)
                    want |= (uint32_t)(m < (unsigned)(col[ch] & 7) ? 0x48 : col[ch]) << (24 - 8 * ch);
                CHECK_EQ(px32(x, y), want);
            }
    }
    /* noise (mode 2): each channel independently either kept or rounded up
       (wiki: "the random sample is different per color channel") */
    uint64_t c[3] = { c_om1(0, 0, 0, 0, 2, 3, 2, 0), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x444444FFu, 0) };
    pipe_run(3, c, 3, 0, 0, 8 << 2, 8 << 2, 0);
    unsigned ups = 0, differ = 0;
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) {
            uint32_t p = px32(x, y);
            for (int ch = 0; ch < 3; ch++) {
                uint32_t v = (p >> (24 - 8 * ch)) & 0xFF;
                CHECK_EQ(v == 0x44 || v == 0x48, 1);
                ups += v == 0x48;
            }
            differ += ((p >> 24) & 0xFF) != ((p >> 16) & 0xFF);
        }
    CHECK_EQ(ups > 20 && ups < 172, 1);
    CHECK_EQ(differ > 0, 1);
    /* 255 stays 255; 250 (low bits 2) rounds up to 255, not 256 */
    uint64_t c2[3] = { c_om1(0, 0, 0, 0, 1, 3, 2, 0), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0xFAFFFAFFu, 0) };
    pipe_run(3, c2, 3, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0), 0xFFFFFFE0u); /* Bayer (0,0) = 0 < 2 */
}

/* Alpha dither (wiki alpha modes: 0 same pattern as RGB, 1 inverse, 3 off),
   seen through the blender: force blend P = white blend color, A = CC
   alpha, M = 0, B = 0 gives 255 * (alpha >> 3) >> 5; CC alpha 0x47 + the
   dither value reaches the next 8 (output 71) iff the value is >= 1; the
   output then gets the RGB dither (magic square, which alpha modes 0 and 1
   follow). */
static void test_rdp_1cycle_alpha_dither(void) {
    static const uint8_t magic[16] = { 0, 6, 1, 7, 4, 2, 5, 3, 3, 5, 2, 4, 7, 1, 6, 0 };
    for (unsigned am = 0; am < 4; am++) {
        if (am == 2) continue;
        uint64_t c[3] = { c_om1(2, 0, 0, 3, 3 * 0, am, 2, OM_FORCE_BLEND), c_combine(15, 15, 31, 7, 7, 7, 7, 3), c_prim(0x00000047u, 0) };
        c[0] = c_om1(2, 0, 0, 3, 0, am, 2, OM_FORCE_BLEND);
        uint64_t all[4] = { c[0], c[1], c[2], c_rgba(0x39, 0xFFFFFFFFu) };
        pipe_run(3, all, 4, 0, 0, 4 << 2, 4 << 2, 0);
        for (unsigned y = 0; y < 4; y++)
            for (unsigned x = 0; x < 4; x++) {
                unsigned m = magic[y * 4 + x], d = am == 0 ? m : am == 1 ? (~m & 7u) : 0;
                unsigned base = d >= 1 ? 71u : 63u;
                /* RGB dither (magic, as alpha modes 0/1 follow it) then
                   rounds the output itself: up where m < its low bits */
                unsigned want = m < (base & 7u) ? (base & 0xF8u) + 8 : base;
                CHECK_EQ(px32(x, y) >> 24, want);
            }
    }
}

/* Coverage (angrylion's sample pattern; the wiki gives only the modes): 8
   samples per pixel, two per quarter-line at quarter positions 0 and 2 on
   even quarter-lines, 1 and 3 on odd ones. A left edge at fraction f
   covers the samples at positions >= ceil(4f); a right edge, those below
   ceil(4f). Written as coverage - 1 in "wrap" mode with no image read
   (memory coverage reads 7). */
static void test_rdp_1cycle_coverage_values(void) {
    for (unsigned e = 0; e < 8; e++) {
        /* left-major triangle, major (left) edge at 3 + e/8, right edge 7 */
        uint64_t w[4];
        tri_words(w, 0x08, 1, 1 << 2, 1 << 2, 0, PX(7), 0, PX(3) + (int32_t)e * 0x2000, 0, PX(7), 0);
        reset();
        uint32_t a = 0x100;
        uint64_t pre[4] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2),
                            c_om1(0, 0, 0, 0, 3, 3, 1, OM_AA), c_combine(15, 15, 31, 6, 7, 7, 7, 6) };
        for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, w[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        unsigned c = (e + 1) / 2, n = 0; /* ceil(4f) with f = e/8, from eighths */
        for (unsigned row = 0; row < 4; row++)
            for (unsigned p = row & 1; p < 4; p += 2) n += p >= c;
        if (n == 0) CHECK_EQ(px32(3, 0), 0);
        else CHECK_EQ((px32(3, 0) >> 5) & 7u, (n - 1) & 7u);
        CHECK_EQ((px32(4, 0) >> 5) & 7u, 7); /* interior: 8 - 1 */
        /* right edge at 5 + e/8 (rectangle: exclusive right edge) */
        uint64_t c2[2] = { c_om1(0, 0, 0, 0, 3, 3, 1, OM_AA), c_combine(15, 15, 31, 6, 7, 7, 7, 6) };
        pipe_run(3, c2, 2, 2 << 2, 0, (5 << 2) | (e >> 1), 1 << 2, 0);
        unsigned m = 0;
        for (unsigned row = 0; row < 4; row++)
            for (unsigned p = row & 1; p < 4; p += 2) m += p < (e >> 1);
        if (m == 0) CHECK_EQ(px32(5, 0), 0);
        else CHECK_EQ((px32(5, 0) >> 5) & 7u, (m - 1) & 7u);
    }
}

/* Coverage destination modes (wiki): clamp, wrap, full, save, on interior
   pixels (coverage 8) over memory coverage m (image read on, 32-bit low
   byte m << 5), without blending: clamp writes coverage - 1 when not
   blending (angrylion; the wiki describes the blended sum) = 7; wrap
   (8 + m) mod 8 = m; full 7; save m. */
static void test_rdp_1cycle_coverage_dest(void) {
    for (unsigned mode = 0; mode < 4; mode++)
        for (unsigned m = 0; m < 8; m++) {
            reset();
            ram[TIMG + 3] = (uint8_t)(m << 5);
            /* a color with blue 0 so coverage spilling past 3 bits shows */
            uint64_t c[3] = { c_om1(0, 0, 0, 0, 3, 3, mode, OM_IMAGE_READ), c_combine(15, 15, 31, 3, 7, 7, 7, 6), c_prim(0x123400FFu, 0) };
            pipe_run(3, c, 3, 0, 0, 1 << 2, 1 << 2, 1);
            unsigned want = mode == 0 ? 7 : mode == 1 ? m : mode == 2 ? 7 : m;
            CHECK_EQ(px32(0, 0), 0x12340000u | want << 5);
        }
    /* save without image read acts like full (wiki hazard): memory
       coverage reads 7 */
    reset();
    uint64_t c[2] = { c_om1(0, 0, 0, 0, 3, 3, 3, 0), c_combine(15, 15, 31, 6, 7, 7, 7, 6) };
    pipe_run(3, c, 2, 0, 0, 1 << 2, 1 << 2, 1);
    CHECK_EQ(px32(0, 0) & 0xFFu, 0xE0u);
}

/* 16-bit images (wiki: RGBA 5551 color image; coverage in the low bit plus
   RDRAM's two hidden bits, angrylion): write r/g/b 5 bits each and
   coverage bit 2 in bit 0, coverage bits 1:0 hidden; reading back gives
   memory coverage from them. Sequence: wrap over memory coverage 0 -> 0;
   then clamp, AA, no blend (coverage overflows: 8 + 0) -> 7; then wrap over
   7 -> 7. */
static void test_rdp_1cycle_16bit_and_hidden_bits(void) {
    reset();
    uint64_t c1[3] = { c_om1(0, 0, 0, 0, 3, 3, 1, OM_IMAGE_READ), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x8844CCFFu, 0) };
    pipe_run(2, c1, 3, 0, 0, 1 << 2, 1 << 2, 1);
    CHECK_EQ(px16(0, 0), (0x88 >> 3) << 11 | (0x44 >> 3) << 6 | (0xCC >> 3) << 1);
    CHECK_EQ(hid[TIMG / 2], 0);
    uint64_t c2[3] = { c_om1(0, 0, 0, 0, 3, 3, 0, OM_IMAGE_READ | OM_AA), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x8844CCFFu, 0) };
    pipe_run(2, c2, 3, 0, 0, 1 << 2, 1 << 2, 1);
    CHECK_EQ(px16(0, 0) & 1u, 1);
    CHECK_EQ(hid[TIMG / 2], 3);
    pipe_run(2, c1, 3, 0, 0, 1 << 2, 1 << 2, 1);
    CHECK_EQ(px16(0, 0) & 1u, 1);
    CHECK_EQ(hid[TIMG / 2], 3);
    /* memory color from a 16-bit pixel: 5 bits shifted up (P = memory) */
    reset();
    ram[TIMG] = 0x8C; ram[TIMG + 1] = 0x63; /* r 10001 g 10001 b 10001 a 1 */
    uint64_t c3[2] = { c_om1(1, 0, 0, 0, 3, 3, 1, OM_IMAGE_READ), c_combine(15, 15, 31, 7, 7, 7, 7, 7) }; /* wrap */
    pipe_run(2, c3, 2, 0, 0, 1 << 2, 1 << 2, 1); /* the pixel over itself */
    CHECK_EQ(px16(0, 0), 0x8C63);
    /* clean hidden bits read as bit 0 repeated: pixel 0x8C63 has bit 0 = 1
       -> memory coverage 7 -> wrap with 8 gives 7 */
    CHECK_EQ(hid[TIMG / 2], 3);
    /* IA 16-bit (format 3 here: not RGBA): intensity r in bits 15:8,
       coverage in 7:5 */
    reset();
    uint64_t c4[4] = { 0x3Full << 56 | 3ull << 53 | 2ull << 51 | (uint64_t)(TW - 1) << 32 | TIMG,
                       c_om1(0, 0, 0, 0, 3, 3, 2, 0), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x9A0000FFu, 0) };
    pipe_run(2, c4, 4, 0, 0, 1 << 2, 1 << 2, 1);
    CHECK_EQ(px16(0, 0), 0x9AE0);
}

/* Alpha compare (wiki: pixels below the threshold, the blend color's alpha,
   are not written); with dither_alpha_en a random threshold
   (NOT FROM HARDWARE: angrylion's generator), so only statistics. */
static void test_rdp_1cycle_alpha_compare(void) {
    for (unsigned t = 0; t < 100; t++) {
        uint32_t al = rnd(256), th = rnd(256);
        uint64_t c[4] = { c_om1(0, 0, 0, 0, 3, 3, 2, OM_ALPHA_COMPARE), c_combine(15, 15, 31, 6, 7, 7, 7, 3),
                          c_prim(al, 0), c_rgba(0x39, th) };
        pipe_run(3, c, 4, 0, 0, 1 << 2, 1 << 2, 0);
        CHECK_EQ(px32(0, 0), al >= th ? 0xFFFFFFE0u : 0);
    }
    uint64_t c[3] = { c_om1(0, 0, 0, 0, 3, 3, 2, OM_ALPHA_COMPARE | OM_DITHER_ALPHA), c_combine(15, 15, 31, 6, 7, 7, 7, 3), c_prim(0x80, 0) };
    pipe_run(3, c, 3, 0, 0, 16 << 2, 8 << 2, 0);
    unsigned n = 0;
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 16; x++) n += px32(x, y) != 0;
    CHECK_EQ(n > 32 && n < 96, 1);
}

/* color_on_cvg (wiki: write the blender output only if coverage overflowed,
   otherwise the M input verbatim): memory coverage 0 (image read); the
   interior pixel overflows (8 + 0) -> P (blend color); the half-covered
   last pixel does not -> M (fog color). */
static void test_rdp_1cycle_color_on_cvg(void) {
    /* A = fog alpha 0x88, so blending the edge pixel would not give M */
    uint64_t c[4] = { c_om1(2, 1, 3, 0, 3, 3, 2, OM_COLOR_ON_CVG | OM_IMAGE_READ | OM_AA), c_combine(15, 15, 31, 7, 7, 7, 7, 7),
                      c_rgba(0x39, 0x11223344u), c_rgba(0x38, 0x55667788u) };
    pipe_run(3, c, 4, 0, 0, (1 << 2) | 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0) & 0xFFFFFF00u, 0x11223300u);
    CHECK_EQ(px32(1, 0) & 0xFFFFFF00u, 0x55667700u);
}

/* Coverage as alpha (wiki alpha_cvg_select, cvg_x_alpha), seen through the
   blender as in the alpha dither test: interior pixel coverage 8 -> 256,
   capped at 255 -> 247; half-covered pixel 4 -> 128 -> 127; times CC alpha
   0x80: (0x80 * 8 + 4) >> 3 = 128 -> 127. */
static void test_rdp_1cycle_coverage_alpha(void) {
    uint64_t c[4] = { c_om1(2, 0, 0, 3, 3, 3, 2, OM_FORCE_BLEND | OM_ALPHA_CVG_SEL | OM_AA), c_combine(15, 15, 31, 7, 7, 7, 7, 3),
                      c_prim(0x80, 0), c_rgba(0x39, 0xFFFFFFFFu) };
    pipe_run(3, c, 4, 0, 0, (1 << 2) | 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0) >> 24, 247);
    CHECK_EQ(px32(1, 0) >> 24, 127);
    c[0] = c_om1(2, 0, 0, 3, 3, 3, 2, OM_FORCE_BLEND | OM_ALPHA_CVG_SEL | OM_CVG_X_ALPHA | OM_AA);
    pipe_run(3, c, 4, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0) >> 24, 127);
}

/* NOISE (wiki: 9-bit, top 3 bits random, bottom 6 = 0x20): (NOISE - 0) *
   PRIM_ALPHA(0xFF) + 0 gives one of eight values, the same in r, g, b;
   several of them over 128 pixels. Which value a pixel gets is NOT FROM
   HARDWARE (angrylion's generator). */
static void test_rdp_1cycle_noise(void) {
    uint64_t c[3] = { PASS_OM, c_combine(7, 8, 10, 7, 7, 7, 7, 7), c_prim(0xFF, 0) };
    pipe_run(3, c, 3, 0, 0, 16 << 2, 8 << 2, 0);
    unsigned seen = 0;
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 16; x++) {
            uint32_t p = px32(x, y), r = p >> 24;
            CHECK_EQ((p >> 16) & 0xFF, r);
            CHECK_EQ((p >> 8) & 0xFF, r);
            int ok = 0;
            for (int32_t k = 0; k < 8; k++) {
                int32_t v = m_clamp((((m_ext(k << 6 | 0x20)) * 255 + 0x80) & 0x1FFFF) >> 8);
                if ((uint32_t)v == r) { ok = 1; seen |= 1u << k; }
            }
            CHECK_EQ(ok, 1);
        }
    unsigned n = 0;
    for (int k = 0; k < 8; k++) n += (seen >> k) & 1u;
    CHECK_EQ(n >= 4, 1);
}

/* Chroma key (wiki "Set Key R/GB", key_en): the color written is the
   combiner's A input; the alpha is the keying result (angrylion's
   arithmetic, NOT FROM THE WIKI: per channel width << 4 minus the
   combiner's 17-bit result, which includes the 0x80 rounding, the minimum
   of the three, 0..255). PRIM at the key center, scale 0, width 8 (0.5):
   128 - 128 = 0 -> alpha 0; width 16: 256 - 128 = 128. Alpha seen through
   the blender. */
static void test_rdp_1cycle_chroma_key(void) {
    for (unsigned wdt = 8; wdt <= 16; wdt += 8) {
        uint64_t c[6] = { c_om1(2, 0, 0, 3, 3, 3, 2, OM_FORCE_BLEND | (1ull << 40)), c_combine(3, 6, 6, 7, 7, 7, 7, 3),
                          c_prim(0x406080FFu, 0), c_rgba(0x39, 0xFFFFFFFFu),
                          0x2Bull << 56 | (uint64_t)wdt << 16 | 0x40ull << 8,
                          0x2Aull << 56 | (uint64_t)wdt << 44 | (uint64_t)wdt << 32 | 0x60ull << 24 | 0x80ull << 8 };
        pipe_run(3, c, 6, 0, 0, 1 << 2, 1 << 2, 0);
        /* blender: P = 255 weighted a >> 3, M = the pixel color (here PRIM
           r 0x40) weighted (B >> 3) + 1 = 1 even for B = 0 (angrylion's
           integer form; the wiki's m*b would be 0): (255 * (a >> 3) + 0x40) >> 5 */
        CHECK_EQ(px32(0, 0) >> 24, wdt == 8 ? (0x40u >> 5) : ((255u * 16 + 0x40) >> 5));
        /* the color itself (blender P = combiner color) is A = PRIM */
        c[0] = c_om1(0, 0, 0, 0, 3, 3, 2, 1ull << 40);
        pipe_run(3, c, 6, 0, 0, 1 << 2, 1 << 2, 0);
        CHECK_EQ(px32(0, 0), 0x406080E0u);
    }
}

/* For the "not yet" tests whose last marker was Z (drawn from step 3f):
   the same primitive drawn with the Z bits zbits and a depth image at
   ZMARK of 0xFFFF halfwords (the maximum depth, angrylion z_decompress:
   every comparator passes) must count nothing in not_drawn and draw
   exactly what it draws without Z (an image window 10x4 at TIMG, bpp
   bytes per pixel); with Z update its first pixel's depth becomes the
   rectangle's z 0 (stored 0x0000; dz encodes 0). run() draws after the
   caller's setup; it must not reset. */
static void tex_draw(const uint64_t *cmds, unsigned n);
enum { ZMARK = 0xF000 };
static uint64_t zmark_bits, zm_cmds[8];
static unsigned zm_n, zm_size, zm_tex;
static uint32_t zm_rect[4];
static void zm_run(void) { /* zm_cmds[0] is the other-modes word */
    uint64_t c[8];
    memcpy(c, zm_cmds, sizeof c);
    c[0] |= zmark_bits;
    if (zm_tex) tex_draw(c, zm_n);
    else pipe_run(zm_size, c, zm_n, zm_rect[0], zm_rect[1], zm_rect[2], zm_rect[3], 1);
}
static void zmark_check(const uint64_t *cmds, unsigned n, unsigned size, int tex, uint32_t lrx, uint32_t lry, uint64_t zbits) {
    unsigned bpp = size == 3 ? 4 : size == 2 ? 2 : 1;
    uint8_t want[4][40];
    memcpy(zm_cmds, cmds, n * sizeof *cmds);
    zm_n = n; zm_size = size; zm_tex = (unsigned)tex;
    zm_rect[0] = 0; zm_rect[1] = 0; zm_rect[2] = lrx; zm_rect[3] = lry;
    reset();
    zmark_bits = 0;
    zm_run();
    for (uint32_t y = 0; y < 4; y++) memcpy(want[y], ram + TIMG + y * TW * bpp, 10 * bpp);
    unsigned nonzero = 0;
    for (uint32_t y = 0; y < 4; y++) for (uint32_t i = 0; i < 10 * bpp; i++) nonzero += want[y][i] != 0;
    CHECK_EQ(nonzero > 0, 1); /* it draws something */
    reset();
    memset(ram + ZMARK, 0xFF, 0x800);
    rdp.z_addr = ZMARK;
    zmark_bits = zbits;
    zm_run();
    zmark_bits = 0;
    CHECK_EQ(rdp.not_drawn, 0);
    unsigned bad = 0;
    for (uint32_t y = 0; y < 4; y++) bad += memcmp(want[y], ram + TIMG + y * TW * bpp, 10 * bpp) != 0;
    CHECK_EQ(bad, 0);
    if (zbits & (1u << 5)) CHECK_EQ(ram16(ZMARK), 0);
}

/* What 1-cycle does not draw yet (later steps): texture inputs, Z, 8-bit
   images. Counted, nothing written. A texture input that cannot affect the
   result (C when A = B) does not count.
   History: until step 3d-2a case 0 was any TEX0 input; point-sampled
   textures draw from 3d-2a on (tests "test_rdp_tex_*"), so case 0 became
   TEX0 with bilinear filtering (sample_type, bit 45); bilinear draws from
   3d-3a on (tests "test_rdp_bilerp_*"), so it became TEX0 with texture
   LOD (bit 48); every 1-cycle texture mode draws from 3d-3c on (tests
   "test_rdp_lod_*"), so it is now TEX0 with LOD and Z compare (bit 4),
   not drawn for the Z. The 8-bit image case (c8) drew nothing until 3e-1;
   4/8-bit images draw from 3e-1 on (tests "test_rdp_ci8_*"), so it now
   also enables Z update (bit 5), not drawn for the Z. From 3f Z draws:
   nothing in 1-cycle is left undrawn, so each case is now checked with
   zmark_check (drawn with not_drawn 0, the same pixels as without its Z
   bits against a far depth buffer, Z written on update) - the cases were
   "not_drawn 1, pixel 0" until then. */
static void test_rdp_1cycle_not_yet(void) {
    uint64_t cases[3][2] = { { PASS_OM | (1ull << 48), c_combine(1, 8, 10, 7, 7, 7, 7, 3) },
                             { PASS_OM, c_combine(15, 15, 31, 6, 7, 7, 7, 6) },
                             { PASS_OM, c_combine(15, 15, 31, 6, 7, 7, 7, 6) } };
    const uint64_t zb[3] = { 1u << 4, 1u << 4, 1u << 5 };
    for (int k = 0; k < 3; k++) zmark_check(cases[k], 2, 3, 0, 2 << 2, 2 << 2, zb[k]);
    uint64_t c8[2] = { PASS_OM, c_combine(15, 15, 31, 6, 7, 7, 7, 6) };
    zmark_check(c8, 2, 1, 0, 2 << 2, 2 << 2, 1u << 5);
    uint64_t c9[2] = { PASS_OM, c_combine(5, 5, 1, 6, 7, 7, 7, 6) }; /* C = TEX0 but A = B */
    pipe_run(3, c9, 2, 0, 0, 2 << 2, 2 << 2, 0);
    CHECK_EQ(rdp.not_drawn, 0);
    CHECK_EQ(px32(0, 0), 0xFFFFFFE0u);
}

/* Gaps found by mutation testing (3c-1), each on one rule:
   - clamp mode without blending writes coverage - 1 also on a partly
     covered pixel (4 -> 3; AA on, no image read so the coverage overflows
     and nothing blends);
   - blending needs AA or force_blend (wiki: "only when ... anti-aliasing
     is enabled"): AA off, no overflow, no force -> P verbatim;
   - without AA a pixel is drawn by one sample, bit 7 of the mask (row 0,
     position 0; angrylion's cvbit): a left edge at x + 0.25 leaves it out
     (pixel not drawn), at x + 0 not;
   - alpha compare passes at equality (wiki: "below the threshold" are not
     written);
   - CC alpha 0xFF counts as 256 in coverage x alpha: (256 * 8 + 4) >> 3 =
     256 -> coverage 8 (wrap over 7 -> 7), not 255 -> 255 -> 7 (-> 6);
   - coverage x alpha rounds: (127 * 4 + 4) >> 3 = 64 (not 63);
   - partial reject: A = CC alpha, B = 1 - A, alpha 0xFF: no blending even
     on an edge pixel -> P exactly;
   - 16-bit coverage 3 (011): bit 0 of the pixel is coverage bit 2 (0), the
     hidden bits 1:0 (3);
   - the red key width has 12 bits (0x100 = 1.0 -> 4096 - 128: alpha 255);
   - FILL mode writes the hidden bits as bit 0 repeated (angrylion). */
static void test_rdp_1cycle_mutation_gaps(void) {
    /* clamp, partial pixel */
    uint64_t c1[2] = { c_om1(0, 0, 0, 0, 3, 3, 0, OM_AA), c_combine(15, 15, 31, 6, 7, 7, 7, 6) };
    pipe_run(3, c1, 2, 0, 0, (1 << 2) | 2, 1 << 2, 0);
    CHECK_EQ((px32(1, 0) >> 5) & 7u, 3);
    /* AA off, no overflow, no force: P (blend color) verbatim */
    reset();
    for (unsigned i = 0; i < 3; i++) ram[TIMG + 4 + i] = 0x10;
    uint64_t c2[4] = { c_om1(2, 1, 1, 0, 3, 3, 0, OM_IMAGE_READ), c_combine(15, 15, 31, 7, 7, 7, 7, 7),
                       c_rgba(0x39, 0xC0C0C0FFu), c_rgba(0x38, 0x00000080u) };
    pipe_run(3, c2, 4, 1 << 2, 0, (1 << 2) | 2, 1 << 2, 1);
    CHECK_EQ(px32(1, 0) >> 8, 0xC0C0C0u);
    /* non-AA: sample bit 7 decides */
    for (unsigned e = 0; e < 2; e++) {
        uint64_t w[4];
        tri_words(w, 0x08, 1, 1 << 2, 1 << 2, 0, PX(7), 0, PX(3) + (int32_t)e * 0x4000, 0, PX(7), 0);
        reset();
        uint32_t a = 0x100;
        uint64_t pre[4] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2),
                            c_om1(0, 0, 0, 0, 3, 3, 2, 0), c_combine(15, 15, 31, 6, 7, 7, 7, 6) };
        for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, w[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        CHECK_EQ(px32(3, 0) != 0, e == 0);
        CHECK_EQ(px32(4, 0) != 0, 1);
    }
    /* alpha compare at equality */
    uint64_t c3[4] = { c_om1(0, 0, 0, 0, 3, 3, 2, OM_ALPHA_COMPARE), c_combine(15, 15, 31, 6, 7, 7, 7, 3), c_prim(0x5A, 0), c_rgba(0x39, 0x5A) };
    pipe_run(3, c3, 4, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0), 0xFFFFFFE0u);
    /* CC alpha 0xFF as 256 in coverage x alpha */
    uint64_t c4[3] = { c_om1(0, 0, 0, 0, 3, 3, 1, OM_CVG_X_ALPHA), c_combine(15, 15, 31, 6, 7, 7, 7, 3), c_prim(0xFF, 0) };
    pipe_run(3, c4, 3, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ((px32(0, 0) >> 5) & 7u, 7); /* (8 + 7) & 7 */
    /* coverage x alpha rounding: half-covered pixel (4), alpha 127 */
    uint64_t c5[4] = { c_om1(2, 0, 0, 3, 3, 3, 2, OM_FORCE_BLEND | OM_ALPHA_CVG_SEL | OM_CVG_X_ALPHA | OM_AA),
                       c_combine(15, 15, 31, 7, 7, 7, 7, 3), c_prim(127, 0), c_rgba(0x39, 0xFFFFFFFFu) };
    pipe_run(3, c5, 4, 0, 0, (1 << 2) | 2, 1 << 2, 0);
    CHECK_EQ(px32(1, 0) >> 24, (255u * 8) >> 5);
    /* partial reject: edge pixel, A = CC alpha 0xFF, B = 1 - A -> P exactly */
    reset();
    for (unsigned i = 0; i < 3; i++) ram[TIMG + 4 + i] = 0x10;
    uint64_t c6[4] = { c_om1(2, 0, 1, 0, 3, 3, 0, OM_IMAGE_READ | OM_AA), c_combine(15, 15, 31, 7, 7, 7, 7, 3),
                       c_prim(0xFF, 0), c_rgba(0x39, 0xC8C8C8FFu) };
    pipe_run(3, c6, 4, 1 << 2, 0, (1 << 2) | 2, 1 << 2, 1);
    CHECK_EQ(px32(1, 0) >> 8, 0xC8C8C8u);
    /* 16-bit coverage 3: memory coverage 3 = pixel bit 0 clear, hidden 3;
       wrap over it with coverage 8 writes 3 again */
    reset();
    ram[TIMG] = 0x8C; ram[TIMG + 1] = 0x62; hid[TIMG / 2] = 3;
    uint64_t c7[2] = { c_om1(1, 0, 0, 0, 3, 3, 1, OM_IMAGE_READ), c_combine(15, 15, 31, 7, 7, 7, 7, 7) };
    pipe_run(2, c7, 2, 0, 0, 1 << 2, 1 << 2, 1);
    CHECK_EQ(px16(0, 0), 0x8C62);
    CHECK_EQ(hid[TIMG / 2], 3);
    /* key width 12 bits */
    uint64_t c8[6] = { c_om1(2, 0, 0, 3, 3, 3, 2, OM_FORCE_BLEND | (1ull << 40)), c_combine(3, 6, 6, 7, 7, 7, 7, 3),
                       c_prim(0x406080FFu, 0), c_rgba(0x39, 0xFFFFFFFFu),
                       0x2Bull << 56 | 0x100ull << 16 | 0x40ull << 8,
                       0x2Aull << 56 | 0x100ull << 44 | 0x100ull << 32 | 0x60ull << 24 | 0x80ull << 8 };
    pipe_run(3, c8, 6, 0, 0, 1 << 2, 1 << 2, 0);
    CHECK_EQ(px32(0, 0) >> 24, (255u * 31 + 0x40) >> 5);
    /* FILL mode hidden bits */
    uint32_t r[4] = { 0, 0, 1 << 2, 0 };
    fill(2, 0xFFFE0001u, full_sc_fill, r, 3);
    CHECK_EQ(hid[0x4000 / 2], 0);
    CHECK_EQ(hid[0x4002 / 2], 3);
}

/* ---- step 3c-2: 2-cycle pipeline ------------------------------------------ */

/* SET_COMBINE_MODE with both cycles (wiki field layout): f0 = first cycle,
   f1 = second, each { A, B, C, D, Aa, Ab, Ac, Ad } */
static uint64_t c_combine2(const unsigned f0[8], const unsigned f1[8]) {
    return 0x3Cull << 56 | (uint64_t)(f0[0] & 0xFu) << 52 | (uint64_t)(f0[2] & 0x1Fu) << 47 | (uint64_t)(f0[4] & 7u) << 44 |
           (uint64_t)(f0[6] & 7u) << 41 | (uint64_t)(f1[0] & 0xFu) << 37 | (uint64_t)(f1[2] & 0x1Fu) << 32 |
           (uint64_t)(f0[1] & 0xFu) << 28 | (uint64_t)(f1[1] & 0xFu) << 24 | (uint64_t)(f1[4] & 7u) << 21 |
           (uint64_t)(f1[6] & 7u) << 18 | (uint64_t)(f0[3] & 7u) << 15 | (uint64_t)(f0[5] & 7u) << 12 |
           (uint64_t)(f0[7] & 7u) << 9 | (uint64_t)(f1[3] & 7u) << 6 | (uint64_t)(f1[5] & 7u) << 3 | (uint64_t)(f1[7] & 7u);
}
/* SET_OTHER_MODES, 2-cycle (cycle_type 1): blender P/A/M/B for both cycles */
static uint64_t c_om2(const unsigned b0[4], const unsigned b1[4], unsigned rgbd, unsigned ad, unsigned cvgd, uint64_t flags) {
    return 0x2Full << 56 | 1ull << 52 | (uint64_t)rgbd << 38 | (uint64_t)ad << 36 |
           (uint64_t)b0[0] << 30 | (uint64_t)b1[0] << 28 | (uint64_t)b0[1] << 26 | (uint64_t)b1[1] << 24 |
           (uint64_t)b0[2] << 22 | (uint64_t)b1[2] << 20 | (uint64_t)b0[3] << 18 | (uint64_t)b1[3] << 16 |
           (uint64_t)cvgd << 8 | flags;
}
/* A blender pass in 2-cycle mode: the first cycle can't pass P untouched
   (P * A + M * (B + 1), 5-bit weights, >> 5), but A = 0, M = the
   combiner's pixel, B = 1 (0xFF: weight 31 + 1) gives M * 32 >> 5 = M
   exactly; the second cycle with blending off passes its P = the first
   cycle's result (wiki: P/M code 0 in the second cycle). */
static const unsigned BL0_PASS[4] = { 0, 3, 0, 2 }, BL1_PASS[4] = { 0, 0, 0, 0 };
#define PASS_OM2 c_om2(BL0_PASS, BL1_PASS, 3, 3, 2, 0)

/* Two combiner cycles against a model written from the wiki: the first
   cycle's result feeds the second as COMBINED / COMBINED_ALPHA, with "no
   clamping occurring between combiner cycles" (the 9-bit value goes on as
   is: 256..383 stays above 255, 384..511 reads negative); the second cycle
   clamps as in 1-cycle. The first cycle reads neither COMBINED (ill-defined
   there, wiki RH#003) nor NOISE (test_rdp_1cycle_noise). Constant inputs,
   so every pixel has the same result. */
static void test_rdp_2cycle_combiner_vs_model(void) {
    static const unsigned abd0[] = { 3, 5, 6, 8 }, d0[] = { 3, 5, 6, 7 } /* D: 7 is 0 */, cc0[] = { 3, 5, 6, 10, 12, 14, 15, 16, 31 };
    static const unsigned abd1[] = { 0, 3, 5, 6, 8 }, cc1[] = { 0, 3, 5, 6, 7, 10, 12, 14, 15, 16, 31 };
    static const unsigned aabd0[] = { 3, 5, 6, 7 }, aabd1[] = { 0, 3, 5, 6, 7 }, ac[] = { 3, 5, 6, 7 };
    unsigned checked = 0, matters = 0;
    for (unsigned t = 0; t < 600; t++) {
        unsigned f0[8] = { abd0[rnd(4)], abd0[rnd(4)], cc0[rnd(9)], d0[rnd(4)], aabd0[rnd(4)], aabd0[rnd(4)], ac[rnd(4)], aabd0[rnd(4)] };
        unsigned f1[8] = { abd1[rnd(5)], abd1[rnd(5)], cc1[rnd(11)], abd1[rnd(5)] & 7u, aabd1[rnd(5)], aabd1[rnd(5)], ac[rnd(4)], aabd1[rnd(5)] };
        if (t % 3 == 0) { f1[0] = 0; f1[2] = 6; f1[1] = 8; f1[3] = 7; } /* (COMBINED - 0) * 1 + 0, often */
        MState m;
        memset(&m, 0, sizeof m);
        uint32_t prim = rnd(0x10000) << 16 | rnd(0x10000), env = rnd(0x10000) << 16 | rnd(0x10000);
        for (int i = 0; i < 4; i++) { m.prim[i] = (int32_t)((prim >> (24 - 8 * i)) & 0xFF); m.env[i] = (int32_t)((env >> (24 - 8 * i)) & 0xFF); }
        for (int i = 0; i < 3; i++) { m.center[i] = (int32_t)rnd(256); m.scale[i] = (int32_t)rnd(256); }
        m.k4 = (int32_t)rnd(512); m.k5 = (int32_t)rnd(512); m.lodf = (int32_t)rnd(256);
        uint64_t cmds[8] = {
            PASS_OM2, c_combine2(f0, f1), c_prim(prim, (unsigned)m.lodf), c_rgba(0x3B, env),
            0x2Bull << 56 | (uint64_t)m.center[0] << 8 | (uint64_t)m.scale[0],
            0x2Aull << 56 | (uint64_t)m.center[1] << 24 | (uint64_t)m.scale[1] << 16 | (uint64_t)m.center[2] << 8 | (uint64_t)m.scale[2],
            0x2Cull << 56 | (uint64_t)m.k4 << 9 | (uint64_t)m.k5, SYNC_PIPE };
        pipe_run(3, cmds, 8, 0, 0, 4 << 2, 2 << 2, 0);
        int32_t out[3], clamped_between[3];
        /* cycle 1 */
        int32_t c0[4];
        for (int ch = 0; ch < 3; ch++)
            c0[ch] = (((m_ext(m_in(&m, 0, f0[0], ch)) - m_ext(m_in(&m, 1, f0[1], ch))) * m_sc(m_in(&m, 2, f0[2], ch)) +
                       m_ext(m_in(&m, 3, f0[3], ch)) * 256 + 0x80) & 0x1FFFF) >> 8;
        c0[3] = (((m_ext(m_ain(&m, 0, f0[4])) - m_ext(m_ain(&m, 1, f0[5]))) * m_sc(m_ain(&m, 2, f0[6])) +
                  m_ext(m_ain(&m, 3, f0[7])) * 256 + 0x80) >> 8) & 0x1FF;
        /* cycle 2, once with the unclamped value (the wiki's rule) and once
           with it clamped (to count cases where the rule decides) */
        for (int pass = 0; pass < 2; pass++) {
            for (int ch = 0; ch < 4; ch++) m.comb[ch] = pass ? m_clamp(c0[ch]) : c0[ch];
            for (int ch = 0; ch < 3; ch++) {
                int32_t v = ((m_ext(m_in(&m, 0, f1[0], ch)) - m_ext(m_in(&m, 1, f1[1], ch))) * m_sc(m_in(&m, 2, f1[2], ch)) +
                             m_ext(m_in(&m, 3, f1[3], ch)) * 256 + 0x80) & 0x1FFFF;
                (pass ? clamped_between : out)[ch] = m_clamp(v >> 8);
            }
        }
        matters += out[0] != clamped_between[0] || out[1] != clamped_between[1] || out[2] != clamped_between[2];
        uint32_t want = (uint32_t)out[0] << 24 | (uint32_t)out[1] << 16 | (uint32_t)out[2] << 8 | 0xE0u;
        unsigned bad = 0;
        for (unsigned y = 0; y < 2; y++)
            for (unsigned x = 0; x < 5; x++, checked++)
                bad += px32(x, y) != (x == 4 ? 0 : want);
        if (bad) { printf("    combine2 %u: f0 %u %u %u %u %u %u %u %u f1 %u %u %u %u %u %u %u %u want %08x:", t, f0[0], f0[1], f0[2], f0[3], f0[4], f0[5], f0[6], f0[7], f1[0], f1[1], f1[2], f1[3], f1[4], f1[5], f1[6], f1[7], want); for (unsigned y = 0; y < 2; y++) for (unsigned x = 0; x < 5; x++) printf(" %08x", px32(x, y)); printf("\n"); }
        CHECK_EQ(bad, 0);
    }
    CHECK_EQ(checked, 6000);
    CHECK_EQ(matters > 30, 1);
}

/* Both blender cycles (wiki: the second cycle's P/M code 0 is the first
   cycle's output), force_blend: c0 = P * A + M * B, c1 the same over c0, in
   angrylion's integer form (5-bit weights, M weight + 1, >> 5) as in the
   1-cycle tests. P = combiner (PRIM), A = fog alpha, M = fog, B = 1 - A in
   the first cycle; P = c0, A = fog alpha, M = blend color, B = 1 - A in the
   second. */
static void test_rdp_2cycle_blender(void) {
    for (unsigned t = 0; t < 200; t++) {
        uint32_t prim = rnd(0x10000) << 16 | rnd(0x10000), fog = rnd(0x10000) << 16 | rnd(0x10000), blend = rnd(0x10000) << 16 | rnd(0x10000);
        static const unsigned b0[4] = { 0, 1, 3, 0 }, b1[4] = { 0, 1, 2, 0 };
        unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 3 };
        uint64_t c[5] = { c_om2(b0, b1, 3, 3, 2, OM_FORCE_BLEND), c_combine2(f, f), c_prim(prim, 0), c_rgba(0x38, fog), c_rgba(0x39, blend) };
        pipe_run(3, c, 5, 0, 0, 1 << 2, 1 << 2, 0);
        int32_t a = (int32_t)(fog & 0xFF), wa = a >> 3, wb = ((~a & 0xFF) >> 3) + 1;
        uint32_t want = 0xE0;
        for (int ch = 0; ch < 3; ch++) {
            int32_t P = (int32_t)((prim >> (24 - 8 * ch)) & 0xFF), F = (int32_t)((fog >> (24 - 8 * ch)) & 0xFF), B = (int32_t)((blend >> (24 - 8 * ch)) & 0xFF);
            int32_t c0 = ((P * wa + F * wb) >> 5) & 0xFF;
            int32_t c1 = ((c0 * wa + B * wb) >> 5) & 0xFF;
            want |= (uint32_t)c1 << (24 - 8 * ch);
        }
        CHECK_EQ(px32(0, 0), want);
    }
    /* the first cycle never divides (angrylion, NOT FROM THE WIKI: the
       wiki's divide is described for the blender as a whole): an AA edge
       pixel with A = 0x80 (16), B = 1 (31 + 1): (0x40 * 16 + 0x60 * 32) >> 5
       = 128, where dividing would give 4096 / 48 = 85. The second cycle
       then passes P by partial reject (A = pixel alpha 0xFF, B = 1 - A). */
    static const unsigned b0[4] = { 0, 1, 2, 2 }, b1[4] = { 0, 0, 0, 0 };
    unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
    uint64_t c[5] = { c_om2(b0, b1, 3, 3, 0, OM_AA | OM_IMAGE_READ), c_combine2(f, f), c_prim(0x404040FFu, 0),
                      c_rgba(0x38, 0x00000080u), c_rgba(0x39, 0x60606000u) };
    pipe_run(3, c, 5, 0, 0, (1 << 2) | 2, 1 << 2, 0);
    CHECK_EQ(px32(1, 0) >> 8, 0x808080u);
}

/* Wiki pipeline bug: "In the first cycle of 2-cycle mode, memory color is
   read from the previous pixel." Memory holds a distinct color per pixel;
   the first blender cycle outputs M = memory (A = 0, B = 1), the second
   passes it. 1-cycle with the same blender reads each pixel's own memory
   (the baseline); 2-cycle gives pixel x the memory of x - 1, and the first
   pixel of a line the last pixel the previous line processed (the span's
   uncovered pixel under the exclusive right edge, x = 4). */
static void test_rdp_2cycle_memory_previous_pixel(void) {
    static const unsigned b0[4] = { 0, 3, 1, 2 };
    unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
    for (int two = 0; two < 2; two++) {
        reset();
        for (unsigned y = 0; y < 3; y++)
            for (unsigned x = 0; x < 6; x++)
                put32(ram, TIMG + (y * TW + x) * 4, (0x10u + y * 0x40u + x * 8u) << 24 | (0x80u + x) << 16 | (0x20u * y) << 8);
        uint64_t c[3] = { two ? c_om2(b0, BL1_PASS, 3, 3, 2, OM_IMAGE_READ) : c_om1(1, 3, 1, 2, 3, 3, 2, OM_IMAGE_READ),
                          two ? c_combine2(f, f) : c_combine(15, 15, 31, 3, 7, 7, 7, 6), c_prim(0x11111100u, 0) };
        pipe_run(3, c, 3, 0, 0, 4 << 2, 3 << 2, 1);
        for (unsigned y = 0; y < 3; y++)
            for (unsigned x = 0; x < 4; x++) {
                unsigned sx = x, sy = y;
                if (two) { if (x > 0) sx = x - 1; else { sx = 4; sy = y - 1; } }
                if (two && x == 0 && y == 0) continue; /* the state before the primitive */
                uint32_t mem = (0x10u + sy * 0x40u + sx * 8u) << 24 | (0x80u + sx) << 16 | (0x20u * sy) << 8;
                CHECK_EQ(px32(x, y), mem | 0xE0u);
            }
    }
}

/* A triangle (lines 1..5, x 2..9, as test_rdp_1cycle_shade) with shade alpha
   a0 + 24 * (x - 2) and the given modes; the 1-cycle runs are the baseline
   (each pixel its own shade alpha). */
static void shade_alpha_tri(const uint64_t *modes, unsigned n) {
    int32_t v[4] = { 0, 0, 0, 20 << 16 }, dx[4] = { 0, 0, 0, 24 << 16 }, de[4] = { 0, 0, 0, 0 };
    uint64_t w[12];
    tri_words(w, 0x0C, 1, 6 << 2, 6 << 2, 1 << 2, PX(10), 0, PX(2), 0, PX(10), 0);
    shade_words(w + 4, v, dx, de, de);
    reset();
    uint32_t a = 0x100;
    put64(ram, a, c_image(0, 3, TW, TIMG)); a += 8;
    put64(ram, a, c_scissor(0, 0, (TW - 1) << 2, TH << 2)); a += 8;
    for (unsigned i = 0; i < n; i++, a += 8) put64(ram, a, modes[i]);
    for (unsigned i = 0; i < 12; i++, a += 8) put64(ram, a, w[i]);
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
}

/* Wiki pipeline bug: "In the second cycle of 2-cycle mode, shade alpha is
   read from the next pixel." Blender P = blend color (white), A = shade
   alpha, M = fog (0), B = 1 - A, force_blend: the output is 255 * (A >> 3)
   >> 5. 2-cycle (that blender in the second cycle) at x equals 1-cycle at
   x + 1, and differs from 1-cycle at x (shade alpha steps 24 per pixel). */
static void test_rdp_2cycle_shade_alpha_next_pixel(void) {
    static const unsigned bl[4] = { 2, 2, 3, 0 };
    unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
    uint64_t one[4] = { c_om1(2, 2, 3, 0, 3, 3, 2, OM_FORCE_BLEND), c_combine(15, 15, 31, 3, 7, 7, 7, 6),
                        c_rgba(0x39, 0xFFFFFFFFu), c_rgba(0x38, 0) };
    shade_alpha_tri(one, 4);
    uint32_t base[8];
    for (unsigned x = 2; x < 10; x++) {
        base[x - 2] = px32(x, 3);
        CHECK_EQ(base[x - 2] >> 24, (255u * ((20u + 24u * (x - 2)) >> 3)) >> 5);
    }
    uint64_t two[4] = { c_om2(BL0_PASS, bl, 3, 3, 2, OM_FORCE_BLEND), c_combine2(f, f), c_rgba(0x39, 0xFFFFFFFFu), c_rgba(0x38, 0) };
    shade_alpha_tri(two, 4);
    for (unsigned x = 2; x < 9; x++) {
        CHECK_EQ(px32(x, 3), base[x - 1]);
        CHECK_EQ(px32(x, 3) != base[x - 2], 1);
    }
}

/* Wiki pipeline bug: "Alpha compare uses the output of the first combiner
   cycle of the next pixel as the value to compare to the threshold." The
   first cycle's alpha = shade alpha (20 + 24 * (x - 2)), the second's = 0,
   threshold (blend alpha) 100: 1-cycle with alpha = shade alpha draws
   x >= 6 (alpha 116); 2-cycle draws x >= 5 - and with the second cycle's
   alpha 0 it would draw nothing if compared. */
static void test_rdp_2cycle_alpha_compare_next_pixel(void) {
    uint64_t one[3] = { c_om1(0, 0, 0, 0, 3, 3, 2, OM_ALPHA_COMPARE), c_combine(15, 15, 31, 3, 7, 7, 7, 4), c_rgba(0x39, 100) };
    shade_alpha_tri(one, 3);
    for (unsigned x = 2; x < 10; x++) CHECK_EQ(px32(x, 3) != 0, x >= 6);
    unsigned f0[8] = { 15, 15, 31, 3, 7, 7, 7, 4 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 7 };
    uint64_t two[3] = { c_om2(BL0_PASS, BL1_PASS, 3, 3, 2, OM_ALPHA_COMPARE), c_combine2(f0, f1), c_rgba(0x39, 100) };
    shade_alpha_tri(two, 3);
    for (unsigned x = 2; x < 10; x++) CHECK_EQ(px32(x, 3) != 0, x >= 5);
}

/* 2-cycle combiner inputs not emulated yet: the LOD fraction in either
   cycle's equations counts the primitive in not_drawn and draws nothing;
   an input where it can't affect the result (C with A = B) draws.
   History: until 3d-4a the cases were TEX0 in cycle 1, TEX0 in cycle 2 and
   TEX1 alpha (D) in cycle 2; 2-cycle textures draw from 3d-4a on (tests
   "test_rdp_tex2_*"), so they became the LOD fraction as RGB C in cycle 1
   and in cycle 2 and as alpha C in cycle 2. Every 2-cycle texture input
   draws from 3d-4b on (tests "test_rdp_lod2_*"), so the same three cases
   now also enable Z compare (case 0, 2: bit 4) or Z update (case 1: bit 5),
   not drawn for the Z; case 3 (harmless, no Z) still draws. From 3f Z
   draws too: cases 0-2 are checked with zmark_check (drawn, the same
   pixels as without Z, Z written on update) instead of "not_drawn 1,
   pixel 0". */
static void test_rdp_2cycle_not_yet(void) {
    unsigned plain[8] = { 15, 15, 31, 3, 7, 7, 7, 6 }, tex0[8] = { 3, 15, 13, 3, 7, 7, 7, 6 } /* (PRIM - 0) * LOD + PRIM */;
    unsigned tex1a[8] = { 15, 15, 31, 7, 6, 7, 0, 7 } /* alpha 1 * LOD */, harmless[8] = { 3, 3, 1, 3, 7, 7, 7, 6 };
    const unsigned *cases[4][2] = { { tex0, plain }, { plain, tex0 }, { plain, tex1a }, { harmless, harmless } };
    for (unsigned i = 0; i < 4; i++) {
        uint64_t zb = i == 3 ? 0 : i == 1 ? 1u << 5 : 1u << 4;
        uint64_t c[3] = { PASS_OM2, c_combine2(cases[i][0], cases[i][1]), c_prim(0x123456FFu, 0) };
        if (i < 3) { zmark_check(c, 3, 3, 0, 2 << 2, 1 << 2, zb); continue; }
        pipe_run(3, c, 3, 0, 0, 2 << 2, 1 << 2, 0);
        CHECK_EQ(rdp.not_drawn, 0);
        CHECK_EQ(px32(0, 0) != 0, 1);
    }
}

/* Gaps found by mutation testing (3c-2), one rule each (all from
   angrylion's 2-cycle order; NOT FROM THE WIKI beyond the wiki's "next
   pixel" rule):
   - the alpha compare value treats a first-cycle alpha of 0xFF as 256 (as
     the 1-cycle pixel alpha): coverage x alpha with the next pixel's
     coverage 6 (right edge at 1.75): (256 * 6 + 4) >> 3 = 192, which passes
     threshold 192 (255 would give 191);
   - past the span's end the "next pixel" has no coverage: the span's last
     pixel compares 0 and is dropped, even with coverage left in the
     coverage buffer by an earlier primitive at that x;
   - the alpha compare value gets the alpha dither of the pixel being drawn
     (the next pixel's first cycle runs before the dither steps on):
     100 + d >= 104 iff the magic-square value d >= 4;
   - with AA a pixel needs any coverage, not the single sample (as 1-cycle):
     a left edge at 3.25 still draws pixel 3 in both blender cycles;
   - NOISE in the first cycle makes the noise generator run. */
static void test_rdp_2cycle_mutation_gaps(void) {
    /* 0xFF as 256, and the span's end */
    unsigned fa[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
    uint64_t c1[6] = { PASS_OM, c_combine(15, 15, 31, 3, 7, 7, 7, 6), c_fillrect(0, 1 << 2, 8 << 2, 2 << 2), /* coverage at x 0..7 */
                       c_om2(BL0_PASS, BL1_PASS, 3, 3, 2, OM_ALPHA_COMPARE | OM_ALPHA_CVG_SEL | OM_CVG_X_ALPHA),
                       c_combine2(fa, fa), c_rgba(0x39, 192) };
    uint64_t c1p[7] = { c1[0], c1[1], c_prim(0x123456FFu, 0), c1[2], c1[3], c1[4], c1[5] };
    pipe_run(3, c1p, 7, 0, 0, (1 << 2) | 3, 1 << 2, 0);
    CHECK_EQ(px32(0, 1) != 0, 1); /* the earlier rectangle */
    CHECK_EQ(px32(0, 0) != 0, 1);
    CHECK_EQ(px32(1, 0), 0);
    /* alpha dither in the compare value */
    static const uint8_t magic[16] = { 0, 6, 1, 7, 4, 2, 5, 3, 3, 5, 2, 4, 7, 1, 6, 0 };
    unsigned fd[8] = { 15, 15, 31, 3, 7, 7, 7, 3 };
    uint64_t c2[4] = { c_om2(BL0_PASS, BL1_PASS, 0, 0, 2, OM_ALPHA_COMPARE), c_combine2(fd, fd), c_prim(0x80808064u, 0), c_rgba(0x39, 104) };
    pipe_run(3, c2, 4, 0, 0, 4 << 2, 4 << 2, 0);
    for (unsigned y = 0; y < 4; y++)
        for (unsigned x = 0; x < 4; x++) CHECK_EQ(px32(x, y) != 0, magic[y * 4 + x] >= 4);
    /* AA: any coverage */
    uint64_t w[4];
    tri_words(w, 0x08, 1, 1 << 2, 1 << 2, 0, PX(7), 0, PX(3) + 0x4000, 0, PX(7), 0);
    reset();
    uint32_t a = 0x100;
    uint64_t pre[5] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2), c_om2(BL0_PASS, BL1_PASS, 3, 3, 2, OM_AA),
                        c_combine2(fa, fa), c_prim(0x123456FFu, 0) };
    for (unsigned i = 0; i < 5; i++, a += 8) put64(ram, a, pre[i]);
    for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, w[i]);
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
    CHECK_EQ(px32(3, 0) >> 8, 0x123456u);
    /* NOISE in the first cycle */
    unsigned fn0[8] = { 7, 8, 3, 7, 7, 7, 7, 6 }, fn1[8] = { 15, 15, 31, 0, 7, 7, 7, 6 };
    uint64_t c3[3] = { PASS_OM2, c_combine2(fn0, fn1), c_prim(0xFFFFFFFFu, 0) };
    pipe_run(3, c3, 3, 0, 0, 4 << 2, 4 << 2, 0);
    unsigned distinct = 0;
    for (unsigned i = 1; i < 16; i++) distinct += px32(i & 3, i >> 2) >> 24 != px32(0, 0) >> 24;
    CHECK_EQ(distinct > 4, 1);
}

/* ---- step 3d-1: texture loading -------------------------------------------- */

enum { TEX = 0x4000 };
static uint64_t c_teximg(unsigned fmt, unsigned size, uint32_t width, uint32_t addr) {
    return 0x3Dull << 56 | (uint64_t)fmt << 53 | (uint64_t)size << 51 | (uint64_t)((width - 1) & 0x3FFu) << 32 | (addr & 0xFFFFFFu);
}
static uint64_t c_settile(unsigned fmt, unsigned size, unsigned line, unsigned tmem, unsigned tile, unsigned pal) {
    return 0x35ull << 56 | (uint64_t)fmt << 53 | (uint64_t)size << 51 | (uint64_t)(line & 0x1FFu) << 41 |
           (uint64_t)(tmem & 0x1FFu) << 32 | (uint64_t)tile << 24 | (uint64_t)pal << 20;
}
/* LOAD_TLUT (0x30), SET_TILE_SIZE (0x32), LOAD_BLOCK (0x33), LOAD_TILE (0x34) */
static uint64_t c_tilecmd(unsigned id, uint32_t sl, uint32_t tl, uint32_t sh, uint32_t th, unsigned tile) {
    return (uint64_t)id << 56 | (uint64_t)(sl & 0xFFFu) << 44 | (uint64_t)(tl & 0xFFFu) << 32 | (uint64_t)tile << 24 |
           (uint64_t)(sh & 0xFFFu) << 12 | (th & 0xFFFu);
}
/* Run commands (RAM keeps its texture data), TMEM first filled with 0xA5 */
static void tex_run(const uint64_t *cmds, unsigned n) {
    irqs = 0;
    memset(rdp.tmem, 0xA5, sizeof rdp.tmem);
    uint32_t a = 0x100;
    for (unsigned i = 0; i < n; i++, a += 8) put64(ram, a, cmds[i]);
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
    CHECK_EQ(irqs, 1);
}
static uint16_t tm16(uint32_t h) { h &= 0x7FF; return (uint16_t)(rdp.tmem[2 * h] << 8 | rdp.tmem[2 * h + 1]); }
static void tex_fill(void) {
    reset();
    for (unsigned i = 0; i < 0x8000; i++) ram[TEX + i] = (uint8_t)rnd(256);
}
/* TMEM bytes written (1) or not (0) as expected: every byte either marked
   or still 0xA5-filled (a byte the model marks may hold 0xA5 by chance;
   unmarked bytes must all still be 0xA5) */
static unsigned tmem_untouched_bad(const uint8_t *mark) {
    unsigned bad = 0;
    for (unsigned i = 0; i < 0x1000; i++) bad += !mark[i] && rdp.tmem[i] != 0xA5;
    return bad;
}

/* SET_TILE, SET_TILE_SIZE, SET_TEXTURE_IMAGE fields (wiki) */
static void test_rdp_tile_fields(void) {
    for (unsigned t = 0; t < 200; t++) {
        uint64_t w = (0x35ull << 56) | ((uint64_t)rnd(0x10000) << 40 | (uint64_t)rnd(0x10000) << 24 | (uint64_t)rnd(0x10000) << 8 | rnd(256));
        w &= ~(0xFFull << 24 & 0xF8ull << 24); /* bits 31:27 reserved */
        uint64_t sz = c_tilecmd(0x32, rnd(0x1000), rnd(0x1000), rnd(0x1000), rnd(0x1000), (unsigned)(w >> 24) & 7u);
        uint64_t ti = (0x3Dull << 56) | (uint64_t)rnd(0x100) << 48 | (uint64_t)rnd(0x10000) << 32 | (uint64_t)rnd(0x10000) << 16 | rnd(0x10000);
        reset();
        tex_run((uint64_t[3]){ w, sz, ti }, 3);
        const RdpTile *tl = &rdp.tile[(w >> 24) & 7u];
        CHECK_EQ(tl->format, (w >> 53) & 7u); CHECK_EQ(tl->size, (w >> 51) & 3u);
        CHECK_EQ(tl->line, (w >> 41) & 0x1FFu); CHECK_EQ(tl->tmem, (w >> 32) & 0x1FFu);
        CHECK_EQ(tl->palette, (w >> 20) & 0xFu);
        CHECK_EQ(tl->ct, (w >> 19) & 1u); CHECK_EQ(tl->mt, (w >> 18) & 1u);
        CHECK_EQ(tl->mask_t, (w >> 14) & 0xFu); CHECK_EQ(tl->shift_t, (w >> 10) & 0xFu);
        CHECK_EQ(tl->cs, (w >> 9) & 1u); CHECK_EQ(tl->ms, (w >> 8) & 1u);
        CHECK_EQ(tl->mask_s, (w >> 4) & 0xFu); CHECK_EQ(tl->shift_s, w & 0xFu);
        CHECK_EQ(tl->sl, (sz >> 44) & 0xFFFu); CHECK_EQ(tl->tl, (sz >> 32) & 0xFFFu);
        CHECK_EQ(tl->sh, (sz >> 12) & 0xFFFu); CHECK_EQ(tl->th, sz & 0xFFFu);
        CHECK_EQ(rdp.ti_format, (ti >> 53) & 7u); CHECK_EQ(rdp.ti_size, (ti >> 51) & 3u);
        CHECK_EQ(rdp.ti_width, ((ti >> 32) & 0x3FFu) + 1); CHECK_EQ(rdp.ti_addr, ti & 0xFFFFFFu);
    }
}

/* Load Tile (wiki): the RDRAM rectangle sl..sh x tl..th (u10.2, integer
   texels), rows of width ti_width, goes to TMEM with the upper-left texel at
   the tile's address and rows `line` 64-bit words apart, each row padded to
   whole words; odd rows have their 32-bit halves swapped (wiki, Load
   Block: "odd lines must have their 32-bit words swapped"; Load Tile does
   it itself); TMEM wraps. 4-, 8- and 16-bit tiles share this layout
   (texels packed in bytes). The pad texels are RDRAM's next texels
   (angrylion: whole words are read). Fractional coordinates use the
   integer texel. Also sets the tile size (wiki). */
static void test_rdp_load_tile(void) {
    static uint8_t mark[0x1000];
    unsigned checked = 0, odd_rows = 0;
    for (unsigned t = 0; t < 600; t++) {
        unsigned size = 1 + (t % 2);          /* 8- or 16-bit */
        unsigned bpt = size == 1 ? 1 : 2, tpw = 8 / bpt;
        uint32_t W = 1 + rnd(60), w = 1 + rnd(24), h = 1 + rnd(8);
        uint32_t sl = rnd(40), tl = rnd(8);
        uint32_t padw = (w + tpw - 1) / tpw;
        unsigned line = padw + rnd(3), tm = rnd(0x200), tn = rnd(8);
        uint32_t slq = sl << 2 | rnd(4), tlq = tl << 2 | rnd(3), shq = (sl + w - 1) << 2 | rnd(4), thq = (tl + h - 1) << 2 | rnd(4);
        tex_fill();
        uint64_t c[3] = { c_teximg(0, size, W, TEX), c_settile(size == 1 ? 4 : 0, size, line, tm, tn, 0), c_tilecmd(0x34, slq, tlq, shq, thq, tn) };
        tex_run(c, 3);
        memset(mark, 0, sizeof mark);
        unsigned bad = 0;
        for (uint32_t r = 0; r < h; r++)
            for (uint32_t k = 0; k < padw * tpw; k++) {
                uint32_t src = TEX + ((tl + r) * W + sl + k) * bpt;
                for (unsigned b = 0; b < bpt; b++) {
                    uint32_t pos = ((tm * 8 + r * line * 8 + k * bpt + b) & 0xFFFu) ^ ((r & 1) ? 4u : 0u);
                    mark[pos] = 1;
                    bad += rdp.tmem[pos] != ram[src + b];
                    checked++;
                }
            }
        odd_rows += h > 1;
        bad += tmem_untouched_bad(mark);
        if (bad) printf("    load_tile %u: size %u W %u sl %u tl %u w %u h %u line %u tmem %u: %u bad\n", t, size, W, sl, tl, w, h, line, tm, bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.tile[tn].sl, slq); CHECK_EQ(rdp.tile[tn].tl, tlq);
        CHECK_EQ(rdp.tile[tn].sh, shq); CHECK_EQ(rdp.tile[tn].th, thq);
        CHECK_EQ(rdp.load_crash, 0);
    }
    CHECK_EQ(checked > 50000, 1); /* measured 59088 */
    CHECK_EQ(odd_rows > 400, 1);
}

/* 32-bit RGBA and YUV tiles (NOT FROM THE WIKI: the wiki only says
   "32-bit texels have a different TMEM layout"; angrylion, matching the
   programming manual's split): a 32-bit texel's first halfword (R, G) goes
   to the lower TMEM half, its second (B, A) to the same place in the upper
   half (+ 0x800 bytes); positions are one halfword per texel from the
   tile's address, rows line words apart, odd rows swapped by 2 halfwords,
   wrapping within each half. YUV (16-bit texels): the first byte of each
   texel to the lower half, the second to the upper, one byte per texel,
   odd rows swapped by 4 bytes. */
static void test_rdp_load_tile_split(void) {
    static uint8_t mark[0x1000];
    for (unsigned t = 0; t < 400; t++) {
        unsigned yuv = t % 2;
        uint32_t W = 1 + rnd(40), w = 1 + rnd(16), h = 1 + rnd(6), sl = rnd(20), tl = rnd(6);
        unsigned tpw = yuv ? 4 : 2; /* texels per 64-bit RDRAM word */
        uint32_t padw = (w + tpw - 1) / tpw;
        unsigned line = padw + rnd(3), tm = rnd(0x200), tn = rnd(8);
        tex_fill();
        uint64_t c[3] = { c_teximg(yuv, yuv ? 2 : 3, W, TEX), c_settile(yuv, yuv ? 2 : 3, line, tm, tn, 0),
                          c_tilecmd(0x34, sl << 2, tl << 2, (sl + w - 1) << 2, (tl + h - 1) << 2, tn) };
        tex_run(c, 3);
        memset(mark, 0, sizeof mark);
        unsigned bad = 0;
        for (uint32_t r = 0; r < h; r++)
            for (uint32_t k = 0; k < padw * tpw; k++) {
                if (!yuv) {
                    uint32_t src = TEX + ((tl + r) * W + sl + k) * 4;
                    uint32_t hpos = ((tm * 4 + r * line * 4 + k) & 0x3FFu) ^ ((r & 1) ? 2u : 0u);
                    for (unsigned b = 0; b < 2; b++) {
                        mark[2 * hpos + b] = mark[0x800 + 2 * hpos + b] = 1;
                        bad += rdp.tmem[2 * hpos + b] != ram[src + b];
                        bad += rdp.tmem[0x800 + 2 * hpos + b] != ram[src + 2 + b];
                    }
                } else {
                    uint32_t src = TEX + ((tl + r) * W + sl + k) * 2;
                    uint32_t pos = ((tm * 8 + r * line * 8 + k) & 0x7FFu) ^ ((r & 1) ? 4u : 0u);
                    mark[pos] = mark[0x800 + pos] = 1;
                    bad += rdp.tmem[pos] != ram[src];
                    bad += rdp.tmem[0x800 + pos] != ram[src + 1];
                }
            }
        bad += tmem_untouched_bad(mark);
        if (bad) printf("    load_tile_split %u: yuv %u W %u sl %u tl %u w %u h %u line %u tmem %u: %u bad\n", t, yuv, W, sl, tl, w, h, line, tm, bad);
        CHECK_EQ(bad, 0);
    }
}

/* Load Block (wiki): sh - sl + 1 texels (u12.0) from RDRAM at the texture
   image + (tl * width + sl) texels, one 64-bit word after another from the
   tile's TMEM address (tile line 0, as for loading); a u1.11 counter adds
   dxt per word and the word belongs to an odd line - its 32-bit halves
   swapped - when the counter's integer part is odd (word m: (m * dxt) >>
   11). dxt values include exact ones (2048 / words per line) and imprecise
   ones. 8-, 16- and 32-bit (32-bit split as test_rdp_load_tile_split).
   The whole TMEM is compared (unwritten bytes keep their fill). */
static void test_rdp_load_block(void) {
    static uint8_t mark[0x1000];
    unsigned odd_words = 0;
    for (unsigned t = 0; t < 600; t++) {
        unsigned size = 1 + (t % 3), bpt = 1u << (size - 1);
        uint32_t n = 1 + rnd(t % 5 == 0 ? 2048 : 300), W = 1 + rnd(200), sl = rnd(64), tl = rnd(4);
        uint32_t words = (n * bpt + 7) / 8;
        uint32_t wpl = 1 + rnd(8), dxt = (t % 4 == 0) ? rnd(0x1000) : (2048 + wpl - 1) / wpl;
        unsigned tm = rnd(0x200), tn = rnd(8);
        if (size == 3) tm &= 0xFF;
        tex_fill();
        uint64_t c[3] = { c_teximg(0, size, W, TEX), c_settile(size == 1 ? 4 : 0, size, 0, tm, tn, 0), c_tilecmd(0x33, sl, tl, sl + n - 1, dxt, tn) };
        tex_run(c, 3);
        /* expected TMEM, words written in order (a later word may land on
           an earlier one: 32-bit words fill half a TMEM word per half, so
           odd/even alternation can collide) */
        memset(mark, 0xA5, sizeof mark);
        uint32_t base = TEX + (tl * W + sl) * bpt;
        for (uint32_t m = 0; m < words; m++) {
            int odd = ((m * dxt) >> 11) & 1;
            odd_words += (unsigned)odd;
            for (unsigned b = 0; b < 8; b++) {
                uint32_t src = base + 8 * m + b, pos;
                if (size != 3)
                    pos = ((tm * 8 + 8 * m + b) & 0xFFFu) ^ (odd ? 4u : 0u);
                else { /* texel 2m + b / 4, halfword (b / 2) & 1 */
                    uint32_t k = 2 * m + b / 4;
                    uint32_t hpos = ((tm * 4 + k) & 0x3FFu) ^ (odd ? 2u : 0u);
                    pos = ((b & 2u) ? 0x800u : 0) + 2 * hpos + (b & 1u);
                }
                mark[pos] = ram[src];
            }
        }
        unsigned bad = 0;
        for (unsigned i = 0; i < 0x1000; i++) bad += rdp.tmem[i] != mark[i];
        if (bad) printf("    load_block %u: size %u n %u sl %u tl %u dxt %u tmem %u: %u bad\n", t, size, n, sl, tl, dxt, tm, bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.tile[tn].sl, sl); CHECK_EQ(rdp.tile[tn].tl, tl);
        CHECK_EQ(rdp.tile[tn].sh, sl + n - 1); CHECK_EQ(rdp.tile[tn].th, dxt); /* wiki: (sl, tl, sh, dxt) */
    }
    CHECK_EQ(odd_words > 1000, 1);
}

/* Wiki: "loads configured to read more than 2048 texels will fail
   resulting in nothing being written into TMEM" (count sh - sl + 1, as
   libultra's lrs = texels - 1): 2048 loads, 2049 writes nothing; the tile
   size is still set. */
static void test_rdp_load_block_limit(void) {
    for (unsigned n = 2047; n <= 2050; n++) {
        tex_fill();
        uint64_t c[3] = { c_teximg(0, 1, 1, TEX), c_settile(4, 1, 0, 0, 2, 0), c_tilecmd(0x33, 0, 0, n - 1, 0, 2) };
        tex_run(c, 3);
        unsigned changed = 0;
        for (unsigned i = 0; i < 0x1000; i++) changed += rdp.tmem[i] != 0xA5;
        CHECK_EQ(changed > 1000, n <= 2048);
        CHECK_EQ(changed == 0, n > 2048);
        CHECK_EQ(rdp.tile[2].sh, n - 1);
    }
}

/* Load TLUT (wiki): each 16-bit entry quadrupled into one 64-bit TMEM word,
   entries from the texture image at (tl * width + sl), the tile 4-bit CI
   in the upper half; a 256-entry TLUT fills 0x800 bytes. Also sets the
   tile size. A TLUT of more than one line hangs the pipeline (angrylion,
   NOT FROM THE WIKI): nothing written, counted in load_crash. */
static void test_rdp_load_tlut(void) {
    static uint8_t mark[0x1000];
    for (unsigned t = 0; t < 300; t++) {
        uint32_t n = 1 + rnd(t % 3 ? 16 : 256), sl = rnd(100), tl = rnd(4), W = 100 + rnd(100);
        unsigned tm = 0x100 + rnd(0x100), tn = rnd(8);
        tex_fill();
        uint64_t c[3] = { c_teximg(0, 2, W, TEX), c_settile(2, 0, 0, tm, tn, 0), c_tilecmd(0x30, sl << 2, tl << 2, (sl + n - 1) << 2, tl << 2, tn) };
        tex_run(c, 3);
        memset(mark, 0, sizeof mark);
        unsigned bad = 0;
        for (uint32_t k = 0; k < n; k++) {
            uint16_t e = ram16(TEX + (tl * W + sl + k) * 2);
            for (unsigned q = 0; q < 4; q++) {
                uint32_t h = (tm * 4 + 4 * k + q) & 0x7FFu;
                mark[2 * h] = mark[2 * h + 1] = 1;
                bad += tm16(h) != e;
            }
        }
        bad += tmem_untouched_bad(mark);
        if (bad) printf("    tlut %u: n %u sl %u tmem %x: %u bad\n", t, n, sl, tm, bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.tile[tn].sh, (sl + n - 1) << 2);
    }
    tex_fill();
    uint64_t c[3] = { c_teximg(0, 2, 16, TEX), c_settile(2, 0, 0, 0x100, 0, 0), c_tilecmd(0x30, 0, 0, 15 << 2, 1 << 2, 0) };
    tex_run(c, 3);
    unsigned changed = 0;
    for (unsigned i = 0; i < 0x1000; i++) changed += rdp.tmem[i] != 0xA5;
    CHECK_EQ(changed, 0);
    CHECK_EQ(rdp.load_crash, 1);
}

/* A 4-bit texture image can't be loaded (wiki: 4-bit textures are loaded
   as 8- or 16-bit; angrylion: the pipeline crashes, NOT FROM THE WIKI):
   nothing written, counted. Texture image reads past the end of RDRAM
   read 0 (angrylion). */
static void test_rdp_load_crash_and_range(void) {
    tex_fill();
    uint64_t c[3] = { c_teximg(0, 0, 16, TEX), c_settile(0, 0, 1, 0, 0, 0), c_tilecmd(0x34, 0, 0, 15 << 2, 0, 0) };
    tex_run(c, 3);
    unsigned changed = 0;
    for (unsigned i = 0; i < 0x1000; i++) changed += rdp.tmem[i] != 0xA5;
    CHECK_EQ(changed, 0);
    CHECK_EQ(rdp.load_crash, 1);
    /* 16 texels at the last 16 bytes of RAM and beyond */
    uint64_t c2[3] = { c_teximg(0, 2, 16, sizeof ram - 16), c_settile(0, 2, 4, 0, 0, 0), c_tilecmd(0x34, 0, 0, 15 << 2, 0, 0) };
    tex_run(c2, 3);
    for (unsigned i = 0; i < 16; i++) CHECK_EQ(rdp.tmem[i], ram[sizeof ram - 16 + i]);
    for (unsigned i = 16; i < 32; i++) CHECK_EQ(rdp.tmem[i], 0);
}

/* Only RGBA 32-bit tiles get the split layout (angrylion, NOT FROM THE
   WIKI; the wiki lists 32-bit as RGBA only). A 32-bit IA tile (unofficial)
   is not split: like RGBA32 its TMEM position advances one halfword per
   texel, but each 8-byte word (2 texels) is written whole into the group of
   4 halfwords it falls in, so words 2j and 2j + 1 share group j and the
   later one stays (no source documents this combination; pinned as
   angrylion). Row 1 is swapped as every odd row. */
static void test_rdp_load_tile_32bit_not_rgba(void) {
    tex_fill();
    uint64_t c[3] = { c_teximg(3, 3, 8, TEX), c_settile(3, 3, 4, 0x10, 1, 0), c_tilecmd(0x34, 0, 0, 7 << 2, 1 << 2, 1) };
    tex_run(c, 3);
    for (uint32_t r = 0; r < 2; r++)
        for (uint32_t g = 0; g < 4; g++)
            for (uint32_t b = 0; b < 8; b++) {
                uint8_t v = rdp.tmem[((0x10u * 8 + r * 32 + g * 8 + b) & 0xFFFu) ^ (r ? 4u : 0u)];
                CHECK_EQ(v, g < 2 ? ram[TEX + r * 32 + 8 * (2 * g + 1) + b] : 0xA5u);
            }
}

/* ---- step 3d-2a: point-sampled textures, 1-cycle --------------------------- */

static uint64_t c_settile_full(unsigned fmt, unsigned size, unsigned line, unsigned tmem, unsigned tile, unsigned pal,
                               unsigned ct, unsigned mt, unsigned maskt, unsigned shiftt,
                               unsigned cs, unsigned ms, unsigned masks, unsigned shifts) {
    return c_settile(fmt, size, line, tmem, tile, pal) | (uint64_t)ct << 19 | (uint64_t)mt << 18 | (uint64_t)maskt << 14 |
           (uint64_t)shiftt << 10 | (uint64_t)cs << 9 | (uint64_t)ms << 8 | (uint64_t)masks << 4 | shifts;
}
/* TEXTURE_RECTANGLE (flip: 0x25): two words */
static void c_texrect(uint64_t w[2], int flip, uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry, unsigned tile,
                      int32_t s, int32_t t, int32_t dsdx, int32_t dtdy) {
    w[0] = (uint64_t)(flip ? 0x25u : 0x24u) << 56 | (uint64_t)(lrx & 0xFFFu) << 44 | (uint64_t)(lry & 0xFFFu) << 32 |
           (uint64_t)tile << 24 | (uint64_t)(ulx & 0xFFFu) << 12 | (uly & 0xFFFu);
    w[1] = (uint64_t)((uint32_t)s & 0xFFFFu) << 48 | (uint64_t)((uint32_t)t & 0xFFFFu) << 32 |
           (uint64_t)((uint32_t)dsdx & 0xFFFFu) << 16 | ((uint32_t)dtdy & 0xFFFFu);
}
/* Run cmds (32-bit image TW wide at TIMG, full scissor first) without
   touching TMEM; the caller set up rdp.tmem after reset(). */
static void tex_draw(const uint64_t *cmds, unsigned n) {
    irqs = 0;
    uint32_t a = 0x100;
    put64(ram, a, c_image(0, 3, TW, TIMG)); a += 8;
    put64(ram, a, c_scissor(0, 0, (TW - 1) << 2, TH << 2)); a += 8;
    for (unsigned i = 0; i < n; i++, a += 8) put64(ram, a, cmds[i]);
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
    CHECK_EQ(irqs, 1);
}
/* Combiner: RGB = TEX0 (D), or TEX0_ALPHA as (1 - 0) * TEX0_ALPHA; the
   same for TEX1 */
#define CC_TEX0 c_combine(15, 15, 31, 1, 7, 7, 7, 1)
#define CC_TEX0_ALPHA c_combine(6, 8, 8, 7, 7, 7, 7, 1)
#define CC_TEX1 c_combine(15, 15, 31, 2, 7, 7, 7, 2)
static int32_t m_c9(int32_t v) { return m_clamp(v & 0x1FF); } /* a 9-bit texel channel through the combiner */
/* Model texel address (wiki: rows `line` words apart from the tile's TMEM
   address, odd rows with 32-bit halves swapped): byte address of the texel
   at (u, v) for bits-per-texel b, and the nibble (4-bit). t uses its low 8
   bits (angrylion, NOT FROM THE WIKI). */
static uint32_t m_taddr_row(unsigned tmem, unsigned line, uint32_t u, uint32_t row, unsigned bits) {
    uint32_t a = tmem * 8 + row * line * 8 + (u * bits) / 8;
    return (a ^ ((row & 1u) ? 4u : 0u)) & 0xFFFu;
}
static uint32_t m_taddr(unsigned tmem, unsigned line, uint32_t u, uint32_t v, unsigned bits) {
    return m_taddr_row(tmem, line, u, v & 0xFFu, bits);
}
static uint8_t rep4(uint32_t n) { return (uint8_t)((n & 0xF) << 4 | (n & 0xF)); }
static uint8_t rep5m(uint32_t n) { n &= 0x1F; return (uint8_t)(n << 3 | n >> 2); }
/* Decoded texel (r, g, b, a) per the documented formats (RGBA 5551 and
   8888, IA 31/44/88, I 4/8, CI index), bit-depth expansion by replication
   (NOT FROM THE WIKI: angrylion; the wiki gives no texel formats) */
static void m_texel_row(unsigned fmt, unsigned size, unsigned tmem, unsigned line, unsigned pal, uint32_t u, uint32_t v, int32_t c[4]) {
    const uint8_t *tm = rdp.tmem;
    if (fmt == 1 && size != 2) { /* YUV4/8/32 (3d-3a; angrylion fetch_texel) */
        uint32_t ya = m_taddr_row(tmem, line, u, v, 8) & 0x7FFu;
        if (size < 2) {
            int32_t y = tm[ya];
            if (size == 0) y = (y & 0xF0) | (y & 0xF0) >> 4; /* YUV4: the byte's upper nibble, repeated */
            c[0] = c[1] = (y - 0x80) & 0x1FF; c[2] = c[3] = y;
        } else {                     /* YUV32: UV as YUV16; Y from the upper half: odd u the byte, even u the UV halfword's twin */
            uint32_t uva = m_taddr_row(tmem, line, u & ~1u, v, 8) & 0x7FEu;
            c[0] = (tm[uva] - 0x80) & 0x1FF; c[1] = (tm[uva + 1] - 0x80) & 0x1FF;
            if (u & 1u) c[2] = c[3] = tm[0x800 + ya];
            else { c[2] = tm[0x800 + uva]; c[3] = (tm[0x800 + uva] & 0xF) | (tm[0x801 + uva] & 0xF0); }
        }
        return;
    }
    if (size == 0) {
        uint8_t byte = tm[m_taddr_row(tmem, line, u, v, 4)];
        uint32_t n = (u & 1u) ? (byte & 0xFu) : (uint32_t)(byte >> 4);
        if (fmt == 3) { uint32_t i = n >> 1; int32_t iv = (int32_t)(i << 5 | i << 2 | i >> 1); c[0] = c[1] = c[2] = iv; c[3] = (n & 1u) ? 255 : 0; }
        else if (fmt == 2) c[0] = c[1] = c[2] = c[3] = (int32_t)((pal << 4 | n) & 0xFFu);
        else c[0] = c[1] = c[2] = c[3] = rep4(n);
    } else if (size == 1) {
        uint8_t byte = tm[m_taddr_row(tmem, line, u, v, 8)];
        if (fmt == 3) { c[0] = c[1] = c[2] = rep4(byte >> 4); c[3] = rep4(byte); }
        else c[0] = c[1] = c[2] = c[3] = byte;
    } else if (size == 2 && fmt != 1) {
        uint32_t a = m_taddr_row(tmem, line, u, v, 16);
        uint16_t h = (uint16_t)(tm[a] << 8 | tm[a + 1]);
        if (fmt == 0) { c[0] = rep5m(h >> 11); c[1] = rep5m(h >> 6); c[2] = rep5m(h >> 1); c[3] = (h & 1u) ? 255 : 0; }
        else if (fmt == 3) { c[0] = c[1] = c[2] = h >> 8; c[3] = h & 0xFF; }
        else { c[0] = c[2] = h >> 8; c[1] = c[3] = h & 0xFF; } /* CI16, I16: unofficial, two bytes (angrylion) */
    } else if (size == 3 && fmt == 0) { /* RGBA32: RG lower half, BA upper half (as loaded) */
        uint32_t a = m_taddr_row(tmem, line, u, v, 16) & 0x7FFu;
        c[0] = tm[a]; c[1] = tm[a + 1]; c[2] = tm[a + 0x800]; c[3] = tm[a + 0x801];
    } else { /* YUV16 (bi_lerp: no conversion): U, V - 128 (9 bits), Y; UV lower half one per 2 texels, Y upper */
        uint32_t ya = m_taddr_row(tmem, line, u, v, 8) & 0x7FFu;
        uint32_t uva = m_taddr_row(tmem, line, u & ~1u, v, 8) & 0x7FEu;
        c[0] = (tm[uva] - 0x80) & 0x1FF; c[1] = (tm[uva + 1] - 0x80) & 0x1FF; c[2] = c[3] = tm[0x800 + ya];
    }
}
static void m_texel(unsigned fmt, unsigned size, unsigned tmem, unsigned line, unsigned pal, uint32_t u, uint32_t v, int32_t c[4]) {
    m_texel_row(fmt, size, tmem, line, pal, u, v & 0xFFu, c);
}

/* Texture rectangles sample (s + dsdx * (x - ulx), t + dtdy * (y - uly))
   (wiki: s, t at (ulx, uly), s10.5; dsdx, dtdy s5.10) from the tile, the
   tile's (sl, tl) being coordinate 0, clamped to the tile's extent (mask 0
   clamps, NOT FROM THE WIKI: angrylion); the rectangle's lower-right edges
   exclusive (1-cycle). Every format, color and alpha, random TMEM,
   coordinates and steps (fractional, negative). */
static void test_rdp_tex_rect_formats(void) {
    static const unsigned fs[][2] = { { 0, 2 }, { 0, 3 }, { 3, 0 }, { 3, 1 }, { 3, 2 }, { 4, 0 }, { 4, 1 }, { 2, 0 }, { 2, 1 }, { 1, 2 }, { 0, 0 }, { 0, 1 }, { 2, 2 } };
    unsigned checked = 0;
    for (unsigned t = 0; t < 520; t++) {
        unsigned fmt = fs[t % 13][0], size = fs[t % 13][1], alpha = (t / 13) & 1u;
        unsigned line = 1 + rnd(6), tm = rnd(0x200), pal = rnd(16), tn = rnd(8);
        if (size == 3 || fmt == 1) tm &= 0xFF;
        uint32_t sl = rnd(8), tl = rnd(8), ws = 2 + rnd(14), ht = 2 + rnd(14);
        uint32_t ulx = rnd(8), uly = rnd(6), w = 1 + rnd(14), h = 1 + rnd(6);
        int32_t s0 = (int32_t)rnd(40 * 32) - 8 * 32, t0 = (int32_t)rnd(40 * 32) - 8 * 32;
        int32_t dsdx = (int32_t)rnd(4 << 10) - (2 << 10), dtdy = (int32_t)rnd(4 << 10) - (2 << 10);
        reset();
        for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)rnd(256);
        uint64_t r[2];
        c_texrect(r, 0, ulx << 2, uly << 2, (ulx + w) << 2, (uly + h) << 2, tn, s0, t0, dsdx, dtdy);
        uint64_t c[6] = { PASS_OM | 1ull << 43 /* bi_lerp_0: no YUV conversion */, alpha ? CC_TEX0_ALPHA : CC_TEX0,
                          c_settile(fmt, size, line, tm, tn, pal),
                          c_tilecmd(0x32, sl << 2, tl << 2, (sl + ws - 1) << 2, (tl + ht - 1) << 2, tn), r[0], r[1] };
        tex_draw(c, 6);
        unsigned bad = 0;
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 24; x++) {
                uint32_t want = 0;
                if (x >= ulx && x < ulx + w && y >= uly && y < uly + h) {
                    int32_t ss = (s0 * 32 + dsdx * (int32_t)(x - ulx)) >> 5, st = (t0 * 32 + dtdy * (int32_t)(y - uly)) >> 5;
                    int32_t us = (ss >> 5) - (int32_t)sl, vt = (st >> 5) - (int32_t)tl;
                    if (us < 0) us = 0;
                    if (us > (int32_t)ws - 1) us = (int32_t)ws - 1;
                    if (vt < 0) vt = 0;
                    if (vt > (int32_t)ht - 1) vt = (int32_t)ht - 1;
                    int32_t tc[4];
                    m_texel(fmt, size, tm, line, pal, (uint32_t)us, (uint32_t)vt, tc);
                    if (alpha) tc[0] = tc[1] = tc[2] = tc[3];
                    want = (uint32_t)m_c9(tc[0]) << 24 | (uint32_t)m_c9(tc[1]) << 16 | (uint32_t)m_c9(tc[2]) << 8 | 0xE0u;
                }
                bad += px32(x, y) != want;
                checked++;
            }
        if (bad) printf("    tex_rect_formats %u: fmt %u size %u alpha %u s %d t %d dsdx %d dtdy %d: %u bad\n", t, fmt, size, alpha, s0, t0, dsdx, dtdy, bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.not_drawn, 0);
    }
    CHECK_EQ(checked, 520u * 8 * 24);
}

/* Shift, clamp, mask, mirror (wiki "Set Tile"): shift 1-10 >>, 11-15 <<
   (16 - shift); clamp: outside the tile the nearest texel in it; mask: the
   low `mask` integer bits (wrap); mirror: flip on odd repeats. Order shift,
   clamp, mask; clamp is on when clamp_x is set or mask is 0; masks above 10
   act as 10 (NOT FROM THE WIKI: angrylion). The shifted coordinate keeps 16
   bits (s10.5). 600 random tiles over an I8 texture, coordinates walking
   well outside the tile. */
static void test_rdp_tex_clamp_mask_mirror(void) {
    unsigned wrapped = 0, mirrored = 0, clamped = 0;
    for (unsigned t = 0; t < 600; t++) {
        unsigned line = 4 + rnd(3), tm = rnd(0x200);
        unsigned cs = rnd(2), ms = rnd(2), masks = rnd(t % 4 ? 7 : 16), shs = rnd(16);
        unsigned ct = rnd(2), mt = rnd(2), maskt = rnd(t % 4 ? 7 : 16), sht = rnd(16);
        uint32_t sl = rnd(10), tl = rnd(10), sh = sl + rnd(40), th = tl + rnd(40);
        uint32_t w = 1 + rnd(20), h = 1 + rnd(6);
        int32_t s0 = (int32_t)rnd(160 * 32) - 80 * 32, t0 = (int32_t)rnd(160 * 32) - 80 * 32;
        int32_t dsdx = (int32_t)rnd(8 << 10) - (4 << 10), dtdy = (int32_t)rnd(8 << 10) - (4 << 10);
        reset();
        for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)rnd(256);
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, w << 2, h << 2, 3, s0, t0, dsdx, dtdy);
        uint64_t c[6] = { PASS_OM | 1ull << 43, CC_TEX0, c_settile_full(4, 1, line, tm, 3, 0, ct, mt, maskt, sht, cs, ms, masks, shs),
                          c_tilecmd(0x32, sl << 2, tl << 2, sh << 2, th << 2, 3), r[0], r[1] };
        tex_draw(c, 6);
        unsigned bad = 0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                int32_t crd[2] = { (s0 * 32 + dsdx * (int32_t)x) >> 5, (t0 * 32 + dtdy * (int32_t)y) >> 5 };
                const unsigned shf[2] = { shs, sht }, clampb[2] = { cs, ct }, mir[2] = { ms, mt }, msk[2] = { masks, maskt };
                const uint32_t lo[2] = { sl, tl }, hi[2] = { sh, th };
                int32_t idx[2];
                for (int k = 0; k < 2; k++) {
                    int32_t v = (int16_t)(uint16_t)((uint32_t)crd[k] & 0xFFFFu);
                    if (shf[k] >= 1 && shf[k] <= 10) v >>= shf[k];
                    else if (shf[k] >= 11) v = (int16_t)(uint16_t)(((uint32_t)v << (16 - shf[k])) & 0xFFFFu);
                    int32_t texel = v >> 5; /* floor */
                    int32_t rel = texel - (int32_t)lo[k];
                    if (clampb[k] || msk[k] == 0) {
                        if (texel >= (int32_t)hi[k]) { rel = (int32_t)(hi[k] - lo[k]); clamped++; }
                        else if (rel < 0) { rel = 0; clamped++; }
                    }
                    if (msk[k]) {
                        unsigned m = msk[k] > 10 ? 10 : msk[k];
                        if (mir[k] && ((rel >> m) & 1)) { rel = ~rel; mirrored++; }
                        if (rel < 0 || rel >= (1 << m)) wrapped++;
                        rel &= (1 << m) - 1;
                    }
                    idx[k] = rel;
                }
                int32_t tc[4];
                m_texel(4, 1, tm, line, 0, (uint32_t)idx[0], (uint32_t)idx[1], tc);
                uint32_t want = (uint32_t)tc[0] * 0x01010100u | 0xE0u;
                bad += px32(x, y) != want;
            }
        if (bad) printf("    clamp_mask %u: s %u/%u/%u/%u t %u/%u/%u/%u sl %u sh %u tl %u th %u s0 %d dsdx %d t0 %d dtdy %d: %u bad\n",
                        t, cs, ms, masks, shs, ct, mt, maskt, sht, sl, sh, tl, th, s0, dsdx, t0, dtdy, bad);
        CHECK_EQ(bad, 0);
    }
    CHECK_EQ(wrapped > 500, 1);
    CHECK_EQ(mirrored > 500, 1);
    CHECK_EQ(clamped > 500, 1);
}

/* An I8 texture whose texel (u, v) is u + 16 v (8x... rows of 16) */
static void tmem_i8_ramp(unsigned line) {
    for (uint32_t v = 0; v < 16; v++)
        for (uint32_t u = 0; u < 16; u++) rdp.tmem[m_taddr(0, line, u, v, 8)] = (uint8_t)(u + 16 * v);
}
#define I8_TILE(tn) c_settile(4, 1, 2, 0, tn, 0), c_tilecmd(0x32, 0, 0, 15 << 2, 15 << 2, tn)
static unsigned red(unsigned x, unsigned y) { return px32(x, y) >> 24; }

/* Wiki RH#001: "In 1-Cycle mode, TEX1 reads next pixel TEX0 (with some
   ambiguity at scanline edges)". With s stepping one texel per pixel, TEX1
   at x shows the texel of x + 1. At a span's end, for spans longer than 8
   pixels whose next line is drawn, the "next pixel" is the next line's
   first (angrylion, NOT FROM THE WIKI: the wiki leaves the edges open); a
   right edge at x + 0.5 makes the last pixel part of the drawn span. */
static void test_rdp_tex_tex1_next_pixel(void) {
    for (unsigned wide = 0; wide < 2; wide++) {
        uint32_t lrxq = wide ? (10u << 2) | 2 : (5u << 2) | 2; /* pixels 0..10 / 0..5, the last half covered */
        reset();
        tmem_i8_ramp(2);
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, lrxq, 3 << 2, 0, 0, 0, 1 << 10, 1 << 10);
        uint64_t c[6] = { PASS_OM | 1ull << 43, CC_TEX1, I8_TILE(0), r[0], r[1] };
        tex_draw(c, 6);
        uint32_t last = lrxq >> 2;
        for (uint32_t y = 0; y < 3; y++) {
            for (uint32_t x = 0; x < last; x++) CHECK_EQ(red(x, y), x + 1 + 16 * y);
            /* the last pixel: next line's start (texel (0, y + 1)) for the
               long span with a next line; else the next texel along */
            unsigned want = (wide && y < 2) ? 16 * (y + 1) : last + 1 + 16 * y;
            CHECK_EQ(red(last, y), want);
        }
        /* TEX0 for comparison: own texel */
        c[1] = CC_TEX0;
        tex_draw(c, 6);
        for (uint32_t x = 0; x <= last; x++) CHECK_EQ(red(x, 1), x + 16);
    }
}

/* Wiki "Set Convert": R = Y + K0 V, G = Y + K1 U + K2 V, B = Y + K3 U, A = Y,
   applied when bi_lerp_0 is 0 (wiki: "YUV to RGB conversion (0)"). K
   scaling: (2K + 1) / 256 per unit with rounding (angrylion, NOT FROM THE
   WIKI: the wiki gives the matrix only). A YUV16 texture with random
   texels and random K0-K3. */
static void test_rdp_tex_yuv_convert(void) {
    for (unsigned t = 0; t < 100; t++) {
        reset();
        for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)rnd(256);
        int32_t k[4];
        uint64_t conv = 0x2Cull << 56;
        for (int i = 0; i < 4; i++) {
            k[i] = (int32_t)rnd(512) - 256;
            conv |= (uint64_t)((uint32_t)k[i] & 0x1FFu) << (45 - 9 * i);
        }
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, 8 << 2, 2 << 2, 0, 0, 0, 1 << 10, 1 << 10);
        uint64_t c[7] = { PASS_OM, CC_TEX0, conv, c_settile(1, 2, 2, 0, 0, 0), c_tilecmd(0x32, 0, 0, 15 << 2, 15 << 2, 0), r[0], r[1] };
        tex_draw(c, 7);
        unsigned bad = 0;
        for (uint32_t y = 0; y < 2; y++)
            for (uint32_t x = 0; x < 8; x++) {
                int32_t tc[4];
                m_texel(1, 2, 0, 2, 0, x, y, tc);
                int32_t U = (int32_t)(int16_t)(uint16_t)(((uint32_t)tc[0] << 7) & 0xFFFFu) >> 7;
                int32_t V = (int32_t)(int16_t)(uint16_t)(((uint32_t)tc[1] << 7) & 0xFFFFu) >> 7, Y = tc[2];
                int32_t R = Y + (((2 * k[0] + 1) * V + 0x80) >> 8);
                int32_t G = Y + (((2 * k[1] + 1) * U + (2 * k[2] + 1) * V + 0x80) >> 8);
                int32_t B = Y + (((2 * k[3] + 1) * U + 0x80) >> 8);
                uint32_t want = (uint32_t)m_c9(R) << 24 | (uint32_t)m_c9(G) << 16 | (uint32_t)m_c9(B) << 8 | 0xE0u;
                bad += px32(x, y) != want;
            }
        CHECK_EQ(bad, 0);
    }
}

/* Texture Rectangle Flip (0x25) exchanges the texture axes: s steps with
   y (by dsdx) and t with x (by dtdy) (angrylion rdp_tex_rect_flip / the
   SDK's gSPTextureRectangleFlip; the wiki gives only the command). */
static void test_rdp_tex_rect_flip(void) {
    reset();
    tmem_i8_ramp(2);
    uint64_t r[2];
    c_texrect(r, 1, 1 << 2, 1 << 2, 6 << 2, 4 << 2, 0, 2 << 5, 1 << 5, 1 << 10, 2 << 10);
    uint64_t c[6] = { PASS_OM | 1ull << 43, CC_TEX0, I8_TILE(0), r[0], r[1] };
    tex_draw(c, 6);
    for (uint32_t y = 1; y < 4; y++)
        for (uint32_t x = 1; x < 6; x++) {
            uint32_t u = 2 + (y - 1), v = 1 + 2 * (x - 1);
            CHECK_EQ(red(x, y), u + 16 * v);
        }
}

/* Scissoring a rectangle's left part keeps each pixel's coordinates (wiki:
   s, t belong to (ulx, uly)); a fractional upper-left x moves s by the
   fraction (s is at x = ulx exactly: pixel x samples s + dsdx (x - ulx));
   t starts at the line uly is in, whatever its fraction (angrylion: the
   attributes are taken at each line's first subscanline for rectangles,
   NOT FROM THE WIKI). */
static void test_rdp_tex_rect_position(void) {
    reset();
    tmem_i8_ramp(2);
    uint64_t r[2];
    c_texrect(r, 0, 0, 0, 10 << 2, 2 << 2, 0, 0, 0, 1 << 10, 1 << 10);
    uint64_t c[7] = { c_scissor(4 << 2, 0, 12 << 2, 8 << 2), PASS_OM | 1ull << 43, CC_TEX0, I8_TILE(0), r[0], r[1] };
    tex_draw(c, 7);
    for (uint32_t x = 0; x < 10; x++) CHECK_EQ(red(x, 1), x < 4 ? 0u : x + 16);
    /* ulx = 2.5, uly = 1.75, dsdx = 2: pixel 3 samples s = 2 * 0.5 = 1 */
    reset();
    tmem_i8_ramp(2);
    c_texrect(r, 0, (2 << 2) | 2, (1 << 2) | 3, 8 << 2, 4 << 2, 0, 0, 0, 2 << 10, 1 << 10);
    uint64_t c2[6] = { PASS_OM | 1ull << 43, CC_TEX0, I8_TILE(0), r[0], r[1] };
    tex_draw(c2, 6);
    for (uint32_t y = 2; y < 4; y++)
        for (uint32_t x = 3; x < 8; x++) CHECK_EQ(red(x, y), 1 + 2 * (x - 3) + 16 * (y - 1));
}

/* Wiki: "In FILL mode this behaves identically to Fill Rectangle, the
   texturing properties are ignored" (inclusive edges, fill color); COPY
   mode: a later step (counted). 2-cycle with textures and the texture
   modes not done yet (bilinear, perspective, LOD, LOD fraction): counted,
   nothing drawn.
   History: until step 3d-2b flags[1] was TLUT (bit 47); TLUT draws from
   3d-2b on (tests "test_rdp_tlut_*"), so it is now detail texture (bit 50),
   still not drawn. Likewise flags[0] was bilinear (bit 45) until 3d-3a
   (tests "test_rdp_bilerp_*"); it is now sharpen (bit 49). flags[2] was
   perspective (bit 51) until 3d-3b (tests "test_rdp_persp_*"); it became
   LOD with detail (bits 48 and 50). From 3d-3c every 1-cycle texture mode
   draws (tests "test_rdp_lod_*"), so cases 0-4 (sharpen, detail, LOD with
   detail, LOD, the LOD fraction input) now run in 2-cycle, where textures
   are not drawn yet; case 5 was already 2-cycle. From 3d-4a 2-cycle
   textures draw without LOD (tests "test_rdp_tex2_*"), so cases 0 and 1
   became sharpen and detail with LOD (bits 48), and case 5 (2-cycle TEX0)
   became 2-cycle TEX0 with Z compare (bit 4). From 3d-4b every 2-cycle
   texture mode draws (tests "test_rdp_lod2_*"), so cases 0-4 also enable Z
   compare, not drawn for the Z. From 3f Z draws: cases 0-5 are checked
   with zmark_check (drawn, the same pixels as without Z) instead of
   "not_drawn 1, pixel (1,1) 0"; the COPY case (32-bit image) is still not
   drawn. */
static void test_rdp_tex_rect_modes_not_yet(void) {
    reset();
    uint64_t r[2];
    c_texrect(r, 0, 1 << 2, 1 << 2, 3 << 2, 2 << 2, 0, 0, 0, 1 << 10, 1 << 10);
    uint64_t c[4] = { c_modes(3), FILL_COLOR(0x11223344u), r[0], r[1] };
    tex_draw(c, 4);
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 5; x++) CHECK_EQ(px32(x, y), (x >= 1 && x <= 3 && y >= 1 && y <= 2) ? 0x11223344u : 0u);
    CHECK_EQ(rdp.not_drawn, 0);
    reset();
    uint64_t cc[3] = { c_modes(2), r[0], r[1] };
    tex_draw(cc, 3);
    CHECK_EQ(rdp.not_drawn, 1);
    const uint64_t flags[5] = { 1ull << 48 | 1ull << 49, 1ull << 48 | 1ull << 50, 1ull << 48 | 1ull << 50, 1ull << 48, 0 };
    for (unsigned k = 0; k < 6; k++) {
        reset();
        uint64_t om = k < 5 ? (PASS_OM2 | 1ull << 43 | flags[k]) : PASS_OM2;
        unsigned ft[8] = { 15, 15, 31, 1, 7, 7, 7, 1 }, fl[8] = { 1, 8, 13, 7, 7, 7, 7, 1 }; /* TEX0; C = LOD fraction */
        uint64_t comb = k == 4 ? c_combine2(fl, fl) : c_combine2(ft, ft);
        uint64_t c3[6] = { om, comb, I8_TILE(0), r[0], r[1] };
        zmark_check(c3, 6, 3, 1, 0, 0, 1u << 4);
    }
}

/* Boundaries found by mutation testing (3d-2a), each pinned to angrylion
   (NOT FROM THE WIKI unless noted):
   - a span counts as long from 8 pixels past its start (length + scissor
     offset > 7): a 9-pixel span (0..8, the last half covered) takes TEX1
     of its last pixel from the next line;
   - clamping compares the coordinate with the tile's sh at quarter-texel
     precision, "at or past sh" clamping: with sl = 0.5, sh = 5.0, s = 5.0
     clamps to sh - sl integer parts = 5, where unclamped (5.0 - 0.5) gives 4;
   - mirroring tests bit 10 for masks above 10: s = -1000, sl = 500 is
     relative -1500 (bit 10 clear, so not mirrored; bit 11 set);
   - the YUV conversion's A is the texel's "Y" (wiki: A = Y), the blue slot,
     also for an RGBA16 texel run through it (bi_lerp_0 = 0). */
static void test_rdp_tex_mutation_gaps(void) {
    reset();
    tmem_i8_ramp(2);
    uint64_t r[2];
    c_texrect(r, 0, 0, 0, (8u << 2) | 2, 2 << 2, 0, 0, 0, 1 << 10, 1 << 10);
    uint64_t c[6] = { PASS_OM | 1ull << 43, CC_TEX1, I8_TILE(0), r[0], r[1] };
    tex_draw(c, 6);
    CHECK_EQ(red(8, 0), 16);
    /* clamp at sh */
    reset();
    tmem_i8_ramp(2);
    c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 0, 5 << 5, 0, 0, 0);
    uint64_t c2[6] = { PASS_OM | 1ull << 43, CC_TEX0, c_settile(4, 1, 2, 0, 0, 0), c_tilecmd(0x32, 2, 0, 5 << 2, 15 << 2, 0), r[0], r[1] };
    tex_draw(c2, 6);
    CHECK_EQ(red(0, 0), 5);
    /* mirror with mask 12 */
    reset();
    for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)i;
    c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 0, -1000 * 32, 0, 0, 0);
    uint64_t c3[6] = { PASS_OM | 1ull << 43, CC_TEX0, c_settile_full(4, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 1, 12, 0),
                       c_tilecmd(0x32, 500 << 2, 0, 600 << 2, 15 << 2, 0), r[0], r[1] };
    tex_draw(c3, 6);
    CHECK_EQ(red(0, 0), rdp.tmem[(uint32_t)(-1500) & 0x3FFu]);
    /* conversion alpha = blue slot: RGBA16 0x003F is b 31 (255), a 1 */
    reset();
    rdp.tmem[0] = 0x00; rdp.tmem[1] = 0x3F; /* r 0, g 0, b 31 (255), a 1 */
    c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 0, 0, 0, 0, 0);
    uint64_t c4[6] = { PASS_OM, CC_TEX0_ALPHA, c_settile(0, 2, 2, 0, 0, 0), c_tilecmd(0x32, 0, 0, 15 << 2, 15 << 2, 0), r[0], r[1] };
    tex_draw(c4, 6);
    CHECK_EQ(red(0, 0), 255);
    rdp.tmem[1] = 0x01; /* b 0, a 1: A = 0 */
    tex_draw(c4, 6);
    CHECK_EQ(red(0, 0), 0);
}

/* ---- step 3d-2b: TLUT (palette) sampling ----------------------------------- */

static void put16(uint8_t *m, uint32_t a, uint16_t v) { m[a] = (uint8_t)(v >> 8); m[a + 1] = (uint8_t)v; }
/* Palette entry k's color: RGBA 5551 (tlut_type 0) or IA 88 (1) */
static void m_entry(uint16_t e, unsigned ia, int32_t c[4]) {
    if (!ia) { c[0] = rep5m((uint32_t)e >> 11); c[1] = rep5m((uint32_t)e >> 6); c[2] = rep5m((uint32_t)e >> 1); c[3] = (e & 1u) ? 255 : 0; }
    else { c[0] = c[1] = c[2] = e >> 8; c[3] = e & 0xFF; }
}
/* The palette index of texel (u, v): wiki "Set Tile": CI4's index is the
   tile's palette and the nibble, CI8's the byte. NOT FROM THE WIKI
   (angrylion): every 4-bit format but YUV indexes like CI4 (4-bit YUV: the
   texel's byte's upper nibble, no palette), every 8-bit format and YUV
   16/32 with the byte at the 8-bit address, other 16/32-bit formats with
   the upper byte of the halfword at the 16-bit address; the low half of
   TMEM only. */
static uint32_t m_tlut_idx_row(unsigned fmt, unsigned size, unsigned tmem, unsigned line, unsigned pal, uint32_t u, uint32_t v) {
    const uint8_t *tm = rdp.tmem;
    if (size == 0 && fmt != 1) {
        uint8_t b = tm[m_taddr_row(tmem, line, u, v, 4) & 0x7FFu];
        return (pal << 4 | ((u & 1u) ? (b & 0xFu) : (uint32_t)(b >> 4))) & 0xFFu;
    }
    if (size == 0) return (uint32_t)tm[m_taddr_row(tmem, line, u, v, 8) & 0x7FFu] >> 4;
    if (size == 1 || fmt == 1) return tm[m_taddr_row(tmem, line, u, v, 8) & 0x7FFu];
    return tm[m_taddr_row(tmem, line, u, v, 16) & 0x7FEu];
}
/* point sampling: the row is t itself, unmasked (angrylion fetch_texel_entlut_quadro_nearest) */
static uint32_t m_tlut_idx(unsigned fmt, unsigned size, unsigned tmem, unsigned line, unsigned pal, uint32_t u, uint32_t v) {
    return m_tlut_idx_row(fmt, size, tmem, line, pal, u, v);
}

/* Wiki: with tlut_en (other modes bit 47) the texel indexes the palette in
   the upper half of TMEM, entry i at halfword 0x400 + 4 i (Load TLUT stores
   each entry four times), of type RGBA16 (tlut_type 0) or IA16 (1). Palettes
   loaded by LOAD_TLUT from RDRAM: every tile format/size, both types, random
   TMEM, fractional coordinates (the four equal copies make the sample exact
   whatever the fraction). Then the YUV conversion (bi_lerp_0 = 0) of the
   entry: R = B + K0 G etc. (the "Y" being the entry's blue). */
static void test_rdp_tlut_point(void) {
    static const unsigned fs[][2] = { { 2, 0 }, { 2, 1 }, { 3, 0 }, { 4, 0 }, { 0, 0 }, { 1, 0 }, { 3, 1 }, { 4, 1 }, { 0, 2 }, { 3, 2 }, { 2, 2 }, { 1, 2 }, { 0, 3 }, { 1, 1 } };
    for (unsigned t = 0; t < 560; t++) {
        unsigned fmt = fs[t % 14][0], size = fs[t % 14][1], ia = (t / 14) & 1u, alpha = (t / 28) & 1u, conv = t >= 420;
        unsigned line = 1 + rnd(6), tm = rnd(0x80), pal = rnd(16), tn = rnd(8), tn2 = (tn + 1) & 7u;
        uint32_t w = 1 + rnd(14), h = 1 + rnd(6);
        int32_t s0 = (int32_t)rnd(12 * 32), t0 = (int32_t)rnd(10 * 32);
        int32_t dsdx = (int32_t)rnd(2 << 10), dtdy = (int32_t)rnd(2 << 10);
        reset();
        for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)rnd(256);
        for (unsigned i = 0; i < 256; i++) put16(ram, TEX + 2 * i, (uint16_t)rnd(0x10000));
        int32_t k[4] = { 0, 0, 0, 0 };
        uint64_t cv = 0x2Cull << 56;
        for (int i = 0; i < 4; i++) {
            k[i] = (int32_t)rnd(512) - 256;
            cv |= (uint64_t)((uint32_t)k[i] & 0x1FFu) << (45 - 9 * i);
        }
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, w << 2, h << 2, tn, s0, t0, dsdx, dtdy);
        uint64_t om = PASS_OM | 1ull << 47 | (uint64_t)ia << 46 | (conv ? 0 : 1ull << 43);
        uint64_t c[10] = { om, alpha ? CC_TEX0_ALPHA : CC_TEX0, cv, c_teximg(0, 2, 256, TEX), c_settile(0, 0, 0, 0x100, tn2, 0),
                           c_tilecmd(0x30, 0, 0, 255 << 2, 0, tn2), c_settile(fmt, size, line, tm, tn, pal),
                           c_tilecmd(0x32, 0, 0, 63 << 2, 63 << 2, tn), r[0], r[1] };
        tex_draw(c, 10);
        unsigned bad = 0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                uint32_t u = (uint32_t)((s0 * 32 + dsdx * (int32_t)x) >> 10), v = (uint32_t)((t0 * 32 + dtdy * (int32_t)y) >> 10);
                uint32_t idx = m_tlut_idx(fmt, size, tm, line, pal, u, v);
                int32_t e[4];
                m_entry(ram16(TEX + 2 * idx), ia, e);
                if (conv) {
                    int32_t R = e[2] + (((2 * k[0] + 1) * e[1] + 0x80) >> 8);
                    int32_t G = e[2] + (((2 * k[1] + 1) * e[0] + (2 * k[2] + 1) * e[1] + 0x80) >> 8);
                    int32_t B = e[2] + (((2 * k[3] + 1) * e[0] + 0x80) >> 8);
                    e[0] = R; e[1] = G; e[3] = e[2]; e[2] = B;
                }
                if (alpha) e[0] = e[1] = e[2] = e[3];
                uint32_t want = (uint32_t)m_c9(e[0]) << 24 | (uint32_t)m_c9(e[1]) << 16 | (uint32_t)m_c9(e[2]) << 8 | 0xE0u;
                bad += px32(x, y) != want;
            }
        if (bad) printf("    tlut_point %u: fmt %u size %u ia %u alpha %u conv %u: %u bad\n", t, fmt, size, ia, alpha, conv, bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.not_drawn, 0);
    }
}

/* When an entry's four copies differ (TMEM written other than by Load
   TLUT), the point sample shows the hardware's filter (angrylion, NOT FROM
   THE WIKI): the four copies are read as t0..t3 (reversed on the "upper"
   triangle, sfrac + tfrac >= 32) and interpolated with the coordinate's
   fraction, rounding; mid_texel (bit 44) at fraction (16, 16) averages all
   four; a clamped coordinate's fraction is 0; for YUV-format tiles R/G use
   the halved s fraction (with s's low bit) and the B/A copies are read the
   other way; without bi_lerp_0 the YUV conversion takes Y from the B/A
   copy and U/V from the R/G one. IA16 entries, CI8 index 0. Expected values
   computed by a separate transcription of angrylion's formulas, one checked
   by hand: (16, 16) upper is 0x10 + (16 * 0x18 + 16 * 0x60 + 16) >> 5 = 0x4C.
   History: in 3d-2b's first version the copies were hi 0x10/0x30/0x50/0xF0
   with 5 cases; mutation testing showed that symmetric set hid the copy
   order, the rounding and the upper threshold, so the copies are now
   asymmetric (all 5 cases kept, expectations recomputed) and 5 cases added;
   a second mutation run added the rounding fractions (1, 0) and (2, 30),
   a t clamp, and a copy set (0, 0, 0, 0x15) where the centre formula's ~t3
   (= -t3 - 1) shows: 0x15 * 64 - 64 + 0xC0 >> 8 = 5 (6 with -t3). */
static void test_rdp_tlut_copies_filter(void) {
    static const struct { int32_t s, t; unsigned mid, fmt, sh, conv; uint32_t want; unsigned th, alt; } cs[] = {
        { 0, 0, 0, 2, 15, 0, 0x10101000u, 15, 0 },   /* lower, fraction 0: copy 0 */
        { 16, 16, 0, 2, 15, 0, 0x4C4C4C00u, 15, 0 }, /* upper */
        { 16, 16, 1, 2, 15, 0, 0x5C5C5C00u, 15, 0 }, /* centre */
        { 48, 16, 0, 2, 0, 0, 0x40404000u, 15, 0 },  /* s clamped (sh 0): sfrac 0 */
        { 16, 16, 0, 1, 15, 0, 0x46464C00u, 15, 0 }, /* YUV tile: R/G lower (sfracrg 8), B upper */
        { 3, 5, 0, 2, 15, 0, 0x21212100u, 15, 0 },   /* lower, rounding */
        { 20, 30, 0, 2, 15, 0, 0x1F1F1F00u, 15, 0 }, /* upper, rounding */
        { 7, 9, 0, 2, 15, 0, 0x30303000u, 15, 0 },
        { 25, 25, 1, 2, 15, 0, 0x2A2A2A00u, 15, 0 }, /* mid_texel away from the centre: ordinary */
        { 16, 16, 0, 1, 15, 1, 0x15071000u, 15, 0 }, /* YUV tile converted, K = 40, -90, 17, -3 */
        { 1, 0, 0, 2, 15, 0, 0x11111100u, 15, 0 },   /* lower: the rounding carries */
        { 2, 30, 0, 2, 15, 0, 0x2D2D2D00u, 15, 0 },  /* upper: the rounding carries */
        { 16, 48, 0, 2, 15, 0, 0x1C1C1C00u, 0, 0 }, /* t clamped (th 0): tfrac 0, lower */
        { 16, 16, 1, 2, 15, 0, 0x05050500u, 15, 1 }, /* centre, copies 0, 0, 0, 0x15 */
    };
    static const uint8_t hi[4] = { 0x10, 0x28, 0x70, 0xC8 }, lo[4] = { 0x05, 0x9A, 0x33, 0xE1 };
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        reset();
        memset(rdp.tmem, 0, sizeof rdp.tmem);
        static const uint8_t hi2[4] = { 0, 0, 0, 0x15 };
        for (unsigned q = 0; q < 4; q++) { rdp.tmem[0x800 + 2 * q] = cs[i].alt ? hi2[q] : hi[q]; rdp.tmem[0x801 + 2 * q] = lo[q]; }
        unsigned th = cs[i].th;
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 0, cs[i].s, cs[i].t, 0, 0);
        uint64_t om = PASS_OM | 1ull << 47 | 1ull << 46 | (cs[i].conv ? 0 : 1ull << 43) | (uint64_t)cs[i].mid << 44;
        uint64_t cv = 0x2Cull << 56 | (uint64_t)(40u & 0x1FFu) << 45 | (uint64_t)((uint32_t)-90 & 0x1FFu) << 36 |
                      (uint64_t)(17u & 0x1FFu) << 27 | (uint64_t)((uint32_t)-3 & 0x1FFu) << 18;
        uint64_t c[7] = { om, CC_TEX0, cv, c_settile(cs[i].fmt, 1, 2, 0, 0, 0), c_tilecmd(0x32, 0, 0, cs[i].sh << 2, th << 2, 0), r[0], r[1] };
        tex_draw(c, 7);
        if (px32(0, 0) != (cs[i].want | 0xE0u)) printf("    copies_filter case %u\n", i);
        CHECK_EQ(px32(0, 0), cs[i].want | 0xE0u);
    }
}

/* ---- step 3d-3a: bilinear filtering ------------------------------------------ */

typedef struct MTile {
    unsigned fmt, size, line, tmem, pal, tlut, ia;
    unsigned cs, ms, masks, shs, ct, mt, maskt, sht;
    uint32_t sl, tl, sh, th; /* u10.2 */
} MTile;
static int32_t sext9(int32_t v) { v &= 0x1FF; return v >= 0x100 ? v - 0x200 : v; }
/* The texel index along one axis after wrap / mirror (wiki "Set Tile":
   mask keeps `mask` bits, mirror flips odd repeats; masks above 10 act as
   10, angrylion) */
static int32_t m_wrap(int32_t x, unsigned mask, unsigned mirror) {
    if (!mask) return x;
    unsigned m = mask > 10 ? 10 : mask;
    if (mirror && ((x >> m) & 1)) x = ~x;
    return x & ((1 << m) - 1);
}
/* One axis: the coordinate (s10.5, 16 bits) -> integer, neighbour, fraction.
   Shift, then relative to the tile's low edge; clamping (clamp bit or mask
   0) to [0, hi - lo] drops the fraction; the neighbour is the next texel
   through the same wrap/mirror (NOT FROM THE WIKI: angrylion) */
static void m_axis(int32_t crd, unsigned shift, uint32_t lo, uint32_t hi, unsigned clamp, unsigned mask, unsigned mirror,
                   int32_t *i0, int32_t *i1, int32_t *frac) {
    int32_t v = (int16_t)(uint16_t)((uint32_t)crd & 0xFFFFu);
    if (shift >= 1 && shift <= 10) v >>= shift;
    else if (shift >= 11) v = (int16_t)(uint16_t)(((uint32_t)v << (16 - shift)) & 0xFFFFu);
    int32_t rel = v - (int32_t)(lo << 3), it = rel >> 5;
    *frac = rel & 31;
    if (clamp || !mask) {
        if ((v >> 3) >= (int32_t)hi) { it = (int32_t)(((hi >> 2) - (lo >> 2)) & 0x3FFu); *frac = 0; }
        else if (rel < 0) { it = 0; *frac = 0; }
    }
    *i0 = m_wrap(it, mask, mirror);
    *i1 = m_wrap(it + 1, mask, mirror);
}
/* Wiki: sample_type 1 is "2x2 bilinear", mid_texel "3-point (0) or average
   mode (1)": the three texels of the triangle (of the 2x2 square) the
   fraction falls in, t00 + fs (t10 - t00) + ft (t01 - t00) for fs + ft < 1
   and from t11 above, rounded to 1/32 (rounding, the >= 1 split and the
   average applying only at the exact centre, rounded: angrylion, NOT FROM
   THE WIKI) */
static int32_t m_filt(int32_t t00, int32_t t10, int32_t t01, int32_t t11, int32_t fs, int32_t ft, int mid) {
    if (mid && fs == 16 && ft == 16) return (t00 + t10 + t01 + t11 + 2) >> 2;
    if (fs + ft < 32) return t00 + ((fs * (t10 - t00) + ft * (t01 - t00) + 16) >> 5);
    return t11 + (((32 - fs) * (t01 - t11) + (32 - ft) * (t10 - t11) + 16) >> 5);
}
/* The filtered sample (r, g, b, a, each & 0x1FF) at coordinate (cs, ct) */
static void m_bilerp(const MTile *m, int32_t crd_s, int32_t crd_t, unsigned mid, unsigned conv, const int32_t k[4], int32_t out[4]) {
    int32_t s0, s1, fs, t0, t1, ft;
    m_axis(crd_s, m->shs, m->sl, m->sh, m->cs, m->masks, m->ms, &s0, &s1, &fs);
    m_axis(crd_t, m->sht, m->tl, m->th, m->ct, m->maskt, m->mt, &t0, &t1, &ft);
    /* rows: t's low 8 bits, the neighbour row one further unless the
       neighbour wrapped (angrylion: rows not masked again) */
    uint32_t r0 = (uint32_t)t0 & 0xFFu, r1;
    int32_t d = t1 - t0;
    r1 = (d >= -1 && d <= 1) ? r0 + (uint32_t)d : ((uint32_t)t1 & 0xFFu);
    int yuv = m->fmt == 1;
    int32_t s2 = s0 + 2 * (s1 - s0); /* YUV: chroma two texels on */
    int32_t c[4][4];
    if (!m->tlut) {
        m_texel_row(m->fmt, m->size, m->tmem, m->line, m->pal, (uint32_t)s0, r0, c[0]);
        m_texel_row(m->fmt, m->size, m->tmem, m->line, m->pal, (uint32_t)(yuv && m->size < 2 ? s2 : s1), r0, c[1]);
        m_texel_row(m->fmt, m->size, m->tmem, m->line, m->pal, (uint32_t)s0, r1, c[2]);
        m_texel_row(m->fmt, m->size, m->tmem, m->line, m->pal, (uint32_t)(yuv && m->size < 2 ? s2 : s1), r1, c[3]);
        if (yuv && m->size >= 2) { /* Y at s1, U/V at s0 + 2 sdiff */
            int32_t uv[4];
            m_texel_row(m->fmt, m->size, m->tmem, m->line, m->pal, (uint32_t)s2, r0, uv); c[1][0] = uv[0]; c[1][1] = uv[1];
            m_texel_row(m->fmt, m->size, m->tmem, m->line, m->pal, (uint32_t)s2, r1, uv); c[3][0] = uv[0]; c[3][1] = uv[1];
        }
        if (yuv) for (int q = 0; q < 4; q++) { c[q][0] = sext9(c[q][0]); c[q][1] = sext9(c[q][1]); }
    } else {
        int32_t sn = yuv ? s2 : s1;
        const uint32_t pos[4][2] = { { (uint32_t)s0, r0 }, { (uint32_t)sn, r0 }, { (uint32_t)s0, r1 }, { (uint32_t)sn, r1 } };
        for (int q = 0; q < 4; q++)
            m_entry(ram16(TEX + 2 * m_tlut_idx_row(m->fmt, m->size, m->tmem, m->line, m->pal, pos[q][0], pos[q][1])), m->ia, c[q]);
    }
    int upper = fs + ft >= 32;
    int32_t fsrg = yuv ? (fs >> 1 | (s0 & 1) << 4) : fs;
    int upperrg = fsrg + ft >= 32;
    if (upper != upperrg && (m->tlut || (yuv && m->size < 2))) /* B/A read the other way round */
        for (int ch = 2; ch < 4; ch++) {
            int32_t x = c[0][ch]; c[0][ch] = c[3][ch]; c[3][ch] = x;
            x = c[1][ch]; c[1][ch] = c[2][ch]; c[2][ch] = x;
        }
    if (!conv) {
        for (int ch = 0; ch < 4; ch++) {
            int32_t f = ch < 2 ? fsrg : fs;
            out[ch] = m_filt(c[0][ch], c[1][ch], c[2][ch], c[3][ch], f, ft, (int)mid) & 0x1FF;
        }
    } else { /* YUV conversion of t00 / t11 (Y from the B side, U/V from the R/G side) */
        const int32_t *yb = upper ? c[3] : c[0], *uv = upperrg ? c[3] : c[0];
        int32_t Y = yb[2], U = uv[0], V = uv[1];
        out[0] = (Y + (((2 * k[0] + 1) * V + 0x80) >> 8)) & 0x1FF;
        out[1] = (Y + (((2 * k[1] + 1) * U + (2 * k[2] + 1) * V + 0x80) >> 8)) & 0x1FF;
        out[2] = (Y + (((2 * k[3] + 1) * U + 0x80) >> 8)) & 0x1FF;
        out[3] = Y & 0x1FF;
    }
}
static uint64_t m_settile(const MTile *m, unsigned tn) {
    return c_settile_full(m->fmt, m->size, m->line, m->tmem, tn, m->pal, m->ct, m->mt, m->maskt, m->sht, m->cs, m->ms, m->masks, m->shs);
}

/* Bilinear sampling (other modes bit 45) of random textures: every format
   (YUV included), clamp / wrap / mirror / shift on random tiles with
   fractional edges, fractional coordinates and steps, mid_texel on and
   off, colour and alpha, and the YUV conversion instead of the filter
   (bi_lerp_0 = 0) for a fifth; TLUT palettes (loaded by LOAD_TLUT) with
   every tile kind in a third. */
static void test_rdp_bilerp_random(void) {
    static const unsigned fs[][2] = { { 0, 2 }, { 0, 3 }, { 3, 0 }, { 3, 1 }, { 3, 2 }, { 4, 0 }, { 4, 1 }, { 2, 0 }, { 2, 1 },
                                      { 1, 2 }, { 0, 0 }, { 0, 1 }, { 2, 2 }, { 1, 0 }, { 1, 1 }, { 1, 3 }, { 4, 2 } };
    unsigned upper_seen = 0, lower_seen = 0, centre_seen = 0, edge_seen = 0;
    for (unsigned t = 0; t < 1200; t++) {
        MTile m;
        m.fmt = fs[t % 17][0]; m.size = fs[t % 17][1];
        m.tlut = (t / 17) % 3 == 2; m.ia = rnd(2);
        m.line = 1 + rnd(8); m.tmem = rnd(m.tlut || m.size == 3 || m.fmt == 1 ? 0xC0 : 0x1C0); m.pal = rnd(16);
        m.cs = rnd(2); m.ms = rnd(2); m.masks = rnd(t % 3 ? 6 : 16); m.shs = t % 4 ? 0 : rnd(16);
        m.ct = rnd(2); m.mt = rnd(2); m.maskt = rnd(t % 3 ? 6 : 16); m.sht = t % 4 ? 0 : rnd(16);
        m.sl = rnd(40); m.tl = rnd(40); m.sh = m.sl + rnd(120); m.th = m.tl + rnd(120);
        unsigned mid = rnd(2), conv = rnd(5) == 0, alpha = rnd(4) == 0, tn = rnd(8), tn2 = (tn + 3) & 7u;
        uint32_t w = 1 + rnd(20), h = 1 + rnd(6);
        int32_t s0 = (int32_t)rnd(80 * 32) - 20 * 32, t0 = (int32_t)rnd(80 * 32) - 20 * 32;
        int32_t dsdx = (int32_t)rnd(4 << 10) - (2 << 10), dtdy = (int32_t)rnd(4 << 10) - (2 << 10);
        if (t % 5 == 0) { dsdx = 1 << 9; dtdy = 1 << 9; s0 &= ~15; t0 &= ~15; } /* half-texel steps from half texels: fractions 0 and 16 */
        reset();
        for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)rnd(256);
        for (unsigned i = 0; i < 256; i++) put16(ram, TEX + 2 * i, (uint16_t)rnd(0x10000));
        int32_t k[4];
        uint64_t cv = 0x2Cull << 56;
        for (int i = 0; i < 4; i++) { k[i] = (int32_t)rnd(512) - 256; cv |= (uint64_t)((uint32_t)k[i] & 0x1FFu) << (45 - 9 * i); }
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, w << 2, h << 2, tn, s0, t0, dsdx, dtdy);
        uint64_t om = PASS_OM | 1ull << 45 | (uint64_t)mid << 44 | (conv ? 0 : 1ull << 43) | (uint64_t)m.tlut << 47 | (uint64_t)m.ia << 46;
        uint64_t c[10] = { om, alpha ? CC_TEX0_ALPHA : CC_TEX0, cv, c_teximg(0, 2, 256, TEX), c_settile(0, 0, 0, 0x100, tn2, 0),
                           c_tilecmd(0x30, 0, 0, 255 << 2, 0, tn2), m_settile(&m, tn), c_tilecmd(0x32, m.sl, m.tl, m.sh, m.th, tn), r[0], r[1] };
        unsigned nc = 10;
        if (!m.tlut) { c[3] = c[6]; c[4] = c[7]; c[5] = c[8]; c[6] = c[9]; nc = 7; } /* keep TMEM's upper half random */
        tex_draw(c, nc);
        unsigned bad = 0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                int32_t cs_ = (s0 * 32 + dsdx * (int32_t)x) >> 5, ct_ = (t0 * 32 + dtdy * (int32_t)y) >> 5;
                int32_t o[4];
                m_bilerp(&m, cs_, ct_, mid, conv, k, o);
                if (alpha) o[0] = o[1] = o[2] = o[3];
                uint32_t want = (uint32_t)m_c9(o[0]) << 24 | (uint32_t)m_c9(o[1]) << 16 | (uint32_t)m_c9(o[2]) << 8 | 0xE0u;
                bad += px32(x, y) != want;
                int32_t a0, a1, f1, b0, b1, f2;
                m_axis(cs_, m.shs, m.sl, m.sh, m.cs, m.masks, m.ms, &a0, &a1, &f1);
                m_axis(ct_, m.sht, m.tl, m.th, m.ct, m.maskt, m.mt, &b0, &b1, &f2);
                if (f1 == 16 && f2 == 16) centre_seen++;
                else if (f1 + f2 >= 32) upper_seen++;
                else if (f1 || f2) lower_seen++;
                if (a1 - a0 != 1 || b1 - b0 != 1) edge_seen++;
            }
        if (bad) printf("    bilerp %u: fmt %u size %u tlut %u ia %u mid %u conv %u masks %u/%u: %u bad\n", t, m.fmt, m.size, m.tlut, m.ia, mid, conv, m.masks, m.maskt, bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.not_drawn, 0);
    }
    printf("    bilerp: upper %u lower %u centre %u wrap/mirror edges %u\n", upper_seen, lower_seen, centre_seen, edge_seen);
    CHECK_EQ(upper_seen > 1000 && lower_seen > 1000 && centre_seen > 100 && edge_seen > 1000, 1);
}

/* Hand-computed: I8 texels (0, 0) = 0, (1, 0) = 100, (0, 1) = 200,
   (1, 1) = 40, (3, 0) = 60, (4, 0) = 250, (3, 1) = 10.
   - fraction (8, 8): lower, 0 + (8 * 100 + 8 * 200 + 16) >> 5 = 75;
   - (24, 24): upper, 40 + (8 * 160 + 8 * 60 + 16) >> 5 = 95;
   - (16, 16) mid_texel: (0 + 100 + 200 + 40 + 2) >> 2 = 85;
   - (16, 16) without: upper, 40 + (16 * 160 + 16 * 60 + 16) >> 5 = 150;
   - s = 3.5 with mask 2 (4 texels): the neighbour wraps to texel 0:
     60 + (16 * (0 - 60) + 16) >> 5 = 60 - 30 = 30;
   - the same mirrored: the neighbour is texel 3 again: 60;
   - s = 3.5, t = 0.25 clamped at sh = 3: fraction 0, 60 + (8 * (10 - 60) +
     16) >> 5 = 48; unclamped (sh 15): 60 + (16 * 190 + 8 * -50 + 16) >> 5
     = 143. */
static void test_rdp_bilerp_hand(void) {
    static const struct { int32_t s, t; unsigned mid, masks, ms; uint32_t sh; unsigned want; } cs[] = {
        { 8, 8, 0, 0, 0, 15, 75 }, { 24, 24, 0, 0, 0, 15, 95 }, { 16, 16, 1, 0, 0, 15, 85 }, { 16, 16, 0, 0, 0, 15, 150 },
        { 112, 0, 0, 2, 0, 15, 30 }, { 112, 0, 0, 2, 1, 15, 60 }, { 112, 8, 0, 0, 0, 3, 48 }, { 112, 8, 0, 0, 0, 15, 143 },
    };
    static const uint32_t tx[][3] = { { 0, 0, 0 }, { 1, 0, 100 }, { 0, 1, 200 }, { 1, 1, 40 }, { 3, 0, 60 }, { 4, 0, 250 }, { 3, 1, 10 } };
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        reset();
        memset(rdp.tmem, 0, sizeof rdp.tmem);
        for (unsigned q = 0; q < 7; q++) rdp.tmem[m_taddr(0, 2, tx[q][0], tx[q][1], 8)] = (uint8_t)tx[q][2];
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 0, cs[i].s, cs[i].t, 0, 0);
        uint64_t om = PASS_OM | 1ull << 45 | 1ull << 43 | (uint64_t)cs[i].mid << 44;
        uint64_t c[6] = { om, CC_TEX0, c_settile_full(4, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, cs[i].ms, cs[i].masks, 0),
                          c_tilecmd(0x32, 0, 0, cs[i].sh << 2, 15 << 2, 0), r[0], r[1] };
        tex_draw(c, 6);
        if (red(0, 0) != cs[i].want) printf("    bilerp_hand case %u: %u\n", i, red(0, 0));
        CHECK_EQ(red(0, 0), cs[i].want);
    }
}

/* Point-sampled YUV4, YUV8, YUV32 (no conversion): found untested in 3d-3a
   (3d-2a's format test has YUV16 only). angrylion fetch_texel, NOT FROM
   THE WIKI: YUV4 the byte's upper nibble repeated, YUV8 the byte, as U = V
   = Y - 128 and Y; YUV32 U/V as YUV16, Y the upper half's byte at odd s,
   at even s the UV halfword's upper-half twin (alpha mixing its nibbles). */
static void test_rdp_tex_yuv_sizes_point(void) {
    for (unsigned t = 0; t < 120; t++) {
        unsigned size = (unsigned[]){ 0, 1, 3 }[t % 3], alpha = (t / 3) & 1u, line = 1 + rnd(6), tm = rnd(0xC0);
        uint32_t w = 1 + rnd(14), h = 1 + rnd(6);
        int32_t s0 = (int32_t)rnd(20 * 32), t0 = (int32_t)rnd(20 * 32), dsdx = (int32_t)rnd(2 << 10), dtdy = (int32_t)rnd(2 << 10);
        reset();
        for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)rnd(256);
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, w << 2, h << 2, 0, s0, t0, dsdx, dtdy);
        uint64_t c[6] = { PASS_OM | 1ull << 43, alpha ? CC_TEX0_ALPHA : CC_TEX0, c_settile(1, size, line, tm, 0, 0),
                          c_tilecmd(0x32, 0, 0, 63 << 2, 63 << 2, 0), r[0], r[1] };
        tex_draw(c, 6);
        unsigned bad = 0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                uint32_t u = (uint32_t)((s0 * 32 + dsdx * (int32_t)x) >> 10), v = (uint32_t)((t0 * 32 + dtdy * (int32_t)y) >> 10);
                int32_t tc[4];
                m_texel(1, size, tm, line, 0, u, v, tc);
                if (alpha) tc[0] = tc[1] = tc[2] = tc[3];
                bad += px32(x, y) != ((uint32_t)m_c9(tc[0]) << 24 | (uint32_t)m_c9(tc[1]) << 16 | (uint32_t)m_c9(tc[2]) << 8 | 0xE0u);
            }
        if (bad) printf("    yuv_sizes %u: size %u alpha %u: %u bad\n", t, size, alpha, bad);
        CHECK_EQ(bad, 0);
    }
}

/* Bilinear edge cases found by mutation testing (3d-3a), NOT FROM THE WIKI
   (angrylion fetch_texel_quadro / tcmask_coupled). I8, line 1, texel 0 of
   row 255 (byte 2040 ^ 4) = 50, of "row 256" (byte 2048) = 90, of row 0 = 10:
   - t = 255.5 (no mask, th 300): the neighbour row is 256, not masked to
     8 bits: 50 + (16 * (90 - 50) + 16) >> 5 = 70 (row 0 would give 30);
   - t = 511.5 with mask_t 9: t is at the wrap point and the step back is
     -(t & 0xFF), to row 0: 30 (a step of -511 reaches "row -256", byte
     0x800: 70);
   - a YUV16 tile with mid_texel at fraction (16, 16): B/A average, R/G
     (whose s fraction is halved) do not (model m_bilerp). */
static void test_rdp_bilerp_edges(void) {
    static const struct { int32_t t; unsigned maskt; uint32_t th; unsigned want; } cs[] = { { 255 * 32 + 16, 0, 300, 70 }, { 511 * 32 + 16, 9, 1000, 30 } };
    for (unsigned i = 0; i < 2; i++) {
        reset();
        memset(rdp.tmem, 0, sizeof rdp.tmem);
        rdp.tmem[2040 ^ 4] = 50; rdp.tmem[2048] = 90; rdp.tmem[0] = 10;
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 0, 0, cs[i].t, 0, 0);
        uint64_t c[6] = { PASS_OM | 1ull << 45 | 1ull << 43, CC_TEX0, c_settile_full(4, 1, 1, 0, 0, 0, 0, 0, cs[i].maskt, 0, 0, 0, 0, 0),
                          c_tilecmd(0x32, 0, 0, 15 << 2, cs[i].th << 2, 0), r[0], r[1] };
        tex_draw(c, 6);
        if (red(0, 0) != cs[i].want) printf("    bilerp_edges case %u: %u\n", i, red(0, 0));
        CHECK_EQ(red(0, 0), cs[i].want);
    }
    unsigned differ = 0;
    for (unsigned i = 0; i < 40; i++) {
        MTile m = { 1, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 63 << 2, 63 << 2 };
        reset();
        for (unsigned q = 0; q < 0x1000; q++) rdp.tmem[q] = (uint8_t)rnd(256);
        int32_t s0 = (int32_t)(rnd(30) * 32 + 16), t0 = (int32_t)(rnd(30) * 32 + 16);
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 0, s0, t0, 0, 0);
        uint64_t c[6] = { PASS_OM | 1ull << 45 | 1ull << 44 | 1ull << 43, CC_TEX0, m_settile(&m, 0), c_tilecmd(0x32, 0, 0, m.sh, m.th, 0), r[0], r[1] };
        tex_draw(c, 6);
        const int32_t k[4] = { 0, 0, 0, 0 };
        int32_t o[4], o2[4];
        m_bilerp(&m, s0, t0, 1, 0, k, o);
        m_bilerp(&m, s0, t0, 0, 0, k, o2);
        differ += o[2] != o2[2]; /* the centre average did apply to B */
        CHECK_EQ(px32(0, 0), (uint32_t)m_c9(o[0]) << 24 | (uint32_t)m_c9(o[1]) << 16 | (uint32_t)m_c9(o[2]) << 8 | 0xE0u);
    }
    CHECK_EQ(differ > 20, 1);
}

/* ---- step 3d-3b: perspective correction, textured triangles ------------------ */

/* Model of the perspective divide (NOT FROM THE WIKI: angrylion
   tcdiv_persp + tclod_tcclamp, restated): w's low 15 bits normalized
   (shift = 14 - the top set bit, at most 14), the reciprocal
   point[m >> 8] + slope[m >> 8] * (m & 0xFF) / 256 by linear interpolation
   in the hardware tables (m the 14 bits below the top bit; slopes stored as
   0x400 - 1 - slope), coordinate = s * rcp >> (13 - shift), saturated to 16
   bits; w <= 0 (as 16 bits signed) gives 0x7FFF. So w = 0x4000 (0.5)
   doubles s exactly. A separate Python transcription of angrylion agrees
   with this statement for every w and 13 s values each (851968 cases). */
static const int32_t m_point[64] = {
    0x4000, 0x3f04, 0x3e10, 0x3d22, 0x3c3c, 0x3b5d, 0x3a83, 0x39b1, 0x38e4, 0x381c, 0x375a, 0x369d, 0x35e5, 0x3532, 0x3483, 0x33d9,
    0x3333, 0x3291, 0x31f4, 0x3159, 0x30c3, 0x3030, 0x2fa1, 0x2f15, 0x2e8c, 0x2e06, 0x2d83, 0x2d03, 0x2c86, 0x2c0b, 0x2b93, 0x2b1e,
    0x2aab, 0x2a3a, 0x29cc, 0x2960, 0x28f6, 0x288e, 0x2828, 0x27c4, 0x2762, 0x2702, 0x26a4, 0x2648, 0x25ed, 0x2594, 0x253d, 0x24e7,
    0x2492, 0x243f, 0x23ee, 0x239e, 0x234f, 0x2302, 0x22b6, 0x226c, 0x2222, 0x21da, 0x2193, 0x214d, 0x2108, 0x20c5, 0x2082, 0x2041 };
static const int32_t m_slope[64] = {
    0xf03, 0xf0b, 0xf11, 0xf19, 0xf20, 0xf25, 0xf2d, 0xf32, 0xf37, 0xf3d, 0xf42, 0xf47, 0xf4c, 0xf50, 0xf55, 0xf59,
    0xf5d, 0xf62, 0xf64, 0xf69, 0xf6c, 0xf70, 0xf73, 0xf76, 0xf79, 0xf7c, 0xf7f, 0xf82, 0xf84, 0xf87, 0xf8a, 0xf8c,
    0xf8e, 0xf91, 0xf93, 0xf95, 0xf97, 0xf99, 0xf9b, 0xf9d, 0xf9f, 0xfa1, 0xfa3, 0xfa4, 0xfa6, 0xfa8, 0xfa9, 0xfaa,
    0xfac, 0xfae, 0xfaf, 0xfb0, 0xfb2, 0xfb3, 0xfb5, 0xfb5, 0xfb7, 0xfb8, 0xfb9, 0xfba, 0xfbc, 0xfbc, 0xfbe, 0xfbe };
static int32_t m_s16(int32_t v) { return (int32_t)(int16_t)(uint16_t)((uint32_t)v & 0xFFFFu); }
static int32_t m_persp(int32_t s, int32_t w) {
    if (m_s16(w) <= 0) return 0x7FFF;
    uint32_t w15 = (uint32_t)w & 0x7FFFu;
    int32_t top = 0;
    for (int32_t b = 0; b < 15; b++) if (w15 >> b & 1u) top = b;
    int32_t shift = w15 ? 14 - top : 14;
    int32_t m = (int32_t)((w15 << shift) & 0x3FFFu), idx = m >> 8, fr = m & 0xFF;
    int32_t slope = (m_slope[idx] & 0x3FF) - 0x3FF;
    int32_t rcp = (m_point[idx] + ((slope * fr * 4) >> 10)) & 0x7FFF;
    int64_t prod = (int64_t)m_s16(s) * rcp;
    int64_t v = shift < 14 ? prod >> (13 - shift) : prod * 2;
    if (v > 32767) return 0x7FFF;
    if (v < -32768) return 0x8000;
    return (int32_t)(v & 0xFFFF);
}
/* An RGBA16 texture whose texel (u, v), 32 x 32, is (u, v, 1, 1): a pixel
   shows which texel it sampled. Tile 0, line 8, clamped to 0..31. */
static void tmem_uv16(void) {
    for (uint32_t v = 0; v < 32; v++)
        for (uint32_t u = 0; u < 32; u++) {
            uint32_t a = m_taddr(0, 8, u, v, 16);
            uint16_t h = (uint16_t)(u << 11 | v << 6 | 1u << 1 | 1u);
            rdp.tmem[a] = (uint8_t)(h >> 8); rdp.tmem[a + 1] = (uint8_t)h;
        }
}
static int32_t m_clamp31(int32_t c) { int32_t t = m_s16(c) >> 5; return t < 0 ? 0 : t > 31 ? 31 : t; }
/* Draw the test_rdp_1cycle_shade triangle (lines 1-5, pixels 2..9) textured
   (command 0x0A: edges + the texture block, wiki "Optional Texture
   Properties", s t w at (xh, floor(yh)) s10.21, d/dx, d/de) with s, t, w
   starting at v, stepping dx per pixel and de per line */
static void persp_tri(const int32_t v[3], const int32_t dx[3], const int32_t de[3], uint64_t om) {
    uint64_t w[12];
    tri_words(w, 0x0A, 1, 6 << 2, 6 << 2, 1 << 2, PX(10), 0, PX(2), 0, PX(10), 0);
    const int32_t v4[4] = { v[0], v[1], v[2], 0 }, dx4[4] = { dx[0], dx[1], dx[2], 0 }, de4[4] = { de[0], de[1], de[2], 0 };
    shade_words(w + 4, v4, dx4, de4, de4);
    uint64_t c[16] = { om | 1ull << 43, CC_TEX0, c_settile(0, 2, 8, 0, 0, 0), c_tilecmd(0x32, 0, 0, 31 << 2, 31 << 2, 0) };
    for (int i = 0; i < 12; i++) c[4 + i] = w[i];
    tex_draw(c, 16);
}

/* Wiki: persp_tex_en (bit 51) "enables perspective correction of texture
   coordinates": the texture coordinate is s / w, t / w with w the
   interpolated perspective scale (s10.21 like s, t). Random triangles,
   s, t, w varying across x and y, w from 1/16 to 1 and some <= 0;
   coordinates that overflow 16 bits saturate. Without bit 51 the same
   triangles sample s, t directly. Each pixel's sampled texel is read back
   from the (u, v) texture. */
static void test_rdp_persp_triangles(void) {
    unsigned sat = 0, carry = 0, checked = 0;
    for (unsigned t = 0; t < 400; t++) {
        unsigned persp = t % 4 != 3;
        int32_t v[3], dx[3], de[3];
        for (int c = 0; c < 2; c++) {
            v[c] = (int32_t)rnd(t % 5 == 0 ? 0x8000 : 0x1000) - 0x200;  /* s10.5 integer part: -16 .. 112 texels, sometimes far */
            v[c] = (int32_t)((uint32_t)v[c] << 16) + (int32_t)rnd(0x10000);
            dx[c] = ((int32_t)rnd(0x2000) - 0x1000) * 1024;
            de[c] = ((int32_t)rnd(0x2000) - 0x1000) * 1024;
        }
        v[2] = (int32_t)((0x800 + rnd(0x7800)) << 16);                 /* w 1/16 .. 1 */
        if (t % 7 == 0) v[2] = (int32_t)(rnd(0x400) << 16);            /* near 0 */
        if (t % 11 == 0) v[2] = (int32_t)((0x8000 + rnd(0x8000)) << 16); /* negative */
        dx[2] = ((int32_t)rnd(0x400) - 0x200) * 4096;
        de[2] = ((int32_t)rnd(0x400) - 0x200) * 4096;
        reset();
        tmem_uv16();
        persp_tri(v, dx, de, PASS_OM | (uint64_t)persp << 51);
        unsigned bad = 0;
        for (unsigned y = 0; y < 7; y++)
            for (unsigned x = 0; x < 12; x++) {
                uint32_t want = 0;
                if (y >= 1 && y <= 5 && x >= 2 && x <= 9) {
                    int32_t val[3];
                    for (int c = 0; c < 3; c++)
                        val[c] = (int32_t)((uint32_t)v[c] + (uint32_t)dx[c] * (x - 2) + (uint32_t)de[c] * (y - 1)) >> 16;
                    int32_t cs = val[0], ct = val[1];
                    if (persp) {
                        cs = m_persp(val[0], val[2]); ct = m_persp(val[1], val[2]);
                        sat += cs == 0x7FFF || cs == 0x8000;
                        carry += m_s16(val[2]) <= 0;
                    }
                    int32_t u = m_clamp31(cs), vv = m_clamp31(ct);
                    want = (uint32_t)rep5m((uint32_t)u) << 24 | (uint32_t)rep5m((uint32_t)vv) << 16 | (uint32_t)rep5m(1) << 8 | 0xE0u;
                    checked++;
                }
                bad += px32(x, y) != want;
            }
        if (bad) printf("    persp_tri %u: persp %u w %08x: %u bad\n", t, persp, (uint32_t)v[2], bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.not_drawn, 0);
    }
    printf("    persp: %u pixels, %u saturated, %u with w <= 0\n", checked, sat, carry);
    CHECK_EQ(sat > 200 && carry > 200, 1);
}

/* Hand values: w = 0x4000 (0.5) doubles s exactly, 0x2000 quadruples, w
   0x7FFF leaves s exactly: shift 0, m = 0x3FFF (index 63, fraction 0xFF),
   slope 0x3BE - 0x3FF = -65, rcp = 0x2041 + (-65 * 255 * 4 >> 10) = 8257 -
   65 = 8192 = 2^13 (s = 320 stays texel 10, 352 texel 11; my first guess,
   texel 9, assumed a reciprocal below 2^13 and was wrong before this test
   ran: corrected by the arithmetic above and the Python transcription);
   w = 0 or negative saturates to 0x7FFF (texel 31
   after clamping), as does an overflow (s = 20000 / 0x1000); a negative
   overflow to 0x8000 (texel 0). Constant s, t, w over the triangle. */
static void test_rdp_persp_hand(void) {
    static const struct { int32_t s, w; int32_t texel; } cs[] = {
        { 160, 0x4000, 10 }, { 64, 0x2000, 8 }, { 320, 0x7FFF, 10 }, { 320, 0, 31 }, { 320, 0x9000, 31 },
        { 20000, 0x1000, 31 }, { -20000, 0x1000, 0 }, { 352, 0x7FFF, 11 },
    };
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        const int32_t v[3] = { cs[i].s * 65536, 5 << 21, (int32_t)((uint32_t)cs[i].w << 16) }, z[3] = { 0, 0, 0 };
        reset();
        tmem_uv16();
        persp_tri(v, z, z, PASS_OM | 1ull << 51);
        if ((int32_t)(red(5, 3) >> 3) != cs[i].texel) printf("    persp_hand case %u: texel %u\n", i, red(5, 3) >> 3);
        CHECK_EQ(red(5, 3) >> 3, (unsigned)cs[i].texel);
        CHECK_EQ(m_clamp31(m_persp(cs[i].s, cs[i].w)), cs[i].texel); /* the model agrees */
    }
}

/* Texture rectangles have no w: with perspective on, w = 0 and every
   coordinate saturates (angrylion, NOT FROM THE WIKI; the SDK turns
   perspective off for rectangles): every pixel samples texel (31, 31). */
static void test_rdp_persp_rect(void) {
    reset();
    tmem_uv16();
    uint64_t r[2];
    c_texrect(r, 0, 0, 0, 4 << 2, 2 << 2, 0, 0, 0, 1 << 10, 1 << 10);
    uint64_t c[6] = { PASS_OM | 1ull << 43 | 1ull << 51, CC_TEX0, c_settile(0, 2, 8, 0, 0, 0), c_tilecmd(0x32, 0, 0, 31 << 2, 31 << 2, 0), r[0], r[1] };
    tex_draw(c, 6);
    for (uint32_t x = 0; x < 4; x++) CHECK_EQ(px32(x, 1), (uint32_t)rep5m(31) << 24 | (uint32_t)rep5m(31) << 16 | (uint32_t)rep5m(1) << 8 | 0xE0u);
    c[0] = PASS_OM | 1ull << 43;
    tex_draw(c, 6);
    for (uint32_t x = 0; x < 4; x++) CHECK_EQ(red(x, 1) >> 3, x);
}

/* A textured triangle with vertical edges at xa and xb (pixels xa..xb-1),
   lines 1..n, left- or right-major (the major edge, where s t w start, at
   xa or xb), an optional scissor left edge, combiner cc */
static void persp_tri_g(const int32_t v[3], const int32_t dx[3], const int32_t de[3], uint64_t om, uint64_t cc,
                        unsigned lft, int32_t xa, int32_t xb, int32_t n, uint32_t sc_ulx) {
    uint64_t w[12];
    int32_t major = lft ? xa : xb, minor = lft ? xb : xa;
    tri_words(w, 0x0A, (int)lft, (1 + n) * 4, (1 + n) * 4, 1 << 2, PX(minor), 0, PX(major), 0, PX(minor), 0);
    const int32_t v4[4] = { v[0], v[1], v[2], 0 }, dx4[4] = { dx[0], dx[1], dx[2], 0 }, de4[4] = { de[0], de[1], de[2], 0 };
    shade_words(w + 4, v4, dx4, de4, de4);
    uint64_t c[17] = { c_scissor(sc_ulx << 2, 0, (TW - 1) << 2, TH << 2), om | 1ull << 43, cc, c_settile(0, 2, 8, 0, 0, 0), c_tilecmd(0x32, 0, 0, 31 << 2, 31 << 2, 0) };
    for (int i = 0; i < 12; i++) c[5 + i] = w[i];
    tex_draw(c, 17);
}
/* the model's (u, v) at pixel (x, y) of such a triangle */
static void m_persp_uv(const int32_t v[3], const int32_t dx[3], const int32_t de[3], int32_t xh, int32_t x, int32_t y, int persp, int32_t *u, int32_t *vv) {
    int32_t val[3];
    for (int c = 0; c < 3; c++)
        val[c] = (int32_t)((uint32_t)v[c] + (uint32_t)dx[c] * (uint32_t)(x - xh) + (uint32_t)de[c] * (uint32_t)(y - 1)) >> 16;
    int32_t cs = persp ? m_persp(val[0], val[2]) : val[0], ct = persp ? m_persp(val[1], val[2]) : val[1];
    *u = m_clamp31(cs); *vv = m_clamp31(ct);
}
static uint32_t uv_px(int32_t u, int32_t v) { return (uint32_t)rep5m((uint32_t)u) << 24 | (uint32_t)rep5m((uint32_t)v) << 16 | (uint32_t)rep5m(1) << 8 | 0xE0u; }

/* Perspective gaps found by mutation testing (3d-3b):
   - right-major triangles (s t w start at the right edge and step by -d/dx
     to the left), with perspective;
   - a scissor cutting the triangle's start: w (like s, t) is advanced over
     the cut pixels;
   - TEX1 (next pixel) in perspective, and at the end of a long span (11
     pixels) its w (like s, t) comes from the next line's start (wiki RH#001
     "TEX1 reads next pixel TEX0", the line end per angrylion);
   - w = 1: the divide's shift-14 case doubles the product: s = -1 gives
     -32768 (texel -1024); with mask 10 and mirror that is texel 1023, byte
     2046 of TMEM, which in the (u, v) texture holds texel (29, 31) (row 31,
     odd: halves swapped); without the doubling -16384 would land in row 15. */
static void test_rdp_persp_mutation_gaps(void) {
    for (unsigned t = 0; t < 120; t++) {
        unsigned lft = t & 1u, cut = (t >> 1) & 1u, tex1 = t % 3 == 2;
        int32_t v[3], dx[3], de[3];
        for (int c = 0; c < 2; c++) {
            v[c] = (int32_t)(((uint32_t)rnd(0x400)) << 16);
            dx[c] = ((int32_t)rnd(0x800) - 0x400) * 1024;
            de[c] = ((int32_t)rnd(0x800) - 0x400) * 1024;
        }
        v[2] = (int32_t)((0x1000 + rnd(0x7000)) << 16);
        dx[2] = ((int32_t)rnd(0x400) - 0x200) * 8192;
        de[2] = ((int32_t)rnd(0x400) - 0x200) * 8192;
        int32_t xa = 2, xb = tex1 ? 13 : 10, n = 4;
        uint32_t sc = cut ? 5 : 0;
        reset();
        tmem_uv16();
        persp_tri_g(v, dx, de, PASS_OM | 1ull << 51, tex1 ? CC_TEX1 : CC_TEX0, lft, xa, xb, n, sc);
        int32_t xh = lft ? xa : xb;
        unsigned bad = 0;
        for (int32_t y = 0; y < 7; y++)
            for (int32_t x = 0; x < 16; x++) {
                uint32_t want = 0;
                if (y >= 1 && y <= n && x >= xa && x < xb && x >= (int32_t)sc) {
                    int32_t px_ = x, py = y;
                    if (tex1) { /* the next pixel along the drawing direction */
                        /* Right-major spans run from xb - 1 down to the
                           scissor/xa, the major edge xb one past the first
                           pixel (length + offset = xb - lo); their last
                           pixel's TEX1 is the next line's start (s, t, w at
                           the major edge) when that is over 7. Left-major
                           spans with an integer minor edge xb end at pixel
                           xb itself, uncovered and not drawn (the walker's
                           span lx = xb, checked), so the last drawn pixel's
                           TEX1 is simply the next pixel along (as for the
                           rectangle in test_rdp_tex_tex1_next_pixel, whose
                           right edge is put at x + 0.5 to reach the rule). */
                        int32_t lo = xa > (int32_t)sc ? xa : (int32_t)sc;
                        if (!lft && x == lo && xb - lo > 7 && y < n) { px_ = xh; py = y + 1; }
                        else px_ = x + (lft ? 1 : -1);
                    }
                    int32_t u, vv;
                    m_persp_uv(v, dx, de, xh, px_, py, 1, &u, &vv);
                    want = uv_px(u, vv);
                }
                bad += px32((unsigned)x, (unsigned)y) != want;
            }
        if (bad) printf("    persp_gaps %u: lft %u cut %u tex1 %u: %u bad\n", t, lft, cut, tex1, bad);
        CHECK_EQ(bad, 0);
    }
    /* w = 1, s = -1, mask 10 mirrored */
    reset();
    tmem_uv16();
    const int32_t v1[3] = { -65536, 0, 1 << 16 }, z[3] = { 0, 0, 0 };
    uint64_t w[12];
    tri_words(w, 0x0A, 1, 6 << 2, 6 << 2, 1 << 2, PX(10), 0, PX(2), 0, PX(10), 0);
    const int32_t v4[4] = { v1[0], v1[1], v1[2], 0 }, z4[4] = { 0, 0, 0, 0 };
    (void)z;
    shade_words(w + 4, v4, z4, z4, z4);
    uint64_t c[16] = { PASS_OM | 1ull << 51 | 1ull << 43, CC_TEX0, c_settile_full(0, 2, 8, 0, 0, 0, 0, 0, 0, 0, 0, 1, 10, 0),
                       c_tilecmd(0x32, 0, 0, 31 << 2, 31 << 2, 0) };
    for (int i = 0; i < 12; i++) c[4 + i] = w[i];
    tex_draw(c, 16);
    CHECK_EQ(px32(5, 3), uv_px(29, 31));
}

/* ---- step 3d-3c: texture LOD in 1-cycle -------------------------------------- */

/* Model of the LOD selection, restated from angrylion (tclod_4x17_to_15,
   lodfrac_lodtile_signals), NOT FROM THE WIKI except where noted:
   lod = the larger of |ds|, |dt| (s10.5 units, so 32 = one texel per
   pixel) between two sample positions, a negative difference counting one
   less, 0x4000 and up (or any coordinate over/underflowing) "distant";
   below 32 or below min_level: magnified, the base tile (wiki: "less than
   the minimum LOD level, tile 0 is used"); otherwise level
   floor(log2(lod / 32)) (wiki: L = 32 * 2^(N - base)) taken from the low 8
   bits of lod / 32, distant from the maximum level (or at 0x2000+), the
   maximum level when distant. LOD fraction: the position between levels in
   1/256 (wrapped to 8 bits), 0xFF when distant, 0 when magnified, unless
   detail or sharpen (then lod * 8 or min_level * 8 when magnified, +0x100
   for sharpen). Detail selects one tile further when not magnified. */
typedef struct MLod { unsigned min_level, max_level, prim_tile, lod_en, detail, sharpen; } MLod;
static void m_lod(const MLod *m, int clamp, int32_t lod, unsigned *tile, int32_t *lf) {
    unsigned l = 0; int magnify = 0, distant;
    if (clamp || lod >= 0x4000) { distant = 1; *lf = 0xFF; }
    else if (lod < (int32_t)m->min_level || lod < 32) {
        magnify = 1; distant = m->max_level == 0;
        int32_t b = lod < (int32_t)m->min_level ? (int32_t)m->min_level : lod;
        *lf = (!m->sharpen && !m->detail) ? (distant ? 0xFF : 0) : (b * 8 | (m->sharpen ? 0x100 : 0));
    } else {
        uint32_t q = ((uint32_t)lod >> 5) & 0xFFu;
        for (unsigned b = 1; b < 8; b++) if (q >> b & 1u) l = b;
        distant = m->max_level ? (lod >= 0x2000 || l >= m->max_level) : 1;
        *lf = (!m->sharpen && !m->detail && distant) ? 0xFF : ((lod * 8) >> l) & 0xFF;
    }
    if (m->lod_en) {
        if (distant) l = m->max_level;
        *tile = (m->prim_tile + l + (m->detail && !magnify ? 1u : 0u)) & 7u;
    }
}
/* The coordinate at pixel position x of line y (s, t, w upper halves) */
static void m_vals(const int32_t v[3], const int32_t dx[3], const int32_t de[3], int32_t xh, int32_t x, int32_t y, int32_t out[3]) {
    for (int c = 0; c < 3; c++) out[c] = (int32_t)((uint32_t)v[c] + (uint32_t)dx[c] * (uint32_t)(x - xh) + (uint32_t)de[c] * (uint32_t)(y - 1)) >> 16;
}
/* raw divide output for the LOD: the value (17 bits suffice) and whether it
   over/underflowed (w <= 0 or outside 17 bits signed) */
static int32_t m_raw(int32_t c, int32_t w, int persp, int *flag) {
    if (!persp) { *flag = 0; return m_s16(c); }
    if (m_s16(w) <= 0) { *flag = 1; return 0; }
    uint32_t w15 = (uint32_t)w & 0x7FFFu;
    int32_t top = 0;
    for (int32_t b = 0; b < 15; b++) if (w15 >> b & 1u) top = b;
    int32_t shift = w15 ? 14 - top : 14;
    int32_t m = (int32_t)((w15 << shift) & 0x3FFFu), idx = m >> 8, fr = m & 0xFF;
    int32_t rcp = (m_point[idx] + ((((m_slope[idx] & 0x3FF) - 0x3FF) * fr * 4) >> 10)) & 0x7FFF;
    int64_t prod = (int64_t)m_s16(c) * rcp;
    int64_t v = shift < 14 ? prod >> (13 - shift) : prod * 2;
    *flag = v < -65536 || v > 65535;
    return (int32_t)v;
}
static int32_t m_lod_of(const int32_t a[3], const int32_t b[3], int persp, int *clamp) {
    int fa0, fa1, fb0, fb1;
    int32_t as = m_raw(a[0], a[2], persp, &fa0), at = m_raw(a[1], a[2], persp, &fa1);
    int32_t bs = m_raw(b[0], b[2], persp, &fb0), bt = m_raw(b[1], b[2], persp, &fb1);
    *clamp = fa0 || fa1 || fb0 || fb1;
    int32_t ds = bs - as, dt = bt - at;
    if (ds < 0) ds = -ds - 1;
    if (dt < 0) dt = -dt - 1;
    int32_t d = ds > dt ? ds : dt;
    return d >= 0x4000 ? (d & 0x7FFF) | 0x4000 : d;
}
/* Per-pixel (tile, fraction) of a vertical-edge triangle (lines 1..n, edges
   xa, xb, left-/right-major, scissor sc), following the sample positions:
   pixel 0 of a span from (next, far) = (+1, +2), near the end of the span
   (+1, -1) or the next line's start (+0, +1); every later pixel inherits
   the TEX1 sample's, taken at (+1, +2) from it or, near the span's end, at
   (+1, -1) / the next line's (+0, +1) / (+1, +2) / (+0, +1) depending on
   the span's length (over 7, exactly 7, exactly 6) (angrylion, NOT FROM
   THE WIKI). Writes tile / fraction for the drawn pixels into tl[y][x],
   lfv[y][x]. */
static void m_lod_tri(const MLod *m, const int32_t v[3], const int32_t dx[3], const int32_t de[3], unsigned lft, int32_t xa, int32_t xb,
                      int32_t n, int32_t sc, int persp, unsigned tl[8][16], int32_t lfv[8][16], unsigned tl1[8][16]) {
    int32_t xh = lft ? xa : xb, inc = lft ? 1 : -1, lo = xa > sc ? xa : sc;
    unsigned tile1 = m->prim_tile, newtile = m->prim_tile;
    int32_t lf = 0, prelf = 0;
    for (int32_t y = 1; y <= n; y++) {
        int32_t start = lft ? lo : xb - 1, scd = lft ? lo - xa : 1, length = lft ? xb - lo : xb - 1 - lo;
        int32_t L = length + scd;
        int lng = L > 7, mid = L == 7, olm = L == 6, nlv = y < n;
        for (int32_t j = 0; j <= length; j++) {
            int32_t x = start + j * inc, a[3], b[3];
            int endspan = j == length, pre = j == length - 1, clamp;
            if (j == 0) {
                if (endspan && lng && nlv) m_vals(v, dx, de, xh, xh, y + 1, a); else m_vals(v, dx, de, xh, x + inc, y, a);
                if (nlv && endspan && lng) m_vals(v, dx, de, xh, xh + inc, y + 1, b);
                else if (nlv && ((pre && lng) || (endspan && mid))) m_vals(v, dx, de, xh, x - inc, y, b);
                else m_vals(v, dx, de, xh, x + 2 * inc, y, b);
                int32_t lod = m_lod_of(a, b, persp, &clamp);
                m_lod(m, clamp, lod, &tile1, &lf);
            } else { tile1 = newtile; lf = prelf; }
            if (x >= lo && x < xb) { tl[y][x] = tile1; lfv[y][x] = lf; }
            /* the TEX1 sample (pixel j + 1) */
            int nextspan = endspan, es = j + 1 == length, ps = j + 2 == length;
            int32_t c = x + inc; /* its position */
            int32_t kn = 1, kf = 2, onnl = 0;
            if (nlv) {
                if (!nextspan) {
                    if (!es || !lng) { if ((ps && lng) || (es && mid)) kf = -1; }
                    else { onnl = 1; kn = 0; kf = 1; }
                } else if (lng) { onnl = 1; kn = 1; kf = 2; }
                else if (mid) { onnl = 1; kn = 0; kf = 1; }
                else if (olm) kf = -1;
            }
            if (onnl) { m_vals(v, dx, de, xh, xh + kn * inc, y + 1, a); m_vals(v, dx, de, xh, xh + kf * inc, y + 1, b); }
            else { m_vals(v, dx, de, xh, c + kn * inc, y, a); m_vals(v, dx, de, xh, c + kf * inc, y, b); }
            int32_t lod = m_lod_of(a, b, persp, &clamp);
            m_lod(m, clamp, lod, &newtile, &prelf);
            if (x >= lo && x < xb) tl1[y][x] = newtile; /* the TEX1 input's tile at this pixel */
        }
    }
}
/* 8 tiles, each an 8 x 8 wrapped I8 texture of the constant (k + 1) * 28 */
static void tmem_lod_tiles(uint64_t *c) {
    for (unsigned k = 0; k < 8; k++) {
        for (unsigned i = 0; i < 64; i++) rdp.tmem[k * 64 + i] = (uint8_t)((k + 1) * 28);
        c[2 * k] = c_settile_full(4, 1, 1, k * 8, k, 0, 0, 0, 3, 0, 0, 0, 3, 0);
        c[2 * k + 1] = c_tilecmd(0x32, 0, 0, 7 << 2, 7 << 2, k);
    }
}
static void lod_tri_draw(const int32_t v[3], const int32_t dx[3], const int32_t de[3], uint64_t om, uint64_t cc, unsigned lft,
                         int32_t xa, int32_t xb, int32_t n, uint32_t sc, unsigned prim_tile, unsigned max_level, unsigned min_level) {
    uint64_t w[12];
    int32_t major = lft ? xa : xb, minor = lft ? xb : xa;
    tri_words(w, 0x0A, (int)lft, (1 + n) * 4, (1 + n) * 4, 1 << 2, PX(minor), 0, PX(major), 0, PX(minor), 0);
    w[0] |= (uint64_t)prim_tile << 48 | (uint64_t)max_level << 51;
    const int32_t v4[4] = { v[0], v[1], v[2], 0 }, dx4[4] = { dx[0], dx[1], dx[2], 0 }, de4[4] = { de[0], de[1], de[2], 0 };
    shade_words(w + 4, v4, dx4, de4, de4);
    uint64_t c[34];
    tmem_lod_tiles(c);
    c[16] = c_scissor(sc << 2, 0, (TW - 1) << 2, TH << 2);
    c[17] = om | 1ull << 43;
    c[18] = cc;
    c[19] = 0x3Aull << 56 | (uint64_t)min_level << 40; /* SET_PRIM_COLOR: min level */
    for (int i = 0; i < 12; i++) c[20 + i] = w[i];
    tex_draw(c, 32);
}

/* Random triangles with LOD (tex_lod_en), detail, sharpen on and off,
   random prim tile, maximum level, minimum level, left/right major, widths
   1..12 (spans of every length class), a scissor cutting the start,
   derivatives from fractions of a texel to hundreds of texels per pixel,
   some in perspective: each pixel's tile (from the texel value) and LOD
   fraction (LOD_FRACTION through the combiner, a second draw) against the
   model; and the TEX1 input's tile (each pixel's next sample, including
   the span-end cases, which only TEX1 shows at a span's last pixel).
   History: the TEX1 pass was added after the first mutation run (3d-3c). */
static void test_rdp_lod_random(void) {
    unsigned tiles_seen = 0, frac_mid = 0, checked = 0;
    static unsigned tl[8][16];
    static int32_t lfv[8][16];
    static unsigned tl1[8][16];
    for (unsigned t = 0; t < 600; t++) {
        MLod m = { rnd(t % 4 ? 8 : 32), rnd(8), rnd(8), t % 5 != 4, rnd(3) == 0, rnd(3) == 0 };
        unsigned lft = rnd(2), persp = t % 6 == 5;
        int32_t xa = 2, xb = 3 + (int32_t)rnd(12), n = 1 + (int32_t)rnd(5);
        uint32_t sc = rnd(4) == 0 ? 2 + rnd(5) : 0;
        int32_t v[3], dx[3], de[3];
        int32_t scale = (int32_t)(1u << rnd(12)); /* derivative magnitude */
        for (int c = 0; c < 2; c++) {
            v[c] = (int32_t)(rnd(0x400) << 16);
            dx[c] = ((int32_t)rnd(0x200) - 0x100) * scale * 64;
            de[c] = ((int32_t)rnd(0x200) - 0x100) * 4096;
        }
        v[2] = (int32_t)((0x2000 + rnd(0x6000)) << 16);
        dx[2] = ((int32_t)rnd(0x200) - 0x100) * 8192;
        de[2] = ((int32_t)rnd(0x200) - 0x100) * 8192;
        if (persp && t % 12 == 11) v[2] = (int32_t)(rnd(0x100) << 16); /* w near 0: overflow -> distant */
        uint64_t om = PASS_OM | (uint64_t)m.lod_en << 48 | (uint64_t)m.sharpen << 49 | (uint64_t)m.detail << 50 | (uint64_t)persp << 51;
        memset(tl, 0, sizeof tl);
        memset(lfv, 0, sizeof lfv);
        m_lod_tri(&m, v, dx, de, lft, xa, xb, n, (int32_t)sc, (int)persp, tl, lfv, tl1);
        unsigned bad = 0;
        for (int pass = 0; pass < 3; pass++) {
            reset();
            uint64_t cc = pass == 0 ? CC_TEX0 : pass == 1 ? c_combine(6, 8, 13, 7, 7, 7, 7, 1) : CC_TEX1;
            lod_tri_draw(v, dx, de, om, cc, lft, xa, xb, n, sc, m.prim_tile, m.max_level, m.min_level);
            for (int32_t y = 0; y < 8; y++)
                for (int32_t x = 0; x < 16; x++) {
                    uint32_t want = 0;
                    if (y >= 1 && y <= n && x >= xa && x < xb && x >= (int32_t)sc) {
                        uint32_t val = pass == 1 ? (uint32_t)m_c9(lfv[y][x]) : ((pass ? tl1[y][x] : tl[y][x]) + 1) * 28;
                        want = val * 0x01010100u | 0xE0u;
                        if (!pass) { tiles_seen |= 1u << tl[y][x]; checked++; }
                        else if (pass == 1 && lfv[y][x] > 0 && lfv[y][x] < 0xFF) frac_mid++;
                    }
                    bad += px32((unsigned)x, (unsigned)y) != want;
                }
        }
        if (bad) printf("    lod %u: lft %u xb %d n %d sc %u persp %u lod_en %u det %u sharp %u min %u max %u: %u bad\n",
                        t, lft, xb, n, sc, persp, m.lod_en, m.detail, m.sharpen, m.min_level, m.max_level, bad);
        CHECK_EQ(bad, 0);
        CHECK_EQ(rdp.not_drawn, 0);
    }
    printf("    lod: %u pixels, tiles seen %02x, %u fractions strictly between\n", checked, tiles_seen, frac_mid);
    CHECK_EQ(tiles_seen, 0xFFu);
    CHECK_EQ(frac_mid > 500, 1);
}

/* Hand values from the wiki's LOD rule (L = 32 * 2^(N - base); below the
   minimum level the base tile): a triangle stepping s by k texels per
   pixel, read at a mid-span pixel (x 5, line 1, of 2..12): base tile 2,
   maximum level 7.
   - k = 1, 2, 4, 8: tiles 2, 3, 4, 5, fraction 0 (exactly at a level);
   - k = 3: lod 96, between levels 1 (64) and 2 (128): tile 3, fraction
     0.5 = 128;
   - k = 1/2 (lod 16): magnified, tile 2, fraction 0;
   - k = 16 with maximum level 2: tile 2 + 2 = 4 (fraction 0xFF: distant);
   - detail with k = 4: one tile further, 5 (fraction 0); detail magnified
     (k = 1/2): tile 2 and fraction lod * 8 = 128 (angrylion);
   - min_level 8 with lod 4 (k = 1/8): fraction min_level * 8 = 64 with
     detail (angrylion);
   - min_level, written 0x48 in SET_PRIM_COLOR's 47:40: the wiki's 8 bits
     (72) would magnify lod 64 (k = 2) to tile 2; angrylion's 5 bits (8)
     give tile 3. Kept at 5 bits pending the user's decision (docs/
     overnight.md 3d-3c): this case pins it and flips with the decision. */
static void test_rdp_lod_hand(void) {
    static const struct { int32_t k64; unsigned max_level, detail, min_level; unsigned tile; int32_t lf; } cs[] = {
        { 64, 7, 0, 0, 2, 0 }, { 128, 7, 0, 0, 3, 0 }, { 256, 7, 0, 0, 4, 0 }, { 512, 7, 0, 0, 5, 0 },
        { 192, 7, 0, 0, 3, 128 }, { 32, 7, 0, 0, 2, 0 }, { 1024, 2, 0, 0, 4, 0xFF }, { 256, 7, 1, 0, 5, 0 },
        { 32, 7, 1, 0, 2, 128 }, { 8, 7, 1, 8, 2, 64 }, { 128, 7, 0, 0x48, 3, 0 },
    };
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        const int32_t v[3] = { 0, 0, 0x4000 << 16 }, dx[3] = { cs[i].k64 << 15, 0, 0 }, de[3] = { 0, 0, 0 };
        uint64_t om = PASS_OM | 1ull << 48 | (uint64_t)cs[i].detail << 50;
        for (int pass = 0; pass < 2; pass++) {
            reset();
            lod_tri_draw(v, dx, de, om, pass ? c_combine(6, 8, 13, 7, 7, 7, 7, 1) : CC_TEX0, 1, 2, 13, 3, 0, 2, cs[i].max_level, cs[i].min_level);
            uint32_t want = pass ? (uint32_t)m_c9(cs[i].lf) : (cs[i].tile + 1) * 28;
            if (red(5, 1) != want) printf("    lod_hand case %u pass %d: %u, want %u\n", i, pass, red(5, 1), want);
            CHECK_EQ(red(5, 1), want);
        }
    }
}

/* Texture rectangles: maximum level 0 (angrylion; the wiki: "for texture
   rectangles this is tile 0" for the base), so with LOD they always use
   their tile (k = 4 texels per pixel would be level 2) and, distant, the
   fraction 0xFF. */
static void test_rdp_lod_rect(void) {
    reset();
    uint64_t c[22];
    tmem_lod_tiles(c);
    uint64_t r[2];
    c_texrect(r, 0, 0, 0, 10 << 2, 2 << 2, 1, 0, 0, 4 << 10, 1 << 10);
    c[16] = PASS_OM | 1ull << 43 | 1ull << 48; c[17] = CC_TEX0; c[18] = r[0]; c[19] = r[1];
    tex_draw(c, 20);
    for (uint32_t x = 0; x < 10; x++) CHECK_EQ(red(x, 1), 2u * 28);
    c[17] = c_combine(6, 8, 13, 7, 7, 7, 7, 1);
    tex_draw(c, 20);
    for (uint32_t x = 0; x < 10; x++) CHECK_EQ(red(x, 1), 0xFFu);
}


/* LOD cases found by mutation testing (3d-3c), angrylion's rules (NOT FROM
   THE WIKI), base tile 2, maximum level 7, each tile's texture the
   constant (tile + 1) * 28:
   A. a one-pixel span (minor edge 10.5, scissor at 10: the walker's span
      is pixel 10, 8 pixels past the major edge, so "long"), next line
      drawn: its pixel-0 LOD is between the next line's start and the one
      after it, d = dx: k = 1 -> lod 32, tile 2 (pixel 12 of this line
      would give 320, tile 5);
   B. the same with edge 9.5, scissor 9 (exactly 7 past: "mid"): far is
      one pixel behind, d = s(8) - s(10) = -64 -> lod 63, fraction
      (63 * 8) & 0xFF = 248 (pixel 11 would give 0);
   C. perspective, w = 0 at the next position only (w steps 0.5 per pixel
      from -2 at x 2): any over/underflowing coordinate makes the LOD
      distant: tile 2 + 7 = 9 -> 1, fraction 0xFF;
   D. k = 260 texels per pixel, lod 8320 (0x2080): 0x2000 and up is
      distant with a maximum level: tile 1; with detail one further, 2, and
      the fraction from level (8320 >> 5) & 0xFF = 4 -> 2: (8320 * 8 >> 2)
      & 0xFF = 0 (not 260 & 0xFF);
   E. the LOD fraction as alpha combiner input (C code 0): read back through
      COMBINED_ALPHA (RGB C 7), the previous pixel's alpha (wiki RH#003):
      k = 3 -> 128. */
static void test_rdp_lod_mutation_gaps(void) {
    /* A, B */
    static const struct { int32_t edge2, sc; uint64_t cc; uint32_t want; } ab[] = {
        { 21, 10, 0, 3 * 28 }, { 19, 9, 1, 248 },
    };
    for (unsigned i = 0; i < 2; i++) {
        const int32_t v[3] = { 0, 0, 0x4000 << 16 }, dx[3] = { 64 << 15, 0, 0 }, de[3] = { 0, 0, 0 };
        uint64_t w[12];
        tri_words(w, 0x0A, 1, 4 * 4, 4 * 4, 1 << 2, ab[i].edge2 * 32768, 0, PX(2), 0, ab[i].edge2 * 32768, 0);
        w[0] |= 2ull << 48 | 7ull << 51;
        const int32_t v4[4] = { v[0], v[1], v[2], 0 }, dx4[4] = { dx[0], 0, 0, 0 }, de4[4] = { de[0], 0, 0, 0 };
        shade_words(w + 4, v4, dx4, de4, de4);
        uint64_t c[34];
        reset();
        tmem_lod_tiles(c);
        c[16] = c_scissor((uint32_t)ab[i].sc << 2, 0, (TW - 1) << 2, TH << 2);
        c[17] = PASS_OM | 1ull << 43 | 1ull << 48;
        c[18] = ab[i].cc ? c_combine(6, 8, 13, 7, 7, 7, 7, 1) : CC_TEX0;
        c[19] = 0x3Aull << 56;
        for (int k = 0; k < 12; k++) c[20 + k] = w[k];
        tex_draw(c, 32);
        if (red((unsigned)ab[i].sc, 1) != ab[i].want) printf("    lod_gaps %c: %u\n", 'A' + i, red((unsigned)ab[i].sc, 1));
        CHECK_EQ(red((unsigned)ab[i].sc, 1), ab[i].want);
    }
    /* C: pixel 5 (TEX0 from pixel 4's next sample: positions 6 and 7) */
    {
        const int32_t v[3] = { 100 << 16, 0, (int32_t)(0xC0000000u) }, dx[3] = { 0, 0, 0x4000 << 16 }, de[3] = { 0, 0, 0 };
        for (int pass = 0; pass < 2; pass++) {
            reset();
            lod_tri_draw(v, dx, de, PASS_OM | 1ull << 48 | 1ull << 51, pass ? c_combine(6, 8, 13, 7, 7, 7, 7, 1) : CC_TEX0, 1, 2, 13, 3, 0, 2, 7, 0);
            CHECK_EQ(red(5, 1), pass ? 0xFFu : 2u * 28);
        }
    }
    /* D: pixel 3 (positions 4 and 5: s 0 and 8320) */
    for (unsigned det = 0; det < 2; det++) {
        const int32_t v[3] = { -(8320 * 2) * 65536, 0, 0x4000 << 16 }, dx[3] = { 8320 * 65536, 0, 0 }, de[3] = { 0, 0, 0 };
        for (int pass = 0; pass < 2; pass++) {
            reset();
            lod_tri_draw(v, dx, de, PASS_OM | 1ull << 48 | (uint64_t)det << 50, pass ? c_combine(6, 8, 13, 7, 7, 7, 7, 1) : CC_TEX0, 1, 2, 13, 3, 0, 2, 7, 0);
            uint32_t want = pass ? (det ? 0u : 0xFFu) : (det ? 3u : 2u) * 28;
            if (red(3, 1) != want) printf("    lod_gaps D det %u pass %d: %u want %u\n", det, pass, red(3, 1), want);
            CHECK_EQ(red(3, 1), want);
        }
    }
    /* E */
    {
        const int32_t v[3] = { 0, 0, 0x4000 << 16 }, dx[3] = { 192 << 15, 0, 0 }, de[3] = { 0, 0, 0 };
        reset();
        lod_tri_draw(v, dx, de, PASS_OM | 1ull << 48, c_combine(6, 8, 7, 7, 6, 7, 0, 7), 1, 2, 13, 3, 0, 2, 7, 0);
        CHECK_EQ(red(6, 1), 128u);
    }
}

/* Perspective with strong w gradients across and down the triangle, so the
   LOD from the next line's start (positions 0-1 or 1-2 there) differs from
   the same distances on this line: the TEX1 input's tile at each span's
   last pixel, long and 7-pixel spans included, against the model (added
   after the 3d-3c mutation run: with affine coordinates every pixel-to-
   pixel distance is the same, so those choices could not show). Also a
   near position underflowing (w <= 0) while the far one is in range:
   distant (angrylion: any of the four coordinates). */
static void test_rdp_lod_persp_spans(void) {
    static unsigned tl[8][16], tl1[8][16];
    static int32_t lfv[8][16];
    unsigned diff_nl = 0;
    for (unsigned t = 0; t < 400; t++) {
        MLod m = { 0, 7, rnd(8), 1, rnd(3) == 0, 0 };
        unsigned lft = rnd(2);
        int32_t xa = 2, xb = 3 + (int32_t)rnd(12), n = 2 + (int32_t)rnd(4);
        int32_t v[3], dx[3], de[3];
        for (int c = 0; c < 2; c++) {
            v[c] = (int32_t)(rnd(0x200) << 16);
            dx[c] = (int32_t)((rnd(2) ? 1 : -1) * (int32_t)(8 + rnd(120))) * 65536;
            de[c] = ((int32_t)rnd(0x100) - 0x80) * 65536;
        }
        v[2] = (int32_t)((0x1000 + rnd(0x1000)) << 16);
        dx[2] = ((int32_t)rnd(0x100) - 0x80) * 65536;
        de[2] = ((int32_t)rnd(0x600) - 0x300) * 65536;
        uint64_t om = PASS_OM | 1ull << 48 | (uint64_t)m.detail << 50 | 1ull << 51;
        memset(tl, 0, sizeof tl); memset(tl1, 0, sizeof tl1); memset(lfv, 0, sizeof lfv);
        m_lod_tri(&m, v, dx, de, lft, xa, xb, n, 0, 1, tl, lfv, tl1);
        /* how often the next-line rule matters: the last pixel's TEX1 tile
           against this line's continuation */
        for (int32_t y = 1; y < n; y++) {
            int32_t x = lft ? xb : xa, inc = lft ? 1 : -1, a[3], b[3], xh = lft ? xa : xb, cl;
            unsigned tt = 0; int32_t lf;
            m_vals(v, dx, de, xh, x + inc, y, a); m_vals(v, dx, de, xh, x + 2 * inc, y, b);
            m_lod(&m, 0, m_lod_of(a, b, 1, &cl), &tt, &lf);
            int32_t last = lft ? xb - 1 : xa;
            diff_nl += tl1[y][last] != tt;
        }
        unsigned bad = 0;
        reset();
        lod_tri_draw(v, dx, de, om, CC_TEX1, lft, xa, xb, n, 0, m.prim_tile, m.max_level, m.min_level);
        for (int32_t y = 1; y <= n; y++)
            for (int32_t x = xa; x < xb; x++) bad += red((unsigned)x, (unsigned)y) != (tl1[y][x] + 1) * 28;
        reset();
        lod_tri_draw(v, dx, de, om, CC_TEX0, lft, xa, xb, n, 0, m.prim_tile, m.max_level, m.min_level);
        for (int32_t y = 1; y <= n; y++)
            for (int32_t x = xa; x < xb; x++) bad += red((unsigned)x, (unsigned)y) != (tl[y][x] + 1) * 28;
        if (bad) printf("    lod_persp %u: %u bad\n", t, bad);
        CHECK_EQ(bad, 0);
    }
    printf("    lod_persp: next-line rule changed the tile %u times\n", diff_nl);
    CHECK_EQ(diff_nl > 50, 1);
    /* near underflow only: s 0, w -0x4000 at x 2 rising 0x1000 per pixel;
       pixel 5's TEX0 LOD is from positions 6 (w 0: flagged) and 7 (w
       0x1000, s 0: in range), distant: tile 2 + 7 = 1, fraction 0xFF */
    const int32_t v[3] = { 0, 0, (int32_t)(-0x4000 * 65536) }, dx[3] = { 0, 0, 0x1000 * 65536 }, de[3] = { 0, 0, 0 };
    for (int pass = 0; pass < 2; pass++) {
        reset();
        lod_tri_draw(v, dx, de, PASS_OM | 1ull << 48 | 1ull << 51, pass ? c_combine(6, 8, 13, 7, 7, 7, 7, 1) : CC_TEX0, 1, 2, 13, 3, 0, 2, 7, 0);
        CHECK_EQ(red(5, 1), pass ? 0xFFu : 2u * 28);
    }
}

/* ---- step 3d-4a: textures in 2-cycle, no LOD --------------------------------- */

/* Eight tiles over the (u, v) texture (tmem_uv16), tile k shifting s and t
   right by k & 1, so neighbouring tiles read different texels */
static void tex2_tiles(uint64_t *c) {
    for (unsigned k = 0; k < 8; k++) {
        c[2 * k] = c_settile_full(0, 2, 8, 0, k, 0, 0, 0, 0, k & 1u, 0, 0, 0, k & 1u);
        c[2 * k + 1] = c_tilecmd(0x32, 0, 0, 31 << 2, 31 << 2, k);
    }
}
static uint32_t m_uv_tile(const int32_t v[3], const int32_t dx[3], const int32_t de[3], int32_t xh, int32_t x, int32_t y, int persp, unsigned tile) {
    int32_t val[3];
    for (int c = 0; c < 3; c++)
        val[c] = (int32_t)((uint32_t)v[c] + (uint32_t)dx[c] * (uint32_t)(x - xh) + (uint32_t)de[c] * (uint32_t)(y - 1)) >> 16;
    int32_t cs = persp ? m_persp(val[0], val[2]) : m_s16(val[0]), ct = persp ? m_persp(val[1], val[2]) : m_s16(val[1]);
    int sh = (int)(tile & 1u);
    int32_t u = (m_s16(cs) >> sh) >> 5, w = (m_s16(ct) >> sh) >> 5;
    u = u < 0 ? 0 : u > 31 ? 31 : u; w = w < 0 ? 0 : w > 31 ? 31 : w;
    return uv_px(u, w);
}

/* Random triangles in 2-cycle mode, point sampled, affine or perspective,
   left/right major, scissor, random primitive tile (7 included: its TEX1
   tile is 0, wiki "mod 8"). Four combiner set-ups read each texture input:
   - cycle 1 TEX0: the primitive's tile at the pixel (wiki), through
     COMBINED in cycle 2;
   - cycle 1 TEX1: the next tile at the pixel (wiki: "plus one (mod 8)");
   - cycle 2 TEX0: cycle 1's TEX1 (wiki RH#002 "TEX0 refers to TEX1");
   - cycle 2 TEX1: the next pixel's TEX0 (RH#002), the next pixel along
     the span, also past the span's end on the same line (angrylion: the
     next-line sample only feeds the overlapped first cycle of the pixel
     past the end; NOT FROM THE WIKI, which leaves the line ends open). */
static void test_rdp_tex2_random(void) {
    unsigned prims[8] = { 0 };
    for (unsigned t = 0; t < 400; t++) {
        unsigned lft = rnd(2), persp = t % 3 == 2, pt = rnd(8);
        int32_t xa = 2, xb = 3 + (int32_t)rnd(12), n = 1 + (int32_t)rnd(5);
        uint32_t sc = rnd(4) == 0 ? 2 + rnd(5) : 0;
        int32_t v[3], dx[3], de[3];
        for (int c = 0; c < 2; c++) {
            v[c] = (int32_t)(rnd(0x400) << 16);
            dx[c] = ((int32_t)rnd(0x800) - 0x400) * 1024;
            de[c] = ((int32_t)rnd(0x800) - 0x400) * 1024;
        }
        v[2] = (int32_t)((0x1000 + rnd(0x7000)) << 16);
        dx[2] = ((int32_t)rnd(0x400) - 0x200) * 8192;
        de[2] = ((int32_t)rnd(0x400) - 0x200) * 8192;
        int32_t xh = lft ? xa : xb, inc = lft ? 1 : -1;
        for (unsigned pass = 0; pass < 4; pass++) {
            unsigned in0 = pass == 1 ? 2 : 1, in1 = pass < 2 ? 0 : pass == 2 ? 1 : 2;
            unsigned f0[8] = { 15, 15, 31, in0, 7, 7, 7, in0 }, f1[8] = { 15, 15, 31, in1, 7, 7, 7, in1 };
            uint64_t w[12];
            int32_t major = lft ? xa : xb, minor = lft ? xb : xa;
            tri_words(w, 0x0A, (int)lft, (1 + n) * 4, (1 + n) * 4, 1 << 2, PX(minor), 0, PX(major), 0, PX(minor), 0);
            w[0] |= (uint64_t)pt << 48;
            const int32_t v4[4] = { v[0], v[1], v[2], 0 }, dx4[4] = { dx[0], dx[1], dx[2], 0 }, de4[4] = { de[0], de[1], de[2], 0 };
            shade_words(w + 4, v4, dx4, de4, de4);
            uint64_t c[31];
            reset();
            tmem_uv16();
            tex2_tiles(c);
            c[16] = c_scissor(sc << 2, 0, (TW - 1) << 2, TH << 2);
            c[17] = PASS_OM2 | 3ull << 42 | (uint64_t)persp << 51;
            c[18] = c_combine2(f0, f1);
            for (int i = 0; i < 12; i++) c[19 + i] = w[i];
            tex_draw(c, 31);
            unsigned bad = 0;
            for (int32_t y = 0; y < 8; y++)
                for (int32_t x = 0; x < 16; x++) {
                    uint32_t want = 0;
                    if (y >= 1 && y <= n && x >= xa && x < xb && x >= (int32_t)sc) {
                        unsigned tile = pass == 0 || pass == 3 ? pt : (pt + 1) & 7u;
                        want = m_uv_tile(v, dx, de, xh, pass == 3 ? x + inc : x, y, (int)persp, tile);
                        prims[pt]++;
                    }
                    bad += px32((unsigned)x, (unsigned)y) != want;
                }
            if (bad) printf("    tex2 %u pass %u: lft %u xb %d n %d sc %u persp %u tile %u: %u bad\n", t, pass, lft, xb, n, sc, persp, pt, bad);
            CHECK_EQ(bad, 0);
            CHECK_EQ(rdp.not_drawn, 0);
        }
    }
    for (unsigned k = 0; k < 8; k++) CHECK_EQ(prims[k] > 0, 1);
}

/* The next-line sample at a span's end (angrylion, NOT FROM THE WIKI):
   when the next line is drawn and the span has 3+ pixels (with the scissor
   offset), the overlapped first cycle of the pixel past the end takes TEX1
   from the next line's start with the primitive's tile and the first
   filter's settings. The wiki's alpha compare bug ("uses the output of the
   first combiner cycle of the next pixel") makes it visible: tiles 2 and 3
   I8 constants 84 and 112, cycle 1 alpha = TEX1 alpha, threshold 100:
   every pixel passes (112) except a span's last when the next line is
   drawn (84 from tile 2), unless the span is under 3 pixels with the
   scissor offset. Right-major spans start at the major edge, one past the
   first pixel (offset 1): spans 2..9: x 2 rejected on lines 1-3, drawn on
   line 4 (no next line); spans 2..3 (length 1 + offset 1 = 2): all drawn;
   spans 2..5 cut by the scissor's right edge at 4 (pixels 2, 3: length 1
   + offset 3 = 4): x 2 rejected; spans 2..4 (length 2 + offset 1 = 3,
   the boundary; added after the 3d-4a mutation run): x 2 rejected. Then the
   filter: tile 2 an RGBA16 texel with alpha 0 and blue 31: with the first
   filter (bi_lerp_0 = 1, no conversion) alpha 0; through the second
   filter (bi_lerp_1 = 0, conversion: alpha = blue) it would be 255. */
static void test_rdp_tex2_span_end(void) {
    static const struct { int32_t xb; uint32_t lrx; } cs[] = { { 10, TW - 1 }, { 4, TW - 1 }, { 6, 4 }, { 5, TW - 1 } };
    for (unsigned k = 0; k < 4; k++) {
        uint64_t c[34];
        reset();
        tmem_lod_tiles(c);
        unsigned f0[8] = { 15, 15, 31, 1, 7, 7, 7, 2 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
        c[16] = c_scissor(0, 0, cs[k].lrx << 2, TH << 2);
        c[17] = c_om2(BL0_PASS, BL1_PASS, 3, 3, 2, OM_ALPHA_COMPARE) | 3ull << 42;
        c[18] = c_combine2(f0, f1);
        c[19] = c_rgba(0x39, 100);
        uint64_t w[12];
        tri_words(w, 0x0A, 0, 5 * 4, 5 * 4, 1 << 2, PX(2), 0, PX(cs[k].xb), 0, PX(2), 0);
        w[0] |= 2ull << 48;
        const int32_t z4[4] = { 0, 0, 0x4000 << 16, 0 }, zz[4] = { 0, 0, 0, 0 };
        shade_words(w + 4, z4, zz, zz, zz);
        for (int i = 0; i < 12; i++) c[20 + i] = w[i];
        tex_draw(c, 32);
        for (uint32_t y = 1; y <= 4; y++) {
            uint32_t lo = 2, hi = (uint32_t)cs[k].xb < cs[k].lrx ? (uint32_t)cs[k].xb : cs[k].lrx;
            for (uint32_t x = lo; x < hi; x++) {
                int drawn = !(x == lo && y < 4 && k != 1);
                if ((px32(x, y) != 0) != drawn) printf("    tex2_span_end case %u (%u,%u): %08x\n", k, x, y, px32(x, y));
                CHECK_EQ(px32(x, y) != 0, drawn);
            }
        }
    }
    /* filter settings: tile 2 RGBA16 (blue 31, alpha 0), tile 3 I8 112 */
    uint64_t c[34];
    reset();
    tmem_lod_tiles(c);
    for (unsigned i = 0; i < 64; i += 2) { rdp.tmem[2 * 64 + i] = 0x00; rdp.tmem[2 * 64 + i + 1] = 0x3E; }
    c[4] = c_settile_full(0, 2, 1, 2 * 8, 2, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    unsigned f0[8] = { 15, 15, 31, 1, 7, 7, 7, 2 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
    c[16] = c_scissor(0, 0, (TW - 1) << 2, TH << 2);
    c[17] = c_om2(BL0_PASS, BL1_PASS, 3, 3, 2, OM_ALPHA_COMPARE) | 1ull << 43;
    c[18] = c_combine2(f0, f1);
    c[19] = c_rgba(0x39, 100);
    uint64_t w[12];
    tri_words(w, 0x0A, 0, 5 * 4, 5 * 4, 1 << 2, PX(2), 0, PX(10), 0, PX(2), 0);
    w[0] |= 2ull << 48;
    const int32_t z4[4] = { 0, 0, 0x4000 << 16, 0 }, zz[4] = { 0, 0, 0, 0 };
    shade_words(w + 4, z4, zz, zz, zz);
    for (int i = 0; i < 12; i++) c[20 + i] = w[i];
    tex_draw(c, 32);
    /* tile 3 through the second filter (conversion): alpha = its blue,
       the intensity 112: drawn; the line ends: rejected (alpha 0) */
    for (uint32_t y = 1; y <= 4; y++)
        for (uint32_t x = 2; x < 10; x++) CHECK_EQ(px32(x, y) != 0, !(x == 2 && y < 4));
}

/* Per-cycle texture filters in 2-cycle (point sampled), random TMEM read
   as YUV16 through tile p (TMEM 0) and tile p + 1 (TMEM word 32), random
   SET_CONVERT K0-K3 (wiki "Set Convert": R = Y + K0 V, G = Y + K1 U + K2 V,
   B = Y + K3 U; the hardware's 2K + 1 / 256 as in test_rdp_tex_yuv_convert):
   - bi_lerp_0 / bi_lerp_1 (wiki: "texture filter mode for the first /
     second cycle. Either YUV to RGB conversion (0) or bilinear filter
     (1)"): the first sample (TEX0) converted unless bi_lerp_0, the second
     (TEX1) unless bi_lerp_1;
   - convert_one (wiki: "the input to the second texture filter stage ...
     the result from the first texture filter cycle (1)"): TEX1 is then
     made from TEX0's result, not from tile p + 1: converted again, the
     first result read as 9-bit signed (all of U, V and Y; angrylion);
     with bi_lerp_1 point sampled every channel is TEX0's blue (angrylion
     texture_pipeline_cycle, NOT FROM THE WIKI).
   Read through cycle 1 TEX0 / TEX1, cycle 2 COMBINED. Half the runs use
   the bilinear filter (sample_type) on RGBA16 at texel corners, where it
   returns the texel itself, except convert_one with bi_lerp_1: the
   filter weighted by TEX0 (test_rdp_tex2_convert_bilerp); added after the
   3d-4a mutation run. */
static void m_conv(const int32_t in[3], const int32_t k[4], int sign_y, int32_t out[3]) {
    int32_t U = sext9(in[0]), V = sext9(in[1]), Y = sign_y ? sext9(in[2]) : in[2];
    out[0] = (Y + (((2 * k[0] + 1) * V + 0x80) >> 8)) & 0x1FF;
    out[1] = (Y + (((2 * k[1] + 1) * U + (2 * k[2] + 1) * V + 0x80) >> 8)) & 0x1FF;
    out[2] = (Y + (((2 * k[3] + 1) * U + 0x80) >> 8)) & 0x1FF;
}
static void test_rdp_tex2_filters(void) {
    unsigned seen = 0;
    for (unsigned t = 0; t < 320; t++) {
        unsigned bl0 = t & 1u, bl1 = (t >> 1) & 1u, conv = (t >> 2) & 1u, pt = rnd(8), filt = t >= 160;
        unsigned fmt = filt ? 0 : 1; /* filtered: RGBA16 (YUV filters the colour at half steps) */
        reset();
        for (unsigned i = 0; i < 0x1000; i++) rdp.tmem[i] = (uint8_t)rnd(256);
        int32_t k[4];
        uint64_t cv = 0x2Cull << 56;
        for (int i = 0; i < 4; i++) {
            k[i] = (int32_t)rnd(512) - 256;
            cv |= (uint64_t)((uint32_t)k[i] & 0x1FFu) << (45 - 9 * i);
        }
        seen |= 1u << (t & 7u);
        for (unsigned pass = 0; pass < 2; pass++) {
            uint64_t r[2];
            c_texrect(r, 0, 0, 0, 8 << 2, 2 << 2, pt, 0, 0, 1 << 10, 1 << 10);
            unsigned in = pass ? 2 : 1, f0[8] = { 15, 15, 31, in, 7, 7, 7, in }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
            uint64_t c[9] = { PASS_OM2 | (uint64_t)bl0 << 43 | (uint64_t)bl1 << 42 | (uint64_t)conv << 41 | (uint64_t)filt << 45, c_combine2(f0, f1), cv,
                              c_settile_full(fmt, 2, 2, 0, pt, 0, 0, 0, 0, 0, 0, 0, 0, 0), c_tilecmd(0x32, 0, 0, 15 << 2, 15 << 2, pt),
                              c_settile_full(fmt, 2, 2, 32, (pt + 1) & 7u, 0, 0, 0, 0, 0, 0, 0, 0, 0),
                              c_tilecmd(0x32, 0, 0, 15 << 2, 15 << 2, (pt + 1) & 7u), r[0], r[1] };
            tex_draw(c, 9);
            unsigned bad = 0;
            for (uint32_t y = 0; y < 2; y++)
                for (uint32_t x = 0; x < 8; x++) {
                    int32_t a[4], b[4], t0[3], t1[3];
                    m_texel(fmt, 2, 0, 2, 0, x, y, a);
                    m_texel(fmt, 2, 32, 2, 0, x, y, b);
                    if (bl0) for (int i = 0; i < 3; i++) t0[i] = a[i] & 0x1FF;
                    else m_conv(a, k, 0, t0);
                    if (conv) {
                        if (bl1 && filt) { /* the convert filter at a texel corner (lower): base b, weights r, g */
                            int32_t b1[4], b2[4];
                            m_texel(fmt, 2, 32, 2, 0, x + 1, y, b1);
                            m_texel(fmt, 2, 32, 2, 0, x, y + 1, b2);
                            int32_t pr = sext9(t0[0]), pg = sext9(t0[1]), pb = sext9(t0[2]);
                            for (int i = 0; i < 3; i++) t1[i] = (pb + ((pr * (b1[i] - b[i]) + pg * (b2[i] - b[i]) + 0x80) >> 8)) & 0x1FF;
                        } else if (bl1) t1[0] = t1[1] = t1[2] = t0[2];
                        else m_conv(t0, k, 1, t1);
                    } else if (bl1) for (int i = 0; i < 3; i++) t1[i] = b[i] & 0x1FF;
                    else m_conv(b, k, 0, t1);
                    const int32_t *o = pass ? t1 : t0;
                    uint32_t want = (uint32_t)m_c9(o[0]) << 24 | (uint32_t)m_c9(o[1]) << 16 | (uint32_t)m_c9(o[2]) << 8 | 0xE0u;
                    bad += px32(x, y) != want;
                }
            if (bad) printf("    tex2_filters %u pass %u (bl0 %u bl1 %u conv %u): %u bad\n", t, pass, bl0, bl1, conv, bad);
            CHECK_EQ(bad, 0);
        }
    }
    CHECK_EQ(seen, 0xFFu);
}

/* convert_one with the bilinear filter (sample_type 1, bi_lerp_1 1): the
   3-point filter of tile p + 1's texels weighted by TEX0's red and green,
   TEX0's blue as the base, 1/256 (angrylion texture_pipeline_cycle, NOT
   FROM THE WIKI). TEX0 an RGBA32 texel (0x40, 0x80, 0x80) everywhere (tile
   p, bi_lerp_0 1); tile p + 1 a 2 x 2 RGBA32 texture, every channel of
   t0 (0,0) = 2, t1 (1,0) = 0, t2 (0,1) = 8, t3 (1,1) = 0:
   - at a texel corner (lower triangle): 0x80 + (0x40 (t1 - t0) + 0x80
     (t2 - t0) + 0x80) >> 8 = 128 + (-128 + 768 + 128) >> 8 = 131;
   - from 0.75, 0.75 (upper): 0x80 + (0x40 (t2 - t3) + 0x80 (t1 - t3) +
     0x80) >> 8 = 128 + 640 >> 8 = 130 (weights the other way round: 132);
   - mid_texel at 0.5, 0.5 (centre): 0x80 + (0x40 (t2 - t3) + 0x80 (t1 -
     t3) + (~t3 + t0) 64 + 0xC0) >> 8 = 128 + (512 + 64 + 192) >> 8 = 131
     (rounding with 0x80: 130).
   History: until the 3d-4a mutation run the values were t0..t3 = 0, 0x40,
   0x20, 0x60 with base 0x10, whose upper result clamped to 0 and so could
   not tell the variants apart. */
static void test_rdp_tex2_convert_bilerp(void) {
    static const struct { int32_t st0; uint64_t mid; uint32_t want; } cs[] = { { 0, 0, 131 }, { 24, 0, 130 }, { 16, 1ull << 44, 131 } };
    for (unsigned k = 0; k < 3; k++) {
        reset();
        for (unsigned i = 0; i < 8; i++) { rdp.tmem[2 * i] = 0x40; rdp.tmem[2 * i + 1] = 0x80; rdp.tmem[0x800 + 2 * i] = 0x80; rdp.tmem[0x801 + 2 * i] = 0; }
        static const uint8_t ch[4] = { 2, 0, 8, 0 }; /* (0,0) (1,0) (0,1) (1,1) */
        for (unsigned v = 0; v < 2; v++)
            for (unsigned u = 0; u < 2; u++) {
                uint32_t a = m_taddr(64, 2, u, v, 16); /* RGBA32: red/green in low TMEM, blue/alpha in high */
                rdp.tmem[a] = rdp.tmem[a + 1] = rdp.tmem[a + 0x800] = rdp.tmem[a + 0x801] = ch[v * 2 + u];
            }
        uint64_t r[2];
        c_texrect(r, 0, 0, 0, 1 << 2, 1 << 2, 2, cs[k].st0, cs[k].st0, 1 << 10, 1 << 10);
        unsigned f0[8] = { 15, 15, 31, 2, 7, 7, 7, 2 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
        uint64_t c[8] = { PASS_OM2 | 1ull << 45 | 1ull << 43 | 1ull << 42 | 1ull << 41 | cs[k].mid, c_combine2(f0, f1),
                          c_settile_full(0, 3, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0), c_tilecmd(0x32, 0, 0, 0, 0, 2),
                          c_settile_full(0, 3, 2, 64, 3, 0, 0, 0, 1, 0, 0, 0, 1, 0), c_tilecmd(0x32, 0, 0, 1 << 2, 1 << 2, 3), r[0], r[1] };
        tex_draw(c, 8);
        if (red(0, 0) != cs[k].want) printf("    tex2_convert_bilerp %u: %u want %u\n", k, red(0, 0), cs[k].want);
        CHECK_EQ(red(0, 0), cs[k].want);
    }
}

/* ---- step 3d-4b: texture LOD in 2-cycle -------------------------------------- */

/* Model (angrylion tclod_2cycle / tclod_2cycle_next, NOT FROM THE WIKI
   beyond L = 32 * 2^(N - base) and "TEX1: the tile after texture LOD, plus
   one"): the LOD at a pixel is the larger difference between its
   coordinate and the next pixel's (+d/dx along the span) or the next
   line's (+d/dy, the low 15 bits of d/dy dropped); signals as in 1-cycle
   (m_lod); tiles: TEX0 base + level (+1 with detail unless magnified),
   TEX1 one more unless distant or magnified without sharpen (detail: one
   more unless distant or magnified). */
static int32_t m_rawd(const int32_t a[3], const int32_t b[3], int persp, int *clamp) {
    int fa0, fa1, fb0, fb1;
    int32_t as = m_raw(a[0], a[2], persp, &fa0), at = m_raw(a[1], a[2], persp, &fa1);
    int32_t bs = m_raw(b[0], b[2], persp, &fb0), bt = m_raw(b[1], b[2], persp, &fb1);
    *clamp |= fa0 || fa1 || fb0 || fb1;
    int32_t ds = bs - as, dt = bt - at;
    if (ds < 0) ds = -ds - 1;
    if (dt < 0) dt = -dt - 1;
    return ds > dt ? ds : dt;
}
static int32_t m_lodf(int32_t d) { return d >= 0x4000 ? (d & 0x7FFF) | 0x4000 : d; }
static void m_sig(const MLod *m, int clamp, int32_t lod, unsigned *l, int *magnify, int *distant, int32_t *lf) {
    *l = 0; *magnify = 0;
    if (clamp || lod >= 0x4000) { *distant = 1; *lf = 0xFF; }
    else if (lod < (int32_t)m->min_level || lod < 32) {
        *magnify = 1; *distant = m->max_level == 0;
        int32_t b = lod < (int32_t)m->min_level ? (int32_t)m->min_level : lod;
        *lf = (!m->sharpen && !m->detail) ? (*distant ? 0xFF : 0) : (b * 8 | (m->sharpen ? 0x100 : 0));
    } else {
        uint32_t q = ((uint32_t)lod >> 5) & 0xFFu;
        for (unsigned b = 1; b < 8; b++) if (q >> b & 1u) *l = b;
        *distant = m->max_level ? (lod >= 0x2000 || *l >= m->max_level) : 1;
        *lf = (!m->sharpen && !m->detail && *distant) ? 0xFF : ((lod * 8) >> *l) & 0xFF;
    }
    if (*distant) *l = m->max_level;
}
/* full 32-bit coordinates at pixel x of line y. The walker's line start
   (3b; angrylion): for vertical edges the offset towards the pixel grid
   applies to right-major triangles only (do_offset = !flip), adding
   3/4 (d/de - d/dy) (high bits), then the low 10 bits are dropped; d/dy
   differs from d/de only in these tests. */
static int32_t m_diff(int32_t de, int32_t dy) {
    int32_t a = (int32_t)((uint32_t)de & ~0x1FFu), b = (int32_t)((uint32_t)dy & ~0x1FFu);
    return a - (a >> 2) - b + (b >> 2);
}
static void m_full_w(const int32_t v[3], const int32_t dx[3], const int32_t de[3], const int32_t dy[3], unsigned lft, int32_t xh,
                     int32_t x, int32_t y, int32_t o[3]) {
    for (int c = 0; c < 3; c++) {
        uint32_t base = (uint32_t)v[c] + (uint32_t)de[c] * (uint32_t)(y - 1);
        if (!lft) base = ((base & ~0x1FFu) + (uint32_t)m_diff(de[c], dy[c])) & ~0x3FFu;
        else base &= ~0x3FFu;
        o[c] = (int32_t)(base + (uint32_t)dx[c] * (uint32_t)(x - xh));
    }
}
static void m_hi(const int32_t f[3], const int32_t add[3], int32_t o[3]) {
    for (int c = 0; c < 3; c++) o[c] = (int32_t)((uint32_t)f[c] + (uint32_t)add[c]) >> 16;
}
static void m_lod2(const MLod *m, const int32_t f[3], const int32_t inc[3], const int32_t dy[3], int persp, unsigned *t1, unsigned *t2, int32_t *lf) {
    int32_t z[3] = { 0, 0, 0 }, cur[3], nx[3], ny[3], dym[3];
    for (int c = 0; c < 3; c++) dym[c] = (int32_t)((uint32_t)dy[c] & ~0x7FFFu);
    m_hi(f, z, cur); m_hi(f, inc, nx); m_hi(f, dym, ny);
    int clamp = 0;
    int32_t da = m_rawd(cur, nx, persp, &clamp), db = m_rawd(cur, ny, persp, &clamp);
    int32_t la = m_lodf(da), lod = m_lodf(db > la ? db : la);
    if (clamp) lod = 0;
    unsigned l; int mag, dist;
    m_sig(m, clamp, lod, &l, &mag, &dist, lf);
    if (!m->lod_en) { *t1 = m->prim_tile; *t2 = (m->prim_tile + 1) & 7u; return; }
    if (!m->detail) {
        *t1 = (m->prim_tile + l) & 7u;
        *t2 = (dist || (!m->sharpen && mag)) ? *t1 : (*t1 + 1u) & 7u;
    } else {
        *t1 = (m->prim_tile + l + (mag ? 0u : 1u)) & 7u;
        *t2 = (m->prim_tile + l + (!dist && !mag ? 2u : 1u)) & 7u;
    }
}
/* At a span's end from the next line's start (tclod_2cycle_next): the
   LOD fraction and the TEX0 tile from its +d/dy; the next-line sample's
   tile (t3) from the larger of that and its +d/dx (the span's direction),
   either position overflowing making it distant */
static void m_lod2_next(const MLod *m, const int32_t f[3], const int32_t inc[3], const int32_t dy[3], int persp, unsigned *t1, unsigned *t3,
                        int32_t *lf) {
    int32_t z[3] = { 0, 0, 0 }, cur[3], ny[3], nx[3], dym[3];
    for (int c = 0; c < 3; c++) dym[c] = (int32_t)((uint32_t)dy[c] & ~0x7FFFu);
    m_hi(f, z, cur); m_hi(f, dym, ny); m_hi(f, inc, nx);
    int clamp = 0;
    int32_t lod = m_lodf(m_rawd(cur, ny, persp, &clamp));
    if (clamp) lod = 0;
    unsigned l; int mag, dist;
    m_sig(m, clamp, lod, &l, &mag, &dist, lf);
    *t1 = m->lod_en ? (m->prim_tile + l + (m->detail && !mag ? 1u : 0u)) & 7u : m->prim_tile;
    int c2 = clamp;
    int32_t dxd = m_rawd(cur, nx, persp, &c2);
    if (!c2) lod = m_lodf(dxd > lod ? dxd : lod);
    int32_t junk;
    m_sig(m, c2, lod, &l, &mag, &dist, &junk);
    *t3 = m->lod_en ? (m->prim_tile + l + (m->detail && !mag ? 1u : 0u)) & 7u : m->prim_tile;
}
static uint32_t lod2_blend_a; /* blend color alpha: the alpha compare threshold */
static void lod2_tri_draw(const int32_t v[3], const int32_t dx[3], const int32_t de[3], const int32_t dy[3], uint64_t om, uint64_t cc,
                          unsigned lft, int32_t xa, int32_t xb, int32_t n, uint32_t sc, unsigned prim_tile, unsigned max_level, unsigned min_level) {
    uint64_t w[12];
    int32_t major = lft ? xa : xb, minor = lft ? xb : xa;
    tri_words(w, 0x0A, (int)lft, (1 + n) * 4, (1 + n) * 4, 1 << 2, PX(minor), 0, PX(major), 0, PX(minor), 0);
    w[0] |= (uint64_t)prim_tile << 48 | (uint64_t)max_level << 51;
    const int32_t v4[4] = { v[0], v[1], v[2], 0 }, dx4[4] = { dx[0], dx[1], dx[2], 0 }, de4[4] = { de[0], de[1], de[2], 0 },
                  dy4[4] = { dy[0], dy[1], dy[2], 0 };
    shade_words(w + 4, v4, dx4, de4, dy4);
    uint64_t c[34];
    tmem_lod_tiles(c);
    c[16] = c_scissor(0, 0, sc << 2, TH << 2);
    c[17] = om | 3ull << 42;
    c[18] = cc;
    c[19] = 0x3Aull << 56 | (uint64_t)min_level << 40;
    c[20] = c_rgba(0x39, lod2_blend_a);
    for (int i = 0; i < 12; i++) c[21 + i] = w[i];
    tex_draw(c, 33);
}

/* Random 2-cycle triangles with LOD on/off, detail, sharpen, prim tile,
   max/min level, left/right major, widths 1..12, the scissor's right edge
   (cutting a right-major span's start), separate d/de and d/dy, affine and
   perspective. Per pixel against the model, through 4 combiner set-ups:
   cycle 1 TEX0 (tile 1), cycle 1 TEX1 (tile 2), the LOD fraction (cycle 1
   C), and cycle 2 TEX1 = the next pixel's TEX0, whose tile is the next
   pixel's LOD - or, at a span's end with the next line drawn and 3+
   pixels with the scissor offset, from the next line's start (m_lod2_next).
   Three more set-ups added after the 3d-4b mutation run: alpha compare on
   cycle 1's TEX1 alpha and on the LOD fraction (the wiki's bug: the next
   pixel's first cycle, so at a span's end the next-line sample's tile and
   LOD), and the LOD fraction read in cycle 2 only; with runs of w near 0
   so single positions overflow. */
static void test_rdp_lod2_random(void) {
    unsigned seen1 = 0, seen2 = 0, nlcases = 0, frac_mid = 0;
    for (unsigned t = 0; t < 500; t++) {
        MLod m = { rnd(t % 4 ? 8 : 32), rnd(8), rnd(8), t % 5 != 4, rnd(3) == 0, rnd(3) == 0 };
        unsigned lft = rnd(2), persp = t % 6 == 5;
        int32_t xa = 2, xb = 3 + (int32_t)rnd(12), n = 1 + (int32_t)rnd(5);
        uint32_t sc = rnd(4) == 0 ? (uint32_t)xb - 1 - rnd(3) : TW - 1;
        int32_t v[3], dx[3], de[3], dy[3];
        int32_t scale = (int32_t)(1u << rnd(12));
        for (int c = 0; c < 2; c++) {
            v[c] = (int32_t)(rnd(0x400) << 16);
            dx[c] = ((int32_t)rnd(0x200) - 0x100) * scale * 64;
            de[c] = ((int32_t)rnd(0x200) - 0x100) * 4096;
            dy[c] = ((int32_t)rnd(0x200) - 0x100) * scale * 64 + (int32_t)rnd(0x8000);
        }
        v[2] = (int32_t)((0x2000 + rnd(0x6000)) << 16);
        dx[2] = ((int32_t)rnd(0x200) - 0x100) * 8192;
        de[2] = ((int32_t)rnd(0x200) - 0x100) * 8192;
        dy[2] = ((int32_t)rnd(0x200) - 0x100) * 8192 + (int32_t)rnd(0x8000);
        if (persp && t % 12 == 11) { /* w near 0: some positions over/underflow (distant) */
            v[2] = (int32_t)(rnd(0x200) << 16);
            dx[2] = ((int32_t)rnd(0x80) - 0x40) * 65536;
            dy[2] = ((int32_t)rnd(0x400) - 0x200) * 65536;
            de[2] = dy[2] + ((int32_t)rnd(0x40) - 0x20) * 65536;
        }
        uint64_t om = PASS_OM2 | (uint64_t)m.lod_en << 48 | (uint64_t)m.sharpen << 49 | (uint64_t)m.detail << 50 | (uint64_t)persp << 51;
        int32_t xh = lft ? xa : xb, inc = lft ? 1 : -1;
        const int32_t incv[3] = { inc * dx[0], inc * dx[1], inc * dx[2] };
        unsigned bad = 0;
        for (unsigned pass = 0; pass < 7; pass++) {
            unsigned f0[8] = { 15, 15, 31, 1, 7, 7, 7, 1 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
            if (pass == 1) { f0[3] = 2; f0[7] = 2; }
            if (pass == 2) { f0[0] = 6; f0[1] = 8; f0[2] = 13; f0[3] = 7; } /* (1 - 0) * LOD + 0 */
            if (pass == 3) { f1[3] = 2; f1[7] = 2; }
            if (pass == 4) f0[7] = 2;                                        /* alpha TEX1: alpha compare */
            if (pass == 5) { f0[4] = 6; f0[5] = 7; f0[6] = 0; f0[7] = 7; }   /* alpha 1 * LOD: alpha compare */
            if (pass == 6) { f1[0] = 6; f1[1] = 8; f1[2] = 13; f1[3] = 7; }  /* LOD in cycle 2 only */
            uint32_t th = pass == 4 ? 14 + 28 * rnd(8) : rnd(256);
            uint64_t omp = om | (pass == 4 || pass == 5 ? (uint64_t)OM_ALPHA_COMPARE : 0);
            reset();
            lod2_blend_a = th;
            lod2_tri_draw(v, dx, de, dy, omp, c_combine2(f0, f1), lft, xa, xb, n, sc, m.prim_tile, m.max_level, m.min_level);
            for (int32_t y = 0; y < 8; y++)
                for (int32_t x = 0; x < 16; x++) {
                    uint32_t want = 0;
                    if (y >= 1 && y <= n && x >= xa && x < xb && x < (int32_t)sc) {
                        int32_t f[3];
                        unsigned t1, t2; int32_t lf;
                        m_full_w(v, dx, de, dy, lft, xh, x, y, f);
                        m_lod2(&m, f, incv, dy, (int)persp, &t1, &t2, &lf);
                        uint32_t val;
                        val = 0;
                        int drawn = 1;
                        if (pass == 0 || pass == 4 || pass == 5) { val = (t1 + 1) * 28; seen1 |= 1u << t1; }
                        else if (pass == 1) { val = (t2 + 1) * 28; seen2 |= 1u << t2; }
                        else if (pass == 2 || pass == 6) { val = (uint32_t)m_c9(lf); frac_mid += lf > 0 && lf < 0xFF; }
                        if (pass >= 3 && pass <= 5) {
                            /* the span's last pixel and the length class */
                            /* left-major spans end at the uncovered pixel min(xb,
                               scissor) (3d-3b), so a drawn pixel is never their
                               last; right-major spans end at xa, starting one
                               before the major edge xb or the scissor */
                            int32_t hi = xb < (int32_t)sc ? xb : (int32_t)sc;
                            int32_t last = lft ? hi : xa;
                            int32_t length = lft ? hi - xa : hi - 1 - xa, scd = lft ? 0 : xb - (hi - 1);
                            /* the next pixel: its TEX0 tile (cycle 2 TEX1); its
                               TEX1 tile and LOD fraction (its first cycle: the
                               alpha compare value) */
                            unsigned nt1, nt2;
                            int32_t nlf;
                            int32_t fn[3];
                            if (x == last && y < n && length + scd >= 3) {
                                m_full_w(v, dx, de, dy, lft, xh, xh, y + 1, fn);
                                m_lod2_next(&m, fn, incv, dy, (int)persp, &nt1, &nt2, &nlf);
                                nlcases += pass == 3;
                            } else {
                                m_full_w(v, dx, de, dy, lft, xh, x + inc, y, fn);
                                m_lod2(&m, fn, incv, dy, (int)persp, &nt1, &nt2, &nlf);
                            }
                            if (pass == 3) val = (nt1 + 1) * 28;
                            else {
                                int32_t ac = pass == 4 ? (int32_t)(nt2 + 1) * 28 : m_c9(nlf);
                                if (ac == 0xFF) ac = 0x100;
                                if (ac < (int32_t)th) drawn = 0;
                            }
                        }
                        want = drawn ? val * 0x01010100u | 0xE0u : 0;
                    }
                    bad += px32((unsigned)x, (unsigned)y) != want;
                }
            if (bad) { printf("    lod2 %u pass %u: lft %u xb %d n %d sc %u persp %u lod_en %u det %u sharp %u min %u max %u: %u bad\n",
                              t, pass, lft, xb, n, sc, persp, m.lod_en, m.detail, m.sharpen, m.min_level, m.max_level, bad); bad = 0; CHECK_EQ(1, 0); }
            CHECK_EQ(rdp.not_drawn, 0);
        }
    }
    printf("    lod2: tiles seen %02x / %02x, %u next-line ends, %u fractions strictly between\n", seen1, seen2, nlcases, frac_mid);
    CHECK_EQ(seen1, 0xFFu);
    CHECK_EQ(seen2, 0xFFu);
    CHECK_EQ(nlcases > 100, 1);
    CHECK_EQ(frac_mid > 500, 1);
}

/* Hand values, 2-cycle (wiki: L = 32 * 2^(N - base); TEX1 "after texture
   LOD ... plus one"; the d/dy part, distant and magnified TEX1 tiles, and
   detail from angrylion, NOT FROM THE WIKI): base tile 2, a left-major
   triangle stepping s by kx texels per pixel and ky per line (d/dy), read
   at pixel (5, 1):
   - kx 2: TEX0 tile 3, TEX1 4, fraction 0;
   - kx 1, ky 4 (the larger: 128): 4, 5;
   - kx 3 (96): 3, 4, fraction 128;
   - kx 1/2 (16, magnified): 2, 2 (no sharpen), fraction 0;
   - the same with sharpen: 2, 3;
   - kx 16 with maximum level 2 (distant): 4, 4, fraction 0xFF;
   - detail, kx 4: 5, 6; detail magnified (kx 1/2): 2, 3, fraction
     16 * 8 = 128. */
static void test_rdp_lod2_hand(void) {
    static const struct { int32_t kx64, ky64; unsigned max_level, sharpen, detail, t1, t2; int32_t lf; } cs[] = {
        { 128, 0, 7, 0, 0, 3, 4, 0 }, { 64, 256, 7, 0, 0, 4, 5, 0 }, { 192, 0, 7, 0, 0, 3, 4, 128 }, { 32, 0, 7, 0, 0, 2, 2, 0 },
        { 32, 0, 7, 1, 0, 2, 3, -1 }, { 1024, 0, 2, 0, 0, 4, 4, 0xFF }, { 256, 0, 7, 0, 1, 5, 6, 0 }, { 32, 0, 7, 0, 1, 2, 3, 128 },
    };
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        const int32_t v[3] = { 0, 0, 0x4000 << 16 }, dx[3] = { cs[i].kx64 << 15, 0, 0 }, de[3] = { 0, 0, 0 }, dy[3] = { cs[i].ky64 << 15, 0, 0 };
        uint64_t om = PASS_OM2 | 1ull << 48 | (uint64_t)cs[i].sharpen << 49 | (uint64_t)cs[i].detail << 50;
        for (unsigned pass = 0; pass < 3; pass++) {
            if (pass == 2 && cs[i].lf < 0) continue;
            unsigned f0[8] = { 15, 15, 31, pass ? 2 : 1, 7, 7, 7, 1 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
            if (pass == 2) { f0[0] = 6; f0[1] = 8; f0[2] = 13; f0[3] = 7; }
            reset();
            lod2_tri_draw(v, dx, de, dy, om, c_combine2(f0, f1), 1, 2, 13, 3, TW - 1, 2, cs[i].max_level, 0);
            uint32_t want = pass == 2 ? (uint32_t)cs[i].lf : ((pass ? cs[i].t2 : cs[i].t1) + 1) * 28;
            if (red(5, 1) != want) printf("    lod2_hand case %u pass %u: %u, want %u\n", i, pass, red(5, 1), want);
            CHECK_EQ(red(5, 1), want);
        }
    }
}

/* Single-position overflow in 2-cycle LOD (angrylion: any of the
   positions over/underflowing the divide makes the LOD distant; NOT FROM
   THE WIKI). Perspective, s = t = 0 everywhere, so every in-range
   coordinate is 0 and the LOD would be 0 (magnified, base tile 2,
   fraction 0) without the clamp; distant: tile 2 + maximum level, fraction
   0xFF. w <= 0 at exactly one position (raw value 0, flagged):
   A. the next line's (+d/dy) only: w 0x1000 everywhere, d/dy -0x1000
      (left-major: no line-start offset), max level 7: tile 1, 0xFF;
   B. the pixel's own only: w 0 at x 5 rising 0x1000 per pixel, d/dy
      +0x1000, read at (5, 1): tile 1, 0xFF;
   C. at a span's end, the next line's start + d/dx only (feeds the
      next-line sample's tile, seen through the alpha compare bug):
      right-major 2..9, w 0x80 + 0x100 (x - 10) + 0x80 (y - 1) (d/dy =
      d/de: no offset), so the next line's start has w 0x100, +d/dx (x 9)
      0, +d/dy 0x180; max level 3: tile 5 (alpha 168 >= threshold 100,
      drawn) - unclamped tile 2 (84) would reject (2, 1). */
static void test_rdp_lod2_clamps(void) {
    for (unsigned k = 0; k < 2; k++) {
        const int32_t v[3] = { 0, 0, k ? -0x3000 * 65536 : 0x1000 * 65536 }, dx[3] = { 0, 0, k ? 0x1000 * 65536 : 0 }, de[3] = { 0, 0, 0 },
                      dy[3] = { 0, 0, k ? 0x1000 * 65536 : -0x1000 * 65536 };
        for (unsigned pass = 0; pass < 2; pass++) {
            unsigned f0[8] = { 15, 15, 31, 1, 7, 7, 7, 1 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
            if (pass) { f0[0] = 6; f0[1] = 8; f0[2] = 13; f0[3] = 7; }
            reset();
            lod2_blend_a = 0;
            lod2_tri_draw(v, dx, de, dy, PASS_OM2 | 1ull << 48 | 1ull << 51, c_combine2(f0, f1), 1, 2, 13, 3, TW - 1, 2, 7, 0);
            uint32_t want = pass ? 0xFFu : 2u * 28;
            if (red(5, 1) != want) printf("    lod2_clamps %c pass %u: %u want %u\n", 'A' + k, pass, red(5, 1), want);
            CHECK_EQ(red(5, 1), want);
        }
    }
    const int32_t v[3] = { 0, 0, 0x80 * 65536 }, dx[3] = { 0, 0, 0x100 * 65536 }, de[3] = { 0, 0, 0x80 * 65536 }, dy[3] = { 0, 0, 0x80 * 65536 };
    unsigned f0[8] = { 15, 15, 31, 1, 7, 7, 7, 2 }, f1[8] = { 15, 15, 31, 0, 7, 7, 7, 0 };
    reset();
    lod2_blend_a = 100;
    lod2_tri_draw(v, dx, de, dy, PASS_OM2 | 1ull << 48 | 1ull << 51 | OM_ALPHA_COMPARE, c_combine2(f0, f1), 0, 2, 10, 3, TW - 1, 2, 3, 0);
    lod2_blend_a = 0;
    if (px32(2, 1) == 0) printf("    lod2_clamps C: (2,1) rejected\n");
    CHECK_EQ(px32(2, 1) != 0, 1);
}

/* ---- step 3e-1: 4- and 8-bit color images in 1/2-cycle ---------------------- */

/* Run cmds on a color image of the given size and width at TIMG, then a
   FILL_RECTANGLE ulx..lrx, uly..lry (pixels, exclusive) */
static void ci_run(unsigned size, unsigned width, const uint64_t *cmds, unsigned n, uint32_t lrx, uint32_t lry) {
    irqs = 0;
    uint32_t a = 0x100;
    put64(ram, a, c_image(0, size, width, TIMG)); a += 8;
    put64(ram, a, c_scissor(0, 0, (width - 1) << 2, TH << 2)); a += 8;
    for (unsigned i = 0; i < n; i++, a += 8) put64(ram, a, cmds[i]);
    put64(ram, a, c_fillrect(0, 0, lrx << 2, lry << 2)); a += 8;
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
    CHECK_EQ(irqs, 1);
}
static uint8_t ram8(uint32_t a) { return ram[a]; }

/* 8-bit images, 1- and 2-cycle: a pixel is one byte at TIMG + y * width +
   x; the wiki: "all 8-bit modes behave identically" (format ignored);
   angrylion (fbwrite_8, NOT FROM THE WIKI): red is written at even
   addresses, green at odd ones - by address, not by x: with the odd width
   7 each line starts on the other parity, and an image at the odd address
   TIMG + 1 (added after the 3e-1 mutation run) swaps them for the same
   pixel index. Primitive color (0x12, 0x34, 0x56) through the combiner
   and blender; bytes outside the rectangle keep 0xEE; the hidden bits are
   untouched (not modelled). */
static void test_rdp_ci8_write(void) {
    for (unsigned two = 0; two < 2; two++)
        for (unsigned fmt = 0; fmt < 9; fmt += 4) {
            uint32_t base = TIMG + (fmt == 8 ? 1u : 0u); /* third run: format 0 at an odd address */
            reset();
            for (uint32_t i = 0; i < 7 * 4 + 1; i++) ram[TIMG + i] = 0xEE;
            unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
            uint64_t c[2] = { two ? PASS_OM2 : PASS_OM, two ? c_combine2(f, f) : c_combine(15, 15, 31, 3, 7, 7, 7, 6) };
            uint64_t cmds[3] = { c[0], c[1], c_prim(0x123456FFu, 0) };
            irqs = 0;
            uint32_t a = 0x100;
            put64(ram, a, c_image(fmt & 4u, 1, 7, base)); a += 8;
            put64(ram, a, c_scissor(0, 0, 6 << 2, TH << 2)); a += 8;
            for (unsigned i = 0; i < 3; i++, a += 8) put64(ram, a, cmds[i]);
            put64(ram, a, c_fillrect(1 << 2, 0, 6 << 2, 3 << 2)); a += 8;
            put64(ram, a, SYNC_FULL); a += 8;
            run_list(0x100, a);
            CHECK_EQ(irqs, 1);
            CHECK_EQ(rdp.not_drawn, 0);
            for (uint32_t y = 0; y < 4; y++)
                for (uint32_t x = 0; x < 7; x++) {
                    uint32_t ad = base + y * 7 + x;
                    uint8_t want = (x >= 1 && x < 6 && y < 3) ? ((ad & 1u) ? 0x34 : 0x12) : 0xEE;
                    CHECK_EQ(ram8(ad), want);
                }
        }
}

/* 8-bit reads (angrylion fbread_8, NOT FROM THE WIKI): the byte as red,
   green and blue with full coverage. Seen through the wiki's 2-cycle bug
   ("In the first cycle of 2-cycle mode, memory color is read from the
   previous pixel"): the blender outputs memory (as in
   test_rdp_2cycle_memory_previous_pixel), so 2-cycle copies each byte from
   the pixel before it (the first pixel of the primitive: the state before
   it, skipped); 1-cycle leaves every byte as it was. Width 8. */
static void test_rdp_ci8_read(void) {
    static const unsigned b0[4] = { 0, 3, 1, 2 };
    unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
    for (int two = 0; two < 2; two++) {
        reset();
        for (uint32_t i = 0; i < 8 * 3; i++) ram[TIMG + i] = (uint8_t)(0x11 * (i % 15) + i / 8);
        uint64_t c[3] = { two ? c_om2(b0, BL1_PASS, 3, 3, 2, OM_IMAGE_READ) : c_om1(1, 3, 1, 2, 3, 3, 2, OM_IMAGE_READ),
                          two ? c_combine2(f, f) : c_combine(15, 15, 31, 3, 7, 7, 7, 6), c_prim(0x11111100u, 0) };
        ci_run(1, 8, c, 3, 4, 3);
        for (uint32_t y = 0; y < 3; y++)
            for (uint32_t x = 0; x < 4; x++) {
                if (two && x == 0 && y == 0) continue;
                uint32_t i = y * 8 + x, src = i;
                if (two) src = x > 0 ? i - 1 : (y - 1) * 8 + 4; /* the previous line's last processed pixel */
                uint8_t orig = (uint8_t)(0x11 * (src % 15) + src / 8);
                if (ram8(TIMG + i) != orig) printf("    ci8_read two %d (%u,%u): %02x want %02x\n", two, x, y, ram8(TIMG + i), orig);
                CHECK_EQ(ram8(TIMG + i), orig);
            }
    }
}

/* 4-bit images (wiki: "4-bit modes only write 0s as bytes"; the byte at
   TIMG + y * width + x per pixel as angrylion fbwrite_4, NOT FROM THE
   WIKI), 1- and 2-cycle: a white primitive writes zeros over 0xEE. */
static void test_rdp_ci4_write(void) {
    for (unsigned two = 0; two < 2; two++) {
        reset();
        for (uint32_t i = 0; i < 9 * 4; i++) ram[TIMG + i] = 0xEE;
        unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
        uint64_t c[3] = { two ? PASS_OM2 : PASS_OM, two ? c_combine2(f, f) : c_combine(15, 15, 31, 3, 7, 7, 7, 6), c_prim(0xFFFFFFFFu, 0) };
        ci_run(0, 9, c, 3, 5, 3);
        CHECK_EQ(rdp.not_drawn, 0);
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 9; x++) CHECK_EQ(ram8(TIMG + y * 9 + x), (x < 5 && y < 3) ? 0 : 0xEE);
    }
}

/* ---- step 3e-2: COPY mode ---------------------------------------------------- */

enum { TEXA = 0xC000, PALA = 0xE000 };
#define OM_COPY (c_modes(2))
#define OM_EN_TLUT (1ull << 47)
#define OM_TEX_LOD (1ull << 48)
#define OM_DETAIL (1ull << 50)
static uint8_t tbyte(uint32_t i) { return (uint8_t)((i * 37u + 11u) ^ ((i >> 3) * 91u)); }
static uint16_t tex16(uint32_t w, uint32_t s, uint32_t t) { return ram16(TEXA + (t * w + s) * 2); }
/* TEXA filled with tbyte(); a LOAD_TILE of `rows` rows of `bytes` bytes
   (as 8-bit, or 16-bit if size16) into TMEM 0 via tile 7: 3 commands */
static unsigned copy_load(uint64_t *c, unsigned bytes, unsigned rows, int size16) {
    for (uint32_t i = 0; i < bytes * rows; i++) ram[TEXA + i] = tbyte(i);
    unsigned w = size16 ? bytes / 2 : bytes;
    c[0] = c_teximg(0, size16 ? 2 : 1, w, TEXA);
    c[1] = c_settile(0, size16 ? 2 : 1, bytes / 8, 0, 7, 0);
    c[2] = c_tilecmd(0x34, 0, 0, (w - 1) << 2, (rows - 1) << 2, 7);
    return 3;
}
/* image (size, width) at TIMG pre-filled with 0xEE for 8 lines, full
   scissor (or sc_lrx pixels if nonzero), cmds, SYNC_FULL */
static void copy_run(unsigned isize, unsigned iw, const uint64_t *cmds, unsigned n, uint32_t sc_lrx) {
    unsigned bpp = isize == 2 ? 2 : isize == 3 ? 4 : 1;
    for (uint32_t i = 0; i < iw * 8 * bpp; i++) ram[TIMG + i] = 0xEE;
    irqs = 0;
    uint32_t a = 0x100;
    put64(ram, a, c_image(0, isize, iw, TIMG)); a += 8;
    put64(ram, a, c_scissor(0, 0, (sc_lrx ? sc_lrx : iw - 1) << 2, TH << 2)); a += 8;
    for (unsigned i = 0; i < n; i++, a += 8) put64(ram, a, cmds[i]);
    put64(ram, a, SYNC_FULL); a += 8;
    run_list(0x100, a);
    CHECK_EQ(irqs, 1);
}

/* 16-bit textures to a 16-bit image (wiki "Texture Rectangle": in COPY
   mode the lower-right bounds are inclusive; dsdx 4.0 steps 64 bits of
   16-bit texels, so each pixel is the texel at (s + x - ulx, t + y -
   uly)); FILL_RECTANGLE in COPY mode is a texture rectangle with tile, s,
   t, dsdx and dtdy all 0 (wiki), so every line repeats texels 0..3 of
   line 0; the scissor is inclusive on the right in COPY mode (wiki); alpha
   compare on a 16-bit image writes only texels with bit 0 set (wiki); a
   32-bit image draws nothing (wiki: "COPY mode is unavailable"; counted in
   not_drawn, NOT FROM THE WIKI). Texture RGBA16 32x8. */
static void test_rdp_copy_16(void) {
    static const uint32_t cs[4][6] = { { 0, 1, 15, 4, 3, 2 }, { 0, 0, 7, 7, 0, 0 }, { 0, 2, 3, 2, 9, 5 }, { 0, 0, 23, 1, 1, 6 } };
    for (int ci = 0; ci < 4; ci++)
        for (int ac = 0; ac < 2; ac++) {
            reset();
            uint64_t c[8], w[2];
            unsigned n = copy_load(c, 64, 8, 1);
            c[n++] = c_settile(0, 2, 8, 0, 0, 0);
            c[n++] = OM_COPY | (ac ? OM_ALPHA_COMPARE : 0);
            const uint32_t *k = cs[ci];
            c_texrect(w, 0, k[0] << 2, k[1] << 2, k[2] << 2, k[3] << 2, 0, (int32_t)(k[4] << 5), (int32_t)(k[5] << 5), 4 << 10, 1 << 10);
            c[n++] = w[0]; c[n++] = w[1];
            copy_run(2, 32, c, n, 0);
            CHECK_EQ(rdp.not_drawn, 0);
            unsigned bad = 0;
            for (uint32_t y = 0; y < 8; y++)
                for (uint32_t x = 0; x < 32; x++) {
                    uint16_t want = 0xEEEE;
                    if (x >= k[0] && x <= k[2] && y >= k[1] && y <= k[3]) {
                        uint16_t tx = tex16(32, k[4] + x - k[0], k[5] + y - k[1]);
                        if (!ac || (tx & 1u)) want = tx;
                    }
                    bad += ram16(TIMG + (y * 32 + x) * 2) != want;
                }
            CHECK_EQ(bad, 0);
        }
    /* FILL_RECTANGLE in COPY mode; then the scissor's inclusive right edge */
    for (int sc = 0; sc < 2; sc++) {
        reset();
        uint64_t c[8];
        unsigned n = copy_load(c, 64, 8, 1);
        c[n++] = c_settile(0, 2, 8, 0, 0, 0);
        c[n++] = OM_COPY;
        c[n++] = c_fillrect(0, 1 << 2, 11 << 2, 3 << 2);
        copy_run(2, 32, c, n, sc ? 6 : 0);
        unsigned bad = 0;
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 32; x++) {
                int in = x <= (sc ? 6u : 11u) && y >= 1 && y <= 3;
                bad += ram16(TIMG + (y * 32 + x) * 2) != (in ? tex16(32, x & 3u, 0) : 0xEEEE);
            }
        CHECK_EQ(bad, 0);
    }
    /* 32-bit image */
    reset();
    uint64_t c[8], w[2];
    unsigned n = copy_load(c, 64, 8, 1);
    c[n++] = c_settile(0, 2, 8, 0, 0, 0);
    c[n++] = OM_COPY;
    c_texrect(w, 0, 0, 0, 7 << 2, 3 << 2, 0, 0, 0, 4 << 10, 1 << 10);
    c[n++] = w[0]; c[n++] = w[1];
    copy_run(3, 32, c, n, 0);
    CHECK_EQ(rdp.not_drawn, 1);
    unsigned bad = 0;
    for (uint32_t i = 0; i < 32 * 8 * 4; i++) bad += ram[TIMG + i] != 0xEE;
    CHECK_EQ(bad, 0);
}

/* The 8 bytes of one COPY step for 4/8-bit textures (angrylion
   fetch_qword_copy, NOT FROM THE WIKI): the upper four are texels s..s+3
   made into bytes; the lower four are the 16-bit TMEM words holding texels
   s+2 and s+3. tsize 0/1; nyb(i) = the nibble index of texel i. */
static uint8_t copy_rep(unsigned fmt, unsigned tsize, unsigned pal, uint32_t texel) {
    if (tsize == 1) return fmt == 3 ? (uint8_t)((texel >> 4) * 0x11u) : (uint8_t)texel;
    if (fmt == 2) return (uint8_t)(pal << 4 | texel);
    if (fmt == 3) { /* IA4 (3-bit intensity, 1-bit alpha) as angrylion: n replicated, then 3:3:2 */
        uint32_t n = texel * 0x11u;
        return (uint8_t)((n & 0xE0u) | ((n & 0xE0u) >> 3) | ((n & 0xC0u) >> 6));
    }
    return (uint8_t)(texel * 0x11u);
}
static uint8_t copy_byte(unsigned fmt, unsigned tsize, unsigned pal, uint32_t rowb, uint32_t s, unsigned k) {
    /* texel s of the row starting at TEXA + rowb */
    #define TX(i) (tsize ? ram[TEXA + rowb + (i)] : (uint32_t)(ram[TEXA + rowb + (i) / 2] >> (((i) & 1u) ? 0 : 4)) & 0xFu)
    if (k < 4) return copy_rep(fmt, tsize, pal, TX(s + k));
    uint32_t tx = s + 2 + ((k - 4) >> 1);              /* texel s+2 (bytes 4, 5) or s+3 (6, 7) */
    uint32_t sb = tsize ? (tx & ~1u) : (tx >> 2) * 2;  /* byte address of its 16-bit word */
    return ram[TEXA + rowb + sb + (k & 1u)];
    #undef TX
}

/* 8-bit images (angrylion, NOT FROM THE WIKI beyond "4-bit or 8-bit
   texture ... only possible if the destination color image is 8-bit"):
   one step per 8 pixels writes the 8 bytes of copy_byte(); I8, CI8 (no
   TLUT), IA8, I4, IA4, CI4; s even and odd, a span that ends inside a step
   (lrx 29: pixels 30, 31 not written), lines t0 + y. */
static void test_rdp_copy_8(void) {
    static const unsigned fmts[6][2] = { { 4, 1 }, { 2, 1 }, { 3, 1 }, { 4, 0 }, { 3, 0 }, { 2, 0 } };
    for (int f = 0; f < 6; f++)
        for (uint32_t s0 = 0; s0 < 3; s0++)
            for (int clip = 0; clip < 2; clip++) {
                unsigned fmt = fmts[f][0], tsz = fmts[f][1];
                reset();
                uint64_t c[8], w[2];
                unsigned n = copy_load(c, 64, 6, 0);
                c[n++] = c_settile(fmt, tsz, 8, 0, 0, 5);
                c[n++] = OM_COPY;
                uint32_t lrx = clip ? 29 : 31;
                c_texrect(w, 0, 0, 1 << 2, lrx << 2, 4 << 2, 0, (int32_t)(s0 << 5), 1 << 5, 8 << 10, 1 << 10);
                c[n++] = w[0]; c[n++] = w[1];
                copy_run(1, 40, c, n, 0);
                CHECK_EQ(rdp.not_drawn, 0);
                unsigned bad = 0;
                for (uint32_t y = 0; y < 8; y++)
                    for (uint32_t x = 0; x < 40; x++) {
                        uint8_t want = 0xEE;
                        if (x <= lrx && y >= 1 && y <= 4)
                            want = copy_byte(fmt, tsz, 5, (y - 1 + 1) * 64, s0 + (x / 8) * 8, x % 8);
                        if (ram[TIMG + y * 40 + x] != want && bad < 4)
                            printf("    copy_8 f%d s%u clip%d (%u,%u): %02x want %02x\n", f, s0, clip, x, y, ram[TIMG + y * 40 + x], want);
                        bad += ram[TIMG + y * 40 + x] != want;
                    }
                CHECK_EQ(bad, 0);
            }
}

/* TLUT (wiki: "CI textures are treated as 16-bit in COPY mode as the TLUT
   is 16-bit"): CI8 and CI4 (palette 3) to a 16-bit image; each pixel is
   the TLUT entry of its texel (angrylion read_tmem_copy, the four texels'
   entries, NOT FROM THE WIKI beyond the quote). Palette loaded with
   LOAD_TLUT to TMEM 0x800. */
static uint16_t palv(uint32_t i) { return (uint16_t)(i * 0x9E37u ^ 0x5A5Au); }
static void test_rdp_copy_tlut(void) {
    for (unsigned tsz = 0; tsz < 2; tsz++)
        for (uint32_t s0 = 0; s0 < 6; s0 += 5) {
            reset();
            uint64_t c[12], w[2];
            unsigned n = copy_load(c, 64, 4, 0);
            for (uint32_t i = 0; i < 256; i++) { ram[PALA + 2 * i] = (uint8_t)(palv(i) >> 8); ram[PALA + 2 * i + 1] = (uint8_t)palv(i); }
            c[n++] = c_teximg(0, 2, 256, PALA);
            c[n++] = c_settile(2, 0, 0, 0x100, 6, 0);
            c[n++] = c_tilecmd(0x30, 0, 0, 255 << 2, 0, 6);
            c[n++] = c_settile(2, tsz, 8, 0, 0, 3);
            c[n++] = OM_COPY | OM_EN_TLUT;
            c_texrect(w, 0, 0, 0, 15 << 2, 3 << 2, 0, (int32_t)(s0 << 5), 0, 4 << 10, 1 << 10);
            c[n++] = w[0]; c[n++] = w[1];
            copy_run(2, 32, c, n, 0);
            unsigned bad = 0;
            for (uint32_t y = 0; y < 8; y++)
                for (uint32_t x = 0; x < 32; x++) {
                    uint16_t want = 0xEEEE;
                    if (x < 16 && y < 4) {
                        uint32_t i = s0 + x, b = ram[TEXA + y * 64 + (tsz ? i : i / 2)];
                        want = palv(tsz ? b : (3u << 4 | ((i & 1u) ? b & 0xFu : b >> 4)));
                    }
                    if (ram16(TIMG + (y * 32 + x) * 2) != want && bad < 3)
                        printf("    copy_tlut tsz %u s0 %u (%u,%u): %04x want %04x\n", tsz, s0, x, y, ram16(TIMG + (y * 32 + x) * 2), want);
                    bad += ram16(TIMG + (y * 32 + x) * 2) != want;
                }
            CHECK_EQ(bad, 0);
        }
}

/* Coordinates (angrylion tc_pipeline_copy, NOT FROM THE WIKI beyond the
   tile fields' meaning): shift, minus the tile's sl/tl, then mask and
   mirror per texel (s..s+3) - no clamping even with cs/ct set. RGBA16
   32x8 to a 16-bit image; s0, t0 integers; dsdx 4.0 so step k starts at
   s0 + 4k before the shift. */
static int32_t wrap_m(int32_t c, unsigned mask, unsigned mir) {
    if (!mask) return c;
    if (mir && ((c >> mask) & 1)) c = ~c;
    return c & ((1 << mask) - 1);
}
static void test_rdp_copy_wrap(void) {
    /* masks, ms, maskt, mt, shifts, shiftt, sl, tl, s0, t0, clamp */
    static const unsigned cs[7][11] = {
        { 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 3, 1, 1, 1, 0, 0, 0, 0, 2, 0, 0 },
        { 0, 0, 2, 0, 1, 0, 0, 0, 4, 1, 0 }, { 0, 0, 0, 0, 0, 15, 3, 1, 5, 1, 1 }, { 2, 1, 2, 1, 0, 0, 1, 1, 3, 2, 1 },
        { 0, 0, 0, 0, 2, 0, 1, 0, 8, 2, 1 } };
    for (int ci = 0; ci < 7; ci++) {
        const unsigned *k = cs[ci];
        reset();
        uint64_t c[10], w[2];
        unsigned n = copy_load(c, 64, 8, 1);
        c[n++] = c_settile_full(0, 2, 8, 0, 0, 0, k[10], k[3], k[2], k[5], k[10], k[1], k[0], k[4]);
        c[n++] = c_tilecmd(0x32, k[6] << 2, k[7] << 2, 1 << 2, 1 << 2, 0); /* sh, th 1: clamping would show */
        c[n++] = OM_COPY;
        c_texrect(w, 0, 0, 0, 15 << 2, 3 << 2, 0, (int32_t)(k[8] << 5), (int32_t)(k[9] << 5), 4 << 10, 1 << 10);
        c[n++] = w[0]; c[n++] = w[1];
        copy_run(2, 32, c, n, 0);
        unsigned bad = 0;
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 32; x++) {
                uint16_t want = 0xEEEE;
                if (x < 16 && y < 4) {
                    int32_t S = (int32_t)(k[8] + (x / 4) * 4), T = (int32_t)(k[9] + y);
                    S = k[4] < 11 ? S >> k[4] : S << (16 - k[4]);
                    T = k[5] < 11 ? T >> k[5] : T << (16 - k[5]);
                    int32_t ss = wrap_m(S - (int32_t)k[6] + (int32_t)(x % 4), k[0], k[1]);
                    int32_t tt = wrap_m(T - (int32_t)k[7], k[2], k[3]);
                    want = tex16(32, (uint32_t)ss, (uint32_t)tt);
                }
                if (ram16(TIMG + (y * 32 + x) * 2) != want && bad < 3)
                    printf("    copy_wrap %d (%u,%u): %04x want %04x\n", ci, x, y, ram16(TIMG + (y * 32 + x) * 2), want);
                bad += ram16(TIMG + (y * 32 + x) * 2) != want;
            }
        CHECK_EQ(bad, 0);
    }
}

/* Alpha compare to an 8-bit image (angrylion, NOT FROM THE WIKI): the four
   lower bytes of the step (copy_byte 4..7) are compared with the threshold
   (blend alpha; dithered: angrylion's noise byte, rotated right 2 bits per
   byte), byte 4 + i gating pixels 2i and 2i+1 of the step. I8, s0 1. */
static uint32_t t_irand(uint32_t *st) { *st = *st * 0x343FDu + 0x269EC3u; return (*st >> 16) & 0x7FFFu; }
static void test_rdp_copy_alpha8(void) {
    static const uint32_t ths[4] = { 0, 0x80, 0xC4, 0xFF };
    for (int dith = 0; dith < 2; dith++)
        for (int ti = 0; ti < 4; ti++) {
            reset();
            uint32_t seed = rdp.rseed;
            uint64_t c[10], w[2];
            unsigned n = copy_load(c, 64, 4, 0);
            c[n++] = c_settile(4, 1, 8, 0, 0, 0);
            c[n++] = OM_COPY | OM_ALPHA_COMPARE | (dith ? OM_DITHER_ALPHA : 0);
            c[n++] = c_rgba(0x39, ths[ti]);
            c_texrect(w, 0, 0, 0, 31 << 2, 3 << 2, 0, 1 << 5, 0, 8 << 10, 1 << 10);
            c[n++] = w[0]; c[n++] = w[1];
            copy_run(1, 40, c, n, 0);
            unsigned bad = 0, written = 0;
            for (uint32_t y = 0; y < 4; y++)
                for (uint32_t st = 0; st < 4; st++) {
                    uint32_t th = dith ? t_irand(&seed) & 0xFFu : ths[ti];
                    for (uint32_t i = 0; i < 8; i++) {
                        uint32_t r = 2 * (i / 2), cur = dith ? ((th >> r) | (th << (8 - r))) & 0xFFu : th;
                        uint8_t g = copy_byte(4, 1, 0, y * 64, 1 + st * 8, 4 + i / 2);
                        uint8_t want = g >= cur ? copy_byte(4, 1, 0, y * 64, 1 + st * 8, i) : 0xEE;
                        written += g >= cur;
                        bad += ram[TIMG + y * 40 + st * 8 + i] != want;
                    }
                }
            CHECK_EQ(bad, 0);
            if (!dith) CHECK_EQ(written > 0 && written < 128, ti > 0 && ti < 3);
        }
}

/* The drawing direction (angrylion render_spans_copy, NOT FROM THE WIKI):
   a step's bytes go from the span's start (rx) towards its end, one byte
   per 8-bit pixel - leftwards for right-major triangles. Untextured
   triangles: s = t = 0, so each step writes the same 8 bytes (I8 tile 0).
   The span ends come from the edge walker (tested in step 3b). */
static void test_rdp_copy_direction(void) {
    uint64_t tw[2][4];
    tri_words(tw[0], 0x08, 1, 32, 32, 0, PX(8), 0, 0, 0, 0, PX(1));
    tri_words(tw[1], 0x08, 0, 32, 32, 0, PX(0), 0, PX(17), 0, PX(17), -PX(2));
    for (int ti = 0; ti < 2; ti++) {
        reset();
        uint64_t c[10];
        unsigned n = copy_load(c, 64, 4, 0);
        c[n++] = c_settile(4, 1, 8, 0, 0, 0);
        c[n++] = OM_COPY;
        for (int i = 0; i < 4; i++) c[n++] = tw[ti][i];
        copy_run(1, 40, c, n, 0);
        unsigned bad = 0, drawn = 0;
        for (uint32_t y = 0; y < 8; y++) {
            const RdpSpan *sp = &rdp.span[y];
            for (int32_t x = 0; x < 40; x++) {
                uint8_t want = 0xEE;
                int in = sp->valid && (ti == 0 ? x >= sp->rx && x <= sp->lx : x <= sp->rx && x >= sp->lx);
                if (in) { int32_t d = ti == 0 ? x - sp->rx : sp->rx - x; want = copy_byte(4, 1, 0, 0, 0, (unsigned)(d % 8)); drawn++; }
                if (ram[TIMG + y * 40 + (uint32_t)x] != want && bad < 6)
                    printf("    copy_dir %d (%d,%u) span %d %d..%d: %02x want %02x\n", ti, x, y, sp->valid, sp->rx, sp->lx, ram[TIMG + y * 40 + (uint32_t)x], want);
                bad += ram[TIMG + y * 40 + (uint32_t)x] != want;
            }
        }
        CHECK_EQ(bad, 0);
        CHECK_EQ(drawn > 20, 1);
    }
}

/* Tile choice (angrylion tclod_copy, NOT FROM THE WIKI): with tex_lod_en
   the LOD comes from the next two steps' coordinates; a rectangle's
   maximum level is 0, so the tile is the primitive's unless detail is on
   and the LOD is not magnifying (>= 1 texel per step): then the next tile.
   Tile 1 here starts two texture lines later. dsdx 4.0 (LOD 4) and 0.5
   (magnify). */
static void test_rdp_copy_lod_tile(void) {
    for (int mode = 0; mode < 4; mode++)
        for (int mag = 0; mag < 2; mag++) {
            reset();
            uint64_t c[10], w[2];
            unsigned n = copy_load(c, 64, 8, 1);
            c[n++] = c_settile(0, 2, 8, 0, 0, 0);
            c[n++] = c_settile(0, 2, 8, 16, 1, 0);
            uint64_t f = mode == 1 ? OM_TEX_LOD : mode == 2 ? OM_TEX_LOD | OM_DETAIL : mode == 3 ? OM_DETAIL : 0;
            c[n++] = OM_COPY | f;
            c_texrect(w, 0, 0, 0, 15 << 2, 1 << 2, 0, 0, 0, mag ? 1 << 9 : 4 << 10, 1 << 10);
            c[n++] = w[0]; c[n++] = w[1];
            copy_run(2, 32, c, n, 0);
            unsigned bad = 0, tile1 = mode == 2 && !mag;
            for (uint32_t y = 0; y < 2; y++)
                for (uint32_t x = 0; x < 16; x++) {
                    uint32_t s = mag ? (x / 4) / 2 + x % 4 : x;
                    bad += ram16(TIMG + (y * 32 + x) * 2) != tex16(32, s, y + (tile1 ? 2 : 0));
                }
            CHECK_EQ(bad, 0);
        }
}

/* Wiki ("Texture Rectangle"): "In COPY and FILL mode the fractional bits
   are ignored and the lower-right bounds are inclusive": fractional
   corners draw the same pixels and texels as their integer parts (the
   texture coordinates get no subpixel correction in COPY mode, angrylion).
   Upper-left 0.75/1.25 and 0.5/1.5, lower-right 15.5/3.75 and 15.25/3.5,
   against 0/1 - 15/3. */
static void test_rdp_copy_fraction(void) {
    static const uint32_t fr[3][4] = { { 0, 0, 0, 0 }, { 3, 1, 2, 3 }, { 2, 2, 1, 2 } };
    for (int f = 0; f < 3; f++) {
        reset();
        uint64_t c[8], w[2];
        unsigned n = copy_load(c, 64, 8, 1);
        c[n++] = c_settile(0, 2, 8, 0, 0, 0);
        c[n++] = OM_COPY;
        c_texrect(w, 0, fr[f][0], (1 << 2) | fr[f][1], (15 << 2) | fr[f][2], (3 << 2) | fr[f][3], 0, 2 << 5, 1 << 5, 4 << 10, 1 << 10);
        c[n++] = w[0]; c[n++] = w[1];
        copy_run(2, 32, c, n, 0);
        unsigned bad = 0;
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 32; x++) {
                uint16_t want = (x <= 15 && y >= 1 && y <= 3) ? tex16(32, 2 + x, y) : 0xEEEE;
                if (ram16(TIMG + (y * 32 + x) * 2) != want && bad < 3)
                    printf("    copy_frac %d (%u,%u): %04x want %04x\n", f, x, y, ram16(TIMG + (y * 32 + x) * 2), want);
                bad += ram16(TIMG + (y * 32 + x) * 2) != want;
            }
        CHECK_EQ(bad, 0);
    }
}

/* 4-bit images in COPY mode (wiki "Set Color Image": "4-bit modes only
   write 0s as bytes"): the rectangle's bytes (one per pixel, angrylion,
   NOT FROM THE WIKI) become 0, with an I8 texture of nonzero bytes. */
static void test_rdp_copy_ci4_image(void) {
    reset();
    uint64_t c[8], w[2];
    unsigned n = copy_load(c, 64, 4, 0);
    c[n++] = c_settile(4, 1, 8, 0, 0, 0);
    c[n++] = OM_COPY;
    c_texrect(w, 0, 0, 1 << 2, 19 << 2, 2 << 2, 0, 0, 0, 8 << 10, 1 << 10);
    c[n++] = w[0]; c[n++] = w[1];
    copy_run(0, 40, c, n, 0);
    unsigned bad = 0;
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 40; x++) bad += ram[TIMG + y * 40 + x] != ((x <= 19 && y >= 1 && y <= 2) ? 0 : 0xEE);
    CHECK_EQ(bad, 0);
}

/* Texture coordinates in COPY mode go through the same divide and clamp
   as in 1-cycle mode (angrylion tclod_copy calls tclod_tcclamp, NOT FROM
   THE WIKI): without perspective a 16-bit s simply wraps (s from 1022.0 in
   steps of 4.0 reaches texels 1026 & 31 = 2, ...); with perspective (w = 0
   in a rectangle) the divide overflows and is clamped. The first pixel of
   COPY step k must show the texel 1-cycle point sampling shows at pixel k
   (dsdx 4.0 in both), compared without bit 0 (coverage in 1-cycle).
   RGBA16 32x4, mask_s 5, mask_t 2: an unmasked t past the texture would
   differ between the two (angrylion: 1-cycle rows t & 0xFF, COPY
   (line * t) & 0x1FF words). */
static void test_rdp_copy_coord_clamp(void) {
    static const int32_t s0s[3] = { 0x7FC0, 0x0123, (int32_t)0x8460 };
    for (int persp = 0; persp < 2; persp++)
        for (int si = 0; si < 3; si++) {
            uint16_t one[16];
            for (int copy = 0; copy < 2; copy++) {
                reset();
                uint64_t c[10], w[2];
                unsigned n = copy_load(c, 64, 4, 1);
                c[n++] = c_settile_full(0, 2, 8, 0, 0, 0, 0, 0, 2, 0, 0, 0, 5, 0);
                uint64_t ps = persp ? 1ull << 51 : 0;
                if (copy) c[n++] = OM_COPY | ps;
                else { c[n++] = PASS_OM | 1ull << 43 /* no YUV conversion */ | ps; c[n++] = CC_TEX0; }
                c_texrect(w, 0, 0, 0, copy ? 63 << 2 : 16 << 2, copy ? 0 : 1 << 2, 0, s0s[si], 0, 4 << 10, 1 << 10);
                c[n++] = w[0]; c[n++] = w[1];
                copy_run(2, 64, c, n, 0);
                if (!copy) for (uint32_t x = 0; x < 16; x++) one[x] = ram16(TIMG + x * 2);
                else {
                    unsigned bad = 0;
                    for (uint32_t k = 0; k < 16; k++) {
                        if ((ram16(TIMG + k * 8) | 1u) != (one[k] | 1u) && bad < 3)
                            printf("    coord persp %d s %x k %u: %04x want %04x\n", persp, (unsigned)s0s[si], k, ram16(TIMG + k * 8), one[k]);
                        bad += (ram16(TIMG + k * 8) | 1u) != (one[k] | 1u);
                    }
                    CHECK_EQ(bad, 0);
                    if (!persp && si == 0) CHECK_EQ(ram16(TIMG + 8), tex16(32, 2, 0)); /* the wrap */
                }
            }
        }
}

/* As test_rdp_copy_direction with textured triangles (id 0x0A): s steps by
   d/dx once per COPY step, in the drawing direction (angrylion: dsinc =
   -ds for right-major spans, NOT FROM THE WIKI); step k of a line fetches
   texels from (span s - k * ds) / 32 (right-major) or + (left-major).
   d/dx 8.0 texels, s 24.0 at the triangles' x origin; added after the
   3e-2 mutation run, where a dropped sign survived the untextured test. */
static void test_rdp_copy_direction_textured(void) {
    uint64_t tw[2][4];
    tri_words(tw[0], 0x0A, 1, 32, 32, 0, PX(8), 0, 0, 0, 0, PX(1));
    tri_words(tw[1], 0x0A, 0, 32, 32, 0, PX(0), 0, PX(17), 0, PX(17), -PX(2));
    int32_t s0[2] = { 8 << 5, 40 << 5 };
    for (int ti = 0; ti < 2; ti++) {
        reset();
        uint64_t c[20];
        unsigned n = copy_load(c, 64, 4, 0);
        c[n++] = c_settile(4, 1, 8, 0, 0, 0);
        c[n++] = OM_COPY;
        for (int i = 0; i < 4; i++) c[n++] = tw[ti][i];
        c[n++] = (uint64_t)(uint16_t)s0[ti] << 48;                  /* s, t, w */
        c[n++] = (uint64_t)(uint16_t)(8 << 5) << 48;                /* ds/dx 8.0 */
        for (int i = 0; i < 6; i++) c[n++] = 0;
        copy_run(1, 40, c, n, 0);
        unsigned bad = 0, steps = 0;
        int32_t ds = (8 << 5) << 16;
        for (uint32_t y = 0; y < 8; y++) {
            const RdpSpan *sp = &rdp.span[y];
            for (int32_t x = 0; x < 40; x++) {
                uint8_t want = 0xEE;
                int in = sp->valid && (ti == 0 ? x >= sp->rx && x <= sp->lx : x <= sp->rx && x >= sp->lx);
                if (in) {
                    int32_t d = ti == 0 ? x - sp->rx : sp->rx - x, k = d / 8;
                    int32_t sk = (int32_t)((uint32_t)sp->s + (uint32_t)(ti == 0 ? ds : -ds) * (uint32_t)k);
                    int32_t idx = (int32_t)(int16_t)(uint16_t)(sk >> 16) >> 5;
                    CHECK_EQ(idx >= 0 && idx < 60, 1);
                    if (idx < 0 || idx >= 60) idx = 0;
                    want = copy_byte(4, 1, 0, 0, (uint32_t)idx, (unsigned)(d % 8));
                    steps += k > 0 && d % 8 == 0;
                }
                bad += ram[TIMG + y * 40 + (uint32_t)x] != want;
            }
        }
        CHECK_EQ(bad, 0);
        CHECK_EQ(steps > 2, ti == 1);
    }
}

/* ---- step 3f: Z buffer ---------------------------------------------------------- */

enum { ZB = 0x8000, OM_ZCMP = 1 << 4, OM_ZUPD = 1 << 5, OM_ZPRIM = 1 << 2 };
static uint64_t c_zimage(uint32_t a) { return 0x3Eull << 56 | (a & 0xFFFFFFu); }
static uint64_t c_primdepth(uint32_t z, uint32_t dz) { return 0x2Eull << 56 | (uint64_t)(z & 0xFFFFu) << 16 | (dz & 0xFFFFu); }
static uint64_t om_zmode(unsigned m) { return (uint64_t)m << 10; }

/* Test models from angrylion (rdp/zbuffer.c, rasterizer.c), NOT FROM THE
   WIKI: the stored form of an 18-bit z (z_build_com_table's ranges), its
   decompression (z_dec_table), the hardware's log2 of dz (dz_compress: the
   wiki's "cheap integer log2", exact for powers of 2), normalize_dzpix. */
static uint32_t m_zcomp(uint32_t z) {
    uint32_t t = (z >> 11) & 0x7Fu;
    if (t < 0x40) return (z >> 4) & 0x1FFCu;
    if (t < 0x60) return ((z >> 3) & 0x1FFCu) | 0x2000u;
    if (t < 0x70) return ((z >> 2) & 0x1FFCu) | 0x4000u;
    if (t < 0x78) return ((z >> 1) & 0x1FFCu) | 0x6000u;
    if (t < 0x7C) return (z & 0x1FFCu) | 0x8000u;
    if (t < 0x7E) return ((z << 1) & 0x1FFCu) | 0xA000u;
    if (t < 0x7F) return ((z << 2) & 0x1FFCu) | 0xC000u;
    return ((z << 2) & 0x1FFCu) | 0xE000u;
}
static uint32_t m_zdec(uint32_t zval) {
    static const uint32_t sh[8] = { 6, 5, 4, 3, 2, 1, 0, 0 }, add[8] = { 0, 0x20000, 0x30000, 0x38000, 0x3C000, 0x3E000, 0x3F000, 0x3F800 };
    uint32_t i = (zval >> 2) & 0x3FFFu, e = i >> 11;
    return (((i & 0x7FFu) << sh[e]) + add[e]) & 0x3FFFFu;
}
static int32_t m_dzc(uint32_t v) {
    return ((v & 0xFF00u) ? 8 : 0) | ((v & 0xF0F0u) ? 4 : 0) | ((v & 0xCCCCu) ? 2 : 0) | ((v & 0xAAAAu) ? 1 : 0);
}
static uint32_t m_normdz(uint32_t sum) {
    if (sum & 0xC000u) return 0x8000u;
    if (!(sum & 0xFFFFu)) return 1;
    if (sum == 1) return 3;
    for (uint32_t c = 0x2000; c; c >>= 1) if (sum & c) return c << 1;
    return 0;
}
static uint32_t zb_off; /* depth image at ZB + zb_off */
static uint32_t zb16(uint32_t x, uint32_t y) { return ram16(ZB + zb_off + (y * TW + x) * 2); }
static uint32_t zbh(uint32_t x, uint32_t y) { return hid[(ZB + zb_off + (y * TW + x) * 2) / 2]; }

/* Primitive depth (wiki "Set Primitive Depth"): z is the integer part of
   an s15.3 depth (so 0x7FFF stores 0x3FFF8: "impossible to ... write the
   maximum possible depth value"); dz's log2 is exact for powers of 2, and
   0xFFFF "happens to work correctly" (15). The depth image has the color
   image's width "irrespective of the color image format" (wiki "Set Depth
   Image"): 2 bytes per pixel at ZB + (y * width + x) * 2 (angrylion) for
   8-, 16- and 32-bit color images; z_update_en writes, z_compare_en alone
   does not (wiki "Set Other Modes"). The stored halfword is m_zcomp(z) |
   log2(dz) >> 2 with log2(dz) & 3 in the hidden bits (angrylion, NOT FROM
   THE WIKI). 1- and 2-cycle. */
static void test_rdp_z_prim_store(void) {
    static const uint32_t special[] = { 0, 1, 0x3FFF, 0x4000, 0x5FFF, 0x6000, 0x6FFF, 0x7000, 0x77FF, 0x7800,
                                        0x7BFF, 0x7C00, 0x7DFF, 0x7E00, 0x7EFF, 0x7F00, 0x7FFF };
    unsigned nsp = sizeof special / sizeof *special, bad = 0, runs = 0;
    for (uint32_t i = 0; i < nsp + 900; i++) {
        uint32_t v = i < nsp ? special[i] : (i - nsp) * 37u, k = i % 17u;
        uint32_t dz = k < 16 ? 1u << k : 0xFFFFu;
        unsigned two = i & 1u, size = 1u + (i / 2) % 3u, flags = (i % 5u == 4) ? 1 : (i % 5u == 3) ? 2 : 0;
        uint64_t z = flags == 1 ? 0 : flags == 2 ? OM_ZCMP : OM_ZUPD;
        uint64_t c[5] = { (two ? PASS_OM2 : PASS_OM) | z | OM_ZPRIM, c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x10203040u, 0),
                          c_zimage(ZB), c_primdepth(v, dz) };
        if (two) { unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 3 }; c[1] = c_combine2(f, f); }
        reset();
        memset(ram + ZB, 0xAB, 0x1000);
        zb_off = (i % 4 == 1) ? 8 : 0; /* added after the 3f mutation run: the address as given (angrylion) */
        c[3] = c_zimage(ZB + zb_off);
        pipe_run(size, c, 5, 3 << 2, 2 << 2, 4 << 2, 3 << 2, 1);
        runs++;
        uint32_t want = flags ? 0xABABu : m_zcomp(v << 3) | (uint32_t)(k < 16 ? k : 15) >> 2;
        uint32_t wanth = flags ? 0xABABu & 1u ? 3u : 0u : (k < 16 ? k : 15) & 3u;
        if (flags) wanth = RDP_HIDDEN_CLEAN;
        int ok = zb16(3, 2) == want && zbh(3, 2) == wanth && zb16(2, 2) == 0xABAB && zb16(4, 2) == 0xABAB && zb16(3, 1) == 0xABAB;
        if (!ok && bad < 4) printf("    zprim v %x dz %x size %u two %u flags %u: %04x/%u want %04x/%u\n", v, dz, size, two, flags, zb16(3, 2), zbh(3, 2), want, wanth);
        bad += !ok;
        if (v == 0x7FFF && !flags) { CHECK_EQ(m_zdec(zb16(3, 2)), 0x3FFF8); }
        zb_off = 0;
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(runs > 900, 1);
}

/* Per-pixel depth (wiki "Fill Z-Buffered Triangle": z at (xh, floor(yh)),
   dz/dx along the line, dz/de along the major edge, dz/dy per line); the
   walker's line value (rdp.span[y].z, step 3b) steps by dz/dx per pixel
   (the scissor's skipped pixels included); then angrylion's z_correct (NOT
   FROM THE WIKI): (z >> 10) & 0x3FFFFF, >> 3 on fully covered pixels, else
   (z * 4 + offx * (dzdx >> 10) + offy * (dzdy >> 10)) >> 5 with the first
   covered sample's offsets (angrylion coverage_init_lut: a top edge 1/4
   down: cvg 6, offx 1, offy 1; 1/2: 4, 0, 2; 3/4: 2, 1, 3), then 0x40000
   and up stored as 0x3FFFF, 0x60000 and up (negative) as 0. dz for the
   stored log2 is normalize_dzpix(|dzdy| + |dzdx|) of the integer halves
   (one's complement for negative ones). The triangle of
   test_rdp_1cycle_shade (x 2..9, lines 1-5) with its top edge at 1 + q/4;
   random depths and slopes, some beyond the range; a scissor from x 4 in
   some runs; z_update only, anti-aliasing on (partly covered pixels
   draw); 1- and 2-cycle. */
static void test_rdp_z_per_pixel(void) {
    static const uint32_t qcvg[4] = { 8, 6, 4, 2 }, qox[4] = { 0, 1, 0, 1 }, qoy[4] = { 0, 1, 2, 3 };
    unsigned bad = 0;
    for (unsigned t = 0; t < 160; t++) {
        unsigned q = t % 4, two = (t / 4) & 1u, sc = (t / 8) % 3 == 2;
        int32_t z0 = (int32_t)(rnd(0x40000) << 13);
        int32_t dzdx = ((int32_t)rnd(0x20000) - 0x10000) * (t % 3 == 0 ? 4096 : 512);
        int32_t dzde = ((int32_t)rnd(0x20000) - 0x10000) * 1024, dzdy = t % 5 ? dzde : ((int32_t)rnd(0x20000) - 0x10000) * 2048;
        if (t % 7 == 0) z0 = (int32_t)(0x3FF00u << 13) ; /* near the maximum: walks past it */
        if (t % 11 == 0) z0 = (int32_t)0xFFF00000u;      /* negative */
        if (t % 13 == 0) dzdx = (int32_t)(0x40000000u + rnd(0x3FFFFFFF)) * (rnd(2) ? 1 : -1); /* d/dx >> 10 past 21 bits (added after the 3f mutation run) */
        uint64_t w[6];
        tri_words(w, 0x09, 1, 6 << 2, 6 << 2, (1 << 2) | (int32_t)q, PX(10), 0, PX(2), 0, PX(10), 0);
        w[4] = (uint64_t)(uint32_t)z0 << 32 | (uint32_t)dzdx;
        w[5] = (uint64_t)(uint32_t)dzde << 32 | (uint32_t)dzdy;
        reset();
        memset(ram + ZB, 0xAB, 0x1000);
        uint32_t a = 0x100;
        uint64_t om = (two ? PASS_OM2 : PASS_OM) | OM_ZUPD | OM_AA | om_zmode(t % 4);
        uint64_t pre[5] = { c_image(0, 3, TW, TIMG), c_scissor(sc ? 4 << 2 : 0, 0, (TW - 1) << 2, TH << 2), om,
                            c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_zimage(ZB) };
        if (two) { unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 3 }; pre[3] = c_combine2(f, f); }
        for (unsigned i = 0; i < 5; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 6; i++, a += 8) put64(ram, a, w[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        uint32_t zx = ((uint32_t)dzdx >> 16) & 0xFFFFu, zy = ((uint32_t)dzdy >> 16) & 0xFFFFu;
        uint32_t sum = ((zy & 0x8000u) ? (~zy & 0x7FFFu) : zy) + ((zx & 0x8000u) ? (~zx & 0x7FFFu) : zx);
        int32_t enc = m_dzc(m_normdz(sum & 0xFFFFu) & 0xFFFFu);
        int32_t cdz = (int32_t)((uint32_t)(dzdx >> 10) << 10) >> 10, cdy = (int32_t)((uint32_t)(dzdy >> 10) << 10) >> 10;
        unsigned drawn = 0;
        for (uint32_t y = 0; y < 7; y++)
            for (uint32_t x = 0; x < 12; x++) {
                uint32_t want = 0xABAB, wh = RDP_HIDDEN_CLEAN;
                const RdpSpan *sp = &rdp.span[y];
                if (y >= 1 && y <= 5 && x >= (sc ? 4u : 2u) && x <= 9) {
                    uint32_t cvg = y == 1 ? qcvg[q] : 8;
                    int32_t zp = (int32_t)((uint32_t)sp->z + (uint32_t)dzdx * (x - (uint32_t)sp->unscrx));
                    int32_t sz = (zp >> 10) & 0x3FFFFF;
                    if (cvg == 8) sz >>= 3;
                    else sz = ((sz << 2) + (int32_t)qox[q] * cdz + (int32_t)qoy[q] * cdy) >> 5;
                    uint32_t zc = ((sz & 0x60000) >> 17) == 2 ? 0x3FFFFu : ((sz & 0x60000) >> 17) == 3 ? 0 : (uint32_t)sz & 0x3FFFFu;
                    want = m_zcomp(zc) | (uint32_t)enc >> 2; wh = (uint32_t)enc & 3u;
                    drawn++;
                }
                int ok = zb16(x, y) == want && zbh(x, y) == wh;
                if (!ok && bad < 4) printf("    zpix t %u (%u,%u): %04x/%u want %04x/%u\n", t, x, y, zb16(x, y), zbh(x, y), want, wh);
                bad += !ok;
            }
        CHECK_EQ(drawn >= 30, 1);
        CHECK_EQ(rdp.not_drawn, 0);
    }
    CHECK_EQ(bad, 0);
}

/* The comparison (angrylion z_compare, NOT FROM THE WIKI beyond the four
   z_mode names): a model, against random stored depths (any 16 bits and
   hidden bits), primitive depths (mostly near the stored one) and dz (any
   16 bits: the primitive dz is used raw), z modes, anti-aliasing and
   memory coverage (32-bit image, image_read on). The rectangle (0, 0.5) -
   (8, 2): line 0 has coverage 4 (first sample not covered), line 1 full.
   A pixel is written when the comparator passes and the blender's
   coverage test passes (aa: coverage, else the first sample); then the
   depth is stored and coverage mode 1 writes (cvg + memory coverage) & 7
   (cvg as interpenetrating scaled it). 1- and 2-cycle. */
typedef struct MZ { int pass; uint32_t cvg; int blend; } MZ;
static MZ m_zcompare(uint32_t zval, uint32_t hval, uint32_t sz, uint32_t dzpix, int32_t dzenc, unsigned mode, int aa, int force,
                     uint32_t cvg, uint32_t memcvg) {
    (void)dzenc;
    MZ r = { 0, cvg, 0 };
    uint32_t oz = m_zdec(zval), raw = ((zval & 3u) << 2) | hval, dzmem = 1u << raw;
    int coplanar = 0;
    if (((zval >> 13) & 0xFu) < 3) {
        if (dzmem != 0x8000) { uint32_t m = 16u >> ((zval >> 13) & 0xFu); dzmem <<= 1; if (dzmem < m) dzmem = m; }
        else { coplanar = 1; dzmem = 0xFFFF; }
    }
    uint32_t v = (dzpix | dzmem) & 0xFFFFu, top = 0;
    for (int k = 15; k >= 0; k--) if (v & (1u << k)) { top = 1u << k; break; }
    uint32_t dznew = top << 3;
    int farther = coplanar || sz + dznew >= oz, overflow = ((memcvg + cvg) & 8u) != 0;
    r.blend = force || (!overflow && aa && farther);
    int infront = sz < oz, max = oz == 0x3FFFF, nearer = coplanar || (int32_t)sz - (int32_t)dznew <= (int32_t)oz;
    switch (mode) {
    case 0: r.pass = max || (overflow ? infront : nearer); break;
    case 1:
        if (!infront || !farther || !overflow) r.pass = max || (overflow ? infront : nearer);
        else { r.pass = 1; int32_t e = m_dzc(top); r.cvg = ((((oz >> e) - (sz >> e)) & 0xFu) * cvg >> 3) & 0xFu; }
        break;
    case 2: r.pass = infront || max; break;
    default: r.pass = farther && nearer && !max; break;
    }
    return r;
}
static void test_rdp_z_compare(void) {
    unsigned bad = 0, passes = 0, fails = 0, interp = 0;
    for (unsigned t = 0; t < 1500; t++) {
        unsigned two = t & 1u, mode = (t >> 1) & 3u, aa = (t >> 3) & 1u;
        int force = (t % 7) == 0;
        uint32_t pz = rnd(0x8000), pdz = rnd(4) ? 1u << rnd(16) : rnd(0x10000);
        /* added after the 3f mutation run: dz 1 against a memory dz of 1
           with depths 8 apart (dznew 8 vs 0), and stored depths at and
           next to the maximum */
        unsigned bias = t % 5, cmode = (t / 5) & 1u;
        if (bias == 1) { pz = 0x7000 + rnd(0xFFF); pdz = 1; }
        reset();
        uint32_t zv[2][8], hv[2][8], mc[2][8];
        for (uint32_t y = 0; y < 2; y++)
            for (uint32_t x = 0; x < 8; x++) {
                uint32_t target = rnd(3) ? (pz << 3) + rnd(0x200) - 0x100 : rnd(0x40000);
                zv[y][x] = rnd(4) ? (m_zcomp(target & 0x3FFFFu) | rnd(4)) : rnd(0x10000);
                hv[y][x] = rnd(4); mc[y][x] = rnd(8);
                if (bias == 1) { zv[y][x] = m_zcomp(((pz << 3) + (rnd(2) ? 8u : 0xFFFFFFF8u)) & 0x3FFFFu); hv[y][x] = 0; }
                if (bias == 2) { zv[y][x] = (rnd(2) ? 0xFFFCu : 0xFFF8u) | rnd(4); }
                uint32_t a = ZB + (y * TW + x) * 2;
                ram[a] = (uint8_t)(zv[y][x] >> 8); ram[a + 1] = (uint8_t)zv[y][x]; hid[a / 2] = (uint8_t)hv[y][x];
                put32(ram, TIMG + (y * TW + x) * 4, 0x11223300u | mc[y][x] << 5);
            }
        uint64_t om = (two ? PASS_OM2 : PASS_OM) | OM_ZCMP | OM_ZUPD | OM_ZPRIM | om_zmode(mode) | OM_IMAGE_READ |
                      (aa ? OM_AA : 0) | (force ? OM_FORCE_BLEND : 0);
        om = (om & ~(3ull << 8)) | (uint64_t)(cmode ? 1 : 0) << 8; /* coverage: wrap, or clamp (depends on blend_en) */
        uint64_t c[5] = { om, c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x405060FFu, 0), c_zimage(ZB), c_primdepth(pz, pdz) };
        if (two) { unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 3 }; c[1] = c_combine2(f, f); }
        pipe_run(3, c, 5, 0, 2, 8 << 2, 2 << 2, 1);
        for (uint32_t y = 0; y < 2; y++)
            for (uint32_t x = 0; x < 8; x++) {
                uint32_t cvg = y ? 8 : 4, cvbit = y ? 1 : 0;
                MZ m = m_zcompare(zv[y][x], hv[y][x], pz << 3, pdz, 0, mode, (int)aa, force, cvg, mc[y][x]);
                int wr = m.pass && (aa ? m.cvg != 0 : cvbit != 0);
                uint32_t wz = wr ? m_zcomp(pz << 3) | (uint32_t)m_dzc(pdz) >> 2 : zv[y][x];
                uint32_t wh = wr ? (uint32_t)m_dzc(pdz) & 3u : hv[y][x];
                uint32_t f0 = m.blend ? m.cvg + mc[y][x] : m.cvg - 1u;
                uint32_t wc = !wr ? mc[y][x] : cmode ? ((m.cvg + mc[y][x]) & 7u) : (f0 & 8u) ? 7u : (f0 & 7u);
                uint32_t gc = (ram32(TIMG + (y * TW + x) * 4) >> 5) & 7u;
                int ok = zb16(x, y) == wz && zbh(x, y) == wh && gc == wc;
                if (!ok && bad < 4) printf("    zcmp t %u (%u,%u) mode %u aa %u: z %04x/%u want %04x/%u cvg %u want %u\n", t, x, y, mode, aa,
                                           zb16(x, y), zbh(x, y), wz, wh, gc, wc);
                bad += !ok; passes += (unsigned)wr; fails += (unsigned)!wr; interp += mode == 1 && m.cvg != cvg;
            }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(passes > 2000 && fails > 2000 && interp > 50, 1);
}

/* With Z compare, a blender B input of memory alpha is weighted by the two
   dz values (angrylion z_compare's blshifta/blshiftb, NOT FROM THE WIKI):
   A >> 3 shifted right by clamp(log2 dz - memory dz, 0, 4), & 0x3C; B >> 3
   shifted right by clamp(memory dz - log2 dz, 0, 4), | 3. Transparent mode
   against the maximum stored depth (always passes) with random memory dz
   per pixel. 1-cycle: P = pixel, A = pixel alpha, M = memory, B = memory
   alpha, force_blend (no divide): r = (P * a + M * (b + 1)) >> 5. 2-cycle
   with the same first cycle (never divides) and a pass second cycle: the
   first cycle sees the previous pixel's memory color and alpha (wiki) and
   the previous pixel's memory dz (angrylion pastblshift), so pixel x is
   computed from pixel x - 1's values (x >= 1). */
static void test_rdp_z_blend_shifts(void) {
    unsigned bad = 0;
    for (unsigned t = 0; t < 120; t++) {
        unsigned two = t & 1u, k = rnd(16);
        uint32_t P = 0x20 + rnd(0xC0), A = rnd(0xFF), M = rnd(256), mcv = rnd(8);
        uint32_t raw[8];
        reset();
        for (uint32_t x = 0; x < 8; x++) {
            raw[x] = rnd(16);
            uint32_t a = ZB + x * 2, zval = 0xFFFCu | raw[x] >> 2;
            ram[a] = (uint8_t)(zval >> 8); ram[a + 1] = (uint8_t)zval; hid[a / 2] = (uint8_t)(raw[x] & 3u);
            put32(ram, TIMG + x * 4, M << 24 | M << 16 | M << 8 | mcv << 5);
        }
        static const unsigned b0[4] = { 0, 0, 1, 1 };
        uint64_t zf = OM_ZCMP | OM_ZPRIM | om_zmode(2) | OM_IMAGE_READ;
        uint64_t om = two ? c_om2(b0, BL1_PASS, 3, 3, 2, zf) : c_om1(0, 0, 1, 1, 3, 3, 2, zf | OM_FORCE_BLEND);
        uint64_t c[5] = { om, c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(P << 24 | P << 16 | P << 8 | A, 0), c_zimage(ZB),
                          c_primdepth(0x100, 1u << k) };
        if (two) { unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 3 }; c[1] = c_combine2(f, f); }
        pipe_run(3, c, 5, 0, 0, 8 << 2, 1 << 2, 1);
        for (uint32_t x = two; x < 8; x++) {
            uint32_t rm = raw[two ? x - 1 : x];
            int32_t sha = (int32_t)k - (int32_t)rm, shb = (int32_t)rm - (int32_t)k;
            sha = sha < 0 ? 0 : sha > 4 ? 4 : sha; shb = shb < 0 ? 0 : shb > 4 ? 4 : shb;
            uint32_t b1 = ((A >> 3) >> sha) & 0x3Cu, b2 = (((mcv << 5) >> 3) >> shb) | 3u;
            uint32_t want = ((P * b1 + M * (b2 + 1)) >> 5) & 0xFFu;
            if ((px32(x, 0) >> 24) != want && bad < 4) printf("    zshift t %u x %u k %u raw %u: %02x want %02x\n", t, x, k, rm, px32(x, 0) >> 24, want);
            bad += (px32(x, 0) >> 24) != want;
        }
    }
    CHECK_EQ(bad, 0);
}

/* COPY mode ignores Z (angrylion render_spans_copy, NOT FROM THE WIKI):
   with compare and update on, the texels are copied and the depth image
   is untouched. */
static void test_rdp_z_copy_ignored(void) {
    reset();
    memset(ram + ZB, 0, 0x400);
    uint64_t c[10], w[2];
    unsigned n = copy_load(c, 64, 4, 1);
    c[n++] = c_settile(0, 2, 8, 0, 0, 0);
    c[n++] = OM_COPY | OM_ZCMP | OM_ZUPD;
    c[n++] = c_zimage(ZB);
    c_texrect(w, 0, 0, 0, 7 << 2, 1 << 2, 0, 0, 0, 4 << 10, 1 << 10);
    c[n++] = w[0]; c[n++] = w[1];
    copy_run(2, 32, c, n, 0);
    unsigned bad = 0;
    for (uint32_t x = 0; x < 8; x++) bad += ram16(TIMG + x * 2) != tex16(32, x, 0);
    for (uint32_t i = 0; i < 0x400; i++) bad += ram[ZB + i] != 0;
    CHECK_EQ(bad, 0);
}

/* Partly covered pixels of any shape (added after the 3f mutation run,
   which needed coverage 7): single-line triangles with random slanted
   edges; each pixel's coverage mask is taken from rdp.cvgbuf (the
   coverage itself is step 3c-1's), and the correction offsets from it as
   angrylion coverage_init_lut (NOT FROM THE WIKI): the first subscanline
   with a covered sample (yarray), then its first covered sample (xarray).
   Expected depths as test_rdp_z_per_pixel. */
static void m_cvoff(uint8_t b, uint32_t *cvg, int32_t *ox, int32_t *oy) {
    static const uint8_t ya[16] = { 0, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0 };
    static const uint8_t xa[16] = { 0, 3, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint32_t m = (b & 5u) | ((b & 0x5Au) << 4) | ((b & 0xA0u) << 8), my = 0;
    *cvg = 0;
    for (int k = 0; k < 8; k++) *cvg += (b >> k) & 1u;
    for (unsigned k = 0; k < 4; k++) my |= (uint32_t)((m & (0xF000u >> (k << 2))) != 0) << k;
    *oy = ya[my];
    *ox = xa[(m & (0xF000u >> ((uint32_t)*oy << 2))) >> (((uint32_t)*oy ^ 3u) << 2)];
}
static void test_rdp_z_masks(void) {
    unsigned bad = 0, partial = 0, seven = 0;
    for (unsigned t = 0; t < 300; t++) {
        int lm = (int)(t & 1u);
        int32_t y0 = 2, yh = y0 * 4 + (int32_t)rnd(3), yl = y0 * 4 + 4;
        int32_t xh = PX(3) + (int32_t)rnd(0x40000), xl = PX(14) + (int32_t)rnd(0x40000);
        int32_t dh = ((int32_t)rnd(0x60000) - 0x30000), dl = ((int32_t)rnd(0x60000) - 0x30000);
        uint64_t w[6];
        if (lm) tri_words(w, 0x09, 1, yl, yl, yh, xl, dl, xh, dh, xl, dl);
        else tri_words(w, 0x09, 0, yl, yl, yh, xh, dh, xl, dl, xh, dh);
        int32_t z0 = (int32_t)(rnd(0x30000) << 13), dzdx = ((int32_t)rnd(0x20000) - 0x10000) * 2048;
        int32_t dzdy = ((int32_t)rnd(0x20000) - 0x10000) * 2048;
        if (t % 9 == 0) dzdx = (int32_t)(0x40000000u + rnd(0x3FFFFFFF)) * (rnd(2) ? 1 : -1);
        w[4] = (uint64_t)(uint32_t)z0 << 32 | (uint32_t)dzdx;
        w[5] = (uint64_t)(uint32_t)dzdy << 32 | (uint32_t)dzdy;
        unsigned two = (t >> 1) & 1u, zprim = t % 3 == 2; /* primitive depth: no correction, no slope (added after the 3f mutation run) */
        uint32_t pz = rnd(0x8000), pdz = 1u << rnd(16);
        reset();
        memset(ram + ZB, 0xAB, 0x1000);
        uint32_t a = 0x100;
        uint64_t pre[6] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2),
                            (two ? PASS_OM2 : PASS_OM) | OM_ZUPD | OM_AA | (zprim ? OM_ZPRIM : 0), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_zimage(ZB),
                            c_primdepth(pz, pdz) };
        if (two) { unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 3 }; pre[3] = c_combine2(f, f); }
        for (unsigned i = 0; i < 6; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 6; i++, a += 8) put64(ram, a, w[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        const RdpSpan *sp = &rdp.span[y0];
        uint32_t zx = ((uint32_t)dzdx >> 16) & 0xFFFFu, zy = ((uint32_t)dzdy >> 16) & 0xFFFFu;
        uint32_t sum = ((zy & 0x8000u) ? (~zy & 0x7FFFu) : zy) + ((zx & 0x8000u) ? (~zx & 0x7FFFu) : zx);
        int32_t enc = m_dzc(m_normdz(sum & 0xFFFFu) & 0xFFFFu);
        int32_t cdz = (int32_t)((uint32_t)(dzdx >> 10) << 10) >> 10, cdy = (int32_t)((uint32_t)(dzdy >> 10) << 10) >> 10;
        if (!sp->valid) continue;
        int32_t lo = lm ? sp->rx : sp->lx, hi = lm ? sp->lx : sp->rx;
        for (int32_t x = lo; x <= hi; x++) {
            uint32_t cvg; int32_t ox, oy;
            m_cvoff(rdp.cvgbuf[x & 1023], &cvg, &ox, &oy);
            uint32_t want = 0xABAB, wh = RDP_HIDDEN_CLEAN;
            if (cvg) {
                /* steps from the unscissored edge: the scissor offset is
                   taken & 0xFFF (angrylion), so a drawn start one past the
                   edge counts 4095 steps */
                int32_t scd = (lm ? sp->rx - sp->unscrx : sp->unscrx - sp->rx) & 0xFFF;
                int32_t d = scd + (lm ? x - sp->rx : sp->rx - x);
                int32_t zp = (int32_t)((uint32_t)sp->z + (uint32_t)(lm ? dzdx : -dzdx) * (uint32_t)d);
                int32_t sz = (zp >> 10) & 0x3FFFFF;
                if (cvg == 8) sz >>= 3;
                else sz = (int32_t)((uint32_t)(sz << 2) + (uint32_t)(ox * cdz) + (uint32_t)(oy * cdy)) >> 5;
                uint32_t zc = ((sz & 0x60000) >> 17) == 2 ? 0x3FFFFu : ((sz & 0x60000) >> 17) == 3 ? 0 : (uint32_t)sz & 0x3FFFFu;
                want = m_zcomp(zc) | (uint32_t)enc >> 2; wh = (uint32_t)enc & 3u;
                if (zprim) { int32_t pe = m_dzc(pdz); want = m_zcomp(pz << 3) | (uint32_t)pe >> 2; wh = (uint32_t)pe & 3u; }
                partial += cvg < 8; seven += cvg == 7;
            }
            int ok = zb16((uint32_t)x, (uint32_t)y0) == want && zbh((uint32_t)x, (uint32_t)y0) == wh;
            if (!ok && bad < 4) printf("    zmask t %u x %d mask %02x: %04x want %04x\n", t, x, rdp.cvgbuf[x & 1023], zb16((uint32_t)x, (uint32_t)y0), want);
            bad += !ok;
        }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(partial > 300 && seven > 20, 1);
}

/* Transparent mode passes a pixel at the maximum depth over a stored
   maximum depth (angrylion: infront || max, NOT FROM THE WIKI): per-pixel
   depth past the range is held at 0x3FFFF (z_correct), which is not "in
   front" of a stored 0x3FFFF; opaque mode (max) and decal (!max) for
   contrast. Added after the 3f mutation run. The triangle of
   test_rdp_z_per_pixel with z far past the maximum. */
static void test_rdp_z_at_max(void) {
    for (unsigned mode = 0; mode < 4; mode++) {
        uint64_t w[6];
        tri_words(w, 0x09, 1, 6 << 2, 6 << 2, 1 << 2, PX(10), 0, PX(2), 0, PX(10), 0);
        w[4] = (uint64_t)0x90000000u << 32; w[5] = 0; /* (z >> 10) >> 3 = 0x48000: bits 18:17 = 2, held at 0x3FFFF */
        reset();
        for (uint32_t i = 0; i < 0x800; i += 2) { ram[ZB + i] = 0xFF; ram[ZB + i + 1] = 0xFC; hid[(ZB + i) / 2] = 0; }
        uint32_t a = 0x100;
        uint64_t pre[5] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2),
                            PASS_OM | OM_ZCMP | om_zmode(mode), c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_zimage(ZB) };
        for (unsigned i = 0; i < 5; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 6; i++, a += 8) put64(ram, a, w[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        /* opaque, interpenetrating (overflow: infront false, so max), transparent: drawn; decal: not */
        CHECK_EQ(px32(5, 3) != 0, mode != 3);
    }
}

/* SHADE as each combiner input (added when a mutant swapping C = SHADE for
   ENV survived: the model test leaves SHADE out). A flat-shaded triangle
   (no slopes; interior pixels, so no coverage correction): A, B, D from
   PRIM / SHADE / ENV, C from SHADE, SHADE_ALPHA, PRIM, ENV; the model as
   test_rdp_1cycle_combiner_vs_model. */
static void test_rdp_1cycle_combiner_shade_inputs(void) {
    static const unsigned abd[3] = { 3, 4, 5 }, cs[4] = { 4, 11, 3, 5 };
    unsigned bad = 0, shade_c = 0;
    for (unsigned t = 0; t < 120; t++) {
        int32_t v[4], z4[4] = { 0, 0, 0, 0 }, sv[4], pv[4], ev[4];
        for (int c = 0; c < 4; c++) { sv[c] = (int32_t)rnd(256); v[c] = sv[c] << 16; }
        uint32_t prim = rnd(0x10000) << 16 | rnd(0x10000), env = rnd(0x10000) << 16 | rnd(0x10000);
        for (int i = 0; i < 4; i++) { pv[i] = (int32_t)((prim >> (24 - 8 * i)) & 0xFF); ev[i] = (int32_t)((env >> (24 - 8 * i)) & 0xFF); }
        unsigned a = abd[rnd(3)], b = abd[rnd(3)], c = cs[t % 4], d = abd[rnd(3)];
        shade_c += c == 4 || c == 11;
        uint64_t w[12];
        tri_words(w, 0x0C, 1, 6 << 2, 6 << 2, 1 << 2, PX(10), 0, PX(2), 0, PX(10), 0);
        shade_words(w + 4, v, z4, z4, z4);
        reset();
        uint32_t ad = 0x100;
        uint64_t pre[6] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2), PASS_OM,
                            c_combine(a, b, c, d, 7, 7, 7, 4), c_prim(prim, 0), c_rgba(0x3B, env) };
        for (unsigned i = 0; i < 6; i++, ad += 8) put64(ram, ad, pre[i]);
        for (unsigned i = 0; i < 12; i++, ad += 8) put64(ram, ad, w[i]);
        put64(ram, ad, SYNC_FULL); ad += 8;
        run_list(0x100, ad);
        for (unsigned y = 1; y <= 5; y++)
            for (unsigned x = 2; x <= 9; x++) {
                int32_t out[3];
                for (int ch = 0; ch < 3; ch++) {
                    const int32_t *src[6] = { NULL, NULL, NULL, pv, sv, ev };
                    int32_t va = src[a][ch], vb = src[b][ch], vd = src[d][ch];
                    int32_t vc = c == 4 ? sv[ch] : c == 11 ? sv[3] : c == 3 ? pv[ch] : ev[ch];
                    out[ch] = m_clamp((((m_ext(va) - m_ext(vb)) * m_sc(vc) + m_ext(vd) * 256 + 0x80) & 0x1FFFF) >> 8);
                }
                uint32_t want = (uint32_t)out[0] << 24 | (uint32_t)out[1] << 16 | (uint32_t)out[2] << 8 | 0xE0u;
                if (px32(x, y) != want && bad < 3) printf("    shade cc %u (%u %u %u %u) at %u,%u: %08x want %08x\n", t, a, b, c, d, x, y, px32(x, y), want);
                bad += px32(x, y) != want;
            }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(shade_c, 60);
}

/* State carried from one primitive to the next (added with multi-threaded
   scanlines, rdp_set_threads: the state after a primitive is the one its
   last line left, whichever thread drew it). A: a flat-shaded triangle,
   lines 1..60, shade changing per line; B: a one-pixel rectangle whose
   combiner outputs COMBINED, the previous pixel's result in 1-cycle mode
   (wiki RH#003): A's last line's shade. */
static void test_rdp_state_after_primitive(void) {
    unsigned bad = 0;
    for (unsigned t = 0; t < 40; t++) {
        int32_t v[4], z4[4] = { 0, 0, 0, 0 }, de[4];
        for (int c = 0; c < 4; c++) { v[c] = (int32_t)(rnd(20) + 1) << 16; de[c] = (int32_t)(rnd(4)) << 16; }
        uint64_t w[12];
        tri_words(w, 0x0C, 1, 61 << 2, 61 << 2, 1 << 2, PX(10), 0, PX(2), 0, PX(10), 0);
        shade_words(w + 4, v, z4, de, de);
        reset();
        uint32_t a = 0x100;
        uint64_t pre[4] = { c_image(0, 3, TW, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2), PASS_OM,
                            c_combine(15, 15, 31, 4, 7, 7, 7, 4) };
        for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 12; i++, a += 8) put64(ram, a, w[i]);
        uint64_t post[3] = { SYNC_PIPE, c_combine(15, 15, 31, 0, 7, 7, 7, 4), c_fillrect(100 << 2, 100 << 2, 101 << 2, 101 << 2) };
        for (unsigned i = 0; i < 3; i++, a += 8) put64(ram, a, post[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        uint32_t ch[3];
        for (int c = 0; c < 3; c++) ch[c] = (uint32_t)((v[c] + de[c] * 59) >> 16);
        uint32_t want = ch[0] << 24 | ch[1] << 16 | ch[2] << 8 | 0xE0u;
        if (px32(100, 100) != want && bad < 3) printf("    after-primitive %u: %08x want %08x\n", t, px32(100, 100), want);
        bad += px32(100, 100) != want;
        bad += px32(9, 60) != want; /* A's last line itself */
    }
    CHECK_EQ(bad, 0);
}

/* Lines wider than the color image overlap the next line's pixels
   (pixel index y * width + x, as the hardware addresses them): later lines
   overwrite earlier ones in drawing order. Width 4, x 0..11, lines 1..30,
   one shade per line. */
static void test_rdp_lines_wider_than_image(void) {
    unsigned bad = 0;
    for (unsigned t = 0; t < 30; t++) {
        int32_t v[4], z4[4] = { 0, 0, 0, 0 }, de[4];
        for (int c = 0; c < 4; c++) { v[c] = (int32_t)(rnd(20) + 1) << 16; de[c] = (int32_t)(rnd(7) + 1) << 16; }
        uint64_t w[12];
        tri_words(w, 0x0C, 1, 31 << 2, 31 << 2, 1 << 2, PX(12), 0, PX(0), 0, PX(12), 0);
        shade_words(w + 4, v, z4, de, de);
        reset();
        uint32_t a = 0x100;
        uint64_t pre[4] = { c_image(0, 3, 4, TIMG), c_scissor(0, 0, (TW - 1) << 2, TH << 2), PASS_OM,
                            c_combine(15, 15, 31, 4, 7, 7, 7, 4) };
        for (unsigned i = 0; i < 4; i++, a += 8) put64(ram, a, pre[i]);
        for (unsigned i = 0; i < 12; i++, a += 8) put64(ram, a, w[i]);
        put64(ram, a, SYNC_FULL); a += 8;
        run_list(0x100, a);
        static uint32_t model[200];
        memset(model, 0, sizeof model);
        for (uint32_t y = 1; y <= 30; y++) {
            uint32_t col = 0xE0u;
            for (int c = 0; c < 3; c++) col |= (uint32_t)((v[c] + de[c] * (int32_t)(y - 1)) >> 16) << (24 - 8 * c);
            for (uint32_t x = 0; x < 12; x++) model[y * 4 + x] = col;
        }
        for (uint32_t k = 0; k < 140; k++) {
            uint32_t got = ram32(TIMG + 4 * k);
            if (got != model[k] && bad < 3) printf("    wide lines %u: pixel %u %08x want %08x\n", t, k, got, model[k]);
            bad += got != model[k];
        }
    }
    CHECK_EQ(bad, 0);
}

/* Multi-threaded scanlines (rdp_set_threads) give the same memory as one
   thread: random scenes (1/2-cycle, random other modes and combiners
   including noise, random dither and alpha compare, COMBINED and memory
   inputs; random TMEM, tiles, colors; random shade/texture/depth words;
   image widths below the lines' x; Z buffers overlapping the image) drawn
   once on one thread and once on four with no size threshold, compared
   with the hidden bits. Speed only, so the reference is the one-thread
   result. */
static uint64_t r64(void) { return (uint64_t)rnd(0x10000) << 48 | (uint64_t)rnd(0x10000) << 32 | rnd(0x10000) << 16 | rnd(0x10000); }
static void test_rdp_threads_same(void) {
    static uint8_t ram_a[sizeof ram], hid_a[sizeof hid], tmem_init[0x1000];
    static uint64_t cmds[600];
    unsigned bad = 0;
    uint64_t par0 = rdp_parallel_primitives();
    for (unsigned t = 0; t < 400; t++) {
        unsigned n = 0;
        static const unsigned widths[6] = { 4, 16, 40, 64, 80, 80 };
        unsigned width = widths[rnd(6)], size = 2 + rnd(2) - (rnd(6) == 0);
        cmds[n++] = c_image(rnd(2) ? 0 : 3, size, width, 0x4000);
        cmds[n++] = 0x3Eull << 56 | (rnd(2) ? 0x8000u : 0x4000u + 0x100u * rnd(8)); /* SET_DEPTH_IMAGE */
        /* right edge: inside the image, exactly at its width (the pixel there
           is uncovered), or a fraction past it (covered: one thread) */
        uint32_t sc_r = rnd(3) ? 64u << 2 : (width << 2) + (rnd(2) ? 0u : 1u + rnd(3));
        cmds[n++] = c_scissor(0, 0, sc_r, 48 << 2);
        cmds[n++] = 0x3Aull << 56 | (r64() & 0x1F00FFFFFFFFull);
        for (unsigned id = 0x38; id <= 0x3B; id++) if (id != 0x3A) cmds[n++] = (uint64_t)id << 56 | (uint32_t)r64();
        cmds[n++] = 0x2Eull << 56 | (uint32_t)r64(); /* SET_PRIM_DEPTH */
        for (unsigned k = 0; k < 8; k++) {
            cmds[n++] = 0x35ull << 56 | (r64() & 0x00FFFFFFFFFFFFFFull & ~(7ull << 24)) | (uint64_t)k << 24; /* SET_TILE */
            cmds[n++] = 0x32ull << 56 | (r64() & 0x00FFFFFFF8FFFFFFull) | (uint64_t)k << 24;                  /* SET_TILE_SIZE */
        }
        for (unsigned prim = 0; prim < 6; prim++) {
            cmds[n++] = SYNC_PIPE;
            uint64_t om = (uint64_t)rnd(2) << 52 | (r64() & 0x000FFFFFFFFFFFFFull);
            uint64_t cc = r64() & 0x00FFFFFFFFFFFFFFull;
            if (rnd(3)) { /* modes whose lines are independent (most of a game's) */
                static const unsigned bl[3] = { 0, 2, 3 };
                om &= ~2ull; /* random alpha compare threshold: one thread */
                if (rnd(2)) om &= ~1ull;
                om &= ~(3ull << 30 | 3ull << 22 | 3ull << 18);
                om |= (uint64_t)bl[rnd(3)] << 30 | (uint64_t)bl[rnd(3)] << 22 | (uint64_t)bl[rnd(3)] << 18;
                if (rnd(4) == 0) om |= 1ull << 52 | 1ull << 22 | 1ull << 6; /* 2-cycle, first blender cycle reads memory: one thread */
                /* SET_COMBINE fields (wiki): no COMBINED (0, C 7); NOISE (A 7) allowed */
                static const struct { unsigned sh, bits, lo, hi, skip; } fl[] = {
                    { 52, 4, 1, 15, 99 }, { 47, 5, 1, 31, 7 }, { 44, 3, 1, 7, 99 }, { 37, 4, 1, 15, 99 }, { 32, 5, 1, 31, 7 },
                    { 28, 4, 1, 15, 99 }, { 24, 4, 1, 15, 99 }, { 21, 3, 1, 7, 99 }, { 15, 3, 1, 7, 99 }, { 12, 3, 1, 7, 99 },
                    { 9, 3, 1, 7, 99 }, { 6, 3, 1, 7, 99 }, { 3, 3, 1, 7, 99 }, { 0, 3, 1, 7, 99 } };
                for (unsigned k = 0; k < sizeof fl / sizeof fl[0]; k++) {
                    unsigned v;
                    do v = fl[k].lo + rnd(fl[k].hi - fl[k].lo + 1); while (v == fl[k].skip);
                    cc = (cc & ~(((1ull << fl[k].bits) - 1) << fl[k].sh)) | (uint64_t)v << fl[k].sh;
                }
            }
            cmds[n++] = 0x2Full << 56 | om;
            cmds[n++] = 0x3Cull << 56 | cc;
            unsigned id = 0x08 | rnd(8);
            int32_t yh = (int32_t)rnd(10), yl = yh + 2 + (int32_t)rnd(36);
            int32_t xh = (int32_t)rnd(40), xm = xh + 1 + (int32_t)rnd(rnd(2) ? 30 : 90);
            uint64_t w[22];
            tri_words(w, id, (int)rnd(2), yl << 2, (yh + (int32_t)rnd((unsigned)(yl - yh))) << 2, yh << 2, PX(xm) + (int32_t)rnd(0x10000),
                      (int32_t)rnd(0x8000) - 0x4000, PX(xh) + (int32_t)rnd(0x10000), (int32_t)rnd(0x8000) - 0x4000,
                      PX(xm), (int32_t)rnd(0x8000) - 0x4000);
            unsigned nw = 4 + ((id & 4) ? 8u : 0u) + ((id & 2) ? 8u : 0u) + ((id & 1) ? 2u : 0u);
            for (unsigned k = 4; k < nw; k++) w[k] = r64();
            for (unsigned k = 0; k < nw; k++) cmds[n++] = w[k];
        }
        cmds[n++] = SYNC_FULL;
        for (unsigned k = 0; k < sizeof tmem_init; k++) tmem_init[k] = (uint8_t)rnd(256);
        for (int run = 0; run < 2; run++) {
            rdp_set_threads(run ? 4u : 1u, 0);
            reset();
            memcpy(rdp.tmem, tmem_init, sizeof tmem_init);
            for (uint32_t a = 0x4000; a < 0xA000; a += 4) put32(ram, a, (uint32_t)(a * 2654435761u)); /* old image and Z contents */
            for (unsigned k = 0; k < n; k++) put64(ram, 0x100 + 8 * k, cmds[k]);
            run_list(0x100, 0x100 + 8 * n);
            if (!run) { memcpy(ram_a, ram, sizeof ram); memcpy(hid_a, hid, sizeof hid); }
        }
        int same = memcmp(ram_a, ram, sizeof ram) == 0 && memcmp(hid_a, hid, sizeof hid) == 0;
        if (!same && bad < 3) printf("    threads differ: scene %u (width %u size %u)\n", t, width, size);
        bad += !same;
    }
#ifdef RDP_TEST_THREADS
    rdp_set_threads(RDP_TEST_THREADS, 0);
#else
    rdp_set_threads(1, 4096);
#endif
    uint64_t par = rdp_parallel_primitives() - par0;
    CHECK_EQ(bad, 0);
    CHECK_EQ(par > 150, 1); /* the threaded path ran */
    if (par <= 150) printf("    only %llu primitives on several threads\n", (unsigned long long)par);
}

/* The uncovered pixel under a rectangle's exclusive right edge at x =
   image width addresses the next line's first pixel; on the last line its
   memory read is the state the next primitive starts from (added with
   multi-threaded scanlines, which skip that read on other lines). A:
   1-cycle rectangle, lines 0..4, x 0..7 of an 8-wide image, image read on;
   B: a 2-cycle pixel whose first blender cycle outputs the previous
   pixel's memory (wiki: "memory color is read from the previous pixel"):
   the memory at line 5, x 0. On one and on four threads. */
static void test_rdp_edge_pixel_memory_carry(void) {
    static const unsigned b0[4] = { 0, 3, 1, 2 };
    unsigned f[8] = { 15, 15, 31, 3, 7, 7, 7, 6 };
    for (int threads = 1; threads <= 4; threads += 3) {
        rdp_set_threads((unsigned)threads, 0);
        reset();
        for (uint32_t k = 0; k < 8 * 20; k++) put32(ram, TIMG + 4 * k, (0x30u + k) << 24 | (0x90u - k) << 16 | (k * 3u) << 8);
        uint64_t c[11] = { c_image(0, 3, 8, TIMG), c_scissor(0, 0, 8 << 2, 20 << 2), c_om1(0, 0, 0, 0, 3, 3, 2, OM_IMAGE_READ),
                           c_combine(15, 15, 31, 3, 7, 7, 7, 3), c_prim(0x11223344u, 0), c_fillrect(0, 0, 8 << 2, 5 << 2),
                           SYNC_PIPE, c_om2(b0, BL1_PASS, 3, 3, 2, OM_IMAGE_READ), c_combine2(f, f),
                           c_fillrect(2 << 2, 10 << 2, 3 << 2, 11 << 2), SYNC_FULL };
        for (unsigned i = 0; i < 11; i++) put64(ram, 0x100 + 8 * i, c[i]);
        run_list(0x100, 0x100 + 8 * 11);
        uint32_t k = 5 * 8, want = ((0x30u + k) << 24 | (0x90u - k) << 16 | (k * 3u) << 8) | 0xE0u;
        uint32_t got = ram32(TIMG + 4 * (10 * 8 + 2)); /* 8-wide image */
        CHECK_EQ(got == want, 1);
        if (got != want) printf("    threads %d: %08x want %08x\n", threads, got, want);
        CHECK_EQ(ram32(TIMG + 4 * 0) >> 8, 0x112233u); /* A drew */
    }
#ifdef RDP_TEST_THREADS
    rdp_set_threads(RDP_TEST_THREADS, 0);
#else
    rdp_set_threads(1, 4096);
#endif
}

void run_rdp_tests(void) {
    RUN(test_rdp_start_end_masking);
    RUN(test_rdp_start_pending);
    RUN(test_rdp_status_flags_during_run);
    RUN(test_rdp_incremental_partial_commands);
    RUN(test_rdp_command_lengths);
    RUN(test_rdp_xbus);
    RUN(test_rdp_freeze_and_double_buffer);
    RUN(test_rdp_flush_not_from_wiki);
    RUN(test_rdp_fill_rectangle);
    RUN(test_rdp_set_color_image);
    RUN(test_rdp_triangle_left_major_staircase);
    RUN(test_rdp_triangle_right_major_staircase);
    RUN(test_rdp_triangle_ym_switch);
    RUN(test_rdp_triangle_crossed_edges);
    RUN(test_rdp_triangle_far_edges);
    RUN(test_rdp_triangle_equals_fill_rect_wiki);
    RUN(test_rdp_rect_vs_triangle_last_column_not_from_wiki);
    RUN(test_rdp_triangle_vs_model);
    RUN(test_rdp_triangle_scissor_field);
    RUN(test_rdp_triangle_extra_words);
    RUN(test_rdp_triangle_not_fill_mode);
    RUN(test_rdp_triangle_span_samples);
    RUN(test_rdp_1cycle_rect_edges);
    RUN(test_rdp_1cycle_combiner_vs_model);
    RUN(test_rdp_1cycle_combiner_wiki_values);
    RUN(test_rdp_1cycle_combined_previous_pixel);
    RUN(test_rdp_1cycle_combiner_shade_inputs);
    RUN(test_rdp_state_after_primitive);
    RUN(test_rdp_lines_wider_than_image);
    RUN(test_rdp_threads_same);
    RUN(test_rdp_edge_pixel_memory_carry);
    RUN(test_rdp_1cycle_blender_force);
    RUN(test_rdp_1cycle_blend_divider);
    RUN(test_rdp_1cycle_shade);
    RUN(test_rdp_1cycle_dither_matrices);
    RUN(test_rdp_1cycle_alpha_dither);
    RUN(test_rdp_1cycle_coverage_values);
    RUN(test_rdp_1cycle_coverage_dest);
    RUN(test_rdp_1cycle_16bit_and_hidden_bits);
    RUN(test_rdp_1cycle_alpha_compare);
    RUN(test_rdp_1cycle_color_on_cvg);
    RUN(test_rdp_1cycle_coverage_alpha);
    RUN(test_rdp_1cycle_noise);
    RUN(test_rdp_1cycle_chroma_key);
    RUN(test_rdp_1cycle_not_yet);
    RUN(test_rdp_1cycle_mutation_gaps);
    RUN(test_rdp_2cycle_combiner_vs_model);
    RUN(test_rdp_2cycle_blender);
    RUN(test_rdp_2cycle_memory_previous_pixel);
    RUN(test_rdp_2cycle_shade_alpha_next_pixel);
    RUN(test_rdp_2cycle_alpha_compare_next_pixel);
    RUN(test_rdp_2cycle_not_yet);
    RUN(test_rdp_2cycle_mutation_gaps);
    RUN(test_rdp_tile_fields);
    RUN(test_rdp_load_tile);
    RUN(test_rdp_load_tile_split);
    RUN(test_rdp_load_block);
    RUN(test_rdp_load_block_limit);
    RUN(test_rdp_load_tlut);
    RUN(test_rdp_load_crash_and_range);
    RUN(test_rdp_load_tile_32bit_not_rgba);
    RUN(test_rdp_tex_rect_formats);
    RUN(test_rdp_tex_clamp_mask_mirror);
    RUN(test_rdp_tex_tex1_next_pixel);
    RUN(test_rdp_tex_yuv_convert);
    RUN(test_rdp_tex_rect_flip);
    RUN(test_rdp_tex_rect_position);
    RUN(test_rdp_tex_rect_modes_not_yet);
    RUN(test_rdp_tex_mutation_gaps);
    RUN(test_rdp_tlut_point);
    RUN(test_rdp_tlut_copies_filter);
    RUN(test_rdp_bilerp_random);
    RUN(test_rdp_bilerp_hand);
    RUN(test_rdp_tex_yuv_sizes_point);
    RUN(test_rdp_bilerp_edges);
    RUN(test_rdp_persp_triangles);
    RUN(test_rdp_persp_hand);
    RUN(test_rdp_persp_rect);
    RUN(test_rdp_persp_mutation_gaps);
    RUN(test_rdp_lod_random);
    RUN(test_rdp_lod_hand);
    RUN(test_rdp_lod_rect);
    RUN(test_rdp_lod_mutation_gaps);
    RUN(test_rdp_lod_persp_spans);
    RUN(test_rdp_tex2_random);
    RUN(test_rdp_tex2_span_end);
    RUN(test_rdp_tex2_filters);
    RUN(test_rdp_tex2_convert_bilerp);
    RUN(test_rdp_lod2_random);
    RUN(test_rdp_lod2_hand);
    RUN(test_rdp_lod2_clamps);
    RUN(test_rdp_ci8_write);
    RUN(test_rdp_ci8_read);
    RUN(test_rdp_ci4_write);
    RUN(test_rdp_copy_16);
    RUN(test_rdp_copy_8);
    RUN(test_rdp_copy_tlut);
    RUN(test_rdp_copy_wrap);
    RUN(test_rdp_copy_alpha8);
    RUN(test_rdp_copy_direction);
    RUN(test_rdp_copy_direction_textured);
    RUN(test_rdp_copy_lod_tile);
    RUN(test_rdp_copy_fraction);
    RUN(test_rdp_copy_ci4_image);
    RUN(test_rdp_copy_coord_clamp);
    RUN(test_rdp_z_prim_store);
    RUN(test_rdp_z_per_pixel);
    RUN(test_rdp_z_compare);
    RUN(test_rdp_z_blend_shifts);
    RUN(test_rdp_z_copy_ignored);
    RUN(test_rdp_z_masks);
    RUN(test_rdp_z_at_max);
}
