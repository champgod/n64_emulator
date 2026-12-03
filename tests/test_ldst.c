/*
 * Group 3a tests: loads and stores (manual 16.2, pp.439-523).
 * Memory is big-endian. Where the manual gives a worked example (LWL, LWR,
 * LDL, LDR, SWL, SWR, SDL, SDR) it is reproduced literally: memory bytes are
 * the characters '0'..'7' and register bytes are 'A'..'H'.
 */
#include "testmem.h"

enum { OP_LB = 0x20, OP_LH = 0x21, OP_LWL = 0x22, OP_LW = 0x23, OP_LBU = 0x24,
       OP_LHU = 0x25, OP_LWR = 0x26, OP_LWU = 0x27, OP_SB = 0x28, OP_SH = 0x29,
       OP_SWL = 0x2A, OP_SW = 0x2B, OP_SDL = 0x2C, OP_SDR = 0x2D, OP_SWR = 0x2E,
       OP_LL = 0x30, OP_LLD = 0x34, OP_LD = 0x37, OP_SC = 0x38, OP_SCD = 0x3C,
       OP_SD = 0x3F, OP_LDL = 0x1A, OP_LDR = 0x1B };

#define D   (KSEG0 + 0x1000) /* data area, doubleword aligned */
#define RT_INIT 0x5A5A5A5A5A5A5A5Aull
#define ABCD     0x41424344ull         /* "ABCD" */
#define ABCDEFGH 0x4142434445464748ull /* "ABCDEFGH" */

static Vr4300 cpu;

/* Memory at D: '0'..'?' (16 bytes) unless a test overrides it. */
static void setup(uint32_t status) {
    tmem_reset(KSEG0);
    for (unsigned i = 0; i < 16; i++)
        tmem.bytes[D - KSEG0 + i] = (uint8_t)('0' + i);
    vr4300_reset(&cpu);
    cpu.cp0_status = status;
    cpu.bus = &tbus;
}

/* Execute op rt=r2, offset(base=r1) with base = addr - off. Returns result. */
static Vr4300Result mem_op(unsigned op, uint64_t addr, int16_t off, uint64_t rt_val) {
    cpu.gpr[1] = addr - (uint64_t)(int64_t)off;
    cpu.gpr[2] = rt_val;
    return vr4300_execute(&cpu, enc_i(op, 1, 2, (uint16_t)off));
}

static uint64_t load(unsigned op, uint64_t addr, uint64_t rt_val) {
    CHECK_EQ(mem_op(op, addr, 0, rt_val), VR4300_OK);
    return cpu.gpr[2];
}

static void load_exc(unsigned op, uint64_t addr, int code) {
    uint64_t bad_before = cpu.bad_vaddr;
    CHECK_EQ(mem_op(op, addr, 0, RT_INIT), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, code);
    CHECK_EQ(cpu.gpr[2], RT_INIT); /* destination not modified */
    if (code == VR4300_EXC_ADEL)
        CHECK_EQ(cpu.bad_vaddr, addr);
    else
        CHECK_EQ(cpu.bad_vaddr, bad_before); /* not set for bus errors / RI */
}

static void store_exc(unsigned op, uint64_t addr, uint64_t val, int code) {
    uint8_t before[TMEM_SIZE];
    memcpy(before, tmem.bytes, TMEM_SIZE);
    CHECK_EQ(mem_op(op, addr, 0, val), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, code);
    CHECK_EQ(memcmp(before, tmem.bytes, TMEM_SIZE), 0); /* memory untouched */
    if (code == VR4300_EXC_ADES)
        CHECK_EQ(cpu.bad_vaddr, addr);
}

static const uint8_t SIGNED_BYTES[8] = { 0x80, 0x01, 0x82, 0x03, 0x84, 0x05, 0x86, 0x07 };

/* ---- plain loads ---------------------------------------------------------- */

static void test_lb_lbu(void) { /* pp.439-440 */
    setup(ST_KERNEL);
    tmem_put_bytes(D, SIGNED_BYTES, 8);
    CHECK_EQ(load(OP_LB, D, RT_INIT), 0xFFFFFFFFFFFFFF80ull);
    CHECK_EQ(load(OP_LB, D + 1, RT_INIT), 0x01);
    CHECK_EQ(load(OP_LBU, D, RT_INIT), 0x80);
    for (unsigned i = 0; i < 8; i++) /* big-endian: address D+i is byte i */
        CHECK_EQ(load(OP_LBU, D + i, RT_INIT), SIGNED_BYTES[i]);
    /* No alignment requirement */
    CHECK_EQ(load(OP_LB, D + 7, RT_INIT), 0x07);
}

static void test_lh_lhu(void) { /* pp.450-451 */
    setup(ST_KERNEL);
    tmem_put_bytes(D, SIGNED_BYTES, 8);
    CHECK_EQ(load(OP_LH, D, RT_INIT), 0xFFFFFFFFFFFF8001ull);
    CHECK_EQ(load(OP_LH, D + 6, RT_INIT), 0xFFFFFFFFFFFF8607ull);
    CHECK_EQ(load(OP_LHU, D, RT_INIT), 0x8001);
    CHECK_EQ(load(OP_LHU, D + 2, RT_INIT), 0x8203);
    tmem_put32(D + 8, 0x7FFF0102);
    CHECK_EQ(load(OP_LH, D + 8, RT_INIT), 0x7FFF);
    load_exc(OP_LH, D + 1, VR4300_EXC_ADEL);
    load_exc(OP_LHU, D + 3, VR4300_EXC_ADEL);
}

