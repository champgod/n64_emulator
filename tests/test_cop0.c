/*
 * COP0 phase tests: TLB and address translation (Chapter 5), TLB / address
 * error / Watch exceptions (6.4.7, 6.4.8, 6.4.17), interrupts (6.4.18,
 * Chapter 14), the Count/Compare timer (6.3.3, 6.3.4), and Cold Reset,
 * Soft Reset and NMI (6.4.4-6.4.6, Figure 6-16).
 *
 * These tests run with cpu.mmu = 1 (set by vr4300_cold_reset): the bus sees
 * physical addresses. Physical memory is RAM at 0..0x3FFFF plus a boot ROM
 * at 0x1FC00000 (the reset vector 0xBFC00000 in kseg1).
 */
#include "testmem.h"

#define ROM_BASE 0x1FC00000u
#define ROM_SIZE 0x1000u

static uint8_t rom[ROM_SIZE];
static uint64_t last_bus_addr;

static int pread(void *ctx, uint64_t addr, unsigned size, uint64_t *out) {
    last_bus_addr = addr;
    if (addr >= ROM_BASE && addr - ROM_BASE <= ROM_SIZE - size) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++)
            v = (v << 8) | rom[addr - ROM_BASE + i];
        *out = v;
        return 0;
    }
    return tmem_read(ctx, addr, size, out);
}

static int pwrite(void *ctx, uint64_t addr, unsigned size, uint64_t val) {
    last_bus_addr = addr;
    return tmem_write(ctx, addr, size, val);
}

static const Vr4300Bus pbus = { NULL, pread, pwrite, NULL, 0, 0, NULL, NULL, NULL };

static void rom_put32(uint32_t pa, uint32_t w) {
    rom[pa - ROM_BASE + 0] = (uint8_t)(w >> 24);
    rom[pa - ROM_BASE + 1] = (uint8_t)(w >> 16);
    rom[pa - ROM_BASE + 2] = (uint8_t)(w >> 8);
    rom[pa - ROM_BASE + 3] = (uint8_t)w;
}

/* Kernel program in kseg0 at physical 0x1000 (clear of the vectors at
   0x000, 0x080 and 0x180). */
#define PROG_PA 0x1000u
#define PROG    (KSEG0 + PROG_PA)
#define VEC_REFILL   0xFFFFFFFF80000000ull
#define VEC_XREFILL  0xFFFFFFFF80000080ull
#define VEC_GENERAL  0xFFFFFFFF80000180ull
#define RESET_VEC    0xFFFFFFFFBFC00000ull
#define K0 26
#define K1 27

static Vr4300 cpu;

#define TLB_INIT_HI(i) (0xFFFFFFFF80000000ull + ((uint64_t)(i) << 13))

static uint32_t cop0(unsigned rs, unsigned rt, unsigned rd) {
    return (0x10u << 26) | (rs << 21) | (rt << 16) | (rd << 11);
}
#define MFC0(rt, rd)  cop0(0x00, rt, rd)
#define DMFC0(rt, rd) cop0(0x01, rt, rd)
#define MTC0(rt, rd)  cop0(0x04, rt, rd)
#define DMTC0(rt, rd) cop0(0x05, rt, rd)
#define TLBR   0x42000001u
#define TLBWI  0x42000002u
#define TLBWR  0x42000006u
#define TLBP   0x42000008u
#define ERET   0x42000018u
#define NOP    0x00000000u
#define SYSCALL 0x0000000Cu
#define ADDIU(rt, rs, imm) enc_i(0x09, rs, rt, imm)
#define LB(rt, base, off)  enc_i(0x20, base, rt, off)
#define LW(rt, base, off)  enc_i(0x23, base, rt, off)
#define SW(rt, base, off)  enc_i(0x2B, base, rt, off)
#define LL(rt, base, off)  enc_i(0x30, base, rt, off)
#define SC(rt, base, off)  enc_i(0x38, base, rt, off)
#define BEQ(rs, rt, off)   enc_i(0x04, rs, rt, off)

/* EntryLo: PFN 25:6, C 5:3, D 2, V 1, G 0 (Figure 5-10). */
static uint32_t lo(uint32_t pfn, unsigned c, unsigned d, unsigned v, unsigned g) {
    return (pfn << 6) | (c << 3) | (d << 2) | (v << 1) | g;
}

static unsigned exc_code_of(uint32_t cause) {
    return (cause & VR4300_CAUSE_EXC_MASK) >> VR4300_CAUSE_EXC_SHIFT;
}

static void boot(uint32_t status) {
    tmem_reset(0);
    memset(rom, 0, sizeof rom);
    vr4300_cold_reset(&cpu, 0);
    /* TLB contents are undefined after reset; like boot code, give every
       entry a distinct kseg0 VPN2 (an unmapped region, so never matched). */
    for (unsigned i = 0; i < VR4300_TLB_ENTRIES; i++)
        cpu.tlb[i].hi = TLB_INIT_HI(i);
    cpu.cp0_status = status;
    cpu.bus = &pbus;
    vr4300_set_pc(&cpu, PROG);
}

static void put(unsigned i, uint32_t instr) { tmem_put32(PROG_PA + 4 * i, instr); }

static Vr4300Result step(void) { return vr4300_step_and_handle(&cpu, &pbus); }

/* Run one instruction at PROG (kernel program). */
static Vr4300Result run1(uint32_t instr) {
    vr4300_set_pc(&cpu, PROG);
    put(0, instr);
    return step();
}

static void wr(unsigned reg, uint64_t v) {
    cpu.gpr[1] = v;
    CHECK_EQ(run1(DMTC0(1, reg)), VR4300_OK);
}

static uint64_t rd(unsigned reg) {
    cpu.gpr[2] = 0xDEADDEADDEADDEADull;
    CHECK_EQ(run1(DMFC0(2, reg)), VR4300_OK);
    return cpu.gpr[2];
}

/* Write a TLB entry through TLBWI (executed in Kernel mode). */
static void tlb_put(unsigned idx, uint64_t hi, uint32_t mask, uint32_t lo0, uint32_t lo1) {
    uint32_t st = cpu.cp0_status;
    uint64_t save_hi = cpu.cp0_entryhi;
    cpu.cp0_status = ST_KERNEL;
    cpu.cp0_index = idx;
    cpu.cp0_entryhi = hi & 0xC00000FFFFFFE0FFull; /* as MTC0 would store it */
    cpu.cp0_pagemask = mask;
    cpu.cp0_entrylo0 = lo0;
    cpu.cp0_entrylo1 = lo1;
    CHECK_EQ(vr4300_execute(&cpu, TLBWI), VR4300_OK);
    cpu.cp0_status = st;
    cpu.cp0_entryhi = save_hi;
}

static void expect_pa(uint64_t va, int acc, uint64_t pa) {
    uint64_t got = 0xBADBADBADull;
    CHECK_EQ(vr4300_translate(&cpu, va, acc, &got), VR4300_OK);
    CHECK_EQ(got, pa);
}

static void expect_fault(uint64_t va, int acc, int code, int refill) {
    uint64_t got;
    cpu.bad_vaddr = 0;
    CHECK_EQ(vr4300_translate(&cpu, va, acc, &got), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, code);
    CHECK_EQ(cpu.bad_vaddr, va);
    CHECK_EQ(cpu.exc_tlb_refill, refill);
}

#define L VR4300_ACCESS_LOAD
#define S VR4300_ACCESS_STORE
#define F VR4300_ACCESS_FETCH
#define ADEL VR4300_EXC_ADEL
#define ADES VR4300_EXC_ADES
#define TLBL VR4300_EXC_TLBL
#define TLBS VR4300_EXC_TLBS
#define MOD  VR4300_EXC_MOD

/* ---- reset ---------------------------------------------------------------- */

static void test_cold_reset(void) { /* 6.4.4, Figure 6-16, 5.4.2, 5.4.4-5.4.6 */
    memset(&cpu, 0xA5, sizeof cpu);
    vr4300_cold_reset(&cpu, 6); /* EC = DivMode = 110 */
    CHECK_EQ(cpu.cp0_status, VR4300_STATUS_ERL | VR4300_STATUS_BEV); /* TS = SR = RP = 0 */
    CHECK_EQ(cpu.cp0_random, 31);
    CHECK_EQ(cpu.cp0_wired, 0);
    /* EC = 110, EP = 0000, fixed 00000110, BE = 1, fixed 11001000110 */
    CHECK_EQ(cpu.cp0_config, 0x6006E460u);
    CHECK_EQ(cpu.cp0_prid >> 8, 0x0B); /* Imp (5.4.5) */
    CHECK_EQ(cpu.pc, RESET_VEC);
    CHECK_EQ(cpu.next_pc, RESET_VEC + 4);
    CHECK_EQ(cpu.mmu, 1);

    /* The reset vector is in kseg1: fetched from physical 0x1FC00000. */
    tmem_reset(0);
    memset(rom, 0, sizeof rom);
    rom_put32(ROM_BASE, ADDIU(1, 0, 0x55));
    CHECK_EQ(vr4300_step(&cpu, &pbus), VR4300_OK);
    CHECK_EQ(last_bus_addr, ROM_BASE);
    CHECK_EQ(cpu.gpr[1], 0x55);
    CHECK_EQ(cpu.pc, RESET_VEC + 4);
}

/* ---- CP0 register formats -------------------------------------------------- */

