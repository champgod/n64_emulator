#include <stdlib.h>
/*
 * System layer tests (src/n64sys.c). Expected behaviour is from the n64brew
 * wiki register descriptions and libdragon's IPL3 sources (see n64sys.h),
 * not from the NEC VR4300 manual, which does not describe the RCP.
 */
#include <string.h>

#include "test.h"

#include "../src/n64sys.h"

static N64Sys sys;
static uint8_t rom[0x2000];

static void boot_sys(void) {
    n64sys_free(&sys);
    for (unsigned i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u + 3u);
    CHECK_EQ(n64sys_init(&sys, rom, sizeof rom), 0);
}

static uint64_t rd(uint32_t a, unsigned size) {
    uint64_t v = 0;
    CHECK_EQ(sys.bus.read(&sys, a, size, &v), 0);
    return v;
}

static void wr(uint32_t a, unsigned size, uint64_t v) {
    CHECK_EQ(sys.bus.write(&sys, a, size, v), 0);
}

/* After the HLE boot the CPU runs from DMEM 0x40: park it in a loop there
   (BEQ zero, zero, -1; NOP) so n64sys_step can drive the RSP. */
static void park_cpu(void) {
    n64sys_hle_boot(&sys);
    wr(0x04000040, 4, 0x1000FFFFu);
    wr(0x04000044, 4, 0);
}

static void steps(unsigned n) {
    unsigned bad = 0;
    for (unsigned i = 0; i < n; i++)
        bad += n64sys_step(&sys) != VR4300_OK;
    CHECK_EQ(bad, 0);
}

static void test_memory_map(void) {
    boot_sys();
    wr(0x00001000, 4, 0x11223344);
    CHECK_EQ(rd(0x00001000, 4), 0x11223344);
    CHECK_EQ(rd(0x00001001, 1), 0x22);
    wr(0x007FFFF8, 8, 0x0102030405060708ull); /* last doubleword of 8 MiB */
    CHECK_EQ(rd(0x007FFFF8, 8), 0x0102030405060708ull);
    /* Beyond 8 MiB: reads 0, writes ignored */
    wr(0x00800000, 4, 0xFFFFFFFF);
    CHECK_EQ(rd(0x00800000, 4), 0);
    /* RDRAM registers. Was CHECK_EQ(rd(0x03F00000, 4), 0) ("not modelled");
       changed after nemu64-test rdram_regs.rs showed hardware returns fixed
       values, see test_rdram_regs. */
    CHECK_EQ(rd(0x03F00000, 4), 0xB4190010u);
    /* SP memory: DMEM, IMEM, mirrored every 8 KiB up to 0x0403FFFF */
    wr(0x04000010, 4, 0xCAFEBABE);
    wr(0x04001010, 4, 0x0BADF00D);
    CHECK_EQ(rd(0x04002010, 4), 0xCAFEBABE);
    CHECK_EQ(rd(0x0403F010, 4), 0x0BADF00D);
    /* Cartridge ROM, big-endian */
    CHECK_EQ(rd(0x10000000, 1), rom[0]);
    CHECK_EQ(rd(0x10000004, 4), ((uint64_t)rom[4] << 24) | ((uint64_t)rom[5] << 16) |
                                    ((uint64_t)rom[6] << 8) | rom[7]);
    /* ROM is read-only. History: the next read was expected to return
       rom[4]; nemu64-test cart_memory/write.rs shows the first read after a
       cart write returns the written value (latch, see test_cart_latch), and
       only later reads see the unchanged ROM. */
    wr(0x10000004, 4, 0);
    CHECK_EQ(rd(0x10000004, 1), 0);      /* latched write, upper byte */
    CHECK_EQ(rd(0x10000004, 1), rom[4]); /* ROM unchanged */
    /* Past the end of the ROM: open bus, low 16 bits of each halfword address */
    CHECK_EQ(rd(0x10002000, 4), 0x20002002u);
    CHECK_EQ(rd(0x1000ABCC, 2), 0xABCC);
    /* PIF RAM */
    wr(0x1FC007C0, 4, 0xA1B2C3D4);
    CHECK_EQ(rd(0x1FC007C0, 4), 0xA1B2C3D4);
    CHECK_EQ(rd(0x1FC00000, 4), 0); /* PIF ROM locked */
    CHECK_EQ(sys.unmapped_accesses, 0);
}

static void test_mi(void) {
    boot_sys();
    CHECK_EQ(rd(0x04300004, 4), 0x02020102); /* MI_VERSION */
    /* MI_MASK: bit pairs clear/set per source */
    wr(0x0430000C, 4, 0x0AAA); /* set all six */
    CHECK_EQ(rd(0x0430000C, 4), 0x3F);
    wr(0x0430000C, 4, 0x0001); /* clear SP */
    CHECK_EQ(rd(0x0430000C, 4), 0x3E);
    wr(0x0430000C, 4, 0x000C); /* clear and set SI (set) together: no change */
    CHECK_EQ(rd(0x0430000C, 4), 0x3E);
    wr(0x0430000C, 4, 0x0003); /* clear and set SP (clear) together: no change */
    CHECK_EQ(rd(0x0430000C, 4), 0x3E);
    /* Pending & mask drives CPU Int0 -> Cause.IP2 */
    wr(0x0430000C, 4, 0x0555); /* clear all */
    wr(0x04600010, 4, 0);      /* nothing */
    wr(0x04600000, 4, 0x100);
    wr(0x04600004, 4, 0x10000000);
    wr(0x0460000C, 4, 7); /* PI DMA -> PI interrupt pending */
    CHECK_EQ(rd(0x04300008, 4), N64_MI_PI);
    CHECK_EQ(sys.cpu.cp0_cause & (1u << 10), 0); /* masked */
    wr(0x0430000C, 4, 0x0200); /* set PI mask */
    CHECK_EQ(sys.cpu.cp0_cause & (1u << 10), 1u << 10);
    wr(0x04600010, 4, 2); /* PI_STATUS clear interrupt */
    CHECK_EQ(rd(0x04300008, 4), 0);
    CHECK_EQ(sys.cpu.cp0_cause & (1u << 10), 0);
    /* MI_MODE: init length and the mode bits; bit 11 clears the DP interrupt */
    wr(0x04300000, 4, 0x017F); /* length 0x7F, set init */
    CHECK_EQ(rd(0x04300000, 4), 0xFF);
    wr(0x04300000, 4, 0x2400); /* set ebus, set upper */
    CHECK_EQ(rd(0x04300000, 4) & 0x380, 0x380);
    /* History: until step 3a any DPC_END write raised the DP interrupt
       (placeholder). Now it comes from a real SYNC_FULL command (wiki), so
       one is placed at RDRAM 0x1000 and run; the END write alone must not
       raise it. */
    wr(0x00001000, 4, 0x29000000u); wr(0x00001004, 4, 0);
    wr(0x04100000, 4, 0x1000);       /* DPC_START */
    wr(0x04100004, 4, 0x1000);       /* DPC_END = START: 0-byte transfer */
    CHECK_EQ(rd(0x04300008, 4), 0);
    wr(0x04100004, 4, 0x1008);       /* incremental: the SYNC_FULL */
    CHECK_EQ(rd(0x04300008, 4), N64_MI_DP);
    /* DP registers mirror every 0x20 across 0x04100000-0x041FFFFF (wiki) */
    CHECK_EQ(rd(0x04100024, 4), 0x1008);
    CHECK_EQ(rd(0x041FFFE8, 4), 0x1008);       /* CURRENT */
    CHECK_EQ(rd(0x041FFFEC, 4) & 0x80u, 0x80u); /* STATUS: CBUF_READY */
    wr(0x04300000, 4, 0x0800);
    CHECK_EQ(rd(0x04300008, 4), 0);
}

static void test_sp_dma(void) {
    boot_sys();
    CHECK_EQ(rd(0x04040010, 4), N64_SP_HALTED); /* RSP halted at power-on */
    for (uint32_t i = 0; i < 64; i++)
        wr(0x00100000 + i, 1, i + 1);
    /* RDRAM -> DMEM, length 13 rounds up to 16 */
    wr(0x04040000, 4, 0x0000);
    wr(0x04040004, 4, 0x100000);
    wr(0x04040008, 4, 12); /* length - 1 */
    CHECK_EQ(rd(0x04000000, 8), 0x0102030405060708ull);
    CHECK_EQ(rd(0x04000008, 8), 0x090A0B0C0D0E0F10ull);
    CHECK_EQ(rd(0x04000010, 1), 0);
    CHECK_EQ(rd(0x04040000, 4), 0x0010); /* addresses advance */
    CHECK_EQ(rd(0x04040004, 4), 0x100010);
    CHECK_EQ(rd(0x04040008, 4), 0xFF8);  /* length reads back 0xFF8 */
    /* Count and skip: 2 rows of 8 bytes, skip 8 in RDRAM */
    wr(0x04040000, 4, 0x1000); /* IMEM */
    wr(0x04040004, 4, 0x100000);
    wr(0x04040008, 4, (8u << 20) | (1u << 12) | 7u);
    CHECK_EQ(rd(0x04001000, 8), 0x0102030405060708ull);
    CHECK_EQ(rd(0x04001008, 8), 0x1112131415161718ull);
    /* Wrap inside the bank: IMEM 0xFF8, 16 bytes -> 0xFF8 and 0x000 of IMEM */
    wr(0x04040000, 4, 0x1FF8);
    wr(0x04040004, 4, 0x100000);
    wr(0x04040008, 4, 15);
    CHECK_EQ(rd(0x04001FF8, 8), 0x0102030405060708ull);
    CHECK_EQ(rd(0x04001000, 8), 0x090A0B0C0D0E0F10ull);
    CHECK_EQ(rd(0x04000FF8, 8), 0); /* DMEM untouched */
    /* RDRAM beyond 8 MiB reads 0, with no mirroring of 0x2000 (IPL3 clears
       IMEM this way) */
    wr(0x00002000, 8, 0x5555555555555555ull);
    wr(0x00002FF8, 8, 0x5555555555555555ull);
    wr(0x04040000, 4, 0x1000);
    wr(0x04040004, 4, 0x802000);
    wr(0x04040008, 4, 0xFFF);
    CHECK_EQ(rd(0x04001000, 8), 0);
    CHECK_EQ(rd(0x04001FF8, 8), 0);
    /* SPMEM -> RDRAM, longer than 4 KiB wraps within IMEM */
    wr(0x04001000, 4, 0xDEADBEEF);
    wr(0x04040000, 4, 0x1000);
    wr(0x04040004, 4, 0x200000);
    wr(0x0404000C, 4, 0x1FFF); /* 8 KiB */
    CHECK_EQ(rd(0x00200000, 4), 0xDEADBEEF);
    CHECK_EQ(rd(0x00201000, 4), 0xDEADBEEF);
    /* SPMEM -> RDRAM beyond 8 MiB: lost, not mirrored to 0 */
    wr(0x04040000, 4, 0x1000);
    wr(0x04040004, 4, 0x800000);
    wr(0x0404000C, 4, 7);
    CHECK_EQ(rd(0x00000000, 4), 0);
    CHECK_EQ(rd(0x00800000, 4), 0);
}

static void test_sp_status(void) {
    boot_sys();
    /* Signals: set 0 and 7, clear 0 */
    wr(0x04040010, 4, (1u << 10) | (1u << 24));
    CHECK_EQ(rd(0x04040010, 4), N64_SP_HALTED | (1u << 7) | (1u << 14));
    wr(0x04040010, 4, 1u << 9);
    CHECK_EQ(rd(0x04040010, 4), N64_SP_HALTED | (1u << 14));
    /* Starting the RSP runs IMEM from SP_PC; a BREAK there halts it with
       BROKE and, with interrupt-on-break, the SP interrupt. History: before
       the RSP core this block expected the same status right after the
       write (starting acted as an immediate BREAK); it now runs a real
       BREAK at IMEM 0. */
    park_cpu();
    wr(0x04001000, 4, 0x0000000Du); /* BREAK */
    wr(0x04080000, 4, 0);           /* SP_PC */
    wr(0x0430000C, 4, 0x0002); /* unmask SP */
    wr(0x04040010, 4, 0x100);  /* set interrupt on break */
    wr(0x04040010, 4, 0x005);  /* clear halt, clear broke */
    CHECK_EQ(rd(0x04040010, 4) & 0x43, N64_SP_INTBREAK); /* running */
    steps(3);
    CHECK_EQ(rd(0x04040010, 4) & 0x43, N64_SP_HALTED | N64_SP_BROKE | N64_SP_INTBREAK);
    CHECK_EQ(rd(0x04300008, 4), N64_MI_SP);
    CHECK_EQ(rd(0x04080000, 4), 4); /* SP_PC: after the BREAK */
    wr(0x04040010, 4, 0x008); /* clear SP interrupt */
    CHECK_EQ(rd(0x04300008, 4), 0);
    /* Without interrupt-on-break: no interrupt */
    wr(0x04080000, 4, 0);
    wr(0x04040010, 4, 0x080 | 0x004 | 0x001);
    steps(3);
    CHECK_EQ(rd(0x04040010, 4) & 0x43, N64_SP_HALTED | N64_SP_BROKE);
    CHECK_EQ(rd(0x04300008, 4), 0);
    /* Set interrupt directly */
    wr(0x04040010, 4, 0x010);
    CHECK_EQ(rd(0x04300008, 4), N64_MI_SP);
    /* Semaphore: read returns it and sets it; write clears */
    CHECK_EQ(rd(0x0404001C, 4), 0);
    CHECK_EQ(rd(0x0404001C, 4), 1);
    wr(0x0404001C, 4, 0);
    CHECK_EQ(rd(0x0404001C, 4), 0);
    /* Registers mirror every 0x20 bytes; narrow reads take their bytes */
    wr(0x04040000, 4, 0x1238);
    CHECK_EQ(rd(0x04040020, 4), 0x1238);
    CHECK_EQ(rd(0x04040002, 2), 0x1238);
    CHECK_EQ(rd(0x04040003, 1), 0x38);
    CHECK_EQ(rd(0x04040000, 8), (0x1238ull << 32) | rd(0x04040004, 4));
    /* SP_PC */
    wr(0x04080000, 4, 0xFFFFFFFF);
    CHECK_EQ(rd(0x04080000, 4), 0xFFC);
}

