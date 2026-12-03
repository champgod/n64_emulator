/*
 * Group 3b tests: system instructions and exception processing.
 * SYSCALL, BREAK, SYNC, traps (pp.401, 524-541), CP0 moves and ERET
 * (pp.419-420, 434, 469, 474), reserved instructions (Figure 16-1),
 * exception processing (Figure 6-14, p.201; Tables 6-2..6-4).
 */
#include "testmem.h"

#define VEC   VR4300_VECTOR_GENERAL
#define PROG  (KSEG0 + 0x400)
#define K0 26
#define K1 27

static Vr4300 cpu;

static void setup(uint32_t status) {
    tmem_reset(KSEG0);
    vr4300_reset(&cpu);
    cpu.cp0_status = status;
    cpu.bus = &tbus;
    vr4300_set_pc(&cpu, PROG);
}

static uint32_t cop0(unsigned rs, unsigned rt, unsigned rd) {
    return (0x10u << 26) | (rs << 21) | (rt << 16) | (rd << 11);
}
#define MFC0(rt, rd)  cop0(0x00, rt, rd)
#define DMFC0(rt, rd) cop0(0x01, rt, rd)
#define MTC0(rt, rd)  cop0(0x04, rt, rd)
#define DMTC0(rt, rd) cop0(0x05, rt, rd)
#define ERET          0x42000018u
#define SYSCALL       0x0000000Cu
#define BREAK         0x0000000Du
#define SYNC          0x0000000Fu
#define ADDIU(rt, rs, imm) enc_i(0x09, rs, rt, imm)

static unsigned exc_code_of(uint32_t cause) {
    return (cause & VR4300_CAUSE_EXC_MASK) >> VR4300_CAUSE_EXC_SHIFT;
}

/* Run the single instruction at PROG with full exception processing and
   check the general-exception outcome. */
static void expect_exception(uint32_t instr, unsigned code) {
    tmem_put32(PROG, instr);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), code);
    CHECK_EQ(cpu.cp0_epc, PROG);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, 0);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_EXL, VR4300_STATUS_EXL);
    CHECK_EQ(cpu.pc, VEC);
    CHECK_EQ(cpu.next_pc, VEC + 4);
}

/* ---- SYSCALL / BREAK / SYNC ---------------------------------------------- */

static void test_syscall_break(void) { /* pp.401, 525; 6.4.10-11 */
    setup(ST_KERNEL);
    expect_exception(SYSCALL, VR4300_EXC_SYS);
    setup(ST_KERNEL);
    expect_exception(BREAK, VR4300_EXC_BP);
    /* code field does not matter */
    setup(ST_KERNEL);
    expect_exception(SYSCALL | (0xFFFFFu << 6), VR4300_EXC_SYS);
    setup(ST_USER); /* allowed from User mode; handler runs in Kernel (EXL) */
    expect_exception(BREAK | (0x12345u << 6), VR4300_EXC_BP);
}

static void test_sync_is_nop(void) { /* p.524 */
    setup(ST_KERNEL);
    for (unsigned r = 1; r < 32; r++)
        cpu.gpr[r] = r;
    Vr4300 before = cpu;
    tmem_put32(PROG, SYNC);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    for (unsigned r = 0; r < 32; r++)
        CHECK_EQ(cpu.gpr[r], before.gpr[r]);
    CHECK_EQ(cpu.pc, PROG + 4);
    CHECK_EQ(cpu.cp0_status, before.cp0_status);
}

/* ---- traps ---------------------------------------------------------------- */

static void trap_case(uint32_t instr, uint64_t rs_val, uint64_t rt_val, int traps) {
    vr4300_reset(&cpu);
    cpu.gpr[1] = rs_val;
    cpu.gpr[2] = rt_val;
    Vr4300Result r = vr4300_execute(&cpu, instr);
    if (traps) {
        CHECK_EQ(r, VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_TR);
    } else {
        CHECK_EQ(r, VR4300_OK);
    }
}
static uint32_t rtrap(unsigned funct) { return enc_r(funct, 1, 2, 0, 0); }
static uint32_t itrap(unsigned code, uint16_t imm) { return enc_i(0x01, 1, code, imm); }