static void test_cp0_register_formats(void) {
    boot(ST_KERNEL);
    /* Index: P (31) and Index 5:0 (Figure 5-11) */
    wr(VR4300_CP0_INDEX, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_INDEX), 0x8000003Fu);
    wr(VR4300_CP0_INDEX, 0x7FFFFFC0u);
    CHECK_EQ(rd(VR4300_CP0_INDEX), 0);
    /* Random: read-only; 31 after cold reset, then one less per instruction */
    boot(ST_KERNEL);
    CHECK_EQ(rd(VR4300_CP0_RANDOM), 31);
    wr(VR4300_CP0_RANDOM, 5);
    CHECK_EQ(rd(VR4300_CP0_RANDOM), 29);
    /* EntryLo0/1: bits 29:0 (Figure 5-10) */
    wr(VR4300_CP0_ENTRYLO0, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_ENTRYLO0), 0x3FFFFFFFu);
    wr(VR4300_CP0_ENTRYLO1, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_ENTRYLO1), 0x3FFFFFFFu);
    /* Context: PTEBase 63:23 writable, BadVPN2 22:4 written by hardware only */
    wr(VR4300_CP0_CONTEXT, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_CONTEXT), 0xFFFFFFFFFF800000ull);
    /* PageMask: MASK 24:13 */
    wr(VR4300_CP0_PAGEMASK, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_PAGEMASK), 0x01FFE000u);
    /* Wired: 5:0; writing it sets Random to 31 */
    wr(VR4300_CP0_WIRED, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_RANDOM), 31);
    CHECK_EQ(rd(VR4300_CP0_WIRED), 0x3F);
    /* Count: 32-bit read/write; MFC0 sign-extends, DMFC0 does not */
    cpu.count_phase = 0;
    wr(VR4300_CP0_COUNT, 0x80000001u);
    cpu.gpr[2] = 0;
    CHECK_EQ(run1(MFC0(2, VR4300_CP0_COUNT)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFF80000001ull);
    /* EntryHi: R 63:62, VPN2 39:13, ASID 7:0; Fill and 12:8 read 0 */
    wr(VR4300_CP0_ENTRYHI, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_ENTRYHI), 0xC00000FFFFFFE0FFull);
    /* Compare: read/write; writing clears IP7 */
    cpu.cp0_cause |= VR4300_CAUSE_IP7;
    wr(VR4300_CP0_COMPARE, 0x12345678u);
    CHECK_EQ(rd(VR4300_CP0_COMPARE), 0x12345678u);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_IP7, 0);
    /* Cause.IP7 is read-only to MTC0 (6.3.6: all bits except IP1, IP0) */
    cpu.cp0_cause |= VR4300_CAUSE_IP7;
    wr(VR4300_CP0_CAUSE, 0);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_IP7, VR4300_CAUSE_IP7);
    /* PRId: read-only */
    wr(VR4300_CP0_PRID, 0);
    CHECK_EQ(rd(VR4300_CP0_PRID) >> 8, 0x0B);
    /* Config: EP, BE, CU, K0 writable; EC read-only; fixed bits stay */
    wr(VR4300_CP0_CONFIG, 0);
    CHECK_EQ(rd(VR4300_CP0_CONFIG), 0x00066460u);
    wr(VR4300_CP0_CONFIG, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_CONFIG), 0x0F06E46Fu);
    /* LLAddr: 32-bit read/write */
    wr(VR4300_CP0_LLADDR, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_LLADDR), 0xFFFFFFFFu);
    /* WatchLo: PAddr0 31:3, R 1, W 0; bit 2 reads 0. WatchHi: PAddr1 3:0 */
    wr(VR4300_CP0_WATCHLO, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_WATCHLO), 0xFFFFFFFBu);
    wr(VR4300_CP0_WATCHLO, 0);
    wr(VR4300_CP0_WATCHHI, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_WATCHHI), 0xFu);
    /* XContext: PTEBase 63:33 writable; R and BadVPN2 by hardware only */
    wr(VR4300_CP0_XCONTEXT, ~0ull);
    CHECK_EQ(rd(VR4300_CP0_XCONTEXT), 0xFFFFFFFE00000000ull);
}

/* ---- TLB instructions ------------------------------------------------------- */

static void test_tlbwi_tlbr(void) { /* pp.533-534 */
    boot(ST_KERNEL);
    /* G of the entry = G(EntryLo0) AND G(EntryLo1); TLBR writes it to both */
    tlb_put(5, 0x0040202Aull, 0, lo(0x10, 3, 1, 1, 1), lo(0x20, 2, 0, 1, 0));
    cpu.cp0_entryhi = cpu.cp0_entrylo0 = cpu.cp0_entrylo1 = cpu.cp0_pagemask = 0;
    cpu.cp0_index = 5;
    CHECK_EQ(run1(TLBR), VR4300_OK);
    CHECK_EQ(cpu.cp0_entryhi, 0x0040202Aull);
    CHECK_EQ(cpu.cp0_pagemask, 0);
    CHECK_EQ(cpu.cp0_entrylo0, lo(0x10, 3, 1, 1, 0));
    CHECK_EQ(cpu.cp0_entrylo1, lo(0x20, 2, 0, 1, 0));

    tlb_put(6, 0x00600000ull, 0, lo(0x30, 0, 0, 0, 1), lo(0x31, 0, 0, 0, 1));
    cpu.cp0_index = 6;
    CHECK_EQ(run1(TLBR), VR4300_OK);
    CHECK_EQ(cpu.cp0_entrylo0, lo(0x30, 0, 0, 0, 1));
    CHECK_EQ(cpu.cp0_entrylo1, lo(0x31, 0, 0, 0, 1));

    /* EntryHi is stored "and not PageMask": 16 KB page clears bits 14:13 */
    tlb_put(7, 0x00406001ull, 0x6000, 0, 0);
    cpu.cp0_index = 7;
    CHECK_EQ(run1(TLBR), VR4300_OK);
    CHECK_EQ(cpu.cp0_entryhi, 0x00400001ull);
    CHECK_EQ(cpu.cp0_pagemask, 0x6000);

    /* Only Index 4:0 select the entry (bit 5 ignored, 5.4.1) */
    tlb_put(0x25, 0x00A00003ull, 0, lo(1, 0, 0, 1, 0), 0);
    cpu.cp0_entryhi = 0;
    cpu.cp0_index = 5;
    CHECK_EQ(run1(TLBR), VR4300_OK);
    CHECK_EQ(cpu.cp0_entryhi, 0x00A00003ull);

    /* 64-bit EntryHi: R and VPN2 39:13 round-trip */
    tlb_put(8, 0xC00000FF00002007ull, 0, 0, 0);
    cpu.cp0_entryhi = 0;
    cpu.cp0_index = 8;
    CHECK_EQ(run1(TLBR), VR4300_OK);
    CHECK_EQ(cpu.cp0_entryhi, 0xC00000FF00002007ull);

    /* TLBWI through MTC0 sequence */
    boot(ST_KERNEL);
    cpu.gpr[1] = 3;
    cpu.gpr[2] = 0x00402005;
    cpu.gpr[3] = lo(0x40, 3, 1, 1, 0);
    cpu.gpr[4] = lo(0x41, 3, 1, 1, 0);
    put(0, MTC0(1, VR4300_CP0_INDEX));
    put(1, MTC0(2, VR4300_CP0_ENTRYHI));
    put(2, MTC0(3, VR4300_CP0_ENTRYLO0));
    put(3, MTC0(4, VR4300_CP0_ENTRYLO1));
    put(4, MTC0(0, VR4300_CP0_PAGEMASK));
    put(5, TLBWI);
    for (int i = 0; i < 6; i++)
        CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.tlb[3].hi, 0x00402005ull);
    CHECK_EQ(cpu.tlb[3].lo0, lo(0x40, 3, 1, 1, 0));
    CHECK_EQ(cpu.tlb[3].lo1, lo(0x41, 3, 1, 1, 0));
    CHECK_EQ(cpu.tlb[3].g, 0);
}

static void test_random_and_tlbwr(void) { /* 5.4.2, 5.4.4, p.535 */
    boot(ST_KERNEL);
    for (unsigned i = 0; i < 32; i++)
        put(i, NOP);
    /* Decrements per instruction from 31 down to Wired (0), then back to 31 */
    for (unsigned k = 1; k <= 31; k++) {
        CHECK_EQ(step(), VR4300_OK);
        CHECK_EQ(cpu.cp0_random, 31 - k);
    }
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_random, 31);

    /* Wired = 29: range is 29..31 */
    boot(ST_KERNEL);
    cpu.gpr[1] = 29;
    put(0, MTC0(1, VR4300_CP0_WIRED));
    put(1, MFC0(2, VR4300_CP0_RANDOM));
    for (unsigned i = 2; i < 8; i++)
        put(i, NOP);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_random, 31); /* "set to the upper bound when Wired is written" */
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 31);
    CHECK_EQ(cpu.cp0_random, 30);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_random, 29);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_random, 31);

    /* TLBWR writes the entry Random points at; wired entries are never chosen */
    boot(ST_KERNEL);
    cpu.gpr[1] = 10;
    cpu.cp0_entryhi = 0x00C00009ull;
    cpu.cp0_entrylo0 = lo(0x77, 0, 1, 1, 0);
    put(0, MTC0(1, VR4300_CP0_WIRED));
    put(1, TLBWR); /* Random = 31 */
    put(2, TLBWR); /* Random = 30 */
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.tlb[31].hi, 0x00C00009ull);
    CHECK_EQ(cpu.tlb[31].lo0, lo(0x77, 0, 1, 1, 0));
    cpu.cp0_entryhi = 0x00E00009ull;
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.tlb[30].hi, 0x00E00009ull);
    for (unsigned i = 0; i < 10; i++)
        CHECK_EQ(cpu.tlb[i].hi, TLB_INIT_HI(i));
    /* 40 more TLBWRs with Wired = 10 only touch entries 10..31 */
    for (unsigned i = 0; i < 40; i++) {
        cpu.cp0_entryhi = 0x01000000ull + ((uint64_t)i << 13);
        CHECK_EQ(run1(TLBWR), VR4300_OK);
    }
    for (unsigned i = 0; i < 10; i++)
        CHECK_EQ(cpu.tlb[i].hi, TLB_INIT_HI(i));
}