static void test_lw_lwu(void) { /* pp.458, 467 */
    setup(ST_KERNEL);
    tmem_put_bytes(D, SIGNED_BYTES, 8);
    CHECK_EQ(load(OP_LW, D, RT_INIT), 0xFFFFFFFF80018203ull);
    CHECK_EQ(load(OP_LW, D + 4, RT_INIT), 0xFFFFFFFF84058607ull);
    CHECK_EQ(load(OP_LWU, D, RT_INIT), 0x0000000080018203ull);
    tmem_put32(D + 8, 0x12345678);
    CHECK_EQ(load(OP_LW, D + 8, RT_INIT), 0x12345678);
    for (unsigned low = 1; low < 4; low++) {
        load_exc(OP_LW, D + low, VR4300_EXC_ADEL);
        load_exc(OP_LWU, D + low, VR4300_EXC_ADEL);
    }
}

static void test_ld(void) { /* p.441 */
    setup(ST_KERNEL);
    tmem_put_bytes(D, SIGNED_BYTES, 8);
    CHECK_EQ(load(OP_LD, D, RT_INIT), 0x8001820384058607ull);
    CHECK_EQ(load(OP_LD, D + 8, RT_INIT), 0x38393A3B3C3D3E3Full); /* "89:;<=>?" */
    for (unsigned low = 1; low < 8; low++)
        load_exc(OP_LD, D + low, VR4300_EXC_ADEL); /* incl. word-aligned D+4 */
}

static void test_address_calculation(void) {
    setup(ST_KERNEL);
    tmem_put32(D, 0x11223344);
    /* negative offset */
    CHECK_EQ(mem_op(OP_LW, D, -0x10, RT_INIT), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x11223344);
    /* most negative / most positive offsets */
    CHECK_EQ(mem_op(OP_LW, D, (int16_t)0x8000, RT_INIT), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x11223344);
    CHECK_EQ(mem_op(OP_LW, D, 0x7FFC, RT_INIT), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x11223344);
    /* 32-bit Kernel mode, base 0x0000000080001000. Manual p.441: "the
       high-order 32 bits are ignored during virtual address creation", so
       it would mean 0xFFFFFFFF80001000. CONTRADICTS THE MANUAL
       (user-approved: follow hardware): AdEL, BadVAddr = the full address
       (nemu64-test "LW with address not sign extended"). History: expected
       VR4300_OK and gpr[2] == 0x11223344. */
    cpu.gpr[1] = 0x0000000080001000ull;
    cpu.gpr[2] = RT_INIT;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LW, 1, 2, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADEL);
    CHECK_EQ(cpu.bad_vaddr, 0x0000000080001000ull);
    CHECK_EQ(cpu.gpr[2], RT_INIT);
    /* 64-bit addressing: the same base is a different (unmapped here) address */
    cpu.cp0_status = ST_KERNEL | VR4300_STATUS_KX;
    cpu.gpr[2] = RT_INIT;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LW, 1, 2, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_DBE);
    CHECK_EQ(cpu.gpr[2], RT_INIT);
    /* Address computed before rt is written when base == rt */
    setup(ST_KERNEL);
    tmem_put32(D, 0xCAFEBABE);
    cpu.gpr[3] = D;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LW, 3, 3, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 0xFFFFFFFFCAFEBABEull);
}

static void test_load_to_r0(void) {
    setup(ST_KERNEL);
    tmem_put32(D, 0xFFFFFFFF);
    cpu.gpr[1] = D;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LW, 1, 0, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[0], 0);
}

static void test_load_bus_error(void) { /* 6.4.9: DBE, BadVAddr not set (p.164) */
    setup(ST_KERNEL);
    cpu.bad_vaddr = 0x1234;
    load_exc(OP_LW, KSEG0 + TMEM_SIZE, VR4300_EXC_DBE);
    /* History: was load_exc(OP_LB, KSEG0 - 1, DBE). KSEG0 - 1 is
       0xFFFFFFFF7FFFFFFF, not sign-extended: AdEL on hardware (see
       test_address_not_sign_extended). The byte below the test memory in
       32-bit space is 0x7FFFFFFF. */
    load_exc(OP_LB, 0x7FFFFFFFull, VR4300_EXC_DBE);
    load_exc(OP_LB, KSEG0 - 1, VR4300_EXC_ADEL);
    /* Alignment is checked before the access: misaligned + unmapped -> AdEL */
    load_exc(OP_LW, KSEG0 + TMEM_SIZE + 2, VR4300_EXC_ADEL);
}

/* ---- unaligned loads: manual examples and tables (pp.444-449, 461-466) ---- */

static void test_lwl_lwr_manual_examples(void) {
    setup(ST_KERNEL);
    /* LWL $24,1($0): ABCD -> 123D (p.461) */
    CHECK_EQ(load(OP_LWL, D + 1, ABCD), 0x31323344);
    /* LWR $24,4($0): ABCD -> ABC4 (p.464) */
    CHECK_EQ(load(OP_LWR, D + 4, ABCD), 0x41424334);
}