#define NEG1 0xFFFFFFFFFFFFFFFFull

static void test_register_traps(void) { /* pp.526-540 */
    trap_case(rtrap(0x30), 5, 5, 1);     /* TGE: 5 >= 5 */
    trap_case(rtrap(0x30), 4, 5, 0);
    trap_case(rtrap(0x30), NEG1, 1, 0);  /* signed: -1 < 1 */
    trap_case(rtrap(0x31), NEG1, 1, 1);  /* TGEU: unsigned */
    trap_case(rtrap(0x31), 1, NEG1, 0);
    trap_case(rtrap(0x32), NEG1, 1, 1);  /* TLT signed */
    trap_case(rtrap(0x32), 5, 5, 0);
    trap_case(rtrap(0x33), NEG1, 1, 0);  /* TLTU unsigned */
    trap_case(rtrap(0x33), 1, NEG1, 1);
    trap_case(rtrap(0x34), 7, 7, 1);     /* TEQ */
    trap_case(rtrap(0x34), 0x100000007ull, 7, 0); /* full 64-bit compare */
    trap_case(rtrap(0x36), 7, 8, 1);     /* TNE */
    trap_case(rtrap(0x36), 7, 7, 0);
    trap_case(rtrap(0x30) | (0x3FFu << 6), 1, 1, 1); /* code field ignored */
    /* 64-bit signed boundary */
    trap_case(rtrap(0x32), 0x8000000000000000ull, 0x7FFFFFFFFFFFFFFFull, 1);
    trap_case(rtrap(0x33), 0x8000000000000000ull, 0x7FFFFFFFFFFFFFFFull, 0);
}

static void test_immediate_traps(void) { /* pp.527-541: immediate sign-extended */
    trap_case(itrap(0x08, 0x0000), NEG1, 0, 0);       /* TGEI: -1 >= 0 ? no */
    trap_case(itrap(0x08, 0xFFFF), 0, 0, 1);          /* 0 >= -1 */
    trap_case(itrap(0x09, 0xFFFF), NEG1, 0, 1);       /* TGEIU: max >= max */
    trap_case(itrap(0x09, 0xFFFF), 0x7FFFFFFFFFFFFFFFull, 0, 0);
    trap_case(itrap(0x0A, 0xFFFF), 0xFFFFFFFFFFFFFFFEull, 0, 1); /* TLTI: -2 < -1 */
    trap_case(itrap(0x0A, 0x8000), 0xFFFFFFFFFFFF8000ull, 0, 0);
    trap_case(itrap(0x0B, 0xFFFF), 5, 0, 1);          /* TLTIU: 5 < 0xFFFF...FFFF */
    trap_case(itrap(0x0B, 0x8000), 0xFFFFFFFFFFFF8000ull, 0, 0); /* equal */
    trap_case(itrap(0x0C, 0xFFFF), NEG1, 0, 1);       /* TEQI with sign-extension */
    trap_case(itrap(0x0C, 0xFFFF), 0xFFFF, 0, 0);     /* 0xFFFF != -1 */
    trap_case(itrap(0x0E, 0x0001), 2, 0, 1);          /* TNEI */
    trap_case(itrap(0x0E, 0x0001), 1, 0, 0);
}

/* ---- reserved instructions (Figure 16-1, p.544) --------------------------- */