static void test_tlbp(void) { /* p.532 */
    boot(ST_KERNEL);
    tlb_put(7, 0x00402010ull, 0, lo(1, 0, 0, 1, 0), lo(2, 0, 0, 1, 0));
    tlb_put(8, 0x00600003ull, 0, lo(3, 0, 0, 1, 1), lo(4, 0, 0, 1, 1)); /* global */
    tlb_put(9, 0x00800001ull, 0x6000, 0, 0);                          /* 16 KB */
    /* hit */
    cpu.cp0_entryhi = 0x00402010ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index, 7);
    /* odd page of the same pair: bit 12 is not part of VPN2 */
    cpu.cp0_entryhi = 0x00403010ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index, 7);
    /* ASID mismatch, not global: miss sets P (bit 31) */
    cpu.cp0_entryhi = 0x00402011ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index >> 31, 1);
    /* global entry ignores ASID */
    cpu.cp0_entryhi = 0x00600063ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index, 8);
    /* 16 KB entry: VPN2 compared without bits 14:13 */
    cpu.cp0_entryhi = 0x00806001ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index, 9);
    cpu.cp0_entryhi = 0x00808001ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index >> 31, 1);
    /* R (EntryHi 63:62). CONTRADICTS THE MANUAL (user-approved: follow
       hardware). The 64-bit Operation compares VPN2 and ASID only; hardware
       also compares R. History: expected a hit (index 10) with R = 0 in
       EntryHi against R = 3 in the entry. */
    tlb_put(10, 0xC000000000A00001ull, 0, 0, 0);
    cpu.cp0_entryhi = 0x0000000000A00001ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index >> 31, 1);
    cpu.cp0_entryhi = 0x4000000000A00001ull; /* R = 1: still no match */
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index >> 31, 1);
    cpu.cp0_entryhi = 0xC000000000A00001ull; /* matching R */
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index, 10);
    /* bit 39 is compared */
    cpu.cp0_entryhi = 0xC000008000A00001ull;
    CHECK_EQ(run1(TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index >> 31, 1);
}

static void test_tlb_instruction_usability(void) { /* "Coprocessor unusable exception" */
    const uint32_t ops[] = { TLBR, TLBWI, TLBWR, TLBP };
    for (unsigned i = 0; i < 4; i++) {
        boot(ST_USER);
        CHECK_EQ(vr4300_execute(&cpu, ops[i]), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_CPU);
        CHECK_EQ(cpu.exc_ce, 0);
        boot(ST_USER | VR4300_STATUS_CU0);
        CHECK_EQ(vr4300_execute(&cpu, ops[i]), VR4300_OK);
    }
    /* CP0 function 0x10 is xi (RI on the VR4300); phi codes do nothing */
    boot(ST_KERNEL);
    CHECK_EQ(vr4300_execute(&cpu, 0x42000010u), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    const uint32_t phi[] = { 0x42000000u, 0x42000003u, 0x42000007u, 0x42000009u,
                             0x42000019u, 0x42000020u, 0x4200003Fu };
    for (unsigned i = 0; i < sizeof phi / sizeof phi[0]; i++) {
        boot(ST_KERNEL);
        Vr4300 before = cpu;
        CHECK_EQ(vr4300_execute(&cpu, phi[i]), VR4300_OK);
        CHECK_EQ(memcmp(&before.tlb, &cpu.tlb, sizeof cpu.tlb), 0);
        CHECK_EQ(memcmp(&before.gpr, &cpu.gpr, sizeof cpu.gpr), 0);
        CHECK_EQ(cpu.cp0_index, before.cp0_index);
        CHECK_EQ(cpu.cp0_entryhi, before.cp0_entryhi);
        CHECK_EQ(cpu.cp0_status, before.cp0_status);
    }
}

/* ---- address translation --------------------------------------------------- */

static void test_kernel32_unmapped(void) { /* Table 5-3 */
    boot(ST_KERNEL);
    expect_pa(0xFFFFFFFF80000000ull, L, 0x00000000);  /* kseg0: va - 0x80000000 */
    expect_pa(0xFFFFFFFF80001234ull, L, 0x00001234);
    expect_pa(0xFFFFFFFF9FFFFFFFull, S, 0x1FFFFFFF);
    expect_pa(0xFFFFFFFFA0000000ull, L, 0x00000000);  /* kseg1: va - 0xA0000000 */
    expect_pa(0xFFFFFFFFA0001234ull, F, 0x00001234);
    expect_pa(0xFFFFFFFFBFFFFFFFull, S, 0x1FFFFFFF);
    /* kuseg is unmapped when ERL = 1 (pa = va) */
    boot(ST_KERNEL | VR4300_STATUS_ERL);
    expect_pa(0x00001234ull, L, 0x1234);
    expect_pa(0x7FFFFFFFull, S, 0x7FFFFFFF);
    /* ... and mapped when ERL = 0 */
    boot(ST_KERNEL);
    expect_fault(0x00001234ull, L, TLBL, 1);
    /* ksseg, kseg3 are mapped */
    expect_fault(0xFFFFFFFFC0000000ull, L, TLBL, 1);
    expect_fault(0xFFFFFFFFDFFFFFFCull, S, TLBS, 1);
    expect_fault(0xFFFFFFFFE0000000ull, F, TLBL, 1);
    expect_fault(0xFFFFFFFFFFFFFFFCull, L, TLBL, 1);
    /* The bus sees the physical address */
    tmem_put32(0x2000, 0xCAFEF00Du);
    cpu.gpr[1] = 0xFFFFFFFFA0002000ull;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFFCAFEF00Dull);
    CHECK_EQ(last_bus_addr, 0x2000);
}

static void test_tlb_mapping_32(void) { /* 5.4.9, Figure 5-19 */
    boot(ST_KERNEL);
    cpu.cp0_entryhi = 1; /* current ASID 1 */
    tlb_put(0, 0x00402001ull, 0, lo(0x10, 3, 1, 1, 0), lo(0x20, 3, 0, 1, 0));
    expect_pa(0x00402000ull, L, 0x10000);
    expect_pa(0x00402004ull, S, 0x10004);
    expect_pa(0x00402FFFull, F, 0x10FFF);
    expect_pa(0x00403000ull, L, 0x20000); /* odd page */
    expect_pa(0x00403FFCull, L, 0x20FFC);
    expect_fault(0x00404000ull, L, TLBL, 1); /* next pair: miss */
    expect_fault(0x00401FFCull, L, TLBL, 1);

    /* Mod: store to a valid, non-dirty page; Context/XContext/EntryHi set */
    cpu.cp0_context = 0x12800000ull;
    cpu.cp0_xcontext = 0x0000000200000000ull;
    expect_fault(0x00403FFCull, S, MOD, 0);
    CHECK_EQ(cpu.cp0_entryhi, 0x00402001ull);           /* VPN2 of va, ASID kept */
    CHECK_EQ(cpu.cp0_context, 0x12800000ull | (0x201u << 4)); /* BadVPN2 = va 31:13 */
    CHECK_EQ(cpu.cp0_xcontext, 0x0000000200000000ull | (0x201u << 4));

    /* ASID: another process misses; a global entry matches any ASID */
    cpu.cp0_entryhi = 2;
    expect_fault(0x00402000ull, L, TLBL, 1);
    CHECK_EQ(cpu.cp0_entryhi, 0x00402002ull);
    tlb_put(1, 0x00402005ull, 0, lo(0x30, 0, 1, 1, 1), lo(0x31, 0, 1, 1, 1));
    expect_pa(0x00402008ull, L, 0x30008);
    cpu.cp0_entryhi = 0x77;
    expect_pa(0x00403008ull, L, 0x31008);
    /* Global needs G in both EntryLo registers */
    tlb_put(1, 0x00402005ull, 0, lo(0x30, 0, 1, 1, 1), lo(0x31, 0, 1, 1, 0));
    expect_fault(0x00402008ull, L, TLBL, 1);

    /* Invalid (V = 0): TLBL/TLBS, not a refill; V is checked before D */
    boot(ST_KERNEL);
    tlb_put(2, 0x00600000ull, 0, lo(0x10, 0, 1, 0, 0), lo(0x11, 0, 0, 0, 0));
    expect_fault(0x00600000ull, L, TLBL, 0);
    expect_fault(0x00600000ull, F, TLBL, 0);
    expect_fault(0x00601000ull, S, TLBS, 0);
    CHECK_EQ(cpu.cp0_entryhi, 0x00600000ull);
    /* Store miss is TLBS */
    expect_fault(0x00700000ull, S, TLBS, 1);
    CHECK_EQ(cpu.cp0_context & 0x7FFFF0u, 0x380u << 4);

    /* kseg3 entry, written as a sign-extended 32-bit EntryHi */
    tlb_put(3, 0xFFFFFFFFE0000000ull, 0, lo(0x15, 0, 1, 1, 0), 0);
    expect_pa(0xFFFFFFFFE0000ABCull, L, 0x15ABC);

    /* More than one matching entry sets TS (5.1) */
    boot(ST_KERNEL);
    tlb_put(4, 0x00900000ull, 0, lo(1, 0, 1, 1, 0), 0);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_TS, 0);
    tlb_put(5, 0x00900000ull, 0, lo(2, 0, 1, 1, 0), 0);
    uint64_t pa;
    (void)vr4300_translate(&cpu, 0x00900000ull, L, &pa);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_TS, VR4300_STATUS_TS);
    wr(VR4300_CP0_STATUS, 0); /* TS is read-only */
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_TS, VR4300_STATUS_TS);
}

static void test_page_sizes(void) { /* Table 5-7 */
    static const uint32_t masks[7] = { 0x0000000, 0x0006000, 0x001E000, 0x007E000,
                                       0x01FE000, 0x07FE000, 0x1FFE000 };
    for (unsigned i = 0; i < 7; i++) {
        uint64_t size = 0x1000ull << (2 * i); /* 4K, 16K, 64K, 256K, 1M, 4M, 16M */
        uint64_t base = 0x04000000ull;        /* aligned to every page pair size */
        uint32_t pfn0 = 0x08000000u >> 12, pfn1 = 0x0A000000u >> 12;
        boot(ST_KERNEL);
        tlb_put(0, base, masks[i], lo(pfn0, 0, 1, 1, 0), lo(pfn1, 0, 1, 1, 0));
        expect_pa(base, L, 0x08000000u);
        expect_pa(base + size - 1, L, 0x08000000u + size - 1);
        expect_pa(base + size, L, 0x0A000000u);
        expect_pa(base + 2 * size - 4, S, 0x0A000000u + size - 4); /* odd page, offset size-4 */
        expect_fault(base + 2 * size, L, TLBL, 1);
        expect_fault(base - 4, L, TLBL, 1);
        /* TLBR returns the mask */
        cpu.cp0_index = 0;
        CHECK_EQ(run1(TLBR), VR4300_OK);
        CHECK_EQ(cpu.cp0_pagemask, masks[i]);
    }
}