static void test_pi_dma(void) {
    boot_sys();
    wr(0x04600000, 4, 0x00000401);  /* DRAM address: bit 0 dropped */
    CHECK_EQ(rd(0x04600000, 4), 0x400);
    wr(0x04600004, 4, 0x10000010);
    /* 5 bytes. History: expected "rounded up to 6" bytes written and DRAM
       address 0x406 (n64brew simplification). nemu64-test cart_memory/dma.rs
       (small sizes) shows a request below 126 bytes writes exactly that many
       bytes, the cart address advances by the size rounded up to 2 and the
       DRAM address by the size rounded up to 8. */
    wr(0x0460000C, 4, 4);
    for (unsigned i = 0; i < 5; i++)
        CHECK_EQ(rd(0x400 + i, 1), rom[0x10 + i]);
    CHECK_EQ(rd(0x405, 1), 0);
    CHECK_EQ(rd(0x406, 1), 0);
    CHECK_EQ(rd(0x04600000, 4), 0x408);
    CHECK_EQ(rd(0x04600004, 4), 0x10000016);
    CHECK_EQ(rd(0x04600010, 4), 8u); /* interrupt pending, not busy */
    wr(0x04600010, 4, 2);
    CHECK_EQ(rd(0x04600010, 4), 0);
    /* DMA past the ROM image reads open bus */
    wr(0x04600000, 4, 0x500);
    wr(0x04600004, 4, 0x10002000);
    wr(0x0460000C, 4, 3);
    CHECK_EQ(rd(0x500, 4), 0x20002002u);
}


/* ---- nemu64-test cart_memory/write.rs: the PI bus write latch ---------- */
static uint32_t rom32(uint32_t off) {
    return ((uint32_t)rom[off] << 24) | ((uint32_t)rom[off + 1] << 16) |
           ((uint32_t)rom[off + 2] << 8) | rom[off + 3];
}

static void test_cart_latch(void) {
    boot_sys();
    /* First write is latched, the second ignored; one read returns it. */
    wr(0x10000100, 4, 0xBADC0FFE);
    CHECK_EQ(rd(0x04600010, 4) & 2u, 2u); /* PI_STATUS IO busy */
    wr(0x10000000, 4, 0xDECAF);
    CHECK_EQ(rd(0x10000000, 4), 0xBADC0FFE);
    CHECK_EQ(rd(0x04600010, 4) & 2u, 0);
    CHECK_EQ(rd(0x10000000, 4), rom32(0));
    /* Narrow reads return the upper bits of the latch */
    wr(0x10000000, 4, 0xBADC0FFE);
    CHECK_EQ(rd(0x10000000, 1), 0xBA);
    CHECK_EQ(rd(0x10000000, 1), rom[0]);
    wr(0x10000000, 4, 0xBADC0FFE);
    CHECK_EQ(rd(0x10000000, 2), 0xBADC);
    CHECK_EQ(rd(0x10000000, 2), ((uint32_t)rom[0] << 8) | rom[1]);
    /* Narrow writes: the register in its byte lane of a 32-bit word
       (the bus gets the whole source register, see Vr4300Bus). */
    wr(0x10000000, 1, 0x123456BA); /* SB at offset 0 */
    CHECK_EQ(rd(0x10000000, 4), 0xBA000000u);
    wr(0x10000001, 1, 0x123456BA); /* SB at offset 1 */
    CHECK_EQ(rd(0x10000000, 4), 0x56BA0000u);
    wr(0x10000000, 2, 0xBADC);
    CHECK_EQ(rd(0x10000000, 4), 0xBADC0000u);
    wr(0x10000000, 8, 0x987654321AF1231Aull); /* SD: upper word */
    CHECK_EQ(rd(0x10000000, 4), 0x98765432u);
    /* The ISViewer buffer is real memory: no latch */
    wr(0x13FF0020, 4, 0x11223344);
    CHECK_EQ(rd(0x10000000, 4), rom32(0));
    /* Decay: still there one PClock before N64_CART_LATCH_PCLOCKS, gone at it */
    wr(0x10000000, 4, 0xBADC0FFE);
    n64sys_tick(&sys, N64_CART_LATCH_PCLOCKS - 1);
    CHECK_EQ(rd(0x04600010, 4) & 2u, 2u);
    CHECK_EQ(rd(0x10000000, 4), 0xBADC0FFE);
    wr(0x10000000, 4, 0xBADC0FFE);
    n64sys_tick(&sys, N64_CART_LATCH_PCLOCKS - 1);
    n64sys_tick(&sys, 1);
    CHECK_EQ(rd(0x04600010, 4) & 2u, 0);
    CHECK_EQ(rd(0x10000000, 4), rom32(0));
}

/* nemu64-test cart_memory/mod.rs: 8/16-bit cart reads see the halfword at
   ((a & ~1) + 2) & ~3, so every other word cannot be reached. */
static void test_cart_narrow_reads(void) {
    static const uint32_t h16[8] = { 0, 4, 4, 8, 8, 12, 12, 16 };
    static const uint32_t b8[16] = { 0, 1, 4, 5, 4, 5, 8, 9, 8, 9, 12, 13, 12, 13, 16, 17 };
    boot_sys();
    for (uint32_t i = 0; i < 8; i++)
        CHECK_EQ(rd(0x10000200 + 2 * i, 2),
                 ((uint32_t)rom[0x200 + h16[i]] << 8) | rom[0x200 + h16[i] + 1]);
    for (uint32_t i = 0; i < 16; i++)
        CHECK_EQ(rd(0x10000200 + i, 1), rom[0x200 + b8[i]]);
}

/* nemu64-test sp_memory/mod.rs, pif_memory/mod.rs: sub-word writes to RCP
   memories write the whole 32-bit word (register in its byte lane). */
static void test_rcp_subword_writes(void) {
    boot_sys();
    const uint32_t bases[2] = { 0x04000000, 0x1FC007C0 };
    for (unsigned b = 0; b < 2; b++) {
        uint32_t m = bases[b];
        for (unsigned i = 0; i < 6; i++)
            wr(m + 4 * i, 4, 0xDEADBEEFu);
        wr(m + 0, 1, 0x12345678);
        wr(m + 5, 1, 0x12345678);
        wr(m + 10, 1, 0x12345678);
        wr(m + 15, 1, 0x12345678);
        CHECK_EQ(rd(m + 0, 4), 0x78000000u);
        CHECK_EQ(rd(m + 4, 4), 0x56780000u);
        CHECK_EQ(rd(m + 8, 4), 0x34567800u);
        CHECK_EQ(rd(m + 12, 4), 0x12345678u);
        wr(m + 0, 2, 0x12345678);
        wr(m + 6, 2, 0x12345678);
        CHECK_EQ(rd(m + 0, 4), 0x56780000u);
        CHECK_EQ(rd(m + 4, 4), 0x12345678u);
        wr(m + 16, 4, 0xDEDEDEDEu);
        wr(m + 20, 4, 0xEFEFEFEFu);
        wr(m + 16, 8, 0xABCDEF9876543210ull); /* SD: upper word only */
        CHECK_EQ(rd(m + 16, 4), 0xABCDEF98u);
        CHECK_EQ(rd(m + 20, 4), 0xEFEFEFEFu);
    }
}

/* nemu64-test rdram/rdram_regs.rs */
static void test_rdram_regs(void) {
    static const uint32_t exp[16] = { 0xb4190010, 0, 0x2b3b1a0b, 0, 0, 0, 0x101c0a04, 0,
                                      0, 0, 0, 0, 0, 0, 0, 0 };
    boot_sys();
    CHECK_EQ(rd(0x03F00000, 8), 0xB419001000000000ull);
    CHECK_EQ(rd(0x03F00000, 4), 0xB4190010u);
    CHECK_EQ(rd(0x03F00000, 2), 0xB419u);
    CHECK_EQ(rd(0x03F00000, 1), 0xB4u);
    CHECK_EQ(rd(0x03F00001, 1), 0x19u);
    for (uint32_t i = 0; i < 8 * 16; i++)
        CHECK_EQ(rd(0x03F00000 + 4 * i, 4), exp[i % 16]);
    wr(0x03F00000, 4, 0); /* writes have no effect here */
    CHECK_EQ(rd(0x03F00000, 4), 0xB4190010u);
    CHECK_EQ(rd(0x03EFFFFC, 4), 0); /* below: unmapped RDRAM space */
}

/* ---- nemu64-test mi/repeat.rs ----------------------------------------- */
/* Expected word i of the buffer after an SB/SH/SW of 0x9ABCDEF1 at byte
   `start` with repeat length `len` (the test's own formula, for SB/SH/SW). */
static uint32_t repeat_expect(unsigned size, uint32_t start, uint32_t len, uint32_t i) {
    uint32_t value = 0x9ABCDEF1u;
    uint32_t ua = start & 3u;
    if (size == 1)
        value = value << (24u - ua * 8u);
    else if (size == 2)
        value = value << (16u - ua * 8u);
    uint32_t sub = start & 7u;
    uint32_t end = start + (len > sub ? len - sub : 0);
    uint32_t unalignend = len & 3u;
    if (start == end || i < start / 4 || i >= (end + 3) / 4)
        return 0xFFFFFFFFu;
    uint32_t check = value;
    if (size != 4 && ua != 0 && i == start / 4) {
        uint32_t sh = ua * 8u;
        check = (check & (0xFFFFFFFFu >> sh)) | (0xFFFFFFFFu << (32u - sh));
    }
    if (unalignend != 0 && i == end / 4) {
        uint32_t sh = unalignend * 8u;
        check = (check & (0xFFFFFFFFu << (32u - sh))) | (0xFFFFFFFFu >> sh);
    }
    return check;
}