static void test_reserved_instructions(void) {
    static const unsigned ops[] = { 0x13, 0x1C, 0x1D, 0x1E, 0x1F, 0x33, 0x3B };
    static const unsigned functs[] = { 0x01, 0x05, 0x0A, 0x0B, 0x0E, 0x15, 0x28,
                                       0x29, 0x35, 0x37, 0x39, 0x3D };
    static const unsigned regimm[] = { 4, 5, 6, 7, 13, 15, 20, 21, 22, 23, 24, 25,
                                       26, 27, 28, 29, 30, 31 };
    /* History: the list was { 2, 3, 6, 7, 8, ... }. Re-reading Figure 16-1,
       rs 2 (CF), 6 (CT) and 8 (BC) are COPz encodings, not gamma; for COP0
       they are inert on hardware (NOT FROM THE MANUAL, see
       test_cop0_cf_ct_bc_inert_not_from_manual). The gamma codes stay here. */
    static const unsigned cop0_rs[] = { 3, 7, 9, 10, 11, 12, 13, 14, 15 };
    for (size_t i = 0; i < sizeof ops / sizeof *ops; i++) {
        vr4300_reset(&cpu);
        CHECK_EQ(vr4300_execute(&cpu, ops[i] << 26), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    }
    for (size_t i = 0; i < sizeof functs / sizeof *functs; i++) {
        vr4300_reset(&cpu);
        cpu.gpr[3] = 0x77;
        CHECK_EQ(vr4300_execute(&cpu, enc_r(functs[i], 1, 2, 3, 0)), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
        CHECK_EQ(cpu.gpr[3], 0x77);
    }
    for (size_t i = 0; i < sizeof regimm / sizeof *regimm; i++) {
        vr4300_reset(&cpu);
        CHECK_EQ(vr4300_execute(&cpu, enc_i(0x01, 1, regimm[i], 0)), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    }
    for (size_t i = 0; i < sizeof cop0_rs / sizeof *cop0_rs; i++) {
        vr4300_reset(&cpu);
        CHECK_EQ(vr4300_execute(&cpu, cop0(cop0_rs[i], 1, 2)), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    }
    /* processed as a general exception */
    setup(ST_KERNEL);
    expect_exception(0x13u << 26, VR4300_EXC_RI);
}

/* ---- CP0 moves (pp.419-420, 469, 474; register formats 6.3) -------------- */

static Vr4300Result run1(uint32_t instr) {
    return vr4300_execute(&cpu, instr);
}

static void test_cop0_moves(void) {
    setup(ST_KERNEL);
    /* EPC: MTC0 / MFC0 */
    cpu.gpr[1] = 0x12345678;
    CHECK_EQ(run1(MTC0(1, VR4300_CP0_EPC)), VR4300_OK);
    CHECK_EQ(cpu.cp0_epc, 0x12345678);
    CHECK_EQ(run1(MFC0(2, VR4300_CP0_EPC)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x12345678);
    /* MFC0 64-bit line: (data31)^32 || data31...0 */
    cpu.cp0_epc = 0x0000000080000000ull;
    CHECK_EQ(run1(MFC0(2, VR4300_CP0_EPC)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFF80000000ull);
    /* DMTC0 / DMFC0: full 64 bits */
    cpu.gpr[1] = 0x8000000000000010ull;
    CHECK_EQ(run1(DMTC0(1, VR4300_CP0_EPC)), VR4300_OK);
    CHECK_EQ(run1(DMFC0(3, VR4300_CP0_EPC)), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 0x8000000000000010ull);
    CHECK_EQ(run1(MFC0(3, VR4300_CP0_EPC)), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 0x10);
    /* ErrorEPC */
    cpu.gpr[1] = 0xFFFFFFFFBFC00000ull;
    CHECK_EQ(run1(DMTC0(1, VR4300_CP0_ERROREPC)), VR4300_OK);
    CHECK_EQ(cpu.cp0_errorepc, 0xFFFFFFFFBFC00000ull);
    /* MFC0 to r0 is discarded */
    CHECK_EQ(run1(MFC0(0, VR4300_CP0_EPC)), VR4300_OK);
    CHECK_EQ(cpu.gpr[0], 0);
}

static void test_cop0_register_masks(void) {
    /* Status: RFU bits 23, 19 read as zero; TS (21) read-only (pp.166-167) */
    setup(ST_KERNEL);
    cpu.gpr[1] = 0xFFFFFFFFull;
    CHECK_EQ(run1(MTC0(1, VR4300_CP0_STATUS)), VR4300_OK);
    CHECK_EQ(cpu.cp0_status, 0xFF57FFFFu);
    CHECK_EQ(run1(MFC0(2, VR4300_CP0_STATUS)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFFFF57FFFFull); /* bit 31 (CU3) sign-extends */
    setup(ST_KERNEL);
    cpu.cp0_status = VR4300_STATUS_TS;
    cpu.gpr[1] = 0;
    CHECK_EQ(run1(MTC0(1, VR4300_CP0_STATUS)), VR4300_OK);
    CHECK_EQ(cpu.cp0_status, VR4300_STATUS_TS);

    /* Cause: only IP1, IP0 writable (p.171) */
    setup(ST_KERNEL);
    cpu.cp0_cause = VR4300_CAUSE_BD | (0x80u << 8) | (12u << 2);
    cpu.gpr[1] = 0xFFFFFFFFull;
    CHECK_EQ(run1(MTC0(1, VR4300_CP0_CAUSE)), VR4300_OK);
    CHECK_EQ(cpu.cp0_cause, VR4300_CAUSE_BD | (0x83u << 8) | (12u << 2));
    cpu.gpr[1] = 0;
    CHECK_EQ(run1(MTC0(1, VR4300_CP0_CAUSE)), VR4300_OK);
    CHECK_EQ(cpu.cp0_cause, VR4300_CAUSE_BD | (0x80u << 8) | (12u << 2));

    /* BadVAddr is read-only (p.164) */
    setup(ST_KERNEL);
    cpu.bad_vaddr = 0x1111;
    cpu.gpr[1] = 0x2222;
    CHECK_EQ(run1(MTC0(1, VR4300_CP0_BADVADDR)), VR4300_OK);
    CHECK_EQ(run1(DMTC0(1, VR4300_CP0_BADVADDR)), VR4300_OK);
    CHECK_EQ(cpu.bad_vaddr, 0x1111);
    CHECK_EQ(run1(MFC0(2, VR4300_CP0_BADVADDR)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x1111);
}

/* CpU when CP0 is used outside Kernel mode with CU0 = 0 (6.4.12, p.193). */
static void test_cop0_usability(void) {
    const uint32_t instrs[] = { MFC0(2, 14), MTC0(1, 14), DMFC0(2, 14),
                                       DMTC0(1, 14), ERET, (0x2Fu << 26) /* CACHE */ };
    static const uint32_t denied[] = { ST_USER, ST_SUPERVISOR, ST_USER | VR4300_STATUS_UX };
    for (size_t m = 0; m < sizeof denied / sizeof *denied; m++)
        for (size_t i = 0; i < sizeof instrs / sizeof *instrs; i++) {
            setup(denied[m]);
            cpu.gpr[1] = 0x99;
            cpu.gpr[2] = 0x55;
            cpu.cp0_epc = 0x1000;
            cpu.exc_ce = 3;
            CHECK_EQ(run1(instrs[i]), VR4300_EXCEPTION);
            CHECK_EQ(cpu.exc_code, VR4300_EXC_CPU);
            CHECK_EQ(cpu.exc_ce, 0);
            CHECK_EQ(cpu.gpr[2], 0x55);
            CHECK_EQ(cpu.cp0_epc, 0x1000);
            CHECK_EQ(cpu.pc, PROG); /* ERET did not jump */
        }
    /* Allowed: Kernel mode (CU0 irrelevant), or CU0 = 1 */
    static const uint32_t allowed[] = {
        ST_KERNEL, ST_USER | VR4300_STATUS_EXL, ST_USER | VR4300_STATUS_ERL,
        ST_USER | VR4300_STATUS_CU0 | VR4300_STATUS_UX,
        ST_SUPERVISOR | VR4300_STATUS_CU0 | VR4300_STATUS_SX };
    for (size_t m = 0; m < sizeof allowed / sizeof *allowed; m++) {
        setup(allowed[m]);
        CHECK_EQ(run1(MFC0(2, 14)), VR4300_OK);
        CHECK_EQ(run1(DMFC0(2, 14)), VR4300_OK);
        CHECK_EQ(run1(0x2Fu << 26), VR4300_OK);
    }
    /* DMFC0/DMTC0 in 32-bit User with CU0 = 1: Reserved Instruction */
    setup(ST_USER | VR4300_STATUS_CU0);
    CHECK_EQ(run1(MFC0(2, 14)), VR4300_OK);
    CHECK_EQ(run1(DMFC0(2, 14)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    CHECK_EQ(run1(DMTC0(2, 14)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    /* ... and CpU outranks RI when CU0 = 0 (Table 6-5) */
    setup(ST_USER);
    CHECK_EQ(run1(DMFC0(2, 14)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_CPU);

    /* Processed: Cause.CE = 0 */
    setup(ST_USER);
    cpu.cp0_cause = 3u << VR4300_CAUSE_CE_SHIFT;
    expect_exception(MFC0(2, 12), VR4300_EXC_CPU);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_CE_MASK, 0);
}

/* ---- ERET (p.434) --------------------------------------------------------- */

static void test_eret(void) {
    setup(ST_KERNEL | VR4300_STATUS_EXL);
    cpu.cp0_epc = KSEG0 + 0x800;
    cpu.cp0_errorepc = KSEG0 + 0x900;
    tmem_put32(PROG, ERET);
    tmem_put32(PROG + 4, ADDIU(20, 0, 1)); /* must NOT execute: no delay slot */
    tmem_put32(KSEG0 + 0x800, ADDIU(21, 0, 1));
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.pc, KSEG0 + 0x800);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_EXL, 0);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.gpr[20], 0);
    CHECK_EQ(cpu.gpr[21], 1);
    CHECK_EQ(cpu.in_delay_slot, 0);

    /* ERL = 1: ErrorEPC, clear ERL only */
    setup(ST_KERNEL | VR4300_STATUS_EXL | VR4300_STATUS_ERL);
    cpu.cp0_epc = KSEG0 + 0x800;
    cpu.cp0_errorepc = KSEG0 + 0x900;
    tmem_put32(PROG, ERET);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.pc, KSEG0 + 0x900);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_ERL, 0);
    CHECK_EQ(cpu.cp0_status & VR4300_STATUS_EXL, VR4300_STATUS_EXL);

    /* ERET clears LLbit, so a following SC fails */
    setup(ST_KERNEL | VR4300_STATUS_EXL);
    cpu.ll_bit = 1;
    cpu.cp0_epc = KSEG0 + 0x800;
    cpu.gpr[1] = KSEG0 + 0x1000;
    cpu.gpr[2] = 0xAA;
    tmem_put32(PROG, ERET);
    tmem_put32(KSEG0 + 0x800, enc_i(0x38, 1, 2, 0)); /* SC r2, 0(r1) */
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.ll_bit, 0);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0);
    CHECK_EQ(tmem_peek64(KSEG0 + 0x1000), 0);

    /* ERET to a misaligned EPC: AdEL on the fetch */
    setup(ST_KERNEL | VR4300_STATUS_EXL);
    cpu.cp0_epc = KSEG0 + 0x802;
    tmem_put32(PROG, ERET);
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADEL);
    CHECK_EQ(cpu.bad_vaddr, KSEG0 + 0x802);
}

/* ---- exception processing (Figure 6-14) ---------------------------------- */

static void test_exception_in_delay_slot(void) {
    setup(ST_KERNEL);
    tmem_put32(PROG, enc_i(0x04, 0, 0, 3)); /* BEQ r0, r0, +3 */
    tmem_put32(PROG + 4, SYSCALL);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_epc, PROG); /* the branch, not the slot */
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, VR4300_CAUSE_BD);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_SYS);
    CHECK_EQ(cpu.pc, VEC);
    CHECK_EQ(cpu.next_in_delay_slot, 0); /* pending branch discarded */

    /* A later exception outside a delay slot clears BD */
    cpu.cp0_status &= ~VR4300_STATUS_EXL;
    vr4300_set_pc(&cpu, PROG + 0x40);
    tmem_put32(PROG + 0x40, BREAK);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, 0);
    CHECK_EQ(cpu.cp0_epc, PROG + 0x40);
}