static void test_lwl_lwr_all_offsets(void) {
    /* BigEndianCPU = 1 column of the tables on pp.463, 466 */
    static const uint32_t lwl[8] = { 0x30313233, 0x31323344, 0x32334344, 0x33424344,
                                     0x34353637, 0x35363744, 0x36374344, 0x37424344 };
    static const uint32_t lwr[8] = { 0x41424330, 0x41423031, 0x41303132, 0x30313233,
                                     0x41424334, 0x41423435, 0x41343536, 0x34353637 };
    setup(ST_KERNEL);
    for (unsigned i = 0; i < 8; i++) {
        CHECK_EQ(load(OP_LWL, D + i, ABCD), lwl[i]);
        CHECK_EQ(load(OP_LWR, D + i, ABCD), lwr[i]);
    }
}

static void test_lwl_lwr_sign_extension(void) {
    setup(ST_KERNEL);
    tmem_put_bytes(D, SIGNED_BYTES, 8);
    /* 64-bit Operation line: GPR[rt] <- (temp31)^32 || temp */
    CHECK_EQ(load(OP_LWL, D, 0), 0xFFFFFFFF80018203ull);
    CHECK_EQ(load(OP_LWL, D + 1, 0x0000000011223344ull), 0x0000000001820344ull);
    CHECK_EQ(load(OP_LWR, D + 3, 0), 0xFFFFFFFF80018203ull);
    /* Upper register bits are replaced by the sign of bit 31 of the merged word */
    CHECK_EQ(load(OP_LWL, D + 3, 0xFFFFFFFF00000000ull), 0x0000000003000000ull);
    /* LWR partial (vAddr & 3 != 3). CONTRADICTS THE MANUAL (user-approved:
       follow hardware): bits 63..32 of rt are kept. History: expected
       0xFFFFFFFF80000080 (manual's (temp31)^32 || temp). */
    CHECK_EQ(load(OP_LWR, D, 0x0000000080000000ull), 0x0000000080000080ull);
}

/* CONTRADICTS THE MANUAL (user-approved: follow hardware). nemu64-test
   tlb64/mod.rs do_all_loads: rt = 0xBEEF000001020304, memory BA DD EC AF.
   LWR at offsets 0..2 keeps rt's upper 32 bits; offset 3 (whole word)
   sign-extends. LWL always sign-extends. */
static void test_lwr_keeps_upper_hardware(void) {
    static const uint8_t mem[4] = { 0xBA, 0xDD, 0xEC, 0xAF };
    const uint64_t seed = 0xBEEF000001020304ull;
    static const uint64_t lwr[4] = { 0xBEEF0000010203BAull, 0xBEEF00000102BADDull,
                                     0xBEEF000001BADDECull, 0xFFFFFFFFBADDECAFull };
    static const uint64_t lwl[4] = { 0xFFFFFFFFBADDECAFull, 0xFFFFFFFFDDECAF04ull,
                                     0xFFFFFFFFECAF0304ull, 0xFFFFFFFFAF020304ull };
    setup(ST_KERNEL);
    tmem_put_bytes(D, mem, 4);
    for (unsigned i = 0; i < 4; i++) {
        CHECK_EQ(load(OP_LWR, D + i, seed), lwr[i]);
        CHECK_EQ(load(OP_LWL, D + i, seed), lwl[i]);
    }
}

static void test_unaligned_word_pair(void) {
    /* LWL addr / LWR addr+3 loads an unaligned word, incl. across a doubleword */
    setup(ST_KERNEL);
    for (unsigned a = 0; a < 12; a++) {
        uint64_t v = load(OP_LWL, D + a, RT_INIT);
        CHECK_EQ(mem_op(OP_LWR, D + a + 3, 0, v), VR4300_OK);
        uint32_t expect = (uint32_t)(('0' + a) << 24 | ('1' + a) << 16 | ('2' + a) << 8 | ('3' + a));
        CHECK_EQ(cpu.gpr[2], expect);
    }
}

static void test_ldl_ldr_manual_examples(void) {
    setup(ST_KERNEL);
    /* LDL $24,3($0): ABCDEFGH -> 34567FGH (p.444) */
    CHECK_EQ(load(OP_LDL, D + 3, ABCDEFGH), 0x3334353637464748ull);
    /* LDR $24,4($0): ABCDEFGH -> ABC01234 (p.447) */
    CHECK_EQ(load(OP_LDR, D + 4, ABCDEFGH), 0x4142433031323334ull);
}

static void test_ldl_ldr_all_offsets(void) {
    /* BigEndianCPU = 1 columns of the tables on pp.446, 449 */
    static const uint64_t ldl[8] = {
        0x3031323334353637ull, 0x3132333435363748ull, 0x3233343536374748ull,
        0x3334353637464748ull, 0x3435363745464748ull, 0x3536374445464748ull,
        0x3637434445464748ull, 0x3742434445464748ull };
    static const uint64_t ldr[8] = {
        0x4142434445464730ull, 0x4142434445463031ull, 0x4142434445303132ull,
        0x4142434430313233ull, 0x4142433031323334ull, 0x4142303132333435ull,
        0x4130313233343536ull, 0x3031323334353637ull };
    setup(ST_KERNEL);
    for (unsigned i = 0; i < 8; i++) {
        CHECK_EQ(load(OP_LDL, D + i, ABCDEFGH), ldl[i]);
        CHECK_EQ(load(OP_LDR, D + i, ABCDEFGH), ldr[i]);
    }
}

static void test_unaligned_doubleword_pair(void) {
    setup(ST_KERNEL);
    for (unsigned a = 0; a < 8; a++) {
        uint64_t v = load(OP_LDL, D + a, RT_INIT);
        CHECK_EQ(mem_op(OP_LDR, D + a + 7, 0, v), VR4300_OK);
        uint64_t expect = 0;
        for (unsigned i = 0; i < 8; i++)
            expect = (expect << 8) | (uint8_t)('0' + a + i);
        CHECK_EQ(cpu.gpr[2], expect);
    }
}