static void test_kernel64_segments(void) { /* Table 5-4, Table 5-5 */
    boot(ST_KERNEL | VR4300_STATUS_KX);
    /* xkphys: PA = va 31:0; bits 58:32 must be zero */
    expect_pa(0x8000000000001000ull, L, 0x1000);
    expect_pa(0x9000000012345678ull, L, 0x12345678);  /* uncached space (2) */
    expect_pa(0xB8000000FFFFFFFCull, S, 0xFFFFFFFC);
    expect_pa(0x8800000000000000ull, F, 0);
    expect_fault(0x8000000100000000ull, L, ADEL, 0);
    expect_fault(0x8400000000000000ull, S, ADES, 0);
    expect_fault(0x87FFFFFF00000000ull, L, ADEL, 0);
    /* ckseg0 / ckseg1 */
    expect_pa(0xFFFFFFFF80001000ull, L, 0x1000);
    expect_pa(0xFFFFFFFFA0002000ull, L, 0x2000);
    /* xkseg 0xC000000000000000..0xC00000FF7FFFFFFF, cksseg, ckseg3 mapped */
    expect_fault(0xC000000000000000ull, L, TLBL, 1);
    CHECK_EQ(cpu.cp0_entryhi, 0xC000000000000000ull);
    CHECK_EQ(cpu.cp0_xcontext, 3ull << 31); /* R = 11, BadVPN2 = 0 */
    expect_fault(0xC00000FF7FFFE000ull, S, TLBS, 1);
    expect_fault(0xC00000FF80000000ull, L, ADEL, 0);
    expect_fault(0xC000010000000000ull, S, ADES, 0);
    expect_fault(0xFFFFFFFF7FFFFFFCull, L, ADEL, 0);
    expect_fault(0xFFFFFFFFC0000000ull, L, TLBL, 1);
    expect_fault(0xFFFFFFFFE0000000ull, L, TLBL, 1);
    /* xkuseg, xksseg: 1 TB each */
    expect_fault(0x000000FFFFFFE000ull, L, TLBL, 1);
    expect_fault(0x0000010000000000ull, L, ADEL, 0);
    expect_fault(0x400000FFFFFFE000ull, L, TLBL, 1);
    expect_fault(0x4000010000000000ull, S, ADES, 0);
    /* XContext / EntryHi for an xksseg miss */
    cpu.cp0_entryhi = 9;
    cpu.cp0_xcontext = 0xFFFFFFFE00000000ull;
    expect_fault(0x4000001000002000ull, L, TLBL, 1);
    CHECK_EQ(cpu.cp0_entryhi, 0x4000001000002009ull);
    CHECK_EQ(cpu.cp0_xcontext,
             0xFFFFFFFE00000000ull | (1ull << 31) | ((0x1000002000ull >> 13) << 4));
    CHECK_EQ(cpu.cp0_context & 0x7FFFF0u, 1u << 4); /* va 31:13 = 1 */

    /* 64-bit TLB hit: R is part of the match during translation */
    cpu.cp0_entryhi = 9;
    tlb_put(0, 0x4000001234560009ull, 0, lo(0x300, 0, 1, 1, 0), 0);
    expect_pa(0x4000001234560010ull, L, 0x300010);
    expect_fault(0x0000001234560010ull, L, TLBL, 1);
    /* ERL = 1: the first 2 GB of xkuseg are unmapped */
    boot(ST_KERNEL | VR4300_STATUS_KX | VR4300_STATUS_ERL);
    expect_pa(0x0000000000001234ull, L, 0x1234);
    expect_pa(0x000000007FFFFFFFull, L, 0x7FFFFFFF);
}

static void test_user_supervisor_segments(void) { /* Tables 5-1, 5-2; 6.4.7 */
    /* 32-bit User: useg only */
    boot(ST_USER);
    expect_fault(0x7FFFF000ull, L, TLBL, 1);
    expect_fault(0x00000000ull, S, TLBS, 1);
    expect_fault(0xFFFFFFFF80000000ull, L, ADEL, 0);
    expect_fault(0xFFFFFFFF80000000ull, S, ADES, 0);
    expect_fault(0xFFFFFFFFA0000000ull, F, ADEL, 0);
    expect_fault(0xFFFFFFFFC0000000ull, L, ADEL, 0);
    expect_fault(0xFFFFFFFFE0000000ull, L, ADEL, 0);
    /* 32-bit Supervisor: suseg and sseg */
    boot(ST_SUPERVISOR);
    expect_fault(0x00001000ull, L, TLBL, 1);
    expect_fault(0xFFFFFFFFC0000000ull, L, TLBL, 1);
    expect_fault(0xFFFFFFFFDFFFF000ull, S, TLBS, 1);
    expect_fault(0xFFFFFFFFE0000000ull, L, ADEL, 0);
    expect_fault(0xFFFFFFFF80000000ull, L, ADEL, 0);
    expect_fault(0xFFFFFFFFA0000000ull, S, ADES, 0);
    /* 64-bit User: xuseg 0..0x000000FFFFFFFFFF */
    boot(ST_USER | VR4300_STATUS_UX);
    expect_fault(0x000000FFFFFFF000ull, L, TLBL, 1);
    expect_fault(0x0000010000000000ull, L, ADEL, 0);
    expect_fault(0x4000000000000000ull, L, ADEL, 0);
    expect_fault(0x9000000000000000ull, L, ADEL, 0); /* xkphys */
    expect_fault(0xFFFFFFFF80000000ull, S, ADES, 0);
    expect_fault(0xFFFFFFFFC0000000ull, L, ADEL, 0);
    /* 64-bit Supervisor: xsuseg, xsseg, csseg */
    boot(ST_SUPERVISOR | VR4300_STATUS_SX);
    expect_fault(0x0000000000000000ull, L, TLBL, 1);
    expect_fault(0x4000000000000000ull, L, TLBL, 1);
    expect_fault(0x400000FFFFFFF000ull, S, TLBS, 1);
    expect_fault(0x4000010000000000ull, L, ADEL, 0);
    expect_fault(0x8000000000000000ull, L, ADEL, 0);
    expect_fault(0xC000000000000000ull, L, ADEL, 0);
    expect_fault(0xFFFFFFFFC0000000ull, L, TLBL, 1);
    expect_fault(0xFFFFFFFFDFFFF000ull, L, TLBL, 1);
    expect_fault(0xFFFFFFFFE0000000ull, L, ADEL, 0);
    expect_fault(0xFFFFFFFF80000000ull, L, ADEL, 0);

    /* User-mode load from kseg0: AdEL, BadVAddr, register unchanged */
    boot(ST_USER);
    cpu.gpr[1] = 0xFFFFFFFF80000010ull;
    cpu.gpr[2] = 0x1234;
    cpu.cur_pc = 0x00400000;
    CHECK_EQ(vr4300_execute(&cpu, LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, ADEL);
    CHECK_EQ(cpu.bad_vaddr, 0xFFFFFFFF80000010ull);
    CHECK_EQ(cpu.gpr[2], 0x1234);
    CHECK_EQ(vr4300_execute(&cpu, SW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, ADES);
    /* Misalignment is still reported (also an address error) */
    cpu.gpr[1] = 0x00000002;
    CHECK_EQ(vr4300_execute(&cpu, LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, ADEL);
    CHECK_EQ(cpu.bad_vaddr, 2);
}

/* ---- TLB exception processing ----------------------------------------------- */

static void test_tlb_exception_vectors(void) { /* 6.4.8, Figure 6-15 */
    /* Miss with EXL = 0: TLB refill vector 0x80000000 */
    boot(ST_KERNEL);
    cpu.cp0_entryhi = 0x42;
    cpu.gpr[1] = 0x00800000;
    CHECK_EQ(run1(LW(2, 1, 4)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), TLBL);
    CHECK_EQ(cpu.cp0_epc, PROG);
    CHECK_EQ(cpu.pc, VEC_REFILL);
    CHECK_EQ(cpu.bad_vaddr, 0x00800004);
    CHECK_EQ(cpu.cp0_entryhi, 0x00800042ull);
    CHECK_EQ(cpu.cp0_context, 0x400u << 4);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_EXL, VR4300_STATUS_EXL);
    /* store miss */
    boot(ST_KERNEL);
    cpu.gpr[1] = 0x00800000;
    CHECK_EQ(run1(SW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), TLBS);
    CHECK_EQ(cpu.pc, VEC_REFILL);
    /* Miss with EXL = 1: general vector, EPC unchanged */
    boot(ST_KERNEL | VR4300_STATUS_EXL);
    cpu.cp0_epc = 0x1111;
    cpu.gpr[1] = 0x00800000;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.pc, VEC_GENERAL);
    CHECK_EQ(cpu.cp0_epc, 0x1111);
    CHECK_EQ(cpu.bad_vaddr, 0x00800000);
    /* BEV = 1: 0xBFC00200 + offset */
    boot(ST_KERNEL | VR4300_STATUS_BEV);
    cpu.gpr[1] = 0x00800000;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.pc, 0xFFFFFFFFBFC00200ull);
    /* 64-bit addressing: XTLB refill vector 0x080 */
    boot(ST_KERNEL | VR4300_STATUS_KX);
    cpu.gpr[1] = 0x0000001000000000ull;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), TLBL);
    CHECK_EQ(cpu.pc, VEC_XREFILL);
    CHECK_EQ(cpu.cp0_xcontext, (0x1000000000ull >> 13) << 4);
    boot(ST_KERNEL | VR4300_STATUS_KX | VR4300_STATUS_BEV);
    cpu.gpr[1] = 0x0000001000000000ull;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.pc, 0xFFFFFFFFBFC00280ull);
    /* User mode with UX = 1 uses the XTLB vector too */
    boot(ST_USER | VR4300_STATUS_UX);
    cpu.gpr[1] = 0x0000000000800000ull;
    cpu.cur_pc = 0x1000;
    CHECK_EQ(vr4300_execute(&cpu, LW(2, 1, 0)), VR4300_EXCEPTION);
    cpu.pc = 0x1000;
    cpu.in_delay_slot = 0;
    vr4300_take_exception(&cpu);
    CHECK_EQ(cpu.pc, VEC_XREFILL);
    /* Invalid and Mod use the general vector */
    boot(ST_KERNEL);
    tlb_put(0, 0x00800000ull, 0, lo(0x10, 0, 0, 0, 0), lo(0x11, 0, 0, 1, 0));
    cpu.gpr[1] = 0x00800000;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), TLBL);
    CHECK_EQ(cpu.pc, VEC_GENERAL);
    boot(ST_KERNEL);
    tlb_put(0, 0x00800000ull, 0, lo(0x10, 0, 0, 0, 0), lo(0x11, 0, 0, 1, 0));
    cpu.gpr[1] = 0x00801000;
    CHECK_EQ(run1(SW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), MOD);
    CHECK_EQ(cpu.pc, VEC_GENERAL);
    CHECK_EQ(cpu.cp0_epc, PROG);
    /* Address error: general vector */
    boot(ST_KERNEL);
    cpu.gpr[1] = 0x00800002;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), ADEL);
    CHECK_EQ(cpu.pc, VEC_GENERAL);

    /* Miss in a branch delay slot: EPC = branch, BD = 1, refill vector */
    boot(ST_KERNEL);
    cpu.gpr[1] = 0x00800000;
    put(0, BEQ(0, 0, 0x10));
    put(1, LW(2, 1, 0));
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_epc, PROG);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, VR4300_CAUSE_BD);
    CHECK_EQ(cpu.pc, VEC_REFILL);
}