static void test_exl_already_set(void) {
    /* EXL = 1: EPC and BD are not updated; ExcCode is; vector as usual */
    setup(ST_KERNEL | VR4300_STATUS_EXL);
    cpu.cp0_epc = 0x1234;
    cpu.cp0_cause = VR4300_CAUSE_BD | (VR4300_EXC_SYS << 2);
    tmem_put32(PROG, BREAK);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_epc, 0x1234);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, VR4300_CAUSE_BD);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_BP);
    CHECK_EQ(cpu.pc, VEC);
}

static void test_vectors_and_cause_bits(void) {
    /* BEV = 1: 0xBFC00200 + 0x180 (Table 6-4) */
    setup(ST_KERNEL | VR4300_STATUS_BEV);
    tmem_put32(PROG, SYSCALL);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.pc, 0xFFFFFFFFBFC00380ull);
    /* 64-bit kernel addressing uses the same (sign-extended) vector */
    setup(ST_KERNEL | VR4300_STATUS_KX);
    tmem_put32(PROG, SYSCALL);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.pc, 0xFFFFFFFF80000180ull);
    /* Pending-interrupt bits in Cause are preserved */
    setup(ST_KERNEL);
    cpu.cp0_cause = 0xFFu << 8;
    tmem_put32(PROG, SYSCALL);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_cause & (0xFFu << 8), 0xFFu << 8);
    /* Other Status bits unchanged apart from EXL */
    setup(ST_USER | VR4300_STATUS_IE | VR4300_STATUS_UX);
    tmem_put32(PROG, SYSCALL);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_status,
             ST_USER | VR4300_STATUS_IE | VR4300_STATUS_UX | VR4300_STATUS_EXL);
}