static void test_mi_repeat(void) {
    static const unsigned sizes[3] = { 1, 2, 4 };
    boot_sys();
    unsigned bad = 0, runs = 0;
    for (unsigned z = 0; z < 3; z++) {
        unsigned size = sizes[z];
        for (uint32_t len = 1; len <= 0x80; len++) {
            for (uint32_t start = 0; start <= 16; start += size) {
                for (uint32_t i = 0; i < 260; i++)
                    sys.rdram[0x2000 + i] = 0xFF;
                wr(0x04300000, 4, 0x100u | (len - 1u));
                wr(0x2000 + start, size, 0x123456789ABCDEF1ull);
                runs++;
                for (uint32_t i = 0; i < 65; i++)
                    if (rd(0x2000 + 4 * i, 4) != repeat_expect(size, start, len, i)) {
                        if (bad++ < 4)
                            printf("    repeat size %u start %u len %u word %u: %08llx want %08x\n",
                                   size, start, len, i, (unsigned long long)rd(0x2000 + 4 * i, 4),
                                   repeat_expect(size, start, len, i));
                    }
                CHECK_EQ(rd(0x04300000, 4) & 0x80u, 0); /* one write only */
            }
        }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(runs, 128u * (17u + 9u + 5u)); /* starts 0..16 step 1, 2, 4 */
    /* SD (test's own formula: whole doublewords, the last one partial) */
    for (uint32_t len = 1; len <= 0x80; len++)
        for (uint32_t start = 0; start <= 16; start += 8) {
            for (uint32_t i = 0; i < 1040; i++)
                sys.rdram[0x2000 + i] = 0xFF;
            wr(0x04300000, 4, 0x100u | (len - 1u));
            wr(0x2000 + start, 8, 0x123456789ABCDEF1ull);
            uint32_t end = start + len, un = len & 7u;
            for (uint32_t i = 0; i < 130; i++) {
                uint64_t want = ~0ull;
                if (i >= start / 8 && i < (end + 7) / 8) {
                    want = 0x123456789ABCDEF1ull;
                    if (un != 0 && i == end / 8)
                        want = (want & (~0ull << (64 - un * 8))) | (~0ull >> (un * 8));
                }
                if (rd(0x2000 + 8 * i, 8) != want)
                    bad++;
            }
        }
    CHECK_EQ(bad, 0);
    /* Wrap2KiB: a repeat starting 8 bytes before the end of a 2 KiB page
       wraps to the start of the same page */
    for (uint32_t i = 0; i < 4096; i++)
        sys.rdram[0x4000 + i] = 0xFF;
    wr(0x04300000, 4, 0x100u | 127u);
    wr(0x4000 + 255 * 8, 8, 0);
    for (uint32_t i = 0; i < 512; i++)
        CHECK_EQ(rd(0x4000 + 8 * i, 8), ((i >= 255 && i < 256) || i < 15) ? 0 : ~0ull);
    /* The write after the repeated one is a plain write */
    wr(0x04300000, 4, 0x100u | 15u);
    wr(0x3000, 4, 0x11111111);
    wr(0x3010, 4, 0x22222222);
    CHECK_EQ(rd(0x3014, 4), 0);
    CHECK_EQ(rd(0x300C, 4), 0x11111111u);
    /* MI_MODE "clear repeat" (bit 7) cancels it */
    wr(0x04300000, 4, 0x100u | 15u);
    wr(0x04300000, 4, 0x080u | 15u);
    wr(0x3100, 4, 0x33333333);
    CHECK_EQ(rd(0x3104, 4), 0);
}

/* ---- nemu64-test cart_memory/dma.rs ------------------------------------ */
/* Run one PI DMA of `req` bytes from cart offset 0x100 to dram_page_base +
   page_off + misalign and check it with the test's own expected-value
   formulas (hole and size rules), given as expected[]/n. */
static void pi_dma_check(uint32_t dram, uint32_t req, const int *expect, int n, uint32_t cart_inc,
                         uint32_t dram_inc) {
    for (uint32_t i = 0; i < 4096; i++)
        sys.rdram[dram - 0x400u + i] = 0xAA; /* around the destination */
    wr(0x04600010, 4, 3);
    wr(0x04600004, 4, 0x10000100);
    wr(0x04600000, 4, dram);
    wr(0x0460000C, 4, req - 1);
    int bad = 0;
    for (int i = -16; i < n + 16; i++) {
        int want = (i < 0 || i >= n) ? 0xAA : expect[i];
        if ((int)sys.rdram[(uint32_t)((int)dram + i)] != want && bad++ < 3)
            printf("    pi dma dram %06x req %u byte %d: %02x want %02x\n", dram, req, i,
                   sys.rdram[(uint32_t)((int)dram + i)], want);
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(rd(0x04600004, 4) - 0x10000100u, cart_inc);
    CHECK_EQ(rd(0x04600000, 4) - dram, dram_inc);
    CHECK_EQ(rd(0x04600010, 4), 8u);
}

static int imax(int a, int b) { return a > b ? a : b; }

static void test_pi_dma_edges(void) {
    static int expect[512];
    boot_sys();
    const uint32_t page = 0x10000; /* a 2 KiB-aligned RDRAM page */
    /* small sizes, aligned, offset 16 into the page */
    static const int small[] = { 1, 2, 3, 4, 5, 7, 124, 125, 126, 127, 128, 129, 131, 133 };
    for (unsigned k = 0; k < sizeof small / sizeof small[0]; k++) {
        int req = small[k], act = req >= 126 ? (req + 1) & ~1 : req;
        for (int x = 0; x < act; x++)
            expect[x] = rom[0x100 + x];
        pi_dma_check(page + 16, (uint32_t)req, expect, act, (uint32_t)((act + 1) & ~1),
                     (uint32_t)((act + 7) & ~7));
    }
    /* misaligned by 6, within the page (offset 16) and crossing it (2048 - 64) */
    static const int mis[] = { 1, 2, 6, 7, 8, 16, 119, 120, 121, 122, 128, 284 };
    static const int cross[] = { 1, 2, 6, 7, 8, 16, 50, 51, 52, 53, 66, 284 };
    for (unsigned pass = 0; pass < 2; pass++) {
        int lim = pass == 0 ? 128 : 64, m = 6;
        uint32_t off = pass == 0 ? 16u : 2048u - 64u;
        const int *list = pass == 0 ? mis : cross;
        for (unsigned k = 0; k < 12; k++) {
            int req = list[k];
            /* sizes from lim - 2 - m up are rounded up to even */
            int rom_sz = req >= lim - 2 - m ? (req + 1) & ~1 : req;
            int act = imax(0, rom_sz < lim - m ? rom_sz - m : rom_sz);
            for (int x = 0; x < act; x++)
                expect[x] = (x >= lim - 2 * m && x < lim - m) ? 0xAA : rom[0x100 + x];
            pi_dma_check(page + off + (uint32_t)m, (uint32_t)req, expect, act,
                         (uint32_t)((rom_sz + 1) & ~1), (uint32_t)(((act + m + 7) & ~7) - m));
        }
    }
    /* misaligned, end of page (page distance 8 - m) */
    static const int eop[3][11] = { { 1, 2, 4, 6, 7, 8, 16, 131, 132, 133, 224 },
                                    { 1, 2, 3, 4, 6, 7, 8, 16, 127, 128, 129 },
                                    { 1, 2, 4, 6, 7, 8, 16, 123, 124, 125, 126 } };
    for (int mi = 0; mi < 3; mi++) {
        int m = 2 + 2 * mi, dist = 8 - m;
        for (unsigned k = 0; k < 11; k++) {
            int req = eop[mi][k];
            int rom_sz = req >= dist ? (req + 1) & ~1 : req;
            int act = imax(0, rom_sz < dist ? rom_sz - m : rom_sz);
            int h1 = imax(0, dist - m), h2 = dist + 128 - m;
            if (act > h2)
                act += m;
            for (int x = 0; x < act; x++) {
                if ((x >= h1 && x < dist) || (x >= h2 && x < h2 + m))
                    expect[x] = 0xAA;
                else if (x >= h2)
                    expect[x] = rom[0x100 + x - m];
                else
                    expect[x] = rom[0x100 + x];
            }
            pi_dma_check(page + 2048 - 8 + (uint32_t)m, (uint32_t)req, expect, act,
                         (uint32_t)((rom_sz + 1) & ~1), (uint32_t)(((act + m + 7) & ~7) - m));
        }
    }
}


/* The CPU passes the whole source register of SB/SH/SD to the bus, so the
   RCP lane behaviour above is what a program sees (sp_memory/mod.rs). */
static void test_cpu_store_to_rcp(void) {
    static const uint32_t prog[] = {
        0x3C031234, /* LUI  v1, 0x1234          */
        0x34635678, /* ORI  v1, v1, 0x5678      */
        0x3C04A400, /* LUI  a0, 0xA400 (DMEM)   */
        0xA0830105, /* SB   v1, 0x105(a0)       */
        0xA4830102, /* SH   v1, 0x102(a0)       */
        0x0003183C, /* DSLL32 v1, v1, 0         */
        0xFC830108, /* SD   v1, 0x108(a0)       */
    };
    boot_sys();
    n64sys_hle_boot(&sys);
    for (unsigned i = 0; i < 7; i++)
        wr(0x04000040 + 4 * i, 4, prog[i]);
    for (unsigned i = 0; i < 4; i++)
        wr(0x04000100 + 4 * i, 4, 0xDEADBEEFu);
    for (unsigned i = 0; i < 7; i++)
        CHECK_EQ(n64sys_step(&sys), VR4300_OK);
    CHECK_EQ(rd(0x04000104, 4), 0x56780000u); /* SB at offset 1 */
    CHECK_EQ(rd(0x04000100, 4), 0x12345678u); /* SH at offset 2 */
    CHECK_EQ(rd(0x04000108, 4), 0x12345678u); /* SD: upper word */
    CHECK_EQ(rd(0x0400010C, 4), 0xDEADBEEFu);
}

static char captured[600];
static size_t captured_len;
static void capture(void *ctx, const char *t, size_t n) {
    (void)ctx;
    if (captured_len + n < sizeof captured) {
        memcpy(captured + captured_len, t, n);
        captured_len += n;
    }
}

static void test_isviewer(void) { /* nemu64-test README "ISViewer" */
    boot_sys();
    sys.text_out = capture;
    captured_len = 0;
    wr(0x13FF0020, 4, 0x12345678); /* detection: buffer reads back */
    CHECK_EQ(rd(0x13FF0020, 4), 0x12345678);
    wr(0x13FF0020, 4, 0x48656C6C); /* "Hell" */
    wr(0x13FF0024, 4, 0x6F0A0000); /* "o\n" */
    wr(0x13FF0014, 4, 6);
    CHECK_EQ(captured_len, 6);
    CHECK_EQ(memcmp(captured, "Hello\n", 6), 0);
    wr(0x13FF0014, 4, 0x1000); /* length clamped to the buffer */
    CHECK_EQ(captured_len, 6 + 0x200);
}

static void test_si(void) {
    boot_sys();
    for (uint32_t i = 0; i < 64; i++)
        wr(0x00300000 + i, 1, 0x80 + i);
    wr(0x04800000, 4, 0x300000);
    wr(0x04800010, 4, 0); /* PIF_AD_WR64B: RDRAM -> PIF RAM */
    CHECK_EQ(rd(0x1FC007C0, 4), 0x80818283);
    /* History: expected 0xBCBDBEBF before the PIF processed its command
       byte. 0xBF has bit 0x01 (parse the joybus frame, then cleared: wiki
       "PIF-NUS") and 0x08 (terminate boot: the first one clears the byte,
       ares), so it reads 0. */
    CHECK_EQ(rd(0x1FC007FC, 4), 0xBCBDBE00);
    CHECK_EQ(rd(0x04300008, 4), N64_MI_SI);
    CHECK_EQ(rd(0x04800018, 4), 0x1000); /* SI_STATUS interrupt bit */
    wr(0x04800018, 4, 0); /* any write clears */
    CHECK_EQ(rd(0x04300008, 4), 0);
    wr(0x04800000, 4, 0x301000);
    wr(0x04800004, 4, 0); /* PIF_AD_RD64B: PIF RAM -> RDRAM */
    CHECK_EQ(rd(0x00301000, 4), 0x80818283);
    wr(0x04800018, 4, 0);
    wr(0x1FC007FC, 4, 8); /* CPU write to PIF RAM completes with SI interrupt */
    CHECK_EQ(rd(0x04300008, 4), N64_MI_SI);
    wr(0x04800018, 4, 0);
    /* after boot, a command byte without 0x01 is kept as written */
    wr(0x0030003F, 1, 0xBE);
    wr(0x04800000, 4, 0x300000);
    wr(0x04800010, 4, 0);
    CHECK_EQ(rd(0x1FC007FC, 4), 0xBCBDBEBE);
}

static void test_vi(void) {
    boot_sys();
    wr(0x04400018, 4, 0x20D); /* V_SYNC: 525 half-lines */
    wr(0x0440000C, 4, 0x10);  /* V_INTR at half-line 0x10 */
    n64sys_tick(&sys, N64_PCLOCKS_PER_VI_LINE - 1);
    CHECK_EQ(rd(0x04400010, 4), 0);
    n64sys_tick(&sys, 1);
    CHECK_EQ(rd(0x04400010, 4), 2);
    n64sys_tick(&sys, 6 * N64_PCLOCKS_PER_VI_LINE);
    CHECK_EQ(rd(0x04400010, 4), 0xE);
    CHECK_EQ(rd(0x04300008, 4), 0);
    n64sys_tick(&sys, N64_PCLOCKS_PER_VI_LINE);
    CHECK_EQ(rd(0x04400010, 4), 0x10);
    CHECK_EQ(rd(0x04300008, 4), N64_MI_VI);
    wr(0x04400010, 4, 0); /* writing V_CURRENT clears the interrupt */
    CHECK_EQ(rd(0x04300008, 4), 0);
    /* wraps at V_SYNC */
    n64sys_tick(&sys, 254 * N64_PCLOCKS_PER_VI_LINE);
    CHECK_EQ(rd(0x04400010, 4), 0x20C);
    n64sys_tick(&sys, N64_PCLOCKS_PER_VI_LINE);
    CHECK_EQ(rd(0x04400010, 4), 0);
    /* The NTSC line is 3094 VI clocks at 48.681812 MHz (wiki): 63.56 us,
       5958 PClocks at 93.75 MHz. (Added with the front end, when 1490 was
       found to be 4x short.) */
    CHECK_EQ(N64_PCLOCKS_PER_VI_LINE, 5958);
    /* H_TOTAL sets the line: 3093 as the default; 2047 (the wiki's
       power-on value) 2048 VI clocks = 3944 PClocks */
    static const uint32_t ht[2] = { 3093, 2047 }, len[2] = { 5958, 3944 };
    for (unsigned i = 0; i < 2; i++) {
        boot_sys();
        wr(0x04400018, 4, 0x20D);
        wr(0x0440001C, 4, ht[i]);
        n64sys_tick(&sys, len[i] - 1);
        CHECK_EQ(rd(0x04400010, 4), 0);
        n64sys_tick(&sys, 1);
        CHECK_EQ(rd(0x04400010, 4), 2);
        n64sys_tick(&sys, 9 * len[i]);
        CHECK_EQ(rd(0x04400010, 4), 20);
    }
}

static void test_hle_boot(void) {
    boot_sys();
    n64sys_hle_boot(&sys);
    CHECK_EQ(sys.cpu.pc, 0xFFFFFFFFA4000040ull);
    CHECK_EQ(sys.cpu.cp0_status, 0x34000000u);
    CHECK_EQ(sys.cpu.cp0_config, 0x7006E463u); /* nemu64-test StartupTest */
    CHECK_EQ(sys.cpu.gpr[29], 0xFFFFFFFFA4001FF0ull);
    CHECK_EQ(sys.cpu.gpr[31], 0xFFFFFFFFA4001550ull);
    CHECK_EQ(sys.cpu.gpr[11], 0xFFFFFFFFA4000040ull);
    CHECK_EQ(sys.cpu.gpr[20], 1); /* NTSC */
    CHECK_EQ(rd(0x04000040, 1), rom[0x40]);
    CHECK_EQ(rd(0x04000FFF, 1), rom[0xFFF]);
    CHECK_EQ(rd(0x04000000, 4), 0); /* only 0x40.. is copied */
    CHECK_EQ(rd(0x0470000C, 4), 0x14); /* RI_SELECT */
    /* The CPU fetches from DMEM through kseg1 */
    wr(0x04000040, 4, 0x24020007); /* ADDIU v0, zero, 7 */
    CHECK_EQ(n64sys_step(&sys), VR4300_OK);
    CHECK_EQ(sys.cpu.gpr[2], 7);
    CHECK_EQ(sys.cpu.pc, 0xFFFFFFFFA4000044ull);
}


/* ---- RSP in the system (rsp.c core; n64brew "Reality Signal Processor/
   Interface"; nemu64-test rsp/mod.rs, rsp/registers.rs) ---- */

#define R_MTC0(rt, rd) (0x40800000u | ((rt) << 16) | ((rd) << 11))
#define R_MFC0(rt, rd) (0x40000000u | ((rt) << 16) | ((rd) << 11))
#define R_ORI(rt, rs, imm) (0x34000000u | ((rs) << 21) | ((rt) << 16) | (imm))
#define R_SW(rt, off) (0xAC000000u | ((rt) << 16) | (off))
#define R_BREAK 0x0000000Du

/* Load a program at IMEM 0, SP_PC = 0, clear halt and broke. */
static void rsp_start(const uint32_t *prog, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        wr(0x04001000 + 4 * i, 4, prog[i]);
    wr(0x04080000, 4, 0);
    wr(0x04040010, 4, 0x005);
}

/* Step until the RSP halts (at most `max` CPU steps); returns steps taken. */
static unsigned until_halted(unsigned max) {
    unsigned n = 0;
    while (n < max && !(rd(0x04040010, 4) & N64_SP_HALTED)) {
        steps(1);
        n++;
    }
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_HALTED, N64_SP_HALTED);
    return n;
}

/* nemu64-test "RSP running in parallel to the CPU": signals both ways */
static void test_rsp_parallel_signals(void) {
    static const uint32_t prog[] = {
        R_ORI(4, 0, 0x400),         /* 0x00 a0 = SET_SIG0 */
        R_MTC0(4, 4),               /* 0x04 SP_STATUS */
        R_ORI(17, 0, 1000),         /* 0x08 s1 = iterations */
        R_MFC0(16, 4),              /* 0x0C loop: s0 = SP_STATUS */
        0x32100100u,                /* 0x10 ANDI s0, s0, SIG1 (bit 8) */
        0x16000004u,                /* 0x14 BNE s0, zero, 0x28 */
        0,                          /* 0x18 */
        0x2631FFFFu,                /* 0x1C ADDIU s1, s1, -1 */
        0x1E20FFFAu,                /* 0x20 BGTZ s1, 0x0C */
        0,                          /* 0x24 */
        R_SW(17, 0x800),            /* 0x28 */
        R_BREAK };
    boot_sys();
    park_cpu();
    rsp_start(prog, sizeof prog / sizeof *prog);
    unsigned n = 0;
    while (n < 100 && !(rd(0x04040010, 4) & 0x80u)) { steps(1); n++; } /* SIG0 */
    CHECK_EQ(rd(0x04040010, 4) & 0x80u, 0x80u);
    steps(30); /* the RSP spins: 20 instructions, 3 or 4 loop iterations */
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_HALTED, 0); /* still running */
    wr(0x04040010, 4, 0x1000); /* SET_SIG1 */
    until_halted(500);
    uint32_t left = (uint32_t)rd(0x04000800, 4);
    CHECK_EQ(left != 0, 1);              /* the RSP saw SIG1 (nemu64 check) */
    CHECK_EQ(left >= 995 && left <= 997, 1); /* after spinning a few times */
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_BROKE, N64_SP_BROKE);
}