static void test_fetch_translation(void) {
    /* Fetch through the TLB from physical memory */
    boot(ST_KERNEL);
    tlb_put(0, 0x00400000ull, 0, lo(0x3, 0, 0, 1, 1), lo(0x4, 0, 0, 1, 1));
    tmem_put32(0x3000, ADDIU(5, 0, 0x77));
    tmem_put32(0x4000, ADDIU(6, 0, 0x66));
    vr4300_set_pc(&cpu, 0x00400000);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.gpr[5], 0x77);
    CHECK_EQ(last_bus_addr, 0x3000);
    vr4300_set_pc(&cpu, 0x00401000);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.gpr[6], 0x66);
    /* Fetch miss: TLBL, EPC = BadVAddr = PC, refill vector */
    vr4300_set_pc(&cpu, 0x00500000);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), TLBL);
    CHECK_EQ(cpu.cp0_epc, 0x00500000);
    CHECK_EQ(cpu.bad_vaddr, 0x00500000);
    CHECK_EQ(cpu.pc, VEC_REFILL);
    /* Fetch from an invalid page: TLBL via the general vector */
    boot(ST_KERNEL);
    tlb_put(0, 0x00400000ull, 0, lo(0x3, 0, 0, 0, 1), lo(0x4, 0, 0, 0, 1));
    vr4300_set_pc(&cpu, 0x00400004);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), TLBL);
    CHECK_EQ(cpu.pc, VEC_GENERAL);
    /* User-mode fetch from kseg0: AdEL with BadVAddr = PC */
    boot(ST_USER);
    vr4300_set_pc(&cpu, PROG);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), ADEL);
    CHECK_EQ(cpu.bad_vaddr, PROG);
    CHECK_EQ(cpu.cp0_epc, PROG);
    CHECK_EQ(cpu.pc, VEC_GENERAL);
}

/* A user program misses in the TLB; the refill handler loads the entry with
   TLBWR and returns with ERET; the load is re-executed and succeeds. */
static void test_tlb_refill_round_trip(void) {
    boot(ST_USER);
    /* Wired entry 0: user code at 0x00400000 -> physical 0x3000 */
    tlb_put(0, 0x00400000ull, 0, lo(0x3, 0, 0, 1, 1), lo(0x4, 0, 0, 1, 1));
    cpu.cp0_wired = 1;
    tmem_put32(0x3000, LW(2, 1, 0));
    tmem_put32(0x3004, ADDIU(3, 2, 1));
    tmem_put32(0x10008, 0x11223344u);
    /* Refill handler at 0x80000000 (physical 0) */
    tmem_put32(0x00, ADDIU(K0, 0, (uint16_t)lo(0x10, 0, 1, 1, 0)));
    tmem_put32(0x04, MTC0(K0, VR4300_CP0_ENTRYLO0));
    tmem_put32(0x08, ADDIU(K1, 0, (uint16_t)lo(0x11, 0, 1, 1, 0)));
    tmem_put32(0x0C, MTC0(K1, VR4300_CP0_ENTRYLO1));
    tmem_put32(0x10, TLBWR);
    tmem_put32(0x14, ERET);
    cpu.gpr[1] = 0x00800008;
    vr4300_set_pc(&cpu, 0x00400000);

    CHECK_EQ(step(), VR4300_EXCEPTION); /* LW misses */
    CHECK_EQ(cpu.pc, VEC_REFILL);
    CHECK_EQ(cpu.cp0_entryhi, 0x00800000ull);
    for (int i = 0; i < 6; i++)
        CHECK_EQ(step(), VR4300_OK); /* handler */
    CHECK_EQ(cpu.pc, 0x00400000);
    CHECK_EQ(cpu.cp0_status, ST_USER); /* EXL cleared by ERET */
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x11223344);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 0x11223345);
    /* The new entry is not a wired one, and TLBP finds it */
    cpu.cp0_status = ST_KERNEL;
    cpu.cp0_entryhi = 0x00800000ull;
    CHECK_EQ(vr4300_execute(&cpu, TLBP), VR4300_OK);
    CHECK_EQ(cpu.cp0_index >> 31, 0);
    CHECK_EQ(cpu.cp0_index >= 1 && cpu.cp0_index <= 31, 1);
    CHECK_EQ(cpu.tlb[cpu.cp0_index].lo0, lo(0x10, 0, 1, 1, 0));
}


/* NOT FROM THE MANUAL (manual silent: 6.4.7 names only BadVAddr). Hardware
   loads Context, XContext and EntryHi from the bad address on every Address
   Error exception, as for a TLB exception; ASID is kept
   (nemu64-test address_error_exception/mod.rs, tlb64/exceptions.rs). */
static void check_adr_regs(uint64_t va, unsigned code) {
    CHECK_EQ(exc_code_of(cpu.cp0_cause), code);
    CHECK_EQ(cpu.bad_vaddr, va);
    uint64_t vpn = (va >> 13) & 0x7FFFFFFull, r = va >> 62;
    CHECK_EQ(cpu.cp0_context, 0xFFFFFFFFFF800000ull | ((vpn & 0x7FFFFu) << 4)); /* PTEBase kept */
    CHECK_EQ(cpu.cp0_xcontext & 0x1FFFFFFFFull, (vpn << 4) | (r << 31));
    CHECK_EQ(cpu.cp0_entryhi, (vpn << 13) | (r << 62) | 0x5Au); /* ASID 0x5A kept */
}

static void adr_setup(uint32_t status) {
    boot(status);
    cpu.cp0_context = 0xFFFFFFFFFF800000ull;
    cpu.cp0_xcontext = 0;
    cpu.cp0_entryhi = 0x5A;
}

static void test_address_error_context_not_from_manual(void) {
    /* unaligned LW / SW (nemu64: Context 0x403ff0 for VA 0x807FE002-ish) */
    adr_setup(ST_KERNEL);
    cpu.gpr[1] = 0xFFFFFFFF807FE002ull;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    check_adr_regs(0xFFFFFFFF807FE002ull, ADEL);
    CHECK_EQ(cpu.cp0_context & 0x7FFFF0u, 0x403FF0u); /* the triage example */
    adr_setup(ST_KERNEL);
    cpu.gpr[1] = 0xFFFFFFFF80012341ull;
    CHECK_EQ(run1(SW(2, 1, 0)), VR4300_EXCEPTION);
    check_adr_regs(0xFFFFFFFF80012341ull, ADES);
    /* unaligned fetch (jump to an odd address) */
    adr_setup(ST_KERNEL);
    cpu.gpr[1] = 0xFFFFFFFF80024682ull;
    put(0, enc_r(0x08, 1, 0, 0, 0)); /* JR r1 */
    put(1, NOP);
    vr4300_set_pc(&cpu, PROG);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    check_adr_regs(0xFFFFFFFF80024682ull, ADEL);
    /* segment errors in 64-bit addressing mode (nemu64 tlb64/exceptions.rs) */
    static const uint64_t bad[] = { 0x0000010000020FF4ull, 0x4000010000020FF4ull,
                                    0xC00000FF80000000ull, 0xC00000FFFFFFFFF4ull,
                                    0xC000010000020FF4ull };
    for (unsigned i = 0; i < 5; i++) {
        adr_setup(ST_KERNEL | VR4300_STATUS_KX);
        cpu.gpr[1] = bad[i];
        CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
        check_adr_regs(bad[i], ADEL);
    }
    /* unaligned in 64-bit mode: XContext R and VPN2(39:13) */
    adr_setup(ST_KERNEL | VR4300_STATUS_KX);
    cpu.gpr[1] = 0x400000FFFFFFFFFBull;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    check_adr_regs(0x400000FFFFFFFFFBull, ADEL);
    CHECK_EQ(cpu.cp0_xcontext & 0x1FFFFFFFFull, 0x80000000ull | 0x7FFFFFF0ull);
}

/* NOT FROM THE MANUAL: CACHE with an address not word-aligned raises AdEL
   (nemu64-test "Unaligned CACHE (data/instruction) address"). */
static void test_cache_alignment_not_from_manual(void) {
    static const unsigned ops[2] = { 0x01, 0x00 }; /* Data / Instr Index (Writeback) Invalidate */
    for (unsigned k = 0; k < 2; k++) {
        adr_setup(ST_KERNEL);
        uint32_t cache = (0x2Fu << 26) | (1u << 21) | (ops[k] << 16);
        cpu.gpr[1] = 0xFFFFFFFF80010000ull;
        CHECK_EQ(run1(cache), VR4300_OK);
        cpu.gpr[1] = 0xFFFFFFFF80010004ull; /* word aligned: fine */
        CHECK_EQ(run1(cache), VR4300_OK);
        cpu.gpr[1] = 0xFFFFFFFF80010002ull;
        CHECK_EQ(run1(cache), VR4300_EXCEPTION);
        check_adr_regs(0xFFFFFFFF80010002ull, ADEL);
        CHECK_EQ(cpu.cp0_epc, PROG);
    }
}