static void test_each_exception_source(void) {
    /* Integer overflow */
    setup(ST_KERNEL);
    cpu.gpr[1] = 0x7FFFFFFF;
    expect_exception(enc_r(0x20, 1, 1, 3, 0), VR4300_EXC_OV);
    /* Trap */
    setup(ST_KERNEL);
    expect_exception(enc_r(0x34, 0, 0, 0, 0), VR4300_EXC_TR);
    /* Address error, store: BadVAddr */
    setup(ST_KERNEL);
    cpu.gpr[1] = KSEG0 + 0x1001;
    expect_exception(enc_i(0x2B, 1, 2, 0), VR4300_EXC_ADES);
    CHECK_EQ(cpu.bad_vaddr, KSEG0 + 0x1001);
    /* Address error, load */
    setup(ST_KERNEL);
    cpu.gpr[1] = KSEG0 + 0x1002;
    expect_exception(enc_i(0x23, 1, 2, 0), VR4300_EXC_ADEL);
    CHECK_EQ(cpu.bad_vaddr, KSEG0 + 0x1002);
    /* Data bus error: BadVAddr untouched */
    setup(ST_KERNEL);
    cpu.bad_vaddr = 0x77;
    cpu.gpr[1] = KSEG0 + TMEM_SIZE;
    expect_exception(enc_i(0x23, 1, 2, 0), VR4300_EXC_DBE);
    CHECK_EQ(cpu.bad_vaddr, 0x77);
    /* Instruction bus error: EPC = the unfetchable address */
    setup(ST_KERNEL);
    vr4300_set_pc(&cpu, KSEG0 + TMEM_SIZE);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_IBE);
    CHECK_EQ(cpu.cp0_epc, KSEG0 + TMEM_SIZE);
    /* Instruction address error via JR: EPC and BadVAddr = target */
    setup(ST_KERNEL);
    cpu.gpr[1] = KSEG0 + 0x601;
    tmem_put32(PROG, enc_r(0x08, 1, 0, 0, 0));
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK); /* delay slot (NOP) */
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_ADEL);
    CHECK_EQ(cpu.cp0_epc, KSEG0 + 0x601);
    CHECK_EQ(cpu.bad_vaddr, KSEG0 + 0x601);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, 0);
    /* Reserved instruction in 32-bit User mode (DADD) */
    setup(ST_USER);
    expect_exception(enc_r(0x2C, 1, 2, 3, 0), VR4300_EXC_RI);
}