/* The RSP halting itself through SP_STATUS sets HALTED but not BROKE
   (nemu64-test rsp/registers.rs: "The RSP can stop itself by setting
   STATUS.HALT. When doing this, Status.broke will not be set") */
static void test_rsp_self_halt(void) {
    static const uint32_t prog[] = { R_ORI(1, 0, 0x2), R_MTC0(1, 4), R_ORI(2, 0, 7), R_BREAK };
    boot_sys();
    park_cpu();
    rsp_start(prog, 4);
    until_halted(50);
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_BROKE, 0);
    CHECK_EQ(sys.rsp.r[2], 0);          /* stopped after the MTC0 */
    CHECK_EQ(rd(0x04080000, 4), 8);     /* SP_PC: the next instruction */
    wr(0x04040010, 4, 0x001);           /* resume */
    until_halted(50);
    CHECK_EQ(sys.rsp.r[2], 7);
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_BROKE, N64_SP_BROKE);
}

/* SSTEP: "RSP auto-halts itself after a single opcode is run" (Interface) */
static void test_rsp_single_step(void) {
    static const uint32_t prog[] = { R_ORI(1, 0, 1), R_ORI(2, 0, 2), R_ORI(3, 0, 3), R_BREAK };
    boot_sys();
    park_cpu();
    wr(0x04040010, 4, 0x40); /* SET_SSTEP */
    rsp_start(prog, 4);
    until_halted(10);
    CHECK_EQ(sys.rsp.r[1], 1);
    CHECK_EQ(sys.rsp.r[2], 0);
    CHECK_EQ(rd(0x04080000, 4), 4);
    wr(0x04040010, 4, 0x001);
    until_halted(10);
    CHECK_EQ(sys.rsp.r[2], 2);
    CHECK_EQ(sys.rsp.r[3], 0);
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_BROKE, 0);
    wr(0x04040010, 4, 0x20 | 0x001); /* CLR_SSTEP, run to the BREAK */
    until_halted(20);
    CHECK_EQ(sys.rsp.r[3], 3);
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_BROKE, N64_SP_BROKE);
}

/* COP0 c0-c3: the RSP starts an SP DMA itself (RDRAM 0x1000 -> DMEM 0x800);
   c2 reads 0xFF8 after it (Interface: SP_DMA_RDLEN). c7: the shared
   semaphore. c8: DPC_START. */
static void test_rsp_cop0_registers(void) {
    static const uint32_t dma[] = {
        R_ORI(8, 0, 0x0800), R_MTC0(8, 0), R_ORI(8, 0, 0x1000), R_MTC0(8, 1),
        R_ORI(8, 0, 7), R_MTC0(8, 2), R_MFC0(9, 2), R_SW(9, 0x900), R_BREAK };
    boot_sys();
    park_cpu();
    wr(0x00001000, 4, 0x01020304u);
    wr(0x00001004, 4, 0x05060708u);
    rsp_start(dma, sizeof dma / sizeof *dma);
    until_halted(50);
    CHECK_EQ(rd(0x04000800, 4), 0x01020304u);
    CHECK_EQ(rd(0x04000804, 4), 0x05060708u);
    CHECK_EQ(rd(0x04000900, 4), 0xFF8u);
    /* Semaphore: an RSP read returns 0 and sets it; the CPU then reads 1.
       Any write clears it (nemu64-test rsp/registers.rs: "If Semaphore is
       written to (value doesn't matter), the next read will return 0";
       see docs/overnight.md for the wiki wording). */
    static const uint32_t sem[] = { R_MFC0(8, 7), R_SW(8, 0x900), R_BREAK };
    wr(0x0404001C, 4, 0);
    rsp_start(sem, 3);
    until_halted(50);
    CHECK_EQ(rd(0x04000900, 4), 0);
    CHECK_EQ(rd(0x0404001C, 4), 1);
    static const uint32_t semw[] = { R_ORI(8, 0, 1), R_MTC0(8, 7), R_BREAK };
    rsp_start(semw, 3);
    until_halted(50);
    CHECK_EQ(rd(0x0404001C, 4), 0);
    static const uint32_t dp[] = { R_ORI(8, 0, 0x2348), R_MTC0(8, 8), R_MFC0(9, 8), R_SW(9, 0x900), R_BREAK };
    rsp_start(dp, 5);
    until_halted(50);
    CHECK_EQ(rd(0x04100000, 4), 0x2348u);
    CHECK_EQ(rd(0x04000900, 4), 0x2348u);
    /* The RSP runs an RDP list from DMEM (XBUS) through COP0 c11, c9: a
       SYNC_FULL at DMEM 0x800 raises the DP interrupt (Interface page).
       c8 cannot be written here: START is still pending from the write
       above, so (hardware) the RSP only writes END to start it, then
       sets START/END again for the list. */
    wr(0x04000800, 4, 0x29000000u); wr(0x04000804, 4, 0);
    wr(0x04300000, 4, 0x0800); /* clear any DP interrupt */
    static const uint32_t xl[] = { R_ORI(8, 0, 0x2348), R_MTC0(8, 9), R_ORI(8, 0, 2), R_MTC0(8, 11),
                                   R_ORI(8, 0, 0x800), R_MTC0(8, 8), R_MTC0(8, 9), R_ORI(8, 0, 0x808),
                                   R_MTC0(8, 9), R_BREAK };
    rsp_start(xl, 10);
    until_halted(100);
    CHECK_EQ(rd(0x04300008, 4) & N64_MI_DP, N64_MI_DP);
    CHECK_EQ(rd(0x04100008, 4), 0x808u);
    CHECK_EQ(rd(0x0410000C, 4) & 1u, 1u); /* XBUS */
}

/* NOT FROM THE WIKI: 2 RSP instructions per 3 CPU steps (RCP 62.5 MHz vs
   VR4300 93.75 MHz; RSP stalls not modelled). 30 steps over NOPs: 20. */
static void test_rsp_clock_ratio_not_from_wiki(void) {
    boot_sys();
    park_cpu();
    wr(0x04080000, 4, 0);
    wr(0x04040010, 4, 0x005);
    steps(30);
    CHECK_EQ(rd(0x04040010, 4) & N64_SP_HALTED, 0);
    wr(0x04040010, 4, 0x002); /* SET_HALT */
    CHECK_EQ(rd(0x04080000, 4), 20u * 4u);
    steps(9);
    CHECK_EQ(rd(0x04080000, 4), 20u * 4u); /* halted: no progress */
}

/* ---- PIF joybus (wiki "PIF-NUS", "Joybus Protocol") ---------------------- */

static uint8_t pif_out[64];
/* Write a frame to PIF RAM by SI DMA (command byte 0x01), then read it
   back by SI DMA, which executes it */
static void pif_xfer(const uint8_t *frame, unsigned n, int write) {
    if (write) {
        for (uint32_t i = 0; i < 64; i++) wr(0x00300000 + i, 1, i < n ? frame[i] : 0);
        wr(0x0030003F, 1, 0x01);
        wr(0x04800000, 4, 0x300000);
        wr(0x04800010, 4, 0);
    }
    wr(0x04800000, 4, 0x301000);
    wr(0x04800004, 4, 0);
    for (uint32_t i = 0; i < 64; i++) pif_out[i] = (uint8_t)rd(0x00301000 + i, 1);
    wr(0x04800018, 4, 0);
}

/* The libultra controller read: per port FF (padding) 01 04 01 and four
   reply bytes, then FE. Port 1 has a controller, the others not: their RX
   byte gets 0x80 (no device), replies untouched. */
static void test_pif_read_buttons(void) {
    boot_sys();
    sys.joy.present = 1u;
    sys.joy.pad[0] = PAD_A | PAD_START | PAD_CLEFT | PAD_STICK(-80, 37);
    uint8_t f[64];
    unsigned n = 0;
    for (unsigned p = 0; p < 4; p++) {
        f[n++] = 0xFF; f[n++] = 0x01; f[n++] = 0x04; f[n++] = 0x01;
        for (unsigned i = 0; i < 4; i++) f[n++] = 0xEE;
    }
    f[n++] = 0xFE;
    pif_xfer(f, n, 1);
    CHECK_EQ(pif_out[2], 0x04);
    CHECK_EQ(pif_out[4], 0x90); /* A, Start */
    CHECK_EQ(pif_out[5], 0x02); /* C-Left */
    CHECK_EQ(pif_out[6], 0xB0); /* X = -80 */
    CHECK_EQ(pif_out[7], 37);
    for (unsigned p = 1; p < 4; p++) {
        CHECK_EQ(pif_out[p * 8 + 2], 0x84);
        CHECK_EQ(pif_out[p * 8 + 4], 0xEE);
    }
    CHECK_EQ(pif_out[0x3F], 0); /* bit 0x01 cleared after the parse */
    /* the parsed frame runs again on every read ("valid to write a new
       frame once, and then execute it multiple times") */
    sys.joy.pad[0] = PAD_Z | PAD_STICK(0, -1);
    pif_xfer(NULL, 0, 0);
    CHECK_EQ(pif_out[4], 0x20);
    CHECK_EQ(pif_out[6], 0x00);
    CHECK_EQ(pif_out[7], 0xFF);
}

/* Info (0x00) and reset (0xFF): identifier 0x0500 and status 0x02 (no
   pak); 0x00 skips a channel; 0xFD resets one (no reply); the cartridge
   channel (5th) has no device here (0x80). */
static void test_pif_info_and_channels(void) {
    boot_sys();
    sys.joy.present = 0xFu;
    static const uint8_t f[] = { 0x01, 0x03, 0x00, 0xEE, 0xEE, 0xEE, /* ch0: info */
                                 0x00,                               /* ch1: skipped */
                                 0xFD,                               /* ch2: reset */
                                 0x01, 0x03, 0xFF, 0xEE, 0xEE, 0xEE, /* ch3: reset/info */
                                 0x02, 0x08, 0x04, 0x00, 0xEE,       /* ch4: EEPROM read, no device */
                                 0xFE };
    pif_xfer(f, sizeof f, 1);
    CHECK_EQ(pif_out[1], 0x03);
    CHECK_EQ(pif_out[3], 0x05); CHECK_EQ(pif_out[4], 0x00); CHECK_EQ(pif_out[5], 0x02);
    CHECK_EQ(pif_out[6], 0x00); CHECK_EQ(pif_out[7], 0xFD);
    CHECK_EQ(pif_out[9], 0x03);
    CHECK_EQ(pif_out[11], 0x05); CHECK_EQ(pif_out[12], 0x00); CHECK_EQ(pif_out[13], 0x02);
    CHECK_EQ(pif_out[15], 0x88);
    CHECK_EQ(pif_out[18], 0xEE);
}