/* ---- plain stores --------------------------------------------------------- */

static void test_sb(void) { /* p.486 */
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_SB, D + 3, 0, 0xFFFFFFFFFFFFFFABull), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x303132AB34353637ull); /* only byte 3 changed */
    CHECK_EQ(mem_op(OP_SB, D + 7, 0, 0x01), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x303132AB34353601ull);
}

static void test_sh(void) { /* p.501 */
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_SH, D + 2, 0, 0xFFFF1234ull), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3031123434353637ull);
    store_exc(OP_SH, D + 1, 0x1234, VR4300_EXC_ADES);
}

static void test_sw(void) { /* p.515 */
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_SW, D + 4, 0, 0xFFFFFFFF89ABCDEFull), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3031323389ABCDEFull);
    for (unsigned low = 1; low < 4; low++)
        store_exc(OP_SW, D + low, 0x11223344, VR4300_EXC_ADES);
}

static void test_sd(void) { /* p.491 */
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_SD, D + 8, 0, 0x0123456789ABCDEFull), VR4300_OK);
    CHECK_EQ(tmem_peek64(D + 8), 0x0123456789ABCDEFull);
    CHECK_EQ(tmem_peek64(D), 0x3031323334353637ull);
    for (unsigned low = 1; low < 8; low++)
        store_exc(OP_SD, D + low, 1, VR4300_EXC_ADES);
}

static void test_store_round_trip(void) {
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_SD, D, 0, 0xFEDCBA9876543210ull), VR4300_OK);
    CHECK_EQ(load(OP_LD, D, 0), 0xFEDCBA9876543210ull);
    CHECK_EQ(load(OP_LW, D, 0), 0xFFFFFFFFFEDCBA98ull);
    CHECK_EQ(load(OP_LW, D + 4, 0), 0x76543210);
    CHECK_EQ(load(OP_LHU, D + 6, 0), 0x3210);
    CHECK_EQ(load(OP_LBU, D + 1, 0), 0xDC);
    /* store from r0 writes zeros */
    cpu.gpr[1] = D;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_SW, 1, 0, 0)), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x0000000076543210ull);
}

static void test_store_bus_error(void) {
    setup(ST_KERNEL);
    store_exc(OP_SW, KSEG0 + TMEM_SIZE, 1, VR4300_EXC_DBE);
    /* History: was store_exc(OP_SB, KSEG0 - 1, 1, DBE); see test_load_bus_error */
    store_exc(OP_SB, 0x7FFFFFFFull, 1, VR4300_EXC_DBE);
    store_exc(OP_SB, KSEG0 - 1, 1, VR4300_EXC_ADES);
    store_exc(OP_SW, KSEG0 + TMEM_SIZE + 1, 1, VR4300_EXC_ADES); /* alignment first */
}

/* ---- unaligned stores: manual examples and pairs (pp.495-500, 518-523) ---- */

static void test_swl_swr_manual_examples(void) {
    setup(ST_KERNEL);
    /* SWL $24,1($0) with ABCD: memory 0123 -> 0ABC (p.518) */
    CHECK_EQ(mem_op(OP_SWL, D + 1, 0, ABCD), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3041424334353637ull);
    /* SWR $24,4($0) with ABCD: memory 4567 -> D567 (p.521) */
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_SWR, D + 4, 0, ABCD), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3031323344353637ull);
}

static void test_swl_swr_all_offsets(void) {
    /* memory word after the store, for each byte offset within the word */
    static const uint32_t swl[4] = { 0x41424344, 0x30414243, 0x30314142, 0x30313241 };
    static const uint32_t swr[4] = { 0x44313233, 0x43443233, 0x42434433, 0x41424344 };
    for (unsigned k = 0; k < 4; k++) {
        setup(ST_KERNEL);
        CHECK_EQ(mem_op(OP_SWL, D + k, 0, 0xFFFFFFFF00000000ull | ABCD), VR4300_OK);
        CHECK_EQ(tmem_peek64(D) >> 32, swl[k]);
        CHECK_EQ(tmem_peek64(D) & 0xFFFFFFFF, 0x34353637); /* other word untouched */
        setup(ST_KERNEL);
        CHECK_EQ(mem_op(OP_SWR, D + k, 0, 0xFFFFFFFF00000000ull | ABCD), VR4300_OK);
        CHECK_EQ(tmem_peek64(D) >> 32, swr[k]);
        CHECK_EQ(tmem_peek64(D) & 0xFFFFFFFF, 0x34353637);
    }
}

static void test_sdl_sdr_manual_examples(void) {
    setup(ST_KERNEL);
    /* SDL $24,1($0): bytes 1..7 <- ABCDEFG (p.495) */
    CHECK_EQ(mem_op(OP_SDL, D + 1, 0, ABCDEFGH), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3041424344454647ull);
    /* SDR $24,10($0): bytes 8..10 <- FGH, rest unchanged (p.498) */
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_SDR, D + 10, 0, ABCDEFGH), VR4300_OK);
    CHECK_EQ(tmem_peek64(D + 8), 0x4647483B3C3D3E3Full);
    CHECK_EQ(tmem_peek64(D), 0x3031323334353637ull);
}

