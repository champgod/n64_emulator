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
}