/* Error bits: RX longer than the reply, or a command the controller does
   not answer: 0x40 (timeout); the error bits of the RX byte are cleared
   first; TX bit 0x80 skips the channel (RX byte untouched); a handshake
   running past the 64 bytes is not executed. */
static void test_pif_errors(void) {
    boot_sys();
    sys.joy.present = 0xFu;
    sys.joy.pad[1] = PAD_B;
    static const uint8_t f[] = { 0x01, 0x06, 0x01, 0, 0, 0, 0, 0, 0,     /* ch0: 4-byte reply, RX 6 */
                                 0x01, 0xC1, 0x01, 0x11,               /* ch1: RX 1 with stale error bits */
                                 0x01, 0x01, 0x7A, 0xEE,               /* ch2: unknown command */
                                 0x81, 0x84, 0x01, 0xEE, 0xEE, 0xEE, 0xEE, /* ch3: skip flag */
                                 0xFE };
    pif_xfer(f, sizeof f, 1);
    CHECK_EQ(pif_out[1], 0x46);
    CHECK_EQ(pif_out[10], 0x01); /* cleared; reply cut to 1 byte */
    CHECK_EQ(pif_out[12], 0x40); /* B */
    CHECK_EQ(pif_out[14], 0x41);
    CHECK_EQ(pif_out[18], 0x84);
    CHECK_EQ(pif_out[20], 0xEE);
    uint8_t g[64];
    memset(g, 0, sizeof g);
    g[60] = 0x01; g[61] = 0x04; g[62] = 0x01; /* the reply would pass 0x3F */
    pif_xfer(g, 63, 1);
    CHECK_EQ(pif_out[61], 0x04);
}

/* Pak commands with no pak (wiki): read gives 32 zeros and the CRC
   complemented; write answers the CRC of the data complemented. CRC8,
   seed 0, polynomial 0x85, here bit by bit with the data shifted in
   (libultra's form) against pif_crc8. */
static uint8_t crc_shift_in(const uint8_t *d, unsigned n) {
    uint32_t t = 0;
    for (unsigned i = 0; i <= n; i++)
        for (int b = 7; b >= 0; b--) {
            t <<= 1;
            if (i < n && (d[i] >> b & 1)) t |= 1;
            if (t & 0x100u) t ^= 0x185u;
        }
    return (uint8_t)t;
}
static void test_pif_pak_and_crc(void) {
    uint8_t d[32];
    unsigned bad = 0;
    for (unsigned t = 0; t < 200; t++) {
        for (unsigned i = 0; i < 32; i++) d[i] = (uint8_t)rand();
        bad += pif_crc8(d, 32) != crc_shift_in(d, 32);
    }
    CHECK_EQ(bad, 0);
    boot_sys();
    sys.joy.present = 1u;
    uint8_t f[64] = { 0x03, 0x21, 0x02, 0x00, 0x00 };
    for (unsigned i = 5; i < 38; i++) f[i] = 0xEE;
    f[38] = 0xFE;
    pif_xfer(f, 39, 1);
    unsigned nz = 0;
    for (unsigned i = 5; i < 37; i++) nz += pif_out[i] != 0;
    CHECK_EQ(nz, 0);
    CHECK_EQ(pif_out[37], 0xFF);
    uint8_t w[64] = { 0x23, 0x01, 0x03, 0x80, 0x01 };
    for (unsigned i = 0; i < 32; i++) w[5 + i] = d[i];
    w[37] = 0xEE; w[38] = 0xFE;
    pif_xfer(w, 39, 1);
    CHECK_EQ(pif_out[37], (uint8_t)~crc_shift_in(d, 32));
}

/* Command 0x02 runs the CIC challenge instead of the joybus frame, only
   with a 6105 (ares PIF::intA); the HLE boot for a 6105 leaves seed 0x91
   (wiki "PIF-NUS" table), the boot word at PIF RAM 0x24 and IPL2's tail in
   IMEM (mupen64plus, NOT FROM THE WIKI). */
static void test_pif_cic6105(void) {
    for (unsigned m = 0; m < 2; m++) {
        boot_sys();
        sys.cic = m ? 6105 : 6102;
        sys.cic_seed = m ? 0x91 : 0x3F;
        n64sys_hle_boot(&sys);
        CHECK_EQ(sys.cpu.gpr[22], m ? 0x91 : 0x3F);
        CHECK_EQ(rd(0x1FC007E4, 4), m ? 0x9100u : 0x3F00u);
        CHECK_EQ(rd(0x04001000, 4), m ? 0x3C0DBFC0u : 0u);
        CHECK_EQ(rd(0x0400101C, 4), m ? 0x3C0BB000u : 0u);
        uint8_t f[64];
        memset(f, 0, sizeof f);
        for (unsigned i = 0; i < 15; i++) f[0x30 + i] = (uint8_t)(0x10 * i + 3);
        for (uint32_t i = 0; i < 64; i++) wr(0x00300000 + i, 1, f[i]);
        wr(0x0030003F, 1, 0x02);
        wr(0x04800000, 4, 0x300000);
        wr(0x04800010, 4, 0);
        pif_xfer(NULL, 0, 0);
        unsigned same = 0;
        for (unsigned i = 0; i < 15; i++) same += pif_out[0x30 + i] == f[0x30 + i];
        if (m) CHECK_EQ(same < 15, 1); else CHECK_EQ(same, 15);
        /* first nibble: key 0xB + 5 * nibble (ares) */
        if (m) CHECK_EQ(pif_out[0x30] >> 4, (0xBu + 5u * 0u) & 0xFu);
    }
}

/* ---- Saves (wiki "Flash", "Joybus Protocol", "Memory map") ------------------ */

static void pi_to_cart(uint32_t dram, uint32_t cart, uint32_t len) {
    wr(0x04600000, 4, dram); wr(0x04600004, 4, cart); wr(0x04600008, 4, len - 1);
    wr(0x04600010, 4, 2);
}
static void pi_from_cart(uint32_t dram, uint32_t cart, uint32_t len) {
    wr(0x04600000, 4, dram); wr(0x04600004, 4, cart); wr(0x0460000C, 4, len - 1);
    wr(0x04600010, 4, 2);
}

/* SRAM: 32 KiB at 0x08000000, by PI DMA both ways and CPU word access */
static void test_save_sram(void) {
    boot_sys();
    save_init(&sys.save, SAVE_SRAM);
    for (uint32_t i = 0; i < 0x400; i++) wr(0x00200000 + i, 1, (i * 7 + 3) & 0xFF);
    pi_to_cart(0x200000, 0x08001000, 0x400);
    pi_from_cart(0x210000, 0x08001000, 0x400);
    unsigned bad = 0;
    for (uint32_t i = 0; i < 0x400; i++) bad += rd(0x00210000 + i, 1) != ((i * 7 + 3) & 0xFF);
    CHECK_EQ(bad, 0);
    CHECK_EQ(sys.save.data[0x1001], 10);
    CHECK_EQ(rd(0x08001000, 4), 0x030A1118u);
    wr(0x08007FFC, 4, 0xDEADBEEF);
    CHECK_EQ(sys.save.data[0x7FFF], 0xEF);
    CHECK_EQ(rd(0x08007FFC, 4), 0xDEADBEEFu);
}

/* FlashRAM: silicon ID by DMA (0x11118001, 0x00C2, a byte-indexed MX29L1101
   0x001D); load a page (unwritten bytes 0xFF), program it, the chip switches
   to status mode with PROGRAM_OK; a write in status mode clears the status;
   sector erase needs its setup and erases 16 KiB; chip erase. */
static void test_save_flash(void) {
    boot_sys();
    save_init(&sys.save, SAVE_FLASH);
    wr(0x08010000, 4, 0xE1000000u);
    pi_from_cart(0x200000, 0x08000000, 8);
    CHECK_EQ(rd(0x00200000, 4), 0x11118001u);
    CHECK_EQ(rd(0x00200004, 4), 0x00C2001Du);
    for (uint32_t i = 0; i < 128; i++) wr(0x00201000 + i, 1, i ^ 0x5A);
    wr(0x08010000, 4, 0xB4000000u);
    pi_to_cart(0x201000, 0x08000000, 100);         /* bytes 100..127 stay 0xFF */
    wr(0x08010000, 4, 0xA5000000u | 0x203u);       /* page 0x203: sector 4 */
    CHECK_EQ(rd(0x08000000, 4) & 0xFF, 0x04);       /* status mode, PROGRAM_OK */
    CHECK_EQ(rd(0x08000000, 4), 0x00040004u);
    wr(0x08000000, 4, 0);
    CHECK_EQ(rd(0x08000000, 4), 0);
    wr(0x08010000, 4, 0xF0000000u);
    pi_from_cart(0x202000, 0x08000000 + 0x203 * 128, 128);
    unsigned bad = 0;
    for (uint32_t i = 0; i < 128; i++) bad += rd(0x00202000 + i, 1) != (i < 100 ? (i ^ 0x5A) : 0xFF);
    CHECK_EQ(bad, 0);
    CHECK_EQ(rd(0x08000000 + 0x203 * 128, 4), 0x5A5B5859u);
    wr(0x08010000, 4, 0x78000000u);                  /* erase without setup: ignored */
    CHECK_EQ(sys.save.data[0x203 * 128], 0x5A);
    memset(sys.save.data + 0xC000, 0x11, 0xC000);  /* 0xC000..0x17FFF */
    wr(0x08010000, 4, 0x4B000000u | 0x203u);         /* sector 4: 0x10000..0x13FFF */
    wr(0x08010000, 4, 0x78000000u);
    CHECK_EQ(rd(0x08000000, 4) & 0xFF, 0x08);         /* ERASE_OK (cleared above) */
    CHECK_EQ(sys.save.data[0x10000], 0xFF); CHECK_EQ(sys.save.data[0x13FFF], 0xFF);
    CHECK_EQ(sys.save.data[0xFFFF], 0x11); CHECK_EQ(sys.save.data[0x14000], 0x11);
    wr(0x08010000, 4, 0x3C000000u);
    wr(0x08010000, 4, 0x78000000u);
    CHECK_EQ(sys.save.data[0xFFFF], 0xFF); CHECK_EQ(sys.save.data[0x14000], 0xFF);
}

/* FlashRAM page buffer (wiki "Flash"): "The content of Internal Page is
   persisted until either a Page is programmed, or chip power off", and
   "After a Program operation, the content on Internal Page is reset to all
   bits set". libultra's write (seen from Majora's Mask): B4, DMA the page,
   B4 again, A5 page. Added when Majora's Mask saves were all 0xFF: B4
   cleared the buffer. */
static void test_save_flash_page_buffer_persists(void) {
    boot_sys();
    save_init(&sys.save, SAVE_FLASH);
    for (uint32_t i = 0; i < 128; i++) wr(0x00201000 + i, 1, (i * 3 + 1) & 0xFF);
    wr(0x08010000, 4, 0xB4000000u);
    pi_to_cart(0x201000, 0x08000000, 128);
    wr(0x08010000, 4, 0xB4000000u);                  /* again, as libultra does */
    wr(0x08010000, 4, 0xA5000000u | 0x100u);
    unsigned bad = 0;
    for (uint32_t i = 0; i < 128; i++) bad += sys.save.data[0x100 * 128 + i] != ((i * 3 + 1) & 0xFF);
    CHECK_EQ(bad, 0);
    /* after the program the buffer is all 1s: programming again without
       loading writes 0xFF */
    wr(0x08010000, 4, 0xB4000000u);
    wr(0x08010000, 4, 0xA5000000u | 0x101u);
    bad = 0;
    for (uint32_t i = 0; i < 128; i++) bad += sys.save.data[0x101 * 128 + i] != 0xFF;
    CHECK_EQ(bad, 0);
    /* a buffer loaded but not yet programmed keeps its bytes across mode
       changes (status, read) */
    wr(0x08010000, 4, 0xB4000000u);
    pi_to_cart(0x201000, 0x08000000, 16);
    wr(0x08010000, 4, 0xD2000000u);
    wr(0x08010000, 4, 0xF0000000u);
    wr(0x08010000, 4, 0xB4000000u);
    wr(0x08010000, 4, 0xA5000000u | 0x102u);
    CHECK_EQ(sys.save.data[0x102 * 128 + 5], 16);
    CHECK_EQ(sys.save.data[0x102 * 128 + 16], 0xFF);
}

/* ---- Speed: the RDP on a thread of its own (n64sys_set_rdp_async) ---------- */

/* The same command lists and CPU/DMA accesses with the RDP executing each
   command when fetched and on its own thread must leave the same RDRAM and
   read the same values. rdp_async_hold keeps queued commands from running
   until something waits for them, so each access below happens before the
   RDP has run unless the guard makes it wait (it otherwise reads/writes too
   early, deterministically):
   - RAW: the CPU reads a pixel a queued FILL_RECTANGLE writes;
   - WAW: the CPU writes a pixel a queued fill also writes (the CPU's write
     is the later one, so it stays);
   - the same RAW and WAW from CPU instructions (LHU, SH: the CPU's fast
     RDRAM path and its guard);
   - WAR: the CPU (and a PI DMA) overwrite texels a queued LOAD_TILE reads;
     the COPY-mode rectangle drawn from TMEM afterwards shows which data the
     load saw. Added with rdp_set_async. */