static void test_sdl_sdr_all_offsets(void) {
    for (unsigned k = 0; k < 8; k++) {
        setup(ST_KERNEL);
        CHECK_EQ(mem_op(OP_SDL, D + k, 0, ABCDEFGH), VR4300_OK);
        /* bytes 0..k-1 keep '0'.., bytes k..7 get A, B, ... */
        uint64_t e = 0;
        for (unsigned i = 0; i < 8; i++)
            e = (e << 8) | (i < k ? (uint8_t)('0' + i) : (uint8_t)('A' + i - k));
        CHECK_EQ(tmem_peek64(D), e);

        setup(ST_KERNEL);
        CHECK_EQ(mem_op(OP_SDR, D + k, 0, ABCDEFGH), VR4300_OK);
        /* bytes 0..k get the low k+1 register bytes, bytes k+1..7 keep '0'.. */
        e = 0;
        for (unsigned i = 0; i < 8; i++)
            e = (e << 8) | (i <= k ? (uint8_t)('H' - k + i) : (uint8_t)('0' + i));
        CHECK_EQ(tmem_peek64(D), e);
    }
}

static void test_unaligned_store_pairs(void) {
    for (unsigned a = 0; a < 12; a++) { /* SWL a / SWR a+3 */
        setup(ST_KERNEL);
        CHECK_EQ(mem_op(OP_SWL, D + a, 0, 0x11223344), VR4300_OK);
        CHECK_EQ(mem_op(OP_SWR, D + a + 3, 0, 0x11223344), VR4300_OK);
        uint64_t v = load(OP_LWL, D + a, 0);
        CHECK_EQ(mem_op(OP_LWR, D + a + 3, 0, v), VR4300_OK);
        CHECK_EQ(cpu.gpr[2], 0x11223344);
        if (a > 0)
            CHECK_EQ(tmem_byte(D + a - 1), (uint8_t)('0' + a - 1)); /* neighbours intact */
        CHECK_EQ(tmem_byte(D + a + 4), (uint8_t)('0' + a + 4));
    }
    for (unsigned a = 0; a < 8; a++) { /* SDL a / SDR a+7 */
        setup(ST_KERNEL);
        CHECK_EQ(mem_op(OP_SDL, D + a, 0, 0x8899AABBCCDDEEFFull), VR4300_OK);
        CHECK_EQ(mem_op(OP_SDR, D + a + 7, 0, 0x8899AABBCCDDEEFFull), VR4300_OK);
        uint64_t v = load(OP_LDL, D + a, 0);
        CHECK_EQ(mem_op(OP_LDR, D + a + 7, 0, v), VR4300_OK);
        CHECK_EQ(cpu.gpr[2], 0x8899AABBCCDDEEFFull);
        if (a > 0)
            CHECK_EQ(tmem_byte(D + a - 1), (uint8_t)('0' + a - 1));
        CHECK_EQ(tmem_byte(D + a + 8), (uint8_t)('0' + a + 8));
    }
}

/* No address error at any offset for the unaligned family (pp.445, 448, 462, ...) */
static void test_unaligned_family_never_adel(void) {
    static const unsigned ops[] = { OP_LWL, OP_LWR, OP_LDL, OP_LDR,
                                    OP_SWL, OP_SWR, OP_SDL, OP_SDR };
    for (size_t i = 0; i < sizeof ops / sizeof *ops; i++)
        for (unsigned k = 0; k < 8; k++) {
            setup(ST_KERNEL);
            CHECK_EQ(mem_op(ops[i], D + k, 0, RT_INIT), VR4300_OK);
        }
}

/* ---- LL / SC (pp.452-456, 487-490) ---------------------------------------- */

static void test_ll_sc(void) {
    setup(ST_KERNEL);
    tmem_put32(D, 0x80000001);
    /* SC without LL fails: no store, rt <- 0 */
    CHECK_EQ(mem_op(OP_SC, D, 0, 0x1234), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0);
    CHECK_EQ(tmem_peek64(D) >> 32, 0x80000001);
    /* LL loads (sign-extended) and sets LLbit */
    CHECK_EQ(load(OP_LL, D, RT_INIT), 0xFFFFFFFF80000001ull);
    CHECK_EQ(cpu.ll_bit, 1);
    CHECK_EQ(cpu.ll_addr, D);
    /* SC succeeds: stores the low word, rt <- 1 */
    CHECK_EQ(mem_op(OP_SC, D, 0, 0xFFFFFFFF00005678ull), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 1);
    CHECK_EQ(tmem_peek64(D) >> 32, 0x00005678);
    /* The Operation section does not clear LLbit on SC, so a second SC also
       stores (manual-literal; see docs/overnight.md). */
    CHECK_EQ(mem_op(OP_SC, D, 0, 0x9ABC), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 1);
    CHECK_EQ(tmem_peek64(D) >> 32, 0x00009ABC);
}

static void test_ll_sc_exceptions(void) {
    setup(ST_KERNEL);
    /* misaligned LL: AdEL, LLbit not set */
    load_exc(OP_LL, D + 2, VR4300_EXC_ADEL);
    CHECK_EQ(cpu.ll_bit, 0);
    /* misaligned SC with LLbit = 0: "the exception takes precedence" */
    store_exc(OP_SC, D + 1, 1, VR4300_EXC_ADES);
    CHECK_EQ(cpu.gpr[2], 1); /* rt not overwritten with 0 */
    /* SC bus error with LLbit = 1: no rt update */
    cpu.ll_bit = 1;
    store_exc(OP_SC, KSEG0 + TMEM_SIZE, 7, VR4300_EXC_DBE);
    CHECK_EQ(cpu.gpr[2], 7);
}

