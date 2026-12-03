/* RDP step 3a: command interface, parsing, SYNC_FULL, FILL-mode rectangles.
   Expected values from the n64brew wiki (Interface, Commands); hardware
   (nemu64-test rdp/mod.rs) where the wiki is silent, marked. */
#include <string.h>

#include "../src/rdp.h"
#include "test.h"

static uint8_t ram[0x10000], dm[0x1000];
static int irqs;
static void irq(void *ctx) { (void)ctx; irqs++; }
static const RdpBus bus = { NULL, ram, sizeof ram, dm, irq };
static Rdp rdp;

enum { START, END, CURRENT, STATUS };
enum { CLR_XBUS = 1, SET_XBUS = 2, CLR_FREEZE = 4, SET_FREEZE = 8, CLR_FLUSH = 16, SET_FLUSH = 32 };

static void reset(void) {
    memset(ram, 0, sizeof ram); memset(dm, 0, sizeof dm);
    irqs = 0;
    rdp_init(&rdp, &bus);
}
static void put64(uint8_t *m, uint32_t a, uint64_t v) {
    for (unsigned i = 0; i < 8; i++) m[a + i] = (uint8_t)(v >> (56 - 8 * i));
}
static uint16_t ram16(uint32_t a) { return (uint16_t)(ram[a] << 8 | ram[a + 1]); }
static uint32_t ram32(uint32_t a) { return (uint32_t)ram16(a) << 16 | ram16(a + 2); }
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
   words are fetched, even across DPC_END writes. */
static void test_rdp_incremental_partial_commands(void) {
    reset();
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
       cycle types: not drawn yet (counted) */
    { uint32_t r[4] = { 0, 0, 15 << 2, 15 << 2 };
      fill(0, 0xFFFFFFFFu, full, r, 3);
      for (unsigned i = 0; i < 0x200; i++) CHECK_EQ(ram[0x4000 + i], 0);
      for (unsigned cyc = 0; cyc < 3; cyc++) {
          fill(2, 0xFFFFFFFFu, full, r, cyc);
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
   run: the staircase's line 5 covers 0..5. A 4-bit image draws nothing. */
static void test_rdp_triangle_not_fill_mode(void) {
    uint64_t w[4];
    tri_words(w, 0x08, 1, 32, 32, 0, PX(8), 0, 0, 0, 0, PX(1));
    for (unsigned cyc = 0; cyc < 3; cyc++) {
        tri_run(w, 4, full_sc, 0, 0, cyc);
        CHECK_EQ(rdp.not_drawn, 1);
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
}