static uint32_t rdpq_at;
static void rdpq(const uint64_t *c, unsigned n) { /* queue n commands (a DPC transfer) */
    uint32_t start = rdpq_at;
    for (unsigned i = 0; i < n; i++, rdpq_at += 8) wr(rdpq_at, 8, c[i]);
    wr(0x04100000, 4, start);
    wr(0x04100004, 4, rdpq_at);
}
static void rdp_async_scenario(int async, uint8_t *img, uint32_t *vals) {
    boot_sys();
    n64sys_set_rdp_async(&sys, async);
    rdpq_at = 0x300000;
    for (uint32_t i = 0; i < 32; i += 4) wr(0x200000 + i, 4, 0x11223344u + i * 0x01010101u); /* texels: 8 x 2, 16-bit */
    wr(0x1000, 4, 0x3C088010u);   /* LUI t0, 0x8010 */
    wr(0x1004, 4, 0x95090006u);   /* LHU t1, 6(t0): pixel (3, 0) */
    wr(0x1008, 4, 0xA50A0290u);   /* SH t2, 0x290(t0): pixel (8, 5) */
    if (async) rdp_async_hold(&sys.rdp);
    const uint64_t fill[6] = {
        0x3Full << 56 | 2ull << 51 | 63ull << 32 | 0x100000u,        /* SET_COLOR_IMAGE 16-bit, width 64 */
        0x2Dull << 56 | (64ull << 2) << 12 | (16ull << 2),           /* SET_SCISSOR 0,0 - 64,16 */
        0x2Full << 56 | 3ull << 52,                                  /* SET_OTHER_MODES: FILL */
        0x37ull << 56 | 0xF00FF00Fu,                                 /* SET_FILL_COLOR */
        0x36ull << 56 | (31ull << 2) << 44 | (7ull << 2) << 32,      /* FILL_RECTANGLE 0,0 - 31,7 */
        0x29ull << 56 };                                             /* SYNC_FULL */
    rdpq(fill, 6);
    vr4300_set_pc(&sys.cpu, 0xFFFFFFFF80001000ull);                  /* RAW, WAW by the CPU */
    sys.cpu.gpr[10] = 0x5678;
    for (unsigned i = 0; i < 3; i++) CHECK_EQ(n64sys_step(&sys), VR4300_OK);
    vals[4] = (uint32_t)sys.cpu.gpr[9];
    if (async) rdp_async_hold(&sys.rdp);
    const uint64_t fill1[2] = { 0x37ull << 56 | 0xA00AA00Au, 0x36ull << 56 | (31ull << 2) << 44 | (3ull << 2) << 32 };
    rdpq(fill1, 2);                                                  /* rows 0-3 */
    vals[0] = (uint32_t)rd(0x100000 + 3 * 2, 2);                     /* RAW */
    if (async) rdp_async_hold(&sys.rdp);
    const uint64_t fill2[2] = { 0x37ull << 56 | 0x0F0F0F0Fu, 0x36ull << 56 | (31ull << 2) << 44 | (3ull << 2) << 32 };
    rdpq(fill2, 2);
    wr(0x100000 + 5 * 2, 2, 0x1234);                                 /* WAW */
    if (async) rdp_async_hold(&sys.rdp);
    const uint64_t load[3] = {
        0x3Dull << 56 | 2ull << 51 | 7ull << 32 | 0x200000u,         /* SET_TEXTURE_IMAGE RGBA16, width 8 */
        0x35ull << 56 | 2ull << 51 | 2ull << 41,                     /* SET_TILE 0: RGBA16, line 2, TMEM 0 */
        0x34ull << 56 | (7ull << 2) << 12 | (1ull << 2) };           /* LOAD_TILE 0: 0,0 - 7,1 */
    rdpq(load, 3);
    wr(0x200000, 4, 0xDEADBEEFu);                                    /* WAR, CPU */
    pi_from_cart(0x200008, 0x10000000, 8);                           /* WAR, DMA */
    const uint64_t copy[4] = {
        0x2Full << 56 | 2ull << 52,                                  /* SET_OTHER_MODES: COPY */
        0x24ull << 56 | (7ull << 2) << 44 | (11ull << 2) << 32 | (0ull << 12) | (10ull << 2), /* TEX_RECT 0,10 - 7,11 */
        0x1000ull << 16 | 0x400ull,                                  /* s, t 0; dsdx 4, dtdy 1 */
        0x29ull << 56 };
    rdpq(copy, 4);
    vals[1] = (uint32_t)rd(0x100000 + 10 * 128, 4);                  /* RAW on the copied texels */
    vals[2] = (uint32_t)rd(0x100000 + 5 * 2, 2);
    vals[3] = (uint32_t)rd(0x04300008, 4) & 0x20u;                   /* MI_INTR: DP */
    vals[5] = (uint32_t)rd(0x100290, 2);
    n64sys_set_rdp_async(&sys, 0);
    memcpy(img, sys.rdram + 0x100000, 64 * 16 * 2);
    memcpy(img + 64 * 16 * 2, sys.rdram + 0x200000, 32);
}
static void test_rdp_async_same(void) {
    static uint8_t a[64 * 16 * 2 + 32], b[64 * 16 * 2 + 32];
    uint32_t va[6], vb[6];
    rdp_async_scenario(0, a, va);
    rdp_async_scenario(1, b, vb);
    for (unsigned i = 0; i < 6; i++) CHECK_EQ(vb[i], va[i]);
    CHECK_EQ(memcmp(a, b, sizeof a), 0);
    /* and what the synchronous run shows is the intended order */
    CHECK_EQ(va[0], 0xA00Au);                       /* the second fill */
    CHECK_EQ(va[2], 0x1234u);                       /* the CPU's write after the second fill */
    CHECK_EQ(va[1], 0x11223344u);                   /* the texels the load saw: the original ones */
    CHECK_EQ(va[3], 0x20u);
    CHECK_EQ(va[4], 0xF00Fu);                       /* the CPU's load sees the fill */
    CHECK_EQ(va[5], 0x5678u);                       /* the CPU's store after the fill stays */
}

/* EEPROM on joybus channel 4: info 00 80 00 (4 Kbit) / 00 C0 00 (16 Kbit),
   write block (reply 0x00), read block; 4 Kbit blocks 64-255 repeat 0-63 */
static void test_save_eeprom(void) {
    for (unsigned big = 0; big < 2; big++) {
        boot_sys();
        save_init(&sys.save, big ? SAVE_EEP16K : SAVE_EEP4K);
        static const uint8_t info[] = { 0x00, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0xEE, 0xEE, 0xEE, 0xFE };
        pif_xfer(info, sizeof info, 1);
        CHECK_EQ(pif_out[5], 0x03);
        CHECK_EQ(pif_out[7], 0x00); CHECK_EQ(pif_out[8], big ? 0xC0 : 0x80); CHECK_EQ(pif_out[9], 0x00);
        uint8_t w[] = { 0, 0, 0, 0, 0x0A, 0x01, 0x05, 0x47, 1, 2, 3, 4, 5, 6, 7, 8, 0xEE, 0xFE };
        pif_xfer(w, sizeof w, 1);
        CHECK_EQ(pif_out[5], 0x01);
        CHECK_EQ(pif_out[16], 0x00);
        CHECK_EQ(sys.save.data[0x47 * 8 % sys.save.size], 1);
        uint8_t r[] = { 0, 0, 0, 0, 0x02, 0x08, 0x04, (uint8_t)(0x47 + 0x40 * (1 - big)), 0, 0, 0, 0, 0, 0, 0, 0, 0xFE };
        pif_xfer(r, sizeof r, 1);
        CHECK_EQ(pif_out[5], 0x08);
        unsigned bad = 0;
        for (unsigned i = 0; i < 8; i++) bad += pif_out[8 + i] != i + 1;
        CHECK_EQ(bad, 0);
        CHECK_EQ(sys.save.size, big ? 2048u : 512u);
    }
}

/* Save type from the header: homebrew "ED" + nibble; the game ID table */
static void test_save_detect(void) {
    uint8_t h[0x40];
    memset(h, 0, sizeof h);
    h[0x3C] = 'E'; h[0x3D] = 'D';
    static const SaveType hb[7] = { SAVE_NONE, SAVE_EEP4K, SAVE_EEP16K, SAVE_SRAM, SAVE_NONE, SAVE_FLASH, SAVE_NONE };
    for (unsigned n = 0; n < 7; n++) { h[0x3F] = (uint8_t)(n << 4); CHECK_EQ(save_detect(h, sizeof h), hb[n]); }
    h[0x3C] = 'Z'; h[0x3D] = 'L'; CHECK_EQ(save_detect(h, sizeof h), SAVE_SRAM);
    h[0x3D] = 'S'; CHECK_EQ(save_detect(h, sizeof h), SAVE_FLASH);
    h[0x3C] = 'Q'; CHECK_EQ(save_detect(h, sizeof h), SAVE_NONE);
}

/* ---- AI (wiki "Audio Interface") ------------------------------------------ */

static int16_t ai_l[64], ai_r[64];
static unsigned ai_n;
static void ai_cap(void *ctx, int16_t l, int16_t r) {
    (void)ctx;
    if (ai_n < 64) { ai_l[ai_n] = l; ai_r[ai_n] = r; }
    ai_n++;
}

/* Queue: the interrupt when a buffer starts; FULL with two; a third is
   dropped; LENGTH and the write-only registers read the bytes left;
   writing STATUS acknowledges the interrupt. Rate: video clock /
   (DACRATE + 1): 1103 gives 48681812 / 1104 = 44095 Hz (the wiki's example
   says 44136, which does not follow from its formula). */
static void test_ai_queue(void) {
    boot_sys();
    wr(0x04500010, 4, 1103);
    CHECK_EQ(n64sys_ai_rate(&sys), 44095);
    CHECK_EQ(rd(0x0450000C, 4), 0);
    wr(0x04500008, 4, 1);
    CHECK_EQ(rd(0x0450000C, 4), 1u << 25);
    wr(0x04500000, 4, 0x100000);
    wr(0x04500004, 4, 0x40);
    CHECK_EQ(rd(0x04300008, 4), N64_MI_AI);
    CHECK_EQ(rd(0x0450000C, 4), 1u << 30 | 1u << 25);
    CHECK_EQ(rd(0x04500004, 4), 0x40);
    CHECK_EQ(rd(0x04500000, 4), 0x40);
    CHECK_EQ(rd(0x04500014, 4), 0x40);
    wr(0x0450000C, 4, 0);
    CHECK_EQ(rd(0x04300008, 4), 0);
    wr(0x04500000, 4, 0x100040);
    wr(0x04500004, 4, 0x20);
    CHECK_EQ(rd(0x04300008, 4), 0); /* queued, not started: no interrupt yet */
    CHECK_EQ(rd(0x0450000C, 4), 0x80000001u | 1u << 30 | 1u << 25);
    wr(0x04500004, 4, 0x1000); /* FULL: dropped */
    CHECK_EQ(sys.ai_count, 2);
    CHECK_EQ(rd(0x04500004, 4), 0x40);
    wr(0x04500004, 4, 0x7FFFF); /* length bits 17:3 */
    boot_sys();
    wr(0x04500000, 4, 0x100000);
    wr(0x04500004, 4, 0xFFFFFFFFu);
    CHECK_EQ(rd(0x04500004, 4), 0x3FFF8);
}

/* Playback: one 32-bit sample (left = upper halfword) every (DACRATE + 1)
   video clocks; LENGTH counts down; the second buffer's start raises the
   interrupt; DMA disabled: nothing plays */
static void test_ai_playback(void) {
    boot_sys();
    sys.audio_out = ai_cap;
    ai_n = 0;
    for (uint32_t i = 0; i < 24; i++) wr(0x00100000 + 4 * i, 4, (0x1000u + i) << 16 | (0xF000u + i));
    const uint32_t D = 999; /* 48681.812 samples/s: 1925.79... PClocks per sample */
    wr(0x04500010, 4, D);
    wr(0x04500000, 4, 0x100000);
    wr(0x04500004, 4, 0x40);  /* 16 samples */
    wr(0x04500000, 4, 0x100040);
    wr(0x04500004, 4, 0x20);  /* 8 samples */
    wr(0x0450000C, 4, 0);
    n64sys_tick(&sys, 100000);
    CHECK_EQ(ai_n, 0); /* DMA disabled */
    wr(0x04500008, 4, 1);
    uint64_t t = 0, per = (uint64_t)(D + 1) * 93750000u;
    unsigned want = 0;
    for (unsigned k = 0; k < 40; k++) {
        n64sys_tick(&sys, 1500); /* 40 steps: 60000 PClocks, past the 24 samples */
        t += 1500;
        want = (unsigned)(t * 48681812u / per);
        if (want > 24) want = 24;
        CHECK_EQ(ai_n, want);
        CHECK_EQ(rd(0x04500004, 4), want < 16 ? 0x40 - 4 * want : want < 24 ? 0x20 - 4 * (want - 16) : 0);
        CHECK_EQ(rd(0x04300008, 4) != 0, want >= 16);
        CHECK_EQ(rd(0x0450000C, 4) >> 30 & 1, want < 24);
        CHECK_EQ(rd(0x0450000C, 4) & 1, want < 16); /* FULL while the first buffer plays */
    }
    unsigned bad = 0;
    for (unsigned i = 0; i < 24; i++)
        bad += (uint16_t)ai_l[i] != 0x1000u + i || (uint16_t)ai_r[i] != 0xF000u + i;
    CHECK_EQ(bad, 0);
    CHECK_EQ(ai_n, 24);
}

/* ---- CPU fast path (speed only): same results as the bus path -------------- */

/* Random kernel-mode programs of loads and stores (every width, the
   unaligned group, kseg0 and kseg1 bases, some 64-bit ones, MI repeat mode
   armed by a store to MI_MODE, Watch exceptions, sign-extension address
   errors) run with and without the Vr4300Bus fast path; CPU state and
   RDRAM must match. Exceptions go to the vector, which holds NOPs. */