static void test_lld_scd(void) {
    setup(ST_KERNEL);
    CHECK_EQ(load(OP_LLD, D, RT_INIT), 0x3031323334353637ull);
    CHECK_EQ(cpu.ll_bit, 1);
    CHECK_EQ(mem_op(OP_SCD, D, 0, 0x1122334455667788ull), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 1);
    CHECK_EQ(tmem_peek64(D), 0x1122334455667788ull);
    cpu.ll_bit = 0;
    CHECK_EQ(mem_op(OP_SCD, D, 0, 0xFFull), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0);
    CHECK_EQ(tmem_peek64(D), 0x1122334455667788ull);
    for (unsigned low = 1; low < 8; low++) {
        load_exc(OP_LLD, D + low, VR4300_EXC_ADEL);
        store_exc(OP_SCD, D + low, 1, VR4300_EXC_ADES);
    }
}

/* ---- 64-bit (MIPS III) loads/stores: RI in 32-bit User/Supervisor -------- */

static void test_64bit_ldst_gating(void) {
    static const unsigned loads[] = { OP_LD, OP_LDL, OP_LDR, OP_LLD, OP_LWU };
    static const unsigned stores[] = { OP_SD, OP_SDL, OP_SDR, OP_SCD };
    static const uint32_t ri_modes[] = { ST_USER, ST_SUPERVISOR };
    for (size_t m = 0; m < 2; m++) {
        for (size_t i = 0; i < sizeof loads / sizeof *loads; i++) {
            setup(ri_modes[m]);
            load_exc(loads[i], D, VR4300_EXC_RI);
            load_exc(loads[i], D + 1, VR4300_EXC_RI); /* RI outranks address error */
        }
        for (size_t i = 0; i < sizeof stores / sizeof *stores; i++) {
            setup(ri_modes[m]);
            cpu.ll_bit = 1;
            store_exc(stores[i], D, 1, VR4300_EXC_RI);
        }
    }
    /* Allowed with UX / SX, and in Kernel mode */
    static const uint32_t ok_modes[] = { ST_USER | VR4300_STATUS_UX,
                                         ST_SUPERVISOR | VR4300_STATUS_SX, ST_KERNEL };
    for (size_t m = 0; m < 3; m++) {
        for (size_t i = 0; i < sizeof loads / sizeof *loads; i++) {
            setup(ok_modes[m]);
            CHECK_EQ(mem_op(loads[i], D, 0, 0), VR4300_OK);
        }
        for (size_t i = 0; i < sizeof stores / sizeof *stores; i++) {
            setup(ok_modes[m]);
            CHECK_EQ(mem_op(stores[i], D, 0, 0), VR4300_OK);
        }
    }
    /* 32-bit loads/stores work in 32-bit User mode */
    setup(ST_USER);
    CHECK_EQ(load(OP_LW, D, 0), 0x30313233);
    CHECK_EQ(mem_op(OP_SW, D, 0, 0x41424344), VR4300_OK);
    CHECK_EQ(load(OP_LWL, D + 1, 0), 0x42434400);
}

/* Through vr4300_step: a load in a branch delay slot. */
static void test_load_in_program(void) {
    setup(ST_KERNEL);
    tmem_put32(D, 0xDEADBEEF);
    tmem_put32(KSEG0 + 0, enc_i(0x0F, 0, 1, 0x8000));      /* LUI  r1, 0x8000      */
    tmem_put32(KSEG0 + 4, enc_i(0x04, 0, 0, 2));           /* BEQ  r0, r0, +2      */
    tmem_put32(KSEG0 + 8, enc_i(OP_LW, 1, 2, 0x1000));     /* LW   r2, 0x1000(r1)  */
    tmem_put32(KSEG0 + 0x10, enc_i(OP_SW, 1, 2, 0x1004));  /* SW   r2, 0x1004(r1)  */
    vr4300_set_pc(&cpu, KSEG0);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFFDEADBEEFull);
    CHECK_EQ(tmem_peek64(D), 0xDEADBEEFDEADBEEFull);
}


/*
 * Reverse endian (6.3.5 "Inverting Endian", 9.3.4, 16.1 ReverseEndian):
 * User mode with Status.RE = 1. Operation sections: pAddr2..0 xor
 * ReverseEndian^3 (byte, LWL/LWR/LDL/LDR, SWL/SWR/SDL/SDR), xor
 * (ReverseEndian^2 || 0) (halfword), xor (ReverseEndian || 0^2) (word),
 * doubleword unchanged. Expected values are also those of a little-endian
 * CPU reading the same bytes (little byte a is memory byte a xor 7).
 * Memory at D: '0' '1' ... '7' (0x30..0x37) '8' ... '?'.
 */