/* Wired > 31 (manual: Random lies in [Wired, 31], which is empty here).
   NOT FROM THE MANUAL: hardware counts down modulo 64 and reloads 31 on
   reaching Wired (nemu64-test "Wired OOB/Random": 0..63 is seen). */
static void test_random_wired_above_31_not_from_manual(void) {
    boot(ST_KERNEL);
    for (unsigned i = 0; i < 64; i++)
        put(i, NOP);
    cpu.cp0_wired = 40;
    cpu.cp0_random = 31;
    unsigned seen[64] = { 0 };
    for (unsigned k = 0; k < 100; k++) {
        vr4300_set_pc(&cpu, PROG);
        CHECK_EQ(step(), VR4300_OK);
        seen[cpu.cp0_random]++;
    }
    for (unsigned v = 0; v < 64; v++)
        CHECK_EQ(seen[v] != 0, v < 32 || v >= 40); /* 31..0, 63..40, then 31 */
    /* sequence detail: 0 -> 63, 40 -> 31 */
    cpu.cp0_random = 0;
    vr4300_set_pc(&cpu, PROG);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_random, 63);
    cpu.cp0_random = 40;
    vr4300_set_pc(&cpu, PROG);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_random, 31);
}

/* NOT FROM THE MANUAL: the TLB keeps the upper bit of each PageMask bit
   pair, and EntryLo bits 25:1 (+G). nemu64-test tlb/mod.rs vectors. */
static void test_tlb_stored_bits_not_from_manual(void) {
    static const uint32_t pm[][2] = {
        { 0x0000u << 13, 0x0000u << 13 }, { 0x0003u << 13, 0x0003u << 13 },
        { 0x00FFu << 13, 0x00FFu << 13 }, { 0x0FFFu << 13, 0x0FFFu << 13 },
        { 0x0001u << 13, 0 },              { 0x0007u << 13, 0x0003u << 13 },
        { 0x00FFu << 13 | (1u << 21), 0x00FFu << 13 }, /* 0x1FF -> 0xFF */
        { 0x0002u << 13, 0x0003u << 13 }, { 0x0004u << 13, 0 },
        { 0x0008u << 13, 0x000Cu << 13 }, { 0x0020u << 13, 0x0030u << 13 },
        { 0x0C69u << 13, 0x0C3Cu << 13 }, /* 0b00_11_00_01_10_10_01 */
        { 0x017FC000u, 0x01FFE000u },
    };
    boot(ST_KERNEL);
    for (unsigned i = 0; i < sizeof pm / sizeof pm[0]; i++) {
        cpu.cp0_pagemask = pm[i][0] & 0x01FFE000u;
        cpu.cp0_entryhi = 0;
        cpu.cp0_index = i;
        CHECK_EQ(run1(TLBWI), VR4300_OK);
        cpu.cp0_pagemask = 0x12345678u;
        CHECK_EQ(run1(TLBR), VR4300_OK);
        CHECK_EQ(cpu.cp0_pagemask, pm[i][1]);
    }
    /* EntryLo: (lo0 written, lo0 read, lo1 written, lo1 read) */
    static const uint32_t el[][4] = {
        { 0x3FFFFFFFu, 0x03FFFFFEu, 0, 0 },
        { 0, 0, 0x3FFFFFFFu, 0x03FFFFFEu },
        { 0x3FFFFFFFu, 0x03FFFFFFu, 0x3FFFFFFFu, 0x03FFFFFFu },
    };
    for (unsigned i = 0; i < 3; i++) {
        cpu.cp0_pagemask = 0;
        cpu.cp0_entryhi = 0xC00000FFFFFFE0FFull;
        cpu.cp0_entrylo0 = el[i][0];
        cpu.cp0_entrylo1 = el[i][2];
        cpu.cp0_index = 3;
        CHECK_EQ(run1(TLBWI), VR4300_OK);
        cpu.cp0_entrylo0 = cpu.cp0_entrylo1 = 0x11111111u;
        cpu.cp0_entryhi = 0;
        CHECK_EQ(run1(TLBR), VR4300_OK);
        CHECK_EQ(cpu.cp0_entrylo0, el[i][1]);
        CHECK_EQ(cpu.cp0_entrylo1, el[i][3]);
        CHECK_EQ(cpu.cp0_entryhi, 0xC00000FFFFFFE0FFull);
    }
    /* 16 KB: VPN2 bits 14:13 read back 0 */
    cpu.cp0_pagemask = 0x6000;
    cpu.cp0_entryhi = 0xFFFFE0FFull;
    CHECK_EQ(run1(TLBWI), VR4300_OK);
    CHECK_EQ(run1(TLBR), VR4300_OK);
    CHECK_EQ(cpu.cp0_entryhi, 0xFFFF80FFull);
}

/* Unused CP0 registers 7, 21-25, 31. NOT FROM THE MANUAL: they read back the
   last value written to any CP0 register (nemu64-test "Unused COP0
   Registers (with extra mtc0)"). */
static void test_unused_cop0_latch_not_from_manual(void) {
    static const unsigned unused[] = { 7, 21, 22, 23, 24, 25, 31 };
    boot(ST_KERNEL);
    for (unsigned i = 0; i < 7; i++) {
        wr(unused[i], 0x13171A1Eu);
        CHECK_EQ(rd(unused[i]), 0x13171A1Eu);
        wr(VR4300_CP0_COMPARE, 0x8BADF00Du);
        cpu.gpr[2] = 0;
        CHECK_EQ(run1(MFC0(2, unused[i])), VR4300_OK);
        CHECK_EQ(cpu.gpr[2], 0xFFFFFFFF8BADF00Dull); /* MFC0 sign-extends */
        wr(VR4300_CP0_EPC, 0x0123456789ABCDEFull);    /* DMTC0: 64-bit latch */
        CHECK_EQ(rd(unused[i]), 0x0123456789ABCDEFull);
        wr(VR4300_CP0_RANDOM, 0x55);                   /* even a read-only one */
        CHECK_EQ(rd(unused[i]), 0x55);
    }
    CHECK_EQ(rd(VR4300_CP0_COMPARE), 0x8BADF00Du); /* real registers unaffected */
}

/* TagLo, TagHi (5.4.8, Figure 5-18), PErr (Figure 6-11), CacheErr (Figure
   6-12). From the manual: RFU bits read 0, CacheErr is read-only. nemu64-test
   agrees for TagHi (0), PErr (mask 0xFF), CacheErr (0). TagLo: CONTRADICTS
   THE MANUAL (user-approved: follow hardware): all 32 bits are kept
   (nemu64-test "TagLo (masking)"). History: expected
   vals[i] & 0x0FFFFFC0u (PTagLo 27:8, PState 7:6). */
static void test_tag_perr_cacheerr(void) {
    static const uint64_t vals[] = { 0xF123456789ABCDEFull, ~0ull, 0xFFFFFFFFull, 0x1FFFFFFFFull, 0 };
    boot(ST_KERNEL);
    for (unsigned i = 0; i < 5; i++) {
        wr(28, vals[i]);
        CHECK_EQ(rd(28), (uint32_t)vals[i]); /* all 32 bits (read with DMFC0) */
        wr(29, vals[i]);
        CHECK_EQ(rd(29), 0);
        wr(26, vals[i]);
        CHECK_EQ(rd(26), vals[i] & 0xFFu);
        wr(27, vals[i]);
        CHECK_EQ(rd(27), 0);
    }
}

/* PRId: Imp 0x0B from the manual; Rev 0x22 is NOT FROM THE MANUAL (hardware;
   nemu64-test "ProcessorRevisionID (masking)" accepts 0x0B22 or 0x0B10). */
static void test_prid_not_from_manual(void) {
    boot(ST_KERNEL);
    CHECK_EQ(rd(VR4300_CP0_PRID), 0x0B22u);
    wr(VR4300_CP0_PRID, 0xFFFFFFFFu);
    CHECK_EQ(rd(VR4300_CP0_PRID), 0x0B22u);
}

/* CFC0, CTC0, BC0 (rs 2, 6, 8): COPz encodings in Figure 16-1, no CP0
   operation defined. NOT FROM THE MANUAL: inert on hardware, no exception
   (nemu64-test "COP0 CFC0/CTC0/BC0 are recognised (no RI)"). */
static void test_cop0_cf_ct_bc_inert_not_from_manual(void) {
    static const unsigned rs[3] = { 2, 6, 8 };
    for (unsigned i = 0; i < 3; i++)
        for (unsigned rt = 0; rt < 4; rt++) {
            boot(ST_KERNEL);
            for (unsigned r = 1; r < 32; r++)
                cpu.gpr[r] = 0x1000 + r;
            uint32_t st = cpu.cp0_status, ca = cpu.cp0_cause;
            CHECK_EQ(run1(cop0(rs[i], rt, 5) | 0x10u), VR4300_OK);
            CHECK_EQ(cpu.gpr[rt], rt ? 0x1000u + rt : 0);
            CHECK_EQ(cpu.gpr[5], 0x1005u);
            CHECK_EQ(cpu.cp0_status, st);
            CHECK_EQ(cpu.cp0_cause, ca);
            CHECK_EQ(cpu.pc, PROG + 4);
            CHECK_EQ(cpu.next_pc, PROG + 8); /* BC0: no branch (offset 0x2810 words) */
            CHECK_EQ(cpu.next_in_delay_slot, 0);
        }
}

/* ---- Watch, LLAddr ---------------------------------------------------------- */