static void put32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t get_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint8_t fp_ram[N64_RDRAM_SIZE];
static unsigned fp_repeat_armed;
static void fp_run(unsigned seed, int fast, Vr4300 *out_cpu) {
    boot_sys();
    srand(seed);
    static const uint32_t ops[] = { 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x37, 0x1A, 0x1B,
                                    0x28, 0x29, 0x2A, 0x2B, 0x2E, 0x3F, 0x2C, 0x2D }; /* LB..LWU LD LDL LDR SB..SWR SD SDL SDR */
    for (uint32_t i = 0; i < 400; i++) {
        uint32_t op = ops[(unsigned)rand() % (sizeof ops / sizeof ops[0])], rs = 1 + (unsigned)rand() % 3;
        uint32_t rt = 4 + (unsigned)rand() % 8, off = (unsigned)rand() % 0x400;
        uint32_t w = op << 26 | rs << 21 | rt << 16 | off;
        if (rand() % 25 == 0) w = 0xAC000000u | 13u << 21 | 14u << 16; /* SW r14, 0(r13): MI_MODE (repeat) */
        if (rand() % 30 == 0) w = 0x24000000u | 1u << 16 | ((unsigned)rand() & 0xFFFFu); /* ADDIU r1, r0, imm: a kuseg/odd base */
        put32be(sys.rdram + 0x1000 + 4 * i, w);
    }
    for (uint32_t i = 0; i < 0x2000; i++) sys.rdram[0x100000 + i] = (uint8_t)rand();
    Vr4300 *c = &sys.cpu;
    vr4300_set_pc(c, 0xFFFFFFFF80001000ull);
    c->cp0_status = VR4300_STATUS_CU0 | VR4300_STATUS_CU1;
    c->gpr[1] = 0xFFFFFFFF80100000ull; c->gpr[2] = 0xFFFFFFFFA0100800ull; c->gpr[3] = 0xFFFFFFFF80101000ull;
    for (unsigned r = 4; r < 12; r++) c->gpr[r] = (uint64_t)rand() << 33 ^ (uint64_t)rand() << 11 ^ (uint64_t)rand();
    c->gpr[13] = 0xFFFFFFFFA4300000ull; c->gpr[14] = 0x100u | ((unsigned)rand() & 0x3Fu); /* set repeat mode, length */
    c->cp0_watchlo = (0x100000u + ((unsigned)rand() % 0x400u)) & ~7u;
    c->cp0_watchlo |= (unsigned)rand() % 4u;
    if (!fast) sys.bus.fast_ram = NULL;
    for (unsigned n = 0; n < 600; n++) {
        n64sys_step(&sys);
        fp_repeat_armed += (sys.mi_mode & 0x80u) != 0;
        if ((uint32_t)c->pc == 0x80000180u + 0x40u) { /* past the vector's NOPs: resume after the fault */
            c->cp0_status &= ~VR4300_STATUS_EXL;
            vr4300_set_pc(c, c->cp0_epc + 4);
        }
    }
    *out_cpu = *c;
    memcpy(fp_ram, sys.rdram, N64_RDRAM_SIZE);
}
static void test_cpu_fast_path_same(void) {
    static uint8_t ram_slow[N64_RDRAM_SIZE];
    Vr4300 a, b;
    unsigned bad = 0, exc = 0, rep = 0;
    for (unsigned t = 0; t < 40; t++) {
        fp_run(1000 + t, 0, &a);
        memcpy(ram_slow, fp_ram, N64_RDRAM_SIZE);
        fp_run(1000 + t, 1, &b);
        int same = memcmp(ram_slow, fp_ram, N64_RDRAM_SIZE) == 0 && memcmp(a.gpr, b.gpr, sizeof a.gpr) == 0 &&
                   a.pc == b.pc && a.cp0_epc == b.cp0_epc && a.cp0_cause == b.cp0_cause && a.bad_vaddr == b.bad_vaddr &&
                   a.cp0_status == b.cp0_status && a.cp0_count == b.cp0_count && a.cp0_random == b.cp0_random;
        if (!same && bad < 3) {
            unsigned firstram = 0xFFFFFFFFu;
            for (unsigned i = 0; i < N64_RDRAM_SIZE; i++) if (ram_slow[i] != fp_ram[i]) { firstram = i; break; }
            printf("    fast path differs: seed %u ram@%x (%02x/%02x) pc %llx/%llx cause %x/%x st %x/%x\n", 1000 + t, firstram,
                   firstram < N64_RDRAM_SIZE ? ram_slow[firstram] : 0, firstram < N64_RDRAM_SIZE ? fp_ram[firstram] : 0,
                   (unsigned long long)a.pc, (unsigned long long)b.pc, a.cp0_cause, b.cp0_cause, a.cp0_status, b.cp0_status);
            for (unsigned r = 0; r < 32; r++) if (a.gpr[r] != b.gpr[r]) printf("      r%u %llx/%llx\n", r, (unsigned long long)a.gpr[r], (unsigned long long)b.gpr[r]);
        }
        bad += !same;
        exc += (b.cp0_cause >> 2 & 31u) != 0;
        rep += (sys.mi_mode & 0x80u) == 0; /* weak: repeat stores happened is seen in coverage below */
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(exc > 5, 1);
    CHECK_EQ(fp_repeat_armed > 20, 1); /* repeat mode was armed for some following stores */
    (void)rep;
}

/* ---- idle-loop skip (speed only): same state as stepping ------------------- */

/* An idle loop (`b .` + NOP, or `j .` + NOP) with VI interrupts (MI) and a
   Count/Compare timer whose handler acknowledges the VI, re-arms Compare
   and counts calls in RDRAM; the AI plays a buffer. N steps one at a time,
   then with n64sys_idle_skip wherever it applies: the CPU, VI, MI, AI, RSP
   clock and RDRAM must end the same, and most steps must have been skipped. */
static unsigned idle_samples;
static void idle_cap(void *ctx, int16_t l, int16_t r) { (void)ctx; (void)l; (void)r; idle_samples++; }
static void idle_setup(unsigned seed, int jump) {
    boot_sys();
    srand(seed);
    /* ack VI; ack AI and queue another 16-sample buffer (added after a
       mutant of the AI bound survived: AI events must be observable);
       Compare = Count + n; count the call */
    static const uint32_t handler[] = { 0x3C1AA440u, 0xAF400010u, 0x3C1AA450u, 0xAF40000Cu, 0x241B0040u,
                                        0xAF5B0004u, 0x401B4800u, 0x277B0000u, 0x409B5800u, 0x3C1A8000u,
                                        0x8F5B0100u, 0x277B0001u, 0xAF5B0100u, 0x42000018u };
    for (unsigned i = 0; i < 14; i++) put32be(sys.rdram + 0x180 + 4 * i, handler[i]);
    put32be(sys.rdram + 0x180 + 28, 0x277B0000u | (300u + (unsigned)rand() % 3000u)); /* ADDIU k1, k1, n */
    put32be(sys.rdram + 0x1000, jump ? (0x08000000u | (0x80001000u >> 2 & 0x03FFFFFFu)) : 0x1000FFFFu);
    put32be(sys.rdram + 0x1004, 0);
    for (uint32_t i = 0; i < 0x2000; i += 4) put32be(sys.rdram + 0x200000 + i, (uint32_t)rand());
    Vr4300 *c = &sys.cpu;
    c->mmu = 1;
    vr4300_set_pc(c, 0xFFFFFFFF80001000ull);
    c->cp0_status = VR4300_STATUS_CU0 | 1u /* IE */ | 1u << 10 /* IM2 */ | 1u << 15 /* IM7 */;
    c->cp0_count = (uint32_t)rand();
    c->cp0_compare = c->cp0_count + 5000u + (uint32_t)rand() % 20000u;
    c->cp0_wired = (uint32_t)rand() % 40u; /* also Wired > 31 */
    c->cp0_random = 31;
    wr(0x0430000C, 4, 0x80 | 0x20);                /* MI_MASK: VI, AI */
    wr(0x04400018, 4, 0x20D);                      /* V_SYNC */
    wr(0x0440000C, 4, 0x10 + 2u * ((unsigned)rand() % 200u));
    wr(0x0440001C, 4, 3000u + (unsigned)rand() % 200u); /* H_TOTAL */
    wr(0x04500010, 4, 500u + (unsigned)rand() % 2000u); /* DACRATE */
    wr(0x04500008, 4, 1);
    wr(0x04500000, 4, 0x200000);
    wr(0x04500004, 4, 0x40);
    wr(0x04500004, 4, 0x40);
    wr(0x0450000C, 4, 0);
    sys.audio_out = idle_cap;
    idle_samples = 0;
}
static void test_idle_skip_same(void) {
    static uint8_t ram_a[N64_RDRAM_SIZE];
    unsigned bad = 0;
    uint64_t skipped_total = 0, steps_total = 0, handler_calls = 0;
    for (unsigned t = 0; t < 6; t++) {
        const uint64_t N = 400000;
        idle_setup(77 + t, t & 1);
        for (uint64_t n = 0; n < N; n++) n64sys_step(&sys);
        n64sys_sync(&sys); /* the clocks are applied lazily (history: added with tick_pending) */
        Vr4300 a = sys.cpu;
        N64Sys sa = sys; /* registers only (pointers are not compared) */
        unsigned samples_a = idle_samples;
        memcpy(ram_a, sys.rdram, N64_RDRAM_SIZE);
        idle_setup(77 + t, t & 1);
        uint64_t n = 0;
        while (n < N) {
            uint64_t k = n64sys_idle_skip(&sys, N - n);
            if (k) { n += k; skipped_total += k; continue; }
            n64sys_step(&sys);
            n++;
        }
        steps_total += N;
        n64sys_sync(&sys);
        Vr4300 *b = &sys.cpu;
        int same = memcmp(a.gpr, b->gpr, sizeof a.gpr) == 0 && a.pc == b->pc && a.next_pc == b->next_pc &&
                   a.cur_pc == b->cur_pc && a.in_delay_slot == b->in_delay_slot &&
                   a.next_in_delay_slot == b->next_in_delay_slot && a.cp0_count == b->cp0_count &&
                   a.count_phase == b->count_phase && a.cp0_compare == b->cp0_compare && a.cp0_cause == b->cp0_cause &&
                   a.cp0_random == b->cp0_random && a.cp0_epc == b->cp0_epc && a.cp0_status == b->cp0_status &&
                   memcmp(sa.vi, sys.vi, sizeof sa.vi) == 0 && sa.vi_line_clock == sys.vi_line_clock &&
                   sa.mi_intr == sys.mi_intr && sa.ai_count == sys.ai_count && sa.ai_clock == sys.ai_clock &&
                   memcmp(sa.ai_len, sys.ai_len, sizeof sa.ai_len) == 0 && sa.rsp_clock == sys.rsp_clock &&
                   samples_a == idle_samples && memcmp(ram_a, sys.rdram, N64_RDRAM_SIZE) == 0;
        if (!same && bad < 3)
            printf("    idle skip differs: t %u pc %llx/%llx count %x/%x random %u/%u vi4 %x/%x line %u/%u ai %llu/%llu samples %u/%u\n", t,
                   (unsigned long long)a.pc, (unsigned long long)b->pc, a.cp0_count, b->cp0_count, a.cp0_random,
                   b->cp0_random, sa.vi[4], sys.vi[4], sa.vi_line_clock, sys.vi_line_clock,
                   (unsigned long long)sa.ai_clock, (unsigned long long)sys.ai_clock, samples_a, idle_samples);
        bad += !same;
        handler_calls += get_be32(ram_a + 0x100);
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(skipped_total * 10 > steps_total * 8, 1); /* over 80% skipped */
    CHECK_EQ(handler_calls > 12, 1);                    /* interrupts were taken */
}

/* The idle skip with the RSP running (speed: idle_run_rsp) must equal plain
   stepping. The RSP counts in a loop with a vector op; every 64 iterations
   it DMAs its counter to RDRAM 0x380000 and raises an SP interrupt; every
   4096 it halts (BREAK), so the halted path alternates with the running
   one. The CPU's handler acknowledges VI, AI and SP, restarts the RSP,
   re-arms Compare (timer interrupts too) and logs EPC and Cause; in seed 5
   the RSP halts by setting SSTEP itself instead of BREAK, so the step at which each
   interrupt is taken is compared, including interrupts between the
   branch and its delay slot (BD set). */
static void test_idle_skip_rsp_same(void) {
    static uint8_t ram_a[N64_RDRAM_SIZE], spmem_a[0x2000];
    static N64Sys sa;
    static const uint32_t rsp_prog[] = {
        0x20010000u,                              /* addi $1, $0, 0 */
        0x20210001u, 0xAC010000u, 0x4A031047u,    /* loop: $1++; DMEM[0] = $1; vmudh */
        0x3022003Fu, 0x1440FFFBu, 0x00000000u,    /* every 64th: */
        0x30270FFFu, 0x14E00003u, 0x00000000u,    /*   every 4096th, before the interrupt (so the
                                                     CPU is idle, a mutant survived otherwise): */
        0x0000000Du, 0x00000000u,                 /*     break (seed 5: SSTEP set by the RSP
                                                     itself, halting it after this instruction) */
        0x40800000u, 0x30230FC0u, 0x3C040038u,    /*   SP_MEM_ADDR 0; $3 = ($1 & 0xFC0) */
        0x00832025u, 0x40840800u, 0x20050007u,    /*   SP_DRAM_ADDR 0x380000 | $3 */
        0x40851800u, 0x20060010u, 0x40862000u,    /*   WR_LEN 7 (8 bytes); SP_STATUS set interrupt */
        0x08000001u, 0x00000000u };               /* j loop */
    static const uint32_t handler[] = {
        0x3C1AA440u, 0xAF400010u,                 /* ack VI */
        0x3C1AA450u, 0xAF40000Cu, 0x241B0040u, 0xAF5B0004u, /* ack AI, queue a buffer */
        0x3C1AA404u, 0x241B0029u, 0xAF5B0010u,    /* SP_STATUS: clear interrupt, halt, SSTEP */
        0x3C1A8030u, 0x8F5B0000u,                 /* k1 = log pointer (0x80300000) */
        0x40017000u, 0xAF610000u, 0x40016800u, 0xAF610004u, /* log EPC, Cause (before the
                                                     Compare write clears IP7) */
        0x277B0008u, 0xAF5B0000u,                 /* advance */
        0x401B4800u, 0x277B0100u, 0x409B5800u,    /* Compare = Count + 256: timer interrupts
                                                     compete with SP ones (a mutant survived at 3000) */
        0x42000018u };                            /* eret */
    unsigned bad = 0;
    uint64_t skipped = 0, total = 0, ints = 0, bd = 0, dmas = 0, timer = 0;
    for (unsigned t = 0; t < 6; t++) {
        const uint64_t N = 400000;
        for (int run = 0; run < 2; run++) {
            idle_setup(500 + t, t & 1);
            for (unsigned i = 0; i < sizeof handler / 4; i++) put32be(sys.rdram + 0x180 + 4 * i, handler[i]);
            put32be(sys.rdram + 0x300000, 0x80300004u);
            for (unsigned i = 0; i < sizeof rsp_prog / 4; i++) put32be(sys.spmem + 0x1000 + 4 * i, rsp_prog[i]);
            wr(0x0430000C, 4, 0x2);       /* MI_MASK: SP too */
            wr(0x04080000, 4, 0);         /* SP_PC */
            wr(0x04040010, 4, 1);         /* clear halt: the RSP runs */
            if (t == 4) /* timer interrupt masked: Count = Compare sets IP7 without an interrupt, so
                           the idle loop goes on from the middle of a pass (a mutant survived) */
                sys.cpu.cp0_status &= ~(1u << 15);
            if (t == 5) { /* addi $6, $0, 0x40; mtc0 $6, SP_STATUS (a mutant survived without it) */
                put32be(sys.spmem + 0x1000 + 4 * 10, 0x20060040u);
                put32be(sys.spmem + 0x1000 + 4 * 11, 0x40862000u);
            }
            uint64_t n = 0;
            while (n < N) {
                uint64_t k = run ? n64sys_idle_skip(&sys, N - n) : 0;
                if (k) { n += k; skipped += k; continue; }
                n64sys_step(&sys);
                n++;
            }
            n64sys_sync(&sys);
            if (run == 0) {
                sa = sys;
                memcpy(ram_a, sys.rdram, N64_RDRAM_SIZE);
                memcpy(spmem_a, sys.spmem, sizeof spmem_a);
                uint32_t end = get_be32(sys.rdram + 0x300000) - 0x80300000u;
                for (uint32_t k = 4; k + 8 <= end && k < 0x80000; k += 8) {
                    ints++;
                    bd += get_be32(sys.rdram + 0x300000 + k + 4) >> 31;
                    timer += (get_be32(sys.rdram + 0x300000 + k + 4) >> 15) & 1u;
                }
                for (uint32_t k = 0; k < 0x1000; k += 64) dmas += get_be32(sys.rdram + 0x380000 + k) != 0;
                continue;
            }
            total += N;
            Vr4300 *a = &sa.cpu, *b = &sys.cpu;
            int same = memcmp(a->gpr, b->gpr, sizeof a->gpr) == 0 && a->pc == b->pc && a->next_pc == b->next_pc &&
                       a->cur_pc == b->cur_pc && a->in_delay_slot == b->in_delay_slot &&
                       a->next_in_delay_slot == b->next_in_delay_slot && a->cp0_count == b->cp0_count &&
                       a->count_phase == b->count_phase && a->cp0_compare == b->cp0_compare &&
                       a->cp0_cause == b->cp0_cause && a->cp0_random == b->cp0_random && a->cp0_epc == b->cp0_epc &&
                       a->cp0_status == b->cp0_status && memcmp(sa.vi, sys.vi, sizeof sa.vi) == 0 &&
                       sa.vi_line_clock == sys.vi_line_clock && sa.mi_intr == sys.mi_intr &&
                       sa.ai_clock == sys.ai_clock && sa.rsp_clock == sys.rsp_clock && sa.sp_status == sys.sp_status &&
                       sa.rsp.pc == sys.rsp.pc && memcmp(sa.rsp.r, sys.rsp.r, sizeof sa.rsp.r) == 0 &&
                       memcmp(spmem_a, sys.spmem, sizeof spmem_a) == 0 && memcmp(ram_a, sys.rdram, N64_RDRAM_SIZE) == 0;
            if (!same && bad < 3)
                printf("    idle skip (RSP running) differs: seed %u pc %llx/%llx count %x/%x rsp pc %x/%x status %x/%x\n", t,
                       (unsigned long long)a->pc, (unsigned long long)b->pc, a->cp0_count, b->cp0_count,
                       sa.rsp.pc, sys.rsp.pc, sa.sp_status, sys.sp_status);
            bad += !same;
        }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(skipped * 10 > total * 7, 1); /* most steps skipped */
    CHECK_EQ(ints > 200, 1);               /* interrupts were taken */
    CHECK_EQ(bd > 0, 1);                   /* some between the branch and its delay slot */
    CHECK_EQ(dmas > 30, 1);                /* the RSP ran and DMAed */
    CHECK_EQ(timer > 50, 1);               /* Count = Compare interrupts (Cause IP7) */
}

static N64Sys lazy_ref;
/* ---- lazy clocks (speed): same as applying every PClock at once ----------------- */

/* n64sys_step applies the VI line clock, AI and cart latch lazily
   (tick_pending); n64sys_sync after every step is the eager reference. A
   program polls VI_CURRENT, AI_LEN and PI_STATUS and logs every value to
   RDRAM; every 4th iteration it changes H_TOTAL (the line length, by up
   to 1792) just
   before 150 iterations without register accesses (events then come from
   the deadline alone, which the write must reschedule) and writes the
   cart (the latch, seen by the next PI_STATUS read). The interrupt handler acknowledges VI and AI,
   queues another 16-sample buffer and logs EPC, so the step at which
   each interrupt is taken is compared too; 10-line fields make VI
   interrupts frequent. Register reads apply the clocks themselves, so the
   deadline matters for interrupts and, through them, EPC. Both runs must leave the same
   CPU, VI, MI, AI state and RDRAM (both logs included). */
static void test_lazy_clock_same(void) {
    static uint8_t ram_a[N64_RDRAM_SIZE];
    static const uint32_t prog[] = {
        0x3C11A440u, 0x3C12A450u, 0x3C13A460u, 0x3C14B000u, 0x3C108020u,  /* lui s1 VI, s2 AI, s3 PI, s4 cart, s0 log */
        0x8E280010u, 0xAE080000u, 0x8E490004u, 0xAE090004u,                /* loop: VI_CURRENT, AI_LEN to the log */
        0x8E6A0010u, 0xAE0A0008u,                                          /* PI_STATUS to the log */
        0x27390001u, 0x332B0003u, 0x15600005u, 0x00000000u,                /* t9++; every 4th iteration: */
        0x00196180u, 0x318C07C0u, 0x258C0B54u, 0xAE2C001Cu,                /*   H_TOTAL = 2900 + ((t9 << 6) & 0x7C0),
                                                                              a different length each time */
        0x240D0096u, 0x25ADFFFFu, 0x15A0FFFEu, 0x00000000u,                /* 150 iterations without register
                                                                              accesses: events come from the deadline */
        0x15600002u, 0x00000000u, 0xAE990000u,                             /* every 4th: cart write (the latch, seen
                                                                              by the PI_STATUS read just after) */
        0x2610000Cu, 0x08000405u, 0x00000000u };                           /* s0 += 12; j loop */
    unsigned bad = 0, distinct_line = 0, latch_seen = 0, interrupts = 0;
    for (unsigned t = 0; t < 4; t++) {
        const uint64_t N = 300000;
        for (int run = 0; run < 2; run++) {
            idle_setup(300 + t, 0);
            for (unsigned i = 0; i < sizeof prog / 4; i++) put32be(sys.rdram + 0x1000 + 4 * i, prog[i]);
            static const uint32_t handler[] = {
                0x3C1AA440u, 0xAF400010u, 0x3C1AA450u, 0xAF40000Cu, 0x241B0040u, 0xAF5B0004u, /* ack VI, AI; queue */
                0x3C1A8030u, 0x8F5A0000u, 0x401B7000u, 0xAF5B0000u, 0x275A0004u,              /* *ptr++ = EPC */
                0x3C1B8030u, 0xAF7A0000u, 0x42000018u };
            for (unsigned i = 0; i < sizeof handler / 4; i++) put32be(sys.rdram + 0x180 + 4 * i, handler[i]);
            put32be(sys.rdram + 0x300000, 0x80300004u);
            sys.cpu.cp0_compare = sys.cpu.cp0_count - 1u; /* no timer interrupt (the handler does not re-arm it) */
            wr(0x04400018, 4, 20);                 /* V_SYNC: 10-line fields, a VI interrupt every 10 lines */
            wr(0x0440000C, 4, 2u * (t % 10u));     /* V_INTR */
            for (uint64_t n = 0; n < N; n++) {
                n64sys_step(&sys);
                if (run == 0) n64sys_sync(&sys); /* eager: every PClock applied at its step */
            }
            n64sys_sync(&sys);
            if (run == 0) {
                memcpy(ram_a, sys.rdram, N64_RDRAM_SIZE);
                static N64Sys sa;
                sa = sys;
                for (uint32_t k = 0; k + 12 <= 0x80000; k += 12) {
                    uint32_t v = get_be32(sys.rdram + 0x200000 + k), pi = get_be32(sys.rdram + 0x200000 + k + 8);
                    if (k && v != get_be32(sys.rdram + 0x200000 + k - 12)) distinct_line++;
                    latch_seen += (pi & 2u) != 0;
                }
                interrupts += (get_be32(sys.rdram + 0x300000) - 0x80300004u) / 4u;
                /* keep the eager run's state for the comparison below */
                memcpy(&lazy_ref, &sa, sizeof sa);
            } else {
                int same = memcmp(ram_a, sys.rdram, N64_RDRAM_SIZE) == 0 &&
                           memcmp(lazy_ref.cpu.gpr, sys.cpu.gpr, sizeof sys.cpu.gpr) == 0 && lazy_ref.cpu.pc == sys.cpu.pc &&
                           lazy_ref.cpu.cp0_count == sys.cpu.cp0_count && lazy_ref.cpu.cp0_cause == sys.cpu.cp0_cause &&
                           memcmp(lazy_ref.vi, sys.vi, sizeof sys.vi) == 0 && lazy_ref.vi_line_clock == sys.vi_line_clock &&
                           lazy_ref.mi_intr == sys.mi_intr && lazy_ref.ai_count == sys.ai_count && lazy_ref.ai_clock == sys.ai_clock &&
                           memcmp(lazy_ref.ai_len, sys.ai_len, sizeof sys.ai_len) == 0 &&
                           lazy_ref.cart_latch_valid == sys.cart_latch_valid && lazy_ref.cart_latch_age == sys.cart_latch_age &&
                           lazy_ref.rsp_clock == sys.rsp_clock;
                if (!same && bad < 3) printf("    lazy clocks differ: seed %u pc %llx/%llx line %u/%u ai %llu/%llu\n", t,
                                             (unsigned long long)lazy_ref.cpu.pc, (unsigned long long)sys.cpu.pc,
                                             lazy_ref.vi_line_clock, sys.vi_line_clock,
                                             (unsigned long long)lazy_ref.ai_clock, (unsigned long long)sys.ai_clock);
                bad += !same;
            }
        }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(distinct_line > 50, 1); /* the log saw the line counter move (about 100 lines per seed) */
    CHECK_EQ(latch_seen > 100, 1);    /* and the cart latch set */
    CHECK_EQ(interrupts > 20, 1);     /* interrupts were taken (EPC log) */
}

void run_n64sys_tests(void) {
    RUN(test_memory_map);
    RUN(test_mi);
    RUN(test_sp_dma);
    RUN(test_sp_status);
    RUN(test_rsp_parallel_signals);
    RUN(test_rsp_self_halt);
    RUN(test_rsp_single_step);
    RUN(test_rsp_cop0_registers);
    RUN(test_rsp_clock_ratio_not_from_wiki);
    RUN(test_pi_dma);
    RUN(test_isviewer);
    RUN(test_si);
    RUN(test_pif_read_buttons);
    RUN(test_pif_info_and_channels);
    RUN(test_pif_errors);
    RUN(test_pif_pak_and_crc);
    RUN(test_pif_cic6105);
    RUN(test_save_sram);
    RUN(test_save_flash);
    RUN(test_save_flash_page_buffer_persists);
    RUN(test_rdp_async_same);
    RUN(test_save_eeprom);
    RUN(test_save_detect);
    RUN(test_ai_queue);
    RUN(test_ai_playback);
    RUN(test_cpu_fast_path_same);
    RUN(test_idle_skip_same);
    RUN(test_idle_skip_rsp_same);
    RUN(test_lazy_clock_same);
    RUN(test_vi);
    RUN(test_hle_boot);
    RUN(test_cart_latch);
    RUN(test_cart_narrow_reads);
    RUN(test_rcp_subword_writes);
    RUN(test_rdram_regs);
    RUN(test_mi_repeat);
    RUN(test_pi_dma_edges);
    RUN(test_cpu_store_to_rcp);
    n64sys_free(&sys);
}