#define ST_RE (ST_USER | VR4300_STATUS_RE | VR4300_STATUS_UX) /* UX: LD/SD/LDL... are RI in 32-bit User mode */
static void test_reverse_endian(void) {
    setup(ST_RE);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(load(OP_LBU, D + i, RT_INIT), 0x30u + (i ^ 7u));
    CHECK_EQ(load(OP_LB, D + 8, RT_INIT), 0x3F);             /* '?' */
    CHECK_EQ(load(OP_LH, D, RT_INIT), 0x3637);                /* bytes 6, 7 */
    CHECK_EQ(load(OP_LHU, D + 2, RT_INIT), 0x3435);
    CHECK_EQ(load(OP_LH, D + 6, RT_INIT), 0x3031);
    CHECK_EQ(load(OP_LW, D, RT_INIT), 0x34353637);            /* word at +4 */
    CHECK_EQ(load(OP_LW, D + 4, RT_INIT), 0x30313233);
    CHECK_EQ(load(OP_LD, D, RT_INIT), 0x3031323334353637ull); /* unchanged */
    /* Unaligned group: little-endian semantics. LWL at D+1: little bytes D+1,
       D+0 ('6', '7') to the top of the word, byte D+1 most significant. */
    CHECK_EQ(load(OP_LWL, D + 1, RT_INIT), 0x36375A5Aull);
    CHECK_EQ(load(OP_LWL, D + 3, RT_INIT), 0x34353637ull);    /* whole word */
    /* LWR at D+1: little bytes D+1..D+3 ('6' '5' '4') to the bottom, byte
       D+1 least significant; partial, so the upper half is kept (hardware
       rule, test_lwr_keeps_upper_hardware) */
    CHECK_EQ(load(OP_LWR, D + 1, RT_INIT), 0x5A5A5A5A5A343536ull);
    CHECK_EQ(load(OP_LWR, D + 0, RT_INIT), 0x34353637ull);    /* whole word */
    /* LDL at D+2: little bytes D+2, D+1, D+0 ('5' '6' '7') to the top */
    CHECK_EQ(load(OP_LDL, D + 2, RT_INIT), 0x3536375A5A5A5A5Aull);
    /* LDR at D+5: little bytes D+5..D+7 ('2' '1' '0') to the bottom */
    CHECK_EQ(load(OP_LDR, D + 5, RT_INIT), 0x5A5A5A5A5A303132ull);
    /* Stores */
    setup(ST_RE);
    CHECK_EQ(mem_op(OP_SB, D, 0, 0xAB), VR4300_OK);
    CHECK_EQ(tmem_byte(D + 7), 0xAB);
    CHECK_EQ(tmem_byte(D), 0x30);
    CHECK_EQ(mem_op(OP_SH, D, 0, 0xBEEF), VR4300_OK);
    CHECK_EQ(tmem_byte(D + 6), 0xBE);
    CHECK_EQ(tmem_byte(D + 7), 0xEF);
    CHECK_EQ(mem_op(OP_SW, D + 4, 0, 0x41424344), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x414243443435BEEFull);            /* SW to +0 */
    setup(ST_RE);
    CHECK_EQ(mem_op(OP_SD, D, 0, ABCDEFGH), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), ABCDEFGH);                       /* unchanged */
    setup(ST_RE); /* SWL at D+1: top two bytes 'A' 'B' to little D+1, D+0 */
    CHECK_EQ(mem_op(OP_SWL, D + 1, 0, ABCD), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3031323334354142ull);
    setup(ST_RE); /* SWR at D+1: bottom three bytes 'D' 'C' 'B' to little D+1..D+3 */
    CHECK_EQ(mem_op(OP_SWR, D + 1, 0, ABCD), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3031323342434437ull);
    setup(ST_RE); /* SDL at D+2: top three bytes 'A' 'B' 'C' to little D+2..D+0 */
    CHECK_EQ(mem_op(OP_SDL, D + 2, 0, ABCDEFGH), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x3031323334414243ull);
    setup(ST_RE); /* SDR at D+5: bottom three bytes 'H' 'G' 'F' to little D+5..D+7 */
    CHECK_EQ(mem_op(OP_SDR, D + 5, 0, ABCDEFGH), VR4300_OK);
    CHECK_EQ(tmem_peek64(D), 0x4647483334353637ull);
    /* LL / SC: word accesses */
    setup(ST_RE);
    CHECK_EQ(load(OP_LL, D, RT_INIT), 0x34353637);
    CHECK_EQ(mem_op(OP_SC, D, 0, ABCD), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 1);
    CHECK_EQ(tmem_peek64(D), 0x3031323341424344ull);
    /* LWC1 / SWC1: word accesses (FR = 1: FGR n is the low half of fgr[n]) */
    setup(ST_RE | VR4300_STATUS_CU1 | VR4300_STATUS_FR);
    cpu.gpr[1] = D;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(0x31, 1, 4, 0)), VR4300_OK); /* LWC1 f4, 0(r1) */
    CHECK_EQ((uint32_t)cpu.fgr[4], 0x34353637u);
    cpu.fgr[5] = 0x41424344u;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(0x39, 1, 5, 4)), VR4300_OK); /* SWC1 f5, 4(r1) */
    CHECK_EQ(tmem_peek64(D), 0x4142434434353637ull);
    /* Only in User mode with EXL = ERL = 0 (16.1: "ReverseEndian is set to 1
       only when the RE bit is set and in User mode"); RE = 0 is normal. */
    static const uint32_t normal[] = { ST_USER, ST_KERNEL | VR4300_STATUS_RE,
        ST_SUPERVISOR | VR4300_STATUS_RE, ST_RE | VR4300_STATUS_EXL, ST_RE | VR4300_STATUS_ERL };
    for (size_t i = 0; i < sizeof normal / sizeof *normal; i++) {
        setup(normal[i]);
        CHECK_EQ(load(OP_LBU, D, RT_INIT), 0x30);
        CHECK_EQ(load(OP_LW, D, RT_INIT), 0x30313233);
        CHECK_EQ(load(OP_LWL, D + 1, RT_INIT), 0x3132335Aull);
    }
    /* Alignment is checked on the address as given */
    setup(ST_RE);
    load_exc(OP_LW, D + 2, VR4300_EXC_ADEL);
    load_exc(OP_LH, D + 1, VR4300_EXC_ADEL);
}