static void test_watch(void) { /* 6.4.17, 6.3.8 */
    boot(ST_KERNEL);
    cpu.cp0_watchlo = 0x00010000u | 2u; /* R */
    cpu.gpr[1] = KSEG0 + 0x10004;
    cpu.gpr[2] = 0x55;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_WATCH);
    CHECK_EQ(cpu.gpr[2], 0x55);
    CHECK_EQ(cpu.cp0_epc, PROG);
    CHECK_EQ(cpu.pc, VEC_GENERAL);
    /* any byte of the doubleword */
    boot(ST_KERNEL);
    cpu.cp0_watchlo = 0x00010000u | 2u;
    cpu.gpr[1] = KSEG0 + 0x10007;
    CHECK_EQ(run1(LB(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_WATCH);
    /* next doubleword: no */
    boot(ST_KERNEL);
    cpu.cp0_watchlo = 0x00010000u | 2u;
    cpu.gpr[1] = KSEG0 + 0x10008;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_OK);
    /* R only: stores do not trigger */
    cpu.gpr[1] = KSEG0 + 0x10000;
    CHECK_EQ(run1(SW(2, 1, 0)), VR4300_OK);
    /* W: stores trigger, loads do not */
    cpu.cp0_watchlo = 0x00010000u | 1u;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_OK);
    CHECK_EQ(run1(SW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_WATCH);
    /* uses the physical address: kseg1 alias of the same location */
    boot(ST_KERNEL);
    cpu.cp0_watchlo = 0x00010000u | 3u;
    cpu.gpr[1] = 0xFFFFFFFFA0010000ull;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_WATCH);
    /* masked while EXL = 1 */
    boot(ST_KERNEL | VR4300_STATUS_EXL);
    cpu.cp0_watchlo = 0x00010000u | 3u;
    tmem_put32(0x10000, 0xABCD);
    cpu.gpr[1] = KSEG0 + 0x10000;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xABCD);
    /* Priority: address error and TLB modification come before Watch */
    boot(ST_KERNEL);
    cpu.cp0_watchlo = 0x00010000u | 3u;
    cpu.gpr[1] = KSEG0 + 0x10002;
    CHECK_EQ(run1(LW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), ADEL);
    boot(ST_KERNEL);
    cpu.cp0_watchlo = 0x00010000u | 3u;
    tlb_put(0, 0x00800000ull, 0, lo(0x10, 0, 0, 1, 0), 0);
    cpu.gpr[1] = 0x00800000;
    CHECK_EQ(run1(SW(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), MOD);
    /* CACHE never causes a Watch exception */
    boot(ST_KERNEL);
    cpu.cp0_watchlo = 0x00010000u | 3u;
    cpu.gpr[1] = KSEG0 + 0x10000;
    CHECK_EQ(run1(enc_i(0x2F, 1, 0, 0)), VR4300_OK);
}

static void test_lladdr_and_sc_translation(void) { /* 5.4.7; SC Operation p.488 */
    boot(ST_KERNEL);
    cpu.gpr[1] = KSEG0 + 0x1238;
    CHECK_EQ(run1(LL(2, 1, 0)), VR4300_OK);
    CHECK_EQ(cpu.cp0_lladdr, 0x123);   /* PA(31:4) */
    tlb_put(0, 0x00402000ull, 0, lo(0x1F, 0, 1, 1, 0), lo(0x10, 0, 0, 1, 0));
    cpu.gpr[1] = 0x00402010;
    CHECK_EQ(run1(LL(2, 1, 0)), VR4300_OK);
    CHECK_EQ(cpu.cp0_lladdr, 0x1F01);
    cpu.gpr[1] = 0xFFFFFFFFBFFFFFF0ull;
    cpu.cp0_lladdr = 0;
    /* kseg1 0xBFFFFFF0 -> PA 0x1FFFFFF0, outside test memory: bus error, no LLAddr */
    CHECK_EQ(run1(LL(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_DBE);
    CHECK_EQ(cpu.cp0_lladdr, 0);
    /* SC translates even when LLbit = 0: Mod on a clean page */
    boot(ST_KERNEL);
    tlb_put(0, 0x00402000ull, 0, lo(0x1F, 0, 1, 1, 0), lo(0x10, 0, 0, 1, 0));
    cpu.ll_bit = 0;
    cpu.gpr[1] = 0x00403000;
    cpu.gpr[2] = 0x99;
    CHECK_EQ(run1(SC(2, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), MOD);
    CHECK_EQ(cpu.gpr[2], 0x99);
    /* ... and succeeds through the TLB with LLbit = 1 */
    boot(ST_KERNEL);
    tlb_put(0, 0x00402000ull, 0, lo(0x1F, 0, 1, 1, 0), 0);
    cpu.ll_bit = 1;
    cpu.gpr[1] = 0x00402100;
    cpu.gpr[2] = 0x89ABCDEF;
    CHECK_EQ(run1(SC(2, 1, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 1);
    CHECK_EQ(tmem_peek64(0x1F100) >> 32, 0x89ABCDEF);
}

/* ---- interrupts -------------------------------------------------------------- */

#define IM(n) (1u << (8 + (n)))
#define IP(n) (1u << (8 + (n)))

static void test_software_interrupts(void) { /* 6.4.18, 14.3 */
    boot(ST_KERNEL | VR4300_STATUS_IE | IM(0));
    cpu.gpr[1] = IP(0);
    put(0, MTC0(1, VR4300_CP0_CAUSE));
    put(1, ADDIU(5, 0, 1));
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_cause & IP(0), IP(0));
    CHECK_EQ(step(), VR4300_EXCEPTION); /* taken before ADDIU executes */
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_INT);
    CHECK_EQ(cpu.cp0_epc, PROG + 4);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, 0);
    CHECK_EQ(cpu.gpr[5], 0);
    CHECK_EQ(cpu.pc, VEC_GENERAL);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_EXL, VR4300_STATUS_EXL);
    CHECK_EQ(cpu.cp0_cause & IP(0), IP(0)); /* stays pending until software clears it */
    /* now masked by EXL */
    tmem_put32(0x180, NOP);
    CHECK_EQ(step(), VR4300_OK);

    /* IP1 with IM1 */
    boot(ST_KERNEL | VR4300_STATUS_IE | IM(1));
    cpu.cp0_cause = IP(1);
    put(0, NOP);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_INT);
    CHECK_EQ(cpu.cp0_epc, PROG);

    /* Each mask blocks it: IM bit clear, IE = 0, EXL = 1, ERL = 1 */
    const uint32_t blocked[] = {
        ST_KERNEL | VR4300_STATUS_IE | IM(1),
        ST_KERNEL | IM(0) | IM(1),
        ST_KERNEL | VR4300_STATUS_IE | IM(0) | VR4300_STATUS_EXL,
        ST_KERNEL | VR4300_STATUS_IE | IM(0) | VR4300_STATUS_ERL,
    };
    for (unsigned i = 0; i < 4; i++) {
        boot(blocked[i]);
        cpu.cp0_cause = IP(0);
        put(0, ADDIU(5, 0, 1));
        CHECK_EQ(step(), VR4300_OK);
        CHECK_EQ(cpu.gpr[5], 1);
    }
    /* Clearing IP0 with MTC0 removes the request */
    boot(ST_KERNEL | VR4300_STATUS_IE | IM(0));
    cpu.cp0_cause = IP(0);
    cpu.cp0_status = ST_KERNEL | VR4300_STATUS_IE | IM(0) | VR4300_STATUS_EXL;
    put(0, MTC0(0, VR4300_CP0_CAUSE));
    CHECK_EQ(step(), VR4300_OK);
    cpu.cp0_status &= ~VR4300_STATUS_EXL;
    put(1, NOP);
    CHECK_EQ(step(), VR4300_OK);
    /* Interrupt in User mode as well */
    boot(ST_USER | VR4300_STATUS_IE | IM(0));
    cpu.cp0_cause = IP(0);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_INT);
    CHECK_EQ(cpu.cp0_epc, PROG);
}

static void test_interrupt_in_delay_slot(void) {
    boot(ST_KERNEL | VR4300_STATUS_IE | IM(0));
    put(0, BEQ(0, 0, 0x10));
    put(1, ADDIU(5, 0, 1));
    CHECK_EQ(step(), VR4300_OK);
    cpu.cp0_cause = IP(0); /* request arrives before the delay slot */
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_epc, PROG); /* the branch */
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, VR4300_CAUSE_BD);
    CHECK_EQ(cpu.gpr[5], 0);
    /* handler: clear IP0, ERET -> branch and delay slot re-execute */
    tmem_put32(0x180, MTC0(0, VR4300_CP0_CAUSE));
    tmem_put32(0x184, ERET);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.pc, PROG);
    CHECK_EQ(step(), VR4300_OK); /* BEQ */
    CHECK_EQ(step(), VR4300_OK); /* delay slot */
    CHECK_EQ(cpu.gpr[5], 1);
    CHECK_EQ(cpu.pc, PROG + 4 + (0x10 << 2));
}

static void test_hardware_interrupts(void) { /* 14.2, 14.5, Figures 14-2, 14-3 */
    boot(ST_KERNEL);
    /* Int0..Int4 -> IP2..IP6 (Cause bits 10..14) */
    for (unsigned n = 0; n < 5; n++) {
        vr4300_set_int_pins(&cpu, 1u << n);
        CHECK_EQ(cpu.cp0_cause & (0xFFu << 8), IP(2 + n));
    }
    vr4300_set_int_pins(&cpu, 0); /* level-triggered: deassert clears */
    CHECK_EQ(cpu.cp0_cause & (0xFFu << 8), 0);
    /* Software bits are left alone */
    cpu.cp0_cause = IP(0) | IP(1);
    vr4300_set_int_pins(&cpu, 0x1F);
    CHECK_EQ(cpu.cp0_cause & (0xFFu << 8), 0xFFu << 8 & ~IP(7));
    vr4300_set_int_pins(&cpu, 0);
    CHECK_EQ(cpu.cp0_cause & (0xFFu << 8), IP(0) | IP(1));

    /* External write: SysAD4..0 with write enables SysAD20..16 */
    boot(ST_KERNEL);
    vr4300_external_interrupt_write(&cpu, 0x001F001Fu);
    CHECK_EQ(cpu.cp0_cause & (0x1Fu << 10), 0x1Fu << 10);
    vr4300_external_interrupt_write(&cpu, 0x00010000u); /* clear bit 0 only */
    CHECK_EQ(cpu.cp0_cause & (0x1Fu << 10), 0x1Eu << 10);
    vr4300_external_interrupt_write(&cpu, 0x0000001Fu); /* no enables: no change */
    CHECK_EQ(cpu.cp0_cause & (0x1Fu << 10), 0x1Eu << 10);
    vr4300_external_interrupt_write(&cpu, 0x001E0000u);
    CHECK_EQ(cpu.cp0_cause & (0x1Fu << 10), 0);
    /* pin OR register */
    vr4300_set_int_pins(&cpu, 1);
    vr4300_external_interrupt_write(&cpu, 0x00010001u);
    vr4300_set_int_pins(&cpu, 0);
    CHECK_EQ(cpu.cp0_cause & IP(2), IP(2));
    vr4300_external_interrupt_write(&cpu, 0x00010000u);
    CHECK_EQ(cpu.cp0_cause & IP(2), 0);

    /* Taken when IM and IE allow */
    boot(ST_KERNEL | VR4300_STATUS_IE | IM(4));
    put(0, NOP);
    vr4300_set_int_pins(&cpu, 1u << 1); /* Int1 -> IP3: masked */
    CHECK_EQ(step(), VR4300_OK);
    vr4300_set_int_pins(&cpu, 1u << 2); /* Int2 -> IP4 */
    vr4300_set_pc(&cpu, PROG);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_INT);
    CHECK_EQ(cpu.cp0_cause & IP(4), IP(4));
}

