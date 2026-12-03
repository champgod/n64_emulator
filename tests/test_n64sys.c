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
    CHECK_EQ(rd(0x03F00000, 4), 0); /* RDRAM registers: not modelled */
    /* SP memory: DMEM, IMEM, mirrored every 8 KiB up to 0x0403FFFF */
    wr(0x04000010, 4, 0xCAFEBABE);
    wr(0x04001010, 4, 0x0BADF00D);
    CHECK_EQ(rd(0x04002010, 4), 0xCAFEBABE);
    CHECK_EQ(rd(0x0403F010, 4), 0x0BADF00D);
    /* Cartridge ROM, big-endian */
    CHECK_EQ(rd(0x10000000, 1), rom[0]);
    CHECK_EQ(rd(0x10000004, 4), ((uint64_t)rom[4] << 24) | ((uint64_t)rom[5] << 16) |
                                    ((uint64_t)rom[6] << 8) | rom[7]);
    wr(0x10000004, 4, 0); /* ROM is read-only */
    CHECK_EQ(rd(0x10000004, 1), rom[4]);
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
    wr(0x04100004, 4, 0x1000); /* DPC_END: DP "done" */
    CHECK_EQ(rd(0x04300008, 4), N64_MI_DP);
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
    /* Starting the RSP: not emulated, behaves as an immediate BREAK */
    wr(0x0430000C, 4, 0x0002); /* unmask SP */
    wr(0x04040010, 4, 0x100);  /* set interrupt on break */
    wr(0x04040010, 4, 0x005);  /* clear halt, clear broke */
    CHECK_EQ(rd(0x04040010, 4) & 0x43, N64_SP_HALTED | N64_SP_BROKE | N64_SP_INTBREAK);
    CHECK_EQ(rd(0x04300008, 4), N64_MI_SP);
    wr(0x04040010, 4, 0x008); /* clear SP interrupt */
    CHECK_EQ(rd(0x04300008, 4), 0);
    /* Without interrupt-on-break: no interrupt */
    wr(0x04040010, 4, 0x080 | 0x004 | 0x001);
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
    wr(0x0460000C, 4, 4); /* 5 bytes -> rounded up to 6 */
    for (unsigned i = 0; i < 6; i++)
        CHECK_EQ(rd(0x400 + i, 1), rom[0x10 + i]);
    CHECK_EQ(rd(0x406, 1), 0);
    CHECK_EQ(rd(0x04600000, 4), 0x406);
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
    CHECK_EQ(rd(0x1FC007FC, 4), 0xBCBDBEBF);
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

void run_n64sys_tests(void) {
    RUN(test_memory_map);
    RUN(test_mi);
    RUN(test_sp_dma);
    RUN(test_sp_status);
    RUN(test_pi_dma);
    RUN(test_isviewer);
    RUN(test_si);
    RUN(test_vi);
    RUN(test_hle_boot);
    n64sys_free(&sys);
}