/* Instruction fetch is a word access too: in User mode with RE, the word at
   PC is fetched from PC xor 4 (9.3.4 "the endian in the User mode is
   reversed"; nemu64-test "RE user mode execute" runs pair-swapped code). */
static void test_reverse_endian_fetch(void) {
    setup(ST_RE);
    tmem_put32(KSEG0 + 0x100, enc_i(0x09, 0, 3, 2)); /* ADDIU r3, r0, 2 */
    tmem_put32(KSEG0 + 0x104, enc_i(0x09, 0, 3, 1)); /* ADDIU r3, r0, 1 */
    vr4300_set_pc(&cpu, KSEG0 + 0x100);
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 1);
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 2);
    /* Kernel mode with RE: normal order */
    setup(ST_KERNEL | VR4300_STATUS_RE);
    tmem_put32(KSEG0 + 0x100, enc_i(0x09, 0, 3, 2));
    tmem_put32(KSEG0 + 0x104, enc_i(0x09, 0, 3, 1));
    vr4300_set_pc(&cpu, KSEG0 + 0x100);
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 2);
}


/* CONTRADICTS THE MANUAL (user-approved: follow hardware). With 32-bit
   addressing, base + offset is computed in 64 bits; a sum that is not a
   sign-extended 32-bit value raises AdEL/AdES with the full sum in BadVAddr
   and Context/XContext loaded (nemu64-test "LW/SW with address not sign
   extended"). The manual (p.441) ignores the upper 32 bits. */
static void test_address_not_sign_extended(void) {
    static const unsigned loads[] = { OP_LB, OP_LBU, OP_LH, OP_LHU, OP_LW, OP_LWL, OP_LWR, OP_LL };
    static const unsigned stores[] = { OP_SB, OP_SH, OP_SW, OP_SWL, OP_SWR };
    const uint64_t bad = 0x0000000080001000ull;
    for (size_t i = 0; i < sizeof loads / sizeof *loads; i++) {
        setup(ST_KERNEL);
        load_exc(loads[i], bad, VR4300_EXC_ADEL);
    }
    for (size_t i = 0; i < sizeof stores / sizeof *stores; i++) {
        setup(ST_KERNEL);
        store_exc(stores[i], bad, 0x41424344, VR4300_EXC_ADES);
    }
    /* SC: AdES, LLbit untouched, rt unchanged */
    setup(ST_KERNEL);
    cpu.ll_bit = 1;
    CHECK_EQ(mem_op(OP_SC, bad, 0, 7), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADES);
    CHECK_EQ(cpu.gpr[2], 7);
    /* nemu64 checks Context (BadVPN2 = VA 31:13) on the AdEL */
    setup(ST_KERNEL);
    cpu.cp0_context = 0;
    load_exc(OP_LW, bad, VR4300_EXC_ADEL);
    CHECK_EQ(cpu.cp0_context, (bad >> 13) << 4);
    /* The 64-bit sum is what is checked: a sign-extended base plus an offset
       that leaves the 32-bit range is also not sign-extended (derived from
       the same rule; nemu64 tests the base case only). */
    setup(ST_KERNEL);
    CHECK_EQ(mem_op(OP_LW, 0x0000000080000000ull, 8, RT_INIT), VR4300_EXCEPTION); /* base 0x7FFFFFF8 */
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADEL);
    CHECK_EQ(cpu.bad_vaddr, 0x0000000080000000ull);
    /* Sign-extended sums are fine, in both halves of the 32-bit space */
    setup(ST_KERNEL);
    tmem_put32(D, 0x11223344);
    CHECK_EQ(load(OP_LW, D, RT_INIT), 0x11223344);
    /* 64-bit addressing (KX): no such check; the address is just unmapped
       memory here (bus error) */
    setup(ST_KERNEL | VR4300_STATUS_KX);
    load_exc(OP_LW, bad, VR4300_EXC_DBE);
}

void run_ldst_tests(void) {
    RUN(test_lb_lbu);
    RUN(test_lh_lhu);
    RUN(test_lw_lwu);
    RUN(test_ld);
    RUN(test_address_calculation);
    RUN(test_address_not_sign_extended);
    RUN(test_load_to_r0);
    RUN(test_load_bus_error);
    RUN(test_lwl_lwr_manual_examples);
    RUN(test_lwl_lwr_all_offsets);
    RUN(test_lwl_lwr_sign_extension);
    RUN(test_lwr_keeps_upper_hardware);
    RUN(test_unaligned_word_pair);
    RUN(test_ldl_ldr_manual_examples);
    RUN(test_ldl_ldr_all_offsets);
    RUN(test_unaligned_doubleword_pair);
    RUN(test_sb);
    RUN(test_sh);
    RUN(test_sw);
    RUN(test_sd);
    RUN(test_store_round_trip);
    RUN(test_store_bus_error);
    RUN(test_swl_swr_manual_examples);
    RUN(test_swl_swr_all_offsets);
    RUN(test_sdl_sdr_manual_examples);
    RUN(test_sdl_sdr_all_offsets);
    RUN(test_unaligned_store_pairs);
    RUN(test_unaligned_family_never_adel);
    RUN(test_ll_sc);
    RUN(test_ll_sc_exceptions);
    RUN(test_lld_scd);
    RUN(test_64bit_ldst_gating);
    RUN(test_load_in_program);
    RUN(test_reverse_endian);
    RUN(test_reverse_endian_fetch);
}