/* ---- Count / Compare ----------------------------------------------------------- */

static void test_count_compare(void) { /* 6.3.3, 6.3.4, 14.4 */
    boot(ST_KERNEL);
    /* Count increments at half the PClock rate */
    cpu.count_phase = 0;
    cpu.cp0_count = 100;
    vr4300_add_pclocks(&cpu, 1);
    CHECK_EQ(cpu.cp0_count, 100);
    vr4300_add_pclocks(&cpu, 1);
    CHECK_EQ(cpu.cp0_count, 101);
    vr4300_add_pclocks(&cpu, 10);
    CHECK_EQ(cpu.cp0_count, 106);
    /* Count = Compare sets IP7 */
    cpu.cp0_compare = 10;
    cpu.cp0_count = 8;
    vr4300_add_pclocks(&cpu, 2);
    CHECK_EQ(cpu.cp0_count, 9);
    CHECK_EQ(cpu.cp0_cause & IP(7), 0);
    vr4300_add_pclocks(&cpu, 2);
    CHECK_EQ(cpu.cp0_count, 10);
    CHECK_EQ(cpu.cp0_cause & IP(7), IP(7));
    /* stays set as Count moves on */
    vr4300_add_pclocks(&cpu, 4);
    CHECK_EQ(cpu.cp0_cause & IP(7), IP(7));
    /* writing Compare clears it (MTC0) */
    cpu.gpr[1] = 50;
    CHECK_EQ(run1(MTC0(1, VR4300_CP0_COMPARE)), VR4300_OK);
    CHECK_EQ(cpu.cp0_cause & IP(7), 0);
    CHECK_EQ(cpu.cp0_compare, 50);
    /* free-running: rolls over from all ones to zero */
    cpu.count_phase = 0;
    cpu.cp0_count = 0xFFFFFFFFu;
    cpu.cp0_compare = 0;
    vr4300_add_pclocks(&cpu, 2);
    CHECK_EQ(cpu.cp0_count, 0);
    CHECK_EQ(cpu.cp0_cause & IP(7), IP(7));

    /* Timer interrupt end to end (IM7) */
    boot(ST_KERNEL | VR4300_STATUS_IE | IM(7));
    for (unsigned i = 0; i < 8; i++)
        put(i, NOP);
    cpu.count_phase = 0;
    cpu.cp0_count = 41;
    cpu.cp0_compare = 42;
    CHECK_EQ(step(), VR4300_OK); /* 1 PClock */
    CHECK_EQ(step(), VR4300_OK); /* 2 PClocks: Count = 42 = Compare -> IP7 */
    CHECK_EQ(cpu.cp0_count, 42);
    CHECK_EQ(step(), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_INT);
    CHECK_EQ(cpu.cp0_epc, PROG + 8);
    /* masked by IM7 = 0 */
    boot(ST_KERNEL | VR4300_STATUS_IE | IM(0));
    for (unsigned i = 0; i < 8; i++)
        put(i, NOP);
    cpu.count_phase = 0;
    cpu.cp0_count = 41;
    cpu.cp0_compare = 42;
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.cp0_cause & IP(7), IP(7));
}

/* ---- Soft Reset / NMI ------------------------------------------------------------- */

static void test_soft_reset_and_nmi(void) { /* 6.4.5, 6.4.6, Figure 6-16 */
    /* Soft Reset: ErrorEPC <- PC (ERL was 0); TS, RP cleared; ERL, SR, BEV set */
    boot(ST_KERNEL | VR4300_STATUS_IE | VR4300_STATUS_KX | VR4300_STATUS_TS | VR4300_STATUS_RP);
    cpu.gpr[7] = 0x77;
    cpu.cp0_count = 1234;
    cpu.cp0_random = 17;
    cpu.cp0_wired = 3;
    vr4300_soft_reset(&cpu);
    CHECK_EQ(cpu.cp0_errorepc, PROG);
    CHECK_EQ(cpu.cp0_status, ST_KERNEL | VR4300_STATUS_IE | VR4300_STATUS_KX |
                                 VR4300_STATUS_ERL | VR4300_STATUS_SR | VR4300_STATUS_BEV);
    CHECK_EQ(cpu.pc, RESET_VEC);
    CHECK_EQ(cpu.gpr[7], 0x77);       /* preserved */
    CHECK_EQ(cpu.cp0_count, 1234);
    CHECK_EQ(cpu.cp0_random, 17);     /* Random/Wired reset only on Cold Reset */
    CHECK_EQ(cpu.cp0_wired, 3);
    /* ERL already 1: ErrorEPC is not overwritten */
    boot(ST_KERNEL | VR4300_STATUS_ERL);
    cpu.cp0_errorepc = 0xABC0;
    vr4300_soft_reset(&cpu);
    CHECK_EQ(cpu.cp0_errorepc, 0xABC0);

    /* NMI: ErrorEPC <- PC regardless of ERL; RP preserved; TS cleared */
    boot(ST_KERNEL | VR4300_STATUS_ERL | VR4300_STATUS_RP | VR4300_STATUS_TS);
    vr4300_nmi(&cpu);
    CHECK_EQ(cpu.cp0_errorepc, PROG);
    CHECK_EQ(cpu.cp0_status, ST_KERNEL | VR4300_STATUS_RP | VR4300_STATUS_ERL |
                                 VR4300_STATUS_SR | VR4300_STATUS_BEV);
    CHECK_EQ(cpu.pc, RESET_VEC);
    /* NMI before a delay slot: ErrorEPC = the branch (6.3.12) */
    boot(ST_KERNEL);
    put(0, BEQ(0, 0, 0x10));
    CHECK_EQ(step(), VR4300_OK);
    vr4300_nmi(&cpu);
    CHECK_EQ(cpu.cp0_errorepc, PROG);
    /* ERET from the reset vector returns to ErrorEPC and clears ERL */
    boot(ST_KERNEL);
    put(0, ADDIU(5, 0, 9));
    rom_put32(ROM_BASE, ERET);
    vr4300_nmi(&cpu);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.pc, PROG);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_ERL, 0);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_SR, VR4300_STATUS_SR);
    CHECK_EQ(step(), VR4300_OK);
    CHECK_EQ(cpu.gpr[5], 9);
    /* NMI via an external write: SysAD6 with enable SysAD22 */
    boot(ST_KERNEL);
    vr4300_external_interrupt_write(&cpu, 0x00000040u); /* not enabled */
    CHECK_EQ(cpu.pc, PROG);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_SR, 0);
    vr4300_external_interrupt_write(&cpu, 0x00400040u);
    CHECK_EQ(cpu.pc, RESET_VEC);
    CHECK_EQ(cpu.cp0_errorepc, PROG);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_SR, VR4300_STATUS_SR);
    /* NMI is not masked by IE/EXL/ERL */
    boot(ST_KERNEL | VR4300_STATUS_EXL | VR4300_STATUS_ERL);
    vr4300_nmi(&cpu);
    CHECK_EQ(cpu.pc, RESET_VEC);
}

static void test_mmu_off_is_untranslated(void) {
    /* The integer-instruction tests run with mmu = 0: va passes through. */
    vr4300_reset(&cpu);
    cpu.cp0_status = ST_USER;
    uint64_t pa = 0;
    CHECK_EQ(vr4300_translate(&cpu, 0xFFFFFFFF80000010ull, L, &pa), VR4300_OK);
    CHECK_EQ(pa, 0xFFFFFFFF80000010ull);
    CHECK_EQ(cpu.mmu, 0);
}

void run_cop0_tests(void) {
    RUN(test_cold_reset);
    RUN(test_cp0_register_formats);
    RUN(test_tlbwi_tlbr);
    RUN(test_random_and_tlbwr);
    RUN(test_tlbp);
    RUN(test_address_error_context_not_from_manual);
    RUN(test_cache_alignment_not_from_manual);
    RUN(test_random_wired_above_31_not_from_manual);
    RUN(test_tlb_stored_bits_not_from_manual);
    RUN(test_unused_cop0_latch_not_from_manual);
    RUN(test_tag_perr_cacheerr);
    RUN(test_prid_not_from_manual);
    RUN(test_cop0_cf_ct_bc_inert_not_from_manual);
    RUN(test_tlb_instruction_usability);
    RUN(test_kernel32_unmapped);
    RUN(test_tlb_mapping_32);
    RUN(test_page_sizes);
    RUN(test_kernel64_segments);
    RUN(test_user_supervisor_segments);
    RUN(test_tlb_exception_vectors);
    RUN(test_fetch_translation);
    RUN(test_tlb_refill_round_trip);
    RUN(test_watch);
    RUN(test_lladdr_and_sc_translation);
    RUN(test_software_interrupts);
    RUN(test_interrupt_in_delay_slot);
    RUN(test_hardware_interrupts);
    RUN(test_count_compare);
    RUN(test_soft_reset_and_nmi);
    RUN(test_mmu_off_is_untranslated);
}