/* A complete SYSCALL handler: EPC += 4, ERET. */
static void install_skip_handler(void) {
    tmem_put32(VEC + 0x0, MFC0(K0, VR4300_CP0_EPC));
    tmem_put32(VEC + 0x4, ADDIU(K0, K0, 4));
    tmem_put32(VEC + 0x8, MTC0(K0, VR4300_CP0_EPC));
    tmem_put32(VEC + 0xC, ERET);
}

static int run_until(uint64_t pc, int limit) {
    int n = 0;
    while (cpu.pc != pc && n < limit) {
        vr4300_step_and_handle(&cpu, &tbus);
        n++;
    }
    return n;
}

static void test_syscall_handler_round_trip(void) {
    setup(ST_USER | VR4300_STATUS_IE);
    install_skip_handler();
    tmem_put32(PROG + 0, ADDIU(1, 0, 1));
    tmem_put32(PROG + 4, SYSCALL);
    tmem_put32(PROG + 8, ADDIU(2, 0, 2));
    int n = run_until(PROG + 12, 50);
    CHECK_EQ(n, 1 + 1 + 4 + 1); /* ADDIU, SYSCALL, 4 handler instrs, ADDIU */
    CHECK_EQ(cpu.gpr[1], 1);
    CHECK_EQ(cpu.gpr[2], 2);
    CHECK_EQ(cpu.cp0_status, ST_USER | VR4300_STATUS_IE); /* back in User mode */
    CHECK_EQ(exc_code_of(cpu.cp0_cause), VR4300_EXC_SYS);
    CHECK_EQ(cpu.gpr[K0], PROG + 8);
}

/* Exception in a delay slot: EPC = branch, so the branch re-executes. */
static void test_delay_slot_reexecution(void) {
    setup(ST_KERNEL);
    /* handler: r1 <- 1, return to EPC */
    tmem_put32(VEC + 0x0, ADDIU(1, 0, 1));
    tmem_put32(VEC + 0x4, ERET);
    tmem_put32(PROG + 0x0, enc_i(0x04, 0, 0, 3));      /* BEQ r0, r0, PROG+0x10 */
    tmem_put32(PROG + 0x4, enc_r(0x34, 1, 0, 0, 0));   /* TEQ r1, r0 (traps while r1 == 0) */
    tmem_put32(PROG + 0x10, ADDIU(22, 0, 0x22));
    int n = run_until(PROG + 0x14, 50);
    CHECK_EQ(n, 2 + 2 + 3); /* BEQ, TEQ(trap), handler x2, BEQ, TEQ, target */
    CHECK_EQ(cpu.gpr[1], 1);
    CHECK_EQ(cpu.gpr[22], 0x22);
    CHECK_EQ(cpu.cp0_epc, PROG);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, VR4300_CAUSE_BD);
}

void run_system_tests(void) {
    RUN(test_syscall_break);
    RUN(test_sync_is_nop);
    RUN(test_register_traps);
    RUN(test_immediate_traps);
    RUN(test_reserved_instructions);
    RUN(test_cop0_moves);
    RUN(test_cop0_register_masks);
    RUN(test_cop0_usability);
    RUN(test_eret);
    RUN(test_exception_in_delay_slot);
    RUN(test_exl_already_set);
    RUN(test_vectors_and_cause_bits);
    RUN(test_each_exception_source);
    RUN(test_syscall_handler_round_trip);
    RUN(test_delay_slot_reexecution);
}
