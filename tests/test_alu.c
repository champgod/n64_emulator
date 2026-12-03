/*
 * Group 1 tests: computational instructions.
 *
 * Expected values are worked out by hand from the Operation sections of
 * Chapter 16 of the manual (page numbers given per test). Tests whose expected
 * values do NOT come from the manual are in test_div_by_zero_not_from_manual().
 */
#include "test.h"

#define SENTINEL 0xDEADBEEFCAFEF00Dull
#define HI_INIT  0x1111111111111111ull
#define LO_INIT  0x2222222222222222ull

/* Opcodes / function codes, from each instruction's encoding in Chapter 16. */
enum { F_SLL = 0x00, F_SRL = 0x02, F_SRA = 0x03, F_SLLV = 0x04, F_SRLV = 0x06,
       F_SRAV = 0x07, F_MFHI = 0x10, F_MTHI = 0x11, F_MFLO = 0x12, F_MTLO = 0x13,
       F_DSLLV = 0x14, F_DSRLV = 0x16, F_DSRAV = 0x17, F_MULT = 0x18, F_MULTU = 0x19,
       F_DIV = 0x1A, F_DIVU = 0x1B, F_DMULT = 0x1C, F_DMULTU = 0x1D, F_DDIV = 0x1E,
       F_DDIVU = 0x1F, F_ADD = 0x20, F_ADDU = 0x21, F_SUB = 0x22, F_SUBU = 0x23,
       F_AND = 0x24, F_OR = 0x25, F_XOR = 0x26, F_NOR = 0x27, F_SLT = 0x2A,
       F_SLTU = 0x2B, F_DADD = 0x2C, F_DADDU = 0x2D, F_DSUB = 0x2E, F_DSUBU = 0x2F,
       F_DSLL = 0x38, F_DSRL = 0x3A, F_DSRA = 0x3B, F_DSLL32 = 0x3C,
       F_DSRL32 = 0x3E, F_DSRA32 = 0x3F };
enum { OP_ADDI = 0x08, OP_ADDIU = 0x09, OP_SLTI = 0x0A, OP_SLTIU = 0x0B,
       OP_ANDI = 0x0C, OP_ORI = 0x0D, OP_XORI = 0x0E, OP_LUI = 0x0F,
       OP_DADDI = 0x18, OP_DADDIU = 0x19 };

static Vr4300 cpu;

static void fresh(uint32_t status) {
    vr4300_reset(&cpu);
    cpu.cp0_status = status;
    cpu.hi = HI_INIT;
    cpu.lo = LO_INIT;
}

/* r3 <- op(rs = r1, rt = r2). Also used for variable shifts (rs = amount). */
static uint64_t rtype(unsigned funct, uint64_t rs_val, uint64_t rt_val) {
    fresh(ST_KERNEL);
    cpu.gpr[1] = rs_val;
    cpu.gpr[2] = rt_val;
    cpu.gpr[3] = SENTINEL;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(funct, 1, 2, 3, 0)), VR4300_OK);
    CHECK_EQ(cpu.hi, HI_INIT);
    CHECK_EQ(cpu.lo, LO_INIT);
    return cpu.gpr[3];
}

/* r3 <- op(rt = r2, sa) */
static uint64_t shift(unsigned funct, uint64_t rt_val, unsigned sa) {
    fresh(ST_KERNEL);
    cpu.gpr[2] = rt_val;
    cpu.gpr[3] = SENTINEL;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(funct, 0, 2, 3, sa)), VR4300_OK);
    return cpu.gpr[3];
}

/* r2 <- op(rs = r1, immediate) */
static uint64_t itype(unsigned op, uint64_t rs_val, uint16_t imm) {
    fresh(ST_KERNEL);
    cpu.gpr[1] = rs_val;
    cpu.gpr[2] = SENTINEL;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(op, 1, 2, imm)), VR4300_OK);
    return cpu.gpr[2];
}

/* Expect an exception from an R-type op; destination and HI/LO must be untouched. */
static void r_exc(unsigned funct, uint64_t rs_val, uint64_t rt_val, uint32_t status,
                  int code) {
    fresh(status);
    cpu.gpr[1] = rs_val;
    cpu.gpr[2] = rt_val;
    cpu.gpr[3] = SENTINEL;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(funct, 1, 2, 3, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, code);
    CHECK_EQ(cpu.gpr[1], rs_val);
    CHECK_EQ(cpu.gpr[2], rt_val);
    CHECK_EQ(cpu.gpr[3], SENTINEL);
    CHECK_EQ(cpu.hi, HI_INIT);
    CHECK_EQ(cpu.lo, LO_INIT);
}

static void i_exc(unsigned op, uint64_t rs_val, uint16_t imm, uint32_t status, int code) {
    fresh(status);
    cpu.gpr[1] = rs_val;
    cpu.gpr[2] = SENTINEL;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(op, 1, 2, imm)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, code);
    CHECK_EQ(cpu.gpr[1], rs_val);
    CHECK_EQ(cpu.gpr[2], SENTINEL);
}

/* Multiply/divide: HI/LO results; GPRs must be untouched. */
static void muldiv(unsigned funct, uint64_t rs_val, uint64_t rt_val, uint64_t exp_hi,
                   uint64_t exp_lo) {
    fresh(ST_KERNEL);
    cpu.gpr[1] = rs_val;
    cpu.gpr[2] = rt_val;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(funct, 1, 2, 0, 0)), VR4300_OK);
    CHECK_EQ(cpu.hi, exp_hi);
    CHECK_EQ(cpu.lo, exp_lo);
    CHECK_EQ(cpu.gpr[1], rs_val);
    CHECK_EQ(cpu.gpr[2], rt_val);
    for (unsigned r = 3; r < 32; r++)
        CHECK_EQ(cpu.gpr[r], 0);
}

#define OV VR4300_EXC_OV
#define RI VR4300_EXC_RI

/* ---- ALU immediate (Tables 3-4, 3-5) ------------------------------------- */

static void test_addi(void) { /* p.372 */
    CHECK_EQ(itype(OP_ADDI, 5, 0xFFFF), 4);                        /* imm sign-extended: -1 */
    CHECK_EQ(itype(OP_ADDI, 0, 0x8000), 0xFFFFFFFFFFFF8000ull);    /* -32768 */
    CHECK_EQ(itype(OP_ADDI, 0x7FFFFFF0, 0x000F), 0x7FFFFFFF);      /* largest, no overflow */
    CHECK_EQ(itype(OP_ADDI, 0x7FFFFFFF, 0xFFFF), 0x7FFFFFFE);
    CHECK_EQ(itype(OP_ADDI, 0xFFFFFFFF80000001ull, 0xFFFF), 0xFFFFFFFF80000000ull);
    i_exc(OP_ADDI, 0x7FFFFFFF, 0x0001, ST_KERNEL, OV);              /* + overflow */
    i_exc(OP_ADDI, 0xFFFFFFFF80000000ull, 0xFFFF, ST_KERNEL, OV);   /* - overflow */
    /* Boundary with the largest positive immediate. */
    CHECK_EQ(itype(OP_ADDI, 0x7FFF8000, 0x7FFF), 0x7FFFFFFF);       /* exactly INT32_MAX */
    i_exc(OP_ADDI, 0x7FFF8001, 0x7FFF, ST_KERNEL, OV);              /* INT32_MAX + 1 */
    /* Boundary with the most negative immediate. */
    CHECK_EQ(itype(OP_ADDI, 0xFFFFFFFF80008000ull, 0x8000), 0xFFFFFFFF80000000ull);
    i_exc(OP_ADDI, 0xFFFFFFFF80007FFFull, 0x8000, ST_KERNEL, OV);
    /* rt == r0: overflow still raised, no write */
    fresh(ST_KERNEL);
    cpu.gpr[1] = 0x7FFFFFFF;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_ADDI, 1, 0, 1)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, OV);
}

static void test_addiu(void) { /* p.373: never traps */
    CHECK_EQ(itype(OP_ADDIU, 0x7FFFFFFF, 0x0001), 0xFFFFFFFF80000000ull); /* wraps, sign-extended */
    CHECK_EQ(itype(OP_ADDIU, 0xFFFFFFFF80000000ull, 0xFFFF), 0x7FFFFFFF);
    CHECK_EQ(itype(OP_ADDIU, 0xFFFFFFFFFFFFFFFFull, 0x0001), 0);
    CHECK_EQ(itype(OP_ADDIU, 0, 0x8000), 0xFFFFFFFFFFFF8000ull);
}

static void test_slti(void) { /* p.506: signed compare with sign-extended imm */
    CHECK_EQ(itype(OP_SLTI, 0xFFFFFFFFFFFFFFFEull, 0xFFFF), 1); /* -2 < -1 */
    CHECK_EQ(itype(OP_SLTI, 0, 0xFFFF), 0);                     /* 0 < -1 false */
    CHECK_EQ(itype(OP_SLTI, 5, 5), 0);                          /* equal */
    CHECK_EQ(itype(OP_SLTI, 4, 5), 1);
    CHECK_EQ(itype(OP_SLTI, 0x8000000000000000ull, 0x7FFF), 1); /* subtraction would overflow */
    CHECK_EQ(itype(OP_SLTI, 0x7FFFFFFFFFFFFFFFull, 0x8000), 0);
}

static void test_sltiu(void) { /* p.507: imm sign-extended, then unsigned compare */
    CHECK_EQ(itype(OP_SLTIU, 0x7FFFFFFFFFFFFFFFull, 0xFFFF), 1); /* < 0xFFFF...FFFF */
    CHECK_EQ(itype(OP_SLTIU, 0xFFFFFFFFFFFFFFFFull, 0xFFFF), 0); /* equal */
    CHECK_EQ(itype(OP_SLTIU, 0xFFFFFFFFFFFF7FFFull, 0x8000), 1); /* < 0xFFFF...8000 */
    CHECK_EQ(itype(OP_SLTIU, 0xFFFFFFFFFFFFFFFFull, 0x0001), 0);
    CHECK_EQ(itype(OP_SLTIU, 0, 0x0001), 1);
}

static void test_andi_ori_xori(void) { /* pp.376, 485, 543: imm zero-extended */
    CHECK_EQ(itype(OP_ANDI, 0xFFFFFFFFFFFFFFFFull, 0x8000), 0x8000);
    CHECK_EQ(itype(OP_ANDI, 0xFFFFFFFFFFFF1234ull, 0x00FF), 0x34);
    CHECK_EQ(itype(OP_ORI, 0xFFFFFFFF00000000ull, 0x8001), 0xFFFFFFFF00008001ull);
    CHECK_EQ(itype(OP_ORI, 0, 0xFFFF), 0xFFFF);
    CHECK_EQ(itype(OP_XORI, 0xFFFFFFFFFFFFFFFFull, 0x00FF), 0xFFFFFFFFFFFFFF00ull);
    CHECK_EQ(itype(OP_XORI, 0x8000, 0x8000), 0);
}

static void test_lui(void) { /* p.457: (imm15)^32 || imm || 0^16 */
    fresh(ST_KERNEL);
    cpu.gpr[2] = SENTINEL;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LUI, 0, 2, 0x1234)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x12340000);
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LUI, 0, 2, 0x8000)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFF80000000ull);
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LUI, 0, 2, 0xFFFF)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFFFFFF0000ull);
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LUI, 0, 2, 0x7FFF)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x7FFF0000);
}

static void test_daddi(void) { /* p.410 */
    CHECK_EQ(itype(OP_DADDI, 0, 0xFFFF), 0xFFFFFFFFFFFFFFFFull);
    CHECK_EQ(itype(OP_DADDI, 0xFFFFFFFF, 0x0001), 0x100000000ull); /* no 32-bit wrap */
    CHECK_EQ(itype(OP_DADDI, 0x7FFFFFFF, 0x0001), 0x80000000ull);  /* no sign-extension */
    i_exc(OP_DADDI, 0x7FFFFFFFFFFFFFFFull, 0x0001, ST_KERNEL, OV);
    i_exc(OP_DADDI, 0x8000000000000000ull, 0xFFFF, ST_KERNEL, OV);
}

static void test_daddiu(void) { /* p.411 */
    CHECK_EQ(itype(OP_DADDIU, 0x7FFFFFFFFFFFFFFFull, 0x0001), 0x8000000000000000ull);
    CHECK_EQ(itype(OP_DADDIU, 0x8000000000000000ull, 0xFFFF), 0x7FFFFFFFFFFFFFFFull);
    CHECK_EQ(itype(OP_DADDIU, 0x7FFFFFFF, 0x0001), 0x80000000ull);
}

/* ---- three-operand (Tables 3-6, 3-7) -------------------------------------- */

static void test_add(void) { /* p.371 */
    CHECK_EQ(rtype(F_ADD, 1, 2), 3);
    CHECK_EQ(rtype(F_ADD, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull), 0xFFFFFFFFFFFFFFFEull);
    CHECK_EQ(rtype(F_ADD, 0x7FFFFFF0, 0x0F), 0x7FFFFFFF);
    CHECK_EQ(rtype(F_ADD, 0xFFFFFFFF80000000ull, 0), 0xFFFFFFFF80000000ull);
    CHECK_EQ(rtype(F_ADD, 0x7FFFFFFF, 0xFFFFFFFF80000000ull), 0xFFFFFFFFFFFFFFFFull);
    r_exc(F_ADD, 0x7FFFFFFF, 1, ST_KERNEL, OV);
    r_exc(F_ADD, 0xFFFFFFFF80000000ull, 0xFFFFFFFFFFFFFFFFull, ST_KERNEL, OV);
    r_exc(F_ADD, 0xFFFFFFFF80000000ull, 0xFFFFFFFF80000000ull, ST_KERNEL, OV);
    /* Operands not sign-extended (manual: "must be"): Operation line gives
       temp = full sum, result = sext(temp31..0). 0x1_00000001 + 1 -> 2. */
    CHECK_EQ(rtype(F_ADD, 0x0000000100000001ull, 1), 2);
}

static void test_addu(void) { /* p.374: never traps */
    CHECK_EQ(rtype(F_ADDU, 0x7FFFFFFF, 1), 0xFFFFFFFF80000000ull);
    CHECK_EQ(rtype(F_ADDU, 0xFFFFFFFFFFFFFFFFull, 1), 0);
    CHECK_EQ(rtype(F_ADDU, 0xFFFFFFFF80000000ull, 0xFFFFFFFF80000000ull), 0);
}

static void test_sub(void) { /* p.513: rd <- rs - rt */
    CHECK_EQ(rtype(F_SUB, 5, 3), 2);
    CHECK_EQ(rtype(F_SUB, 3, 5), 0xFFFFFFFFFFFFFFFEull); /* operand order is rs - rt */
    CHECK_EQ(rtype(F_SUB, 0, 0x7FFFFFFF), 0xFFFFFFFF80000001ull);
    r_exc(F_SUB, 0xFFFFFFFF80000000ull, 1, ST_KERNEL, OV);
    r_exc(F_SUB, 0x7FFFFFFF, 0xFFFFFFFFFFFFFFFFull, ST_KERNEL, OV);
    r_exc(F_SUB, 0, 0xFFFFFFFF80000000ull, ST_KERNEL, OV); /* 0 - (-2^31) */
}

static void test_subu(void) { /* p.514 */
    CHECK_EQ(rtype(F_SUBU, 0xFFFFFFFF80000000ull, 1), 0x7FFFFFFF);
    CHECK_EQ(rtype(F_SUBU, 0, 1), 0xFFFFFFFFFFFFFFFFull);
    CHECK_EQ(rtype(F_SUBU, 0, 0xFFFFFFFF80000000ull), 0xFFFFFFFF80000000ull);
}

static void test_dadd(void) { /* p.409 */
    CHECK_EQ(rtype(F_DADD, 1, 2), 3);
    CHECK_EQ(rtype(F_DADD, 0x7FFFFFFF, 1), 0x80000000ull); /* differs from ADD */
    CHECK_EQ(rtype(F_DADD, 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull), 0xFFFFFFFFFFFFFFFFull);
    r_exc(F_DADD, 0x7FFFFFFFFFFFFFFFull, 1, ST_KERNEL, OV);
    r_exc(F_DADD, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull, ST_KERNEL, OV);
}

static void test_daddu(void) { /* p.412 */
    CHECK_EQ(rtype(F_DADDU, 0x7FFFFFFFFFFFFFFFull, 1), 0x8000000000000000ull);
    CHECK_EQ(rtype(F_DADDU, 0xFFFFFFFFFFFFFFFFull, 1), 0);
}

static void test_dsub(void) { /* p.432 */
    CHECK_EQ(rtype(F_DSUB, 5, 7), 0xFFFFFFFFFFFFFFFEull);
    CHECK_EQ(rtype(F_DSUB, 0, 0x7FFFFFFFFFFFFFFFull), 0x8000000000000001ull);
    r_exc(F_DSUB, 0x8000000000000000ull, 1, ST_KERNEL, OV);
    r_exc(F_DSUB, 0, 0x8000000000000000ull, ST_KERNEL, OV);
}

static void test_dsubu(void) { /* p.433 */
    CHECK_EQ(rtype(F_DSUBU, 0x8000000000000000ull, 1), 0x7FFFFFFFFFFFFFFFull);
    CHECK_EQ(rtype(F_DSUBU, 0, 1), 0xFFFFFFFFFFFFFFFFull);
}

static void test_logic(void) { /* pp.375, 483, 484, 542: full 64-bit */
    const uint64_t a = 0xF0F0F0F0F0F0F0F0ull, b = 0xFF00FF00FF00FF00ull;
    CHECK_EQ(rtype(F_AND, a, b), 0xF000F000F000F000ull);
    CHECK_EQ(rtype(F_OR, a, b), 0xFFF0FFF0FFF0FFF0ull);
    CHECK_EQ(rtype(F_XOR, a, b), 0x0FF00FF00FF00FF0ull);
    CHECK_EQ(rtype(F_NOR, a, b), 0x000F000F000F000Full);
    CHECK_EQ(rtype(F_NOR, 0, 0), 0xFFFFFFFFFFFFFFFFull);
}

static void test_slt_sltu(void) { /* pp.505, 508 */
    CHECK_EQ(rtype(F_SLT, 0xFFFFFFFFFFFFFFFFull, 1), 1);
    CHECK_EQ(rtype(F_SLT, 1, 0xFFFFFFFFFFFFFFFFull), 0);
    CHECK_EQ(rtype(F_SLT, 7, 7), 0);
    CHECK_EQ(rtype(F_SLT, 0x8000000000000000ull, 0x7FFFFFFFFFFFFFFFull), 1); /* sub overflows */
    CHECK_EQ(rtype(F_SLT, 0x100000000ull, 1), 0); /* full 64-bit compare */
    CHECK_EQ(rtype(F_SLTU, 1, 0xFFFFFFFFFFFFFFFFull), 1);
    CHECK_EQ(rtype(F_SLTU, 0xFFFFFFFFFFFFFFFFull, 1), 0);
    CHECK_EQ(rtype(F_SLTU, 7, 7), 0);
    CHECK_EQ(rtype(F_SLTU, 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull), 1);
}

/* ---- shifts (Tables 3-8, 3-9) ---------------------------------------------- */

static void test_sll(void) { /* p.503 */
    CHECK_EQ(shift(F_SLL, 1, 31), 0xFFFFFFFF80000000ull);
    CHECK_EQ(shift(F_SLL, 1, 4), 16);
    CHECK_EQ(shift(F_SLL, 0x00000000FFFFFFFFull, 0), 0xFFFFFFFFFFFFFFFFull); /* sa=0 sign-extends */
    CHECK_EQ(shift(F_SLL, 0x0000000180000001ull, 1), 2); /* only bits 31..0 used */
    CHECK_EQ(shift(F_SLL, 0x40000000, 1), 0xFFFFFFFF80000000ull);
}

static void test_srl(void) { /* p.511 */
    CHECK_EQ(shift(F_SRL, 0xFFFFFFFF80000000ull, 1), 0x40000000);
    CHECK_EQ(shift(F_SRL, 0x0000000080000000ull, 0), 0xFFFFFFFF80000000ull); /* sa=0: temp31=1 */
    CHECK_EQ(shift(F_SRL, 0xFFFFFFFF00000000ull, 4), 0);
    CHECK_EQ(shift(F_SRL, 0xFFFFFFFFFFFFFFFFull, 31), 1);
}

static void test_sra(void) { /* p.509 */
    CHECK_EQ(shift(F_SRA, 0xFFFFFFFF80000000ull, 4), 0xFFFFFFFFF8000000ull);
    CHECK_EQ(shift(F_SRA, 0x7FFFFFF0, 4), 0x07FFFFFF);
    CHECK_EQ(shift(F_SRA, 0xFFFFFFFF80000000ull, 31), 0xFFFFFFFFFFFFFFFFull);
    CHECK_EQ(shift(F_SRA, 0x0000000080000000ull, 0), 0xFFFFFFFF80000000ull);
    /* Was written from the manual (only GPR[rt]31..0 used); the value is the
       same under the hardware model: 0x1_80000000 >> 1 = 0xC0000000 */
    CHECK_EQ(shift(F_SRA, 0x0000000180000000ull, 1), 0xFFFFFFFFC0000000ull);
    /* Hardware model (Dillon's n64-tests, user decision 2026-12-03): the
       64-bit register is shifted, then bits 31..0 sign-extended. Each of these
       fails under the manual's formula (p.509). */
    CHECK_EQ(shift(F_SRA, 0x0000000080000000ull, 4), 0x08000000);             /* manual: 0xFFFFFFFFF8000000 */
    CHECK_EQ(shift(F_SRA, 0x0000000100000000ull, 1), 0xFFFFFFFF80000000ull);  /* manual: 0 */
    CHECK_EQ(shift(F_SRA, 0xFFFFFFFF7FFFFFFFull, 31), 0xFFFFFFFFFFFFFFFEull); /* manual: 0 */
    CHECK_EQ(shift(F_SRA, 0x123456789ABCDEF0ull, 8), 0x789ABCDE);             /* manual: 0xFFFFFFFFFF9ABCDE */
}

static void test_sllv_srlv_srav(void) { /* pp.504, 512, 510: amount = rs4..0 */
    CHECK_EQ(rtype(F_SLLV, 33, 1), 2);
    CHECK_EQ(rtype(F_SLLV, 0xFFFFFFFFFFFFFFE0ull, 0x80000000), 0xFFFFFFFF80000000ull);
    CHECK_EQ(rtype(F_SLLV, 31, 1), 0xFFFFFFFF80000000ull);
    CHECK_EQ(rtype(F_SRLV, 36, 0x80000000), 0x08000000);
    CHECK_EQ(rtype(F_SRLV, 0, 0x80000000), 0xFFFFFFFF80000000ull);
    CHECK_EQ(rtype(F_SRLV, 31, 0xFFFFFFFF80000000ull), 1);
    /* Changed 2026-12-03 (user decision: hardware over manual p.510): was
       0xFFFFFFFFFFFFFFFF from the manual's formula; hardware shifts the 64-bit
       register, so 0x00000000_80000000 >> 31 = 1. */
    CHECK_EQ(rtype(F_SRAV, 63, 0x80000000), 1);
    CHECK_EQ(rtype(F_SRAV, 63, 0xFFFFFFFF80000000ull), 0xFFFFFFFFFFFFFFFFull);
    CHECK_EQ(rtype(F_SRAV, 0x20, 0x0000000100000000ull), 0);                       /* amount 0 */
    CHECK_EQ(rtype(F_SRAV, 0x21, 0x0000000100000000ull), 0xFFFFFFFF80000000ull);    /* manual: 0 */
    CHECK_EQ(rtype(F_SRAV, 8, 0x123456789ABCDEF0ull), 0x789ABCDE);                  /* manual: 0xFFFFFFFFFF9ABCDE */
    CHECK_EQ(rtype(F_SRAV, 4, 0x7FFFFFF0), 0x07FFFFFF);
    CHECK_EQ(rtype(F_SRAV, 32, 0xFFFFFFFF80000000ull), 0xFFFFFFFF80000000ull);
}

static void test_dsll_dsrl_dsra(void) { /* pp.423, 429, 426 */
    CHECK_EQ(shift(F_DSLL, 1, 31), 0x80000000ull); /* no sign-extension */
    CHECK_EQ(shift(F_DSLL, 0x8000000000000001ull, 1), 2);
    CHECK_EQ(shift(F_DSLL, 0x123456789ABCDEF0ull, 0), 0x123456789ABCDEF0ull);
    CHECK_EQ(shift(F_DSRL, 0x8000000000000000ull, 1), 0x4000000000000000ull);
    CHECK_EQ(shift(F_DSRL, 0xFFFFFFFFFFFFFFFFull, 31), 0x1FFFFFFFFull);
    CHECK_EQ(shift(F_DSRA, 0x8000000000000000ull, 4), 0xF800000000000000ull);
    CHECK_EQ(shift(F_DSRA, 0x7000000000000000ull, 4), 0x0700000000000000ull);
}

static void test_dshift32(void) { /* pp.425, 431, 428: shift by 32+sa */
    CHECK_EQ(shift(F_DSLL32, 1, 0), 0x100000000ull);
    CHECK_EQ(shift(F_DSLL32, 1, 31), 0x8000000000000000ull);
    CHECK_EQ(shift(F_DSLL32, 0xFFFFFFFF00000001ull, 0), 0x100000000ull);
    CHECK_EQ(shift(F_DSRL32, 0x8000000000000000ull, 31), 1);
    CHECK_EQ(shift(F_DSRL32, 0x8000000000000000ull, 0), 0x80000000ull);
    CHECK_EQ(shift(F_DSRA32, 0x8000000000000000ull, 31), 0xFFFFFFFFFFFFFFFFull);
    CHECK_EQ(shift(F_DSRA32, 0x8000000000000000ull, 0), 0xFFFFFFFF80000000ull);
    CHECK_EQ(shift(F_DSRA32, 0x7FFFFFFF00000000ull, 0), 0x7FFFFFFFull);
}

static void test_dshiftv(void) { /* pp.424, 430, 427: amount = rs5..0 */
    CHECK_EQ(rtype(F_DSLLV, 68, 1), 16);
    CHECK_EQ(rtype(F_DSLLV, 63, 1), 0x8000000000000000ull);
    CHECK_EQ(rtype(F_DSRLV, 63, 0x8000000000000000ull), 1);
    CHECK_EQ(rtype(F_DSRLV, 32, 0xFFFFFFFF00000000ull), 0xFFFFFFFFull);
    CHECK_EQ(rtype(F_DSRAV, 0x40, 0x8000000000000000ull), 0x8000000000000000ull);
    CHECK_EQ(rtype(F_DSRAV, 63, 0x8000000000000000ull), 0xFFFFFFFFFFFFFFFFull);
}

/* ---- multiply / divide (Tables 3-10, 3-11) -------------------------------- */

static void test_mult(void) { /* pp.479-480 */
    muldiv(F_MULT, 3, 0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFAull);
    muldiv(F_MULT, 0x7FFFFFFF, 0x7FFFFFFF, 0x3FFFFFFF, 1);
    muldiv(F_MULT, 0xFFFFFFFF80000000ull, 0xFFFFFFFF80000000ull, 0x40000000, 0);
    muldiv(F_MULT, 0xFFFFFFFF80000000ull, 1, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFF80000000ull);
    muldiv(F_MULT, 0x10000, 0x8000, 0, 0xFFFFFFFF80000000ull); /* LO word sign-extended */
    /* History: expected HI 0 / LO 6 ("uses rs31..0 only", p.479). Changed to
       hardware (user-approved contradiction): rs is used as a 64-bit value,
       0x100000002 * 3 = 0x300000006. See test_mult_hardware_operands. */
    muldiv(F_MULT, 0x0000000100000002ull, 3, 3, 6);
}

/* CONTRADICTS THE MANUAL (user-approved: follow hardware). nemu64-test
   arithmetic/mul.rs vectors (rs, rt, HI, LO): rs is a 64-bit and rt a 35-bit
   signed value, the low 64 bits of the product are split into HI/LO and each
   sign-extended from bit 31. Every case here fails with the manual's
   GPR[rs]31..0 * GPR[rt]31..0. */
static void test_mult_hardware_operands(void) {
    muldiv(F_MULT, 0xFFFFFFFFull, 0x10, 0xF, 0xFFFFFFFFFFFFFFF0ull);
    muldiv(F_MULT, 0xEEFFFFFFFFull, 0x10, 0xEEF, 0xFFFFFFFFFFFFFFF0ull);
    muldiv(F_MULT, 0x10, 0xEEFFFFFFFFull, 0xFFFFFFFFFFFFFFEFull, 0xFFFFFFFFFFFFFFF0ull);
    muldiv(F_MULT, 0xFF012345678ull, 0x12334, 0x12212175, 0x30EBF860);
    muldiv(F_MULT, 0xF70000001ull, 0x10, 0xF7, 0x10);
    muldiv(F_MULT, 0x10, 0xF70000001ull, 0xFFFFFFFFFFFFFFF7ull, 0x10);
    muldiv(F_MULT, 0xF00000000ull, 0x10, 0xF0, 0);
    muldiv(F_MULT, 0x10, 0xF00000000ull, 0xFFFFFFFFFFFFFFF0ull, 0);
    muldiv(F_MULT, 0xC00000000ull, 1, 0xC, 0);
    muldiv(F_MULT, 1, 0xC00000000ull, 0xFFFFFFFFFFFFFFFCull, 0);
    muldiv(F_MULT, 0x200000000ull, 1, 2, 0);
    muldiv(F_MULT, 1, 0x200000000ull, 2, 0);
    muldiv(F_MULT, 0x400000000ull, 1, 4, 0);
    muldiv(F_MULT, 1, 0x400000000ull, 0xFFFFFFFFFFFFFFFCull, 0); /* rt bit 34 = sign */
    muldiv(F_MULT, 0x800000000ull, 1, 8, 0);
    muldiv(F_MULT, 1, 0x800000000ull, 0, 0);                     /* rt bit 35 ignored */
}

static void test_multu(void) { /* pp.481-482 */
    muldiv(F_MULTU, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFEull, 1);
    muldiv(F_MULTU, 0xFFFFFFFF80000000ull, 2, 1, 0);
    muldiv(F_MULTU, 0x10000, 0x8000, 0, 0xFFFFFFFF80000000ull);
}

static void test_dmult(void) { /* p.421 */
    muldiv(F_DMULT, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0, 1);
    muldiv(F_DMULT, 0x8000000000000000ull, 0x8000000000000000ull, 0x4000000000000000ull, 0);
    muldiv(F_DMULT, 0x8000000000000000ull, 1, 0xFFFFFFFFFFFFFFFFull, 0x8000000000000000ull);
    muldiv(F_DMULT, 3, 0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFAull);
    muldiv(F_DMULT, 0x7FFFFFFFFFFFFFFFull, 0x7FFFFFFFFFFFFFFFull, 0x3FFFFFFFFFFFFFFFull, 1);
    muldiv(F_DMULT, 0x123456789ABCDEF0ull, 0xF0123456789ABCDFull,
           0xFEDE05FF528828BDull, 0xDDC927701A9E7310ull);
}

static void test_dmultu(void) { /* p.422 */
    muldiv(F_DMULTU, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFEull, 1);
    muldiv(F_DMULTU, 0x100000000ull, 0x100000000ull, 1, 0);
    muldiv(F_DMULTU, 0x123456789ABCDEF0ull, 0x0FEDCBA987654321ull,
           0x0121FA00AD77D742ull, 0x2236D88FE5618CF0ull);
}

#ifdef __SIZEOF_INT128__
__extension__ typedef unsigned __int128 u128;
__extension__ typedef __int128 s128;
/* DMULT/DMULTU vs the Operation line t <- GPR[rs] * GPR[rt] computed in 128 bits. */
static void test_dmult_oracle(void) {
    uint64_t x = 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 2000; i++) {
        uint64_t a = (x ^= x << 13, x ^= x >> 7, x ^= x << 17);
        uint64_t b = (x ^= x << 13, x ^= x >> 7, x ^= x << 17);
        u128 tu = (u128)a * b;
        s128 ts = (s128)(int64_t)a * (s128)(int64_t)b;
        u128 ts_bits = (u128)ts;
        muldiv(F_DMULTU, a, b, (uint64_t)(tu >> 64), (uint64_t)tu);
        muldiv(F_DMULT, a, b, (uint64_t)(ts_bits >> 64), (uint64_t)ts_bits);
    }
}
#endif

static void test_div(void) { /* pp.415-416 */
    muldiv(F_DIV, 7, 2, 1, 3);
    muldiv(F_DIV, 0xFFFFFFFF80000000ull, 1, 0, 0xFFFFFFFF80000000ull);
    muldiv(F_DIV, 0x0000000100000006ull, 3, 0, 2); /* uses rs31..0 only */
    /* Negative operands: rounding direction is not stated by the manual;
       truncation toward zero assumed (see report). */
    muldiv(F_DIV, 0xFFFFFFFFFFFFFFF9ull, 2, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFDull); /* -7/2 */
    muldiv(F_DIV, 7, 0xFFFFFFFFFFFFFFFEull, 1, 0xFFFFFFFFFFFFFFFDull);                      /* 7/-2 */
    muldiv(F_DIV, 0xFFFFFFFFFFFFFFF9ull, 0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFFull, 3);  /* -7/-2 */
    /* -2^31 / -1: manual says no exception; quotient 2^31 truncated to 32 bits,
       then (q31)^32 || q31..0. */
    muldiv(F_DIV, 0xFFFFFFFF80000000ull, 0xFFFFFFFFFFFFFFFFull, 0, 0xFFFFFFFF80000000ull);
}

static void test_divu(void) { /* pp.417-418 */
    muldiv(F_DIVU, 0xFFFFFFFFFFFFFFFFull, 2, 1, 0x7FFFFFFF);
    muldiv(F_DIVU, 0xFFFFFFFFFFFFFFFFull, 0x10000, 0xFFFF, 0xFFFF);
    muldiv(F_DIVU, 0xFFFFFFFFFFFFFFFEull, 1, 0, 0xFFFFFFFFFFFFFFFEull); /* LO sign-extended */
    muldiv(F_DIVU, 0xFFFFFFFF80000000ull, 0xFFFFFFFF80000000ull, 0, 1);
    muldiv(F_DIVU, 5, 7, 5, 0);
}

static void test_ddiv(void) { /* p.413 */
    muldiv(F_DDIV, 7, 2, 1, 3);
    muldiv(F_DDIV, 0xFFFFFFFFFFFFFFF9ull, 2, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFDull);
    muldiv(F_DDIV, 0x7FFFFFFFFFFFFFFFull, 0x100000000ull, 0xFFFFFFFF, 0x7FFFFFFF);
    /* -2^63 / -1: no exception per manual; 2^63 truncated to 64 bits. */
    muldiv(F_DDIV, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull, 0, 0x8000000000000000ull);
}

static void test_ddivu(void) { /* p.414 */
    muldiv(F_DDIVU, 0xFFFFFFFFFFFFFFFFull, 2, 1, 0x7FFFFFFFFFFFFFFFull);
    muldiv(F_DDIVU, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0, 1);
    muldiv(F_DDIVU, 5, 7, 5, 0);
    muldiv(F_DDIVU, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0);
}

/* DIV by zero. CONTRADICTS THE MANUAL (user-approved: follow hardware).
   Hi = dividend; Lo = -1 for a dividend >= 0, +1 for a dividend < 0
   (nemu64-test arithmetic/div.rs, e.g. (0x1234567, 0) -> Lo -1,
   (0xFFFFFFFFF1234567, 0) -> Lo 1).
   History:
   - Until the FPU phase these cases lived in test_div_by_zero_not_from_manual
     with Lo -1 / +1 (the divide-algorithm guess).
   - Then Appendix B.1.6 (p.631) was found, and its VR4300 row gave Lo =
     0x7FFFFFFF (>= 0) / 0x80000001 (< 0). Those were the expected values until
     the nemu64-test triage showed hardware gives -1 / +1, which is the table's
     VR4400 row. Each line keeps the old Lo in a comment. */
static void test_div_by_zero_appendix_b(void) {
    muldiv(F_DIV, 5, 0, 5, 0xFFFFFFFFFFFFFFFFull);                    /* was 0x7FFFFFFF */
    muldiv(F_DIV, 0xFFFFFFFFFFFFFFFBull, 0, 0xFFFFFFFFFFFFFFFBull, 1); /* was 0x..80000001 */
    muldiv(F_DIV, 7, 0xFFFFFFFF00000000ull, 7, 0xFFFFFFFFFFFFFFFFull); /* rt31..0 == 0; was 0x7FFFFFFF */
    muldiv(F_DIV, 0, 0, 0, 0xFFFFFFFFFFFFFFFFull);                    /* 0 is ">= 0"; was 0x7FFFFFFF */
    muldiv(F_DIV, 0x7FFFFFFF, 0, 0x7FFFFFFF, 0xFFFFFFFFFFFFFFFFull);  /* was 0x7FFFFFFF */
    muldiv(F_DIV, 0xFFFFFFFF80000000ull, 0, 0xFFFFFFFF80000000ull, 1); /* was 0x..80000001 */
    muldiv(F_DIV, 0xFFFFFFFFFFFFFFFFull, 0, 0xFFFFFFFFFFFFFFFFull, 1); /* was 0x..80000001 */
    /* nemu64-test vectors */
    muldiv(F_DIV, 0x1234567, 0, 0x1234567, 0xFFFFFFFFFFFFFFFFull);
    muldiv(F_DIV, 0xFFFFFFFFF1234567ull, 0, 0xFFFFFFFFF1234567ull, 1);
}

/* Manual: result undefined, no exception. Only the "no exception, no GPR
   change, no crash" part is from the manual; the HI/LO values pin the chosen
   behaviour in vr4300.c:divide_by_zero() so any change is deliberate. */
static void test_div_by_zero_not_from_manual(void) {
    muldiv(F_DIVU, 0xFFFFFFFF80000000ull, 0, 0xFFFFFFFF80000000ull, 0xFFFFFFFFFFFFFFFFull);
    muldiv(F_DDIV, 5, 0, 5, 0xFFFFFFFFFFFFFFFFull);
    muldiv(F_DDIV, 0x8000000000000000ull, 0, 0x8000000000000000ull, 1);
    muldiv(F_DDIVU, 0x8000000000000000ull, 0, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull);
}

static void test_hilo_moves(void) { /* pp.472-478 */
    fresh(ST_KERNEL);
    cpu.gpr[1] = 0x0123456789ABCDEFull;
    cpu.gpr[2] = 0xFEDCBA9876543210ull;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_MTHI, 1, 0, 0, 0)), VR4300_OK);
    CHECK_EQ(cpu.hi, 0x0123456789ABCDEFull);
    CHECK_EQ(cpu.lo, LO_INIT);
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_MTLO, 2, 0, 0, 0)), VR4300_OK);
    CHECK_EQ(cpu.lo, 0xFEDCBA9876543210ull);
    CHECK_EQ(cpu.hi, 0x0123456789ABCDEFull);
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_MFHI, 0, 0, 5, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[5], 0x0123456789ABCDEFull);
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_MFLO, 0, 0, 6, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[6], 0xFEDCBA9876543210ull);
    /* MFHI/MFLO to r0 are discarded */
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_MFHI, 0, 0, 0, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[0], 0);
    /* MTHI from r0 writes zero */
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_MTHI, 0, 0, 0, 0)), VR4300_OK);
    CHECK_EQ(cpu.hi, 0);
}

/* ---- cross-cutting -------------------------------------------------------- */

static void test_r0_is_zero(void) { /* p.365: writes to GPR[0] have no effect */
    fresh(ST_KERNEL);
    cpu.gpr[1] = 0x1234;
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_LUI, 0, 0, 0xFFFF)), VR4300_OK);
    CHECK_EQ(vr4300_execute(&cpu, enc_i(OP_ADDIU, 1, 0, 1)), VR4300_OK);
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_OR, 1, 1, 0, 0)), VR4300_OK);
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_DSLL32, 0, 1, 0, 3)), VR4300_OK);
    CHECK_EQ(cpu.gpr[0], 0);
    /* reading r0 yields 0 */
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_NOR, 0, 0, 4, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[4], 0xFFFFFFFFFFFFFFFFull);
}

static void test_nop(void) { /* 0x00000000 = SLL r0, r0, 0 */
    fresh(ST_KERNEL);
    for (unsigned r = 1; r < 32; r++)
        cpu.gpr[r] = r * 0x0101010101010101ull;
    Vr4300 before = cpu;
    CHECK_EQ(vr4300_execute(&cpu, 0x00000000), VR4300_OK);
    for (unsigned r = 0; r < 32; r++)
        CHECK_EQ(cpu.gpr[r], before.gpr[r]);
    CHECK_EQ(cpu.hi, before.hi);
    CHECK_EQ(cpu.lo, before.lo);
}

static void test_register_aliasing(void) { /* rd == rs == rt */
    fresh(ST_KERNEL);
    cpu.gpr[7] = 21;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_ADDU, 7, 7, 7, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[7], 42);
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_SUBU, 7, 7, 7, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[7], 0);
    cpu.gpr[7] = 3;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_SLLV, 7, 7, 7, 0)), VR4300_OK); /* 3 << 3 */
    CHECK_EQ(cpu.gpr[7], 24);
}

/* 64-bit (MIPS III) ops: RI unless Kernel mode or SX/UX enabled (p.169, 409-433). */
static void test_64bit_mode_gating(void) {
    static const unsigned rfuncts[] = { F_DADD, F_DADDU, F_DSUB, F_DSUBU, F_DSLLV, F_DSRLV,
                                        F_DSRAV, F_DSLL, F_DSRL, F_DSRA, F_DSLL32,
                                        F_DSRL32, F_DSRA32, F_DMULT, F_DMULTU, F_DDIV,
                                        F_DDIVU };
    static const unsigned iops[] = { OP_DADDI, OP_DADDIU };
    static const uint32_t ri_modes[] = { ST_USER, ST_SUPERVISOR, ST_USER | VR4300_STATUS_SX,
                                         ST_SUPERVISOR | VR4300_STATUS_UX };
    static const uint32_t ok_modes[] = {
        ST_KERNEL, ST_KERNEL | VR4300_STATUS_KX, ST_USER | VR4300_STATUS_UX,
        ST_SUPERVISOR | VR4300_STATUS_SX, ST_USER | VR4300_STATUS_EXL,
        ST_USER | VR4300_STATUS_ERL, ST_SUPERVISOR | VR4300_STATUS_EXL };

    for (size_t m = 0; m < sizeof ri_modes / sizeof *ri_modes; m++) {
        for (size_t i = 0; i < sizeof rfuncts / sizeof *rfuncts; i++)
            r_exc(rfuncts[i], 1, 1, ri_modes[m], RI);
        for (size_t i = 0; i < sizeof iops / sizeof *iops; i++)
            i_exc(iops[i], 1, 1, ri_modes[m], RI);
    }
    for (size_t m = 0; m < sizeof ok_modes / sizeof *ok_modes; m++) {
        for (size_t i = 0; i < sizeof rfuncts / sizeof *rfuncts; i++) {
            fresh(ok_modes[m]);
            cpu.gpr[1] = cpu.gpr[2] = 1;
            CHECK_EQ(vr4300_execute(&cpu, enc_r(rfuncts[i], 1, 2, 3, 0)), VR4300_OK);
        }
        for (size_t i = 0; i < sizeof iops / sizeof *iops; i++) {
            fresh(ok_modes[m]);
            CHECK_EQ(vr4300_execute(&cpu, enc_i(iops[i], 1, 2, 1)), VR4300_OK);
        }
    }
    /* 32-bit instructions are always allowed, even in 32-bit User mode. */
    fresh(ST_USER);
    cpu.gpr[1] = 2;
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_ADDU, 1, 1, 3, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 4);
    CHECK_EQ(vr4300_execute(&cpu, enc_r(F_MULT, 1, 1, 0, 0)), VR4300_OK);
    CHECK_EQ(cpu.lo, 4);
    /* Overflow takes effect in User mode too; Ov, not RI, for 32-bit ADD. */
    r_exc(F_ADD, 0x7FFFFFFF, 1, ST_USER, OV);
}

static void test_unimplemented_groups(void) {
    /* Not built: COP2 (op 0x12) and LWC2 (op 0x32); the VR4300 has no CP2.
       History: was J (until group 2), then LW and SYSCALL (until group 3),
       then COP1 and TLBWI 0x42000002 (until the COP0 phase), then COP1
       0x44000000 and LWC1 0xC4000000 (until the FPU phase). */
    /* Since the system-layer step these need CU2 = 1: with CU2 = 0 they raise
       Coprocessor Unusable (6.4.12), tested in test_cop2_unusable below.
       MFC2 0x48000000 was checked here until the COP2 latch was added; now
       LDC2 0xD8000000 (still unimplemented with CU2 = 1). */
    fresh(ST_KERNEL | VR4300_STATUS_CU2);
    CHECK_EQ(vr4300_execute(&cpu, 0xD8000000u), VR4300_UNIMPLEMENTED);
    CHECK_EQ(vr4300_execute(&cpu, 0xC8000000u), VR4300_UNIMPLEMENTED);
}

/* NOT FROM THE MANUAL: COP2 with CU2 = 1 (manual silent). Expected values
   are those of nemu64-test COP2MFCBehavior (hardware). */
static void test_cop2_latch_not_from_manual(void) {
    const uint64_t v = 0x0123456789ABCDEFull;
    const uint32_t MTC2 = 0x48800000u, DMTC2 = 0x48A00000u, CTC2 = 0x48C00000u;
    const uint32_t MFC2 = 0x48000000u, DMFC2 = 0x48200000u, CFC2 = 0x48400000u;
    const uint32_t writers[3] = { MTC2, DMTC2, CTC2 };
    for (unsigned w = 0; w < 3; w++) {
        fresh(ST_KERNEL | VR4300_STATUS_CU2);
        cpu.gpr[2] = v;
        /* writer: rt = 2, rd = 5 */
        CHECK_EQ(vr4300_execute(&cpu, writers[w] | (2u << 16) | (5u << 11)), VR4300_OK);
        /* MFC2 r4, $6 (different rd) */
        CHECK_EQ(vr4300_execute(&cpu, MFC2 | (4u << 16) | (6u << 11)), VR4300_OK);
        CHECK_EQ(cpu.gpr[4], 0xFFFFFFFF89ABCDEFull); /* "MFC2 after MTC2" */
        CHECK_EQ(vr4300_execute(&cpu, DMFC2 | (5u << 16) | (31u << 11)), VR4300_OK);
        CHECK_EQ(cpu.gpr[5], v);                     /* "DMFC2 after MTC2" */
        CHECK_EQ(vr4300_execute(&cpu, CFC2 | (6u << 16) | (5u << 11)), VR4300_OK);
        CHECK_EQ(cpu.gpr[6], 0xFFFFFFFF89ABCDEFull);
    }
    /* Other COP2 encodings: RI with CE = 2 (DCFC2 = rs 3, DCTC2 = rs 7, BC2, CO) */
    const uint32_t ri_ops[] = { 0x48600000u, 0x48E00000u, 0x49000000u, 0x4A000000u };
    for (unsigned i = 0; i < 4; i++) {
        fresh(ST_KERNEL | VR4300_STATUS_CU2);
        CHECK_EQ(vr4300_execute(&cpu, ri_ops[i]), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
        CHECK_EQ(cpu.exc_ce, 2);
    }
    /* MFC2 into r0 has no effect */
    fresh(ST_KERNEL | VR4300_STATUS_CU2);
    cpu.cop2_latch = v;
    CHECK_EQ(vr4300_execute(&cpu, MFC2), VR4300_OK);
    CHECK_EQ(cpu.gpr[0], 0);
}

/* NOT FROM THE MANUAL (CE "undefined" except for CpU): CE is cleared on
   other exceptions (nemu64-test expects Cause.CE = 0 there). */
static void test_ce_cleared_not_from_manual(void) {
    fresh(ST_KERNEL);
    CHECK_EQ(vr4300_execute(&cpu, 0x44000000u), VR4300_EXCEPTION); /* MFC1, CU1 = 0 */
    CHECK_EQ(cpu.exc_ce, 1);
    CHECK_EQ(vr4300_execute(&cpu, 0x0000000Du), VR4300_EXCEPTION); /* BREAK */
    CHECK_EQ(cpu.exc_ce, 0);
    CHECK_EQ(vr4300_execute(&cpu, 0x4C000000u), VR4300_EXCEPTION); /* COP3: RI */
    CHECK_EQ(cpu.exc_ce, 0);
}

static void test_cop2_unusable(void) { /* 6.4.12: CU2 = 0 -> CpU, CE = 2 */
    const uint32_t ops[] = { 0x48000000u, /* MFC2 */ 0x48800000u, /* MTC2 */
                             0x4A000000u, /* COP2 CO */ 0xC8000000u, /* LWC2 */
                             0xD8000000u, /* LDC2 */ 0xE8000000u, /* SWC2 */
                             0xF8000000u /* SDC2 */ };
    const uint32_t modes[] = { ST_KERNEL, ST_SUPERVISOR, ST_USER,
                               ST_KERNEL | VR4300_STATUS_CU0 | VR4300_STATUS_CU1 };
    for (unsigned m = 0; m < 4; m++) {
        for (unsigned i = 0; i < sizeof ops / sizeof ops[0]; i++) {
            fresh(modes[m]);
            cpu.gpr[0] = 0;
            CHECK_EQ(vr4300_execute(&cpu, ops[i]), VR4300_EXCEPTION);
            CHECK_EQ(cpu.exc_code, VR4300_EXC_CPU);
            CHECK_EQ(cpu.exc_ce, 2);
        }
    }
    /* COP3 / LWC3 / SWC3 stay Reserved Instruction (Figure 16-1 "*") */
    fresh(ST_KERNEL);
    CHECK_EQ(vr4300_execute(&cpu, 0x4C000000u), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
}

void run_alu_tests(void) {
    RUN(test_addi);
    RUN(test_addiu);
    RUN(test_slti);
    RUN(test_sltiu);
    RUN(test_andi_ori_xori);
    RUN(test_lui);
    RUN(test_daddi);
    RUN(test_daddiu);
    RUN(test_add);
    RUN(test_addu);
    RUN(test_sub);
    RUN(test_subu);
    RUN(test_dadd);
    RUN(test_daddu);
    RUN(test_dsub);
    RUN(test_dsubu);
    RUN(test_logic);
    RUN(test_slt_sltu);
    RUN(test_sll);
    RUN(test_srl);
    RUN(test_sra);
    RUN(test_sllv_srlv_srav);
    RUN(test_dsll_dsrl_dsra);
    RUN(test_dshift32);
    RUN(test_dshiftv);
    RUN(test_mult);
    RUN(test_multu);
    RUN(test_dmult);
    RUN(test_dmultu);
#ifdef __SIZEOF_INT128__
    RUN(test_dmult_oracle);
#endif
    RUN(test_div);
    RUN(test_divu);
    RUN(test_ddiv);
    RUN(test_ddivu);
    RUN(test_div_by_zero_appendix_b);
    RUN(test_mult_hardware_operands);
    RUN(test_div_by_zero_not_from_manual);
    RUN(test_hilo_moves);
    RUN(test_r0_is_zero);
    RUN(test_nop);
    RUN(test_register_aliasing);
    RUN(test_64bit_mode_gating);
    RUN(test_unimplemented_groups);
    RUN(test_cop2_unusable);
    RUN(test_cop2_latch_not_from_manual);
    RUN(test_ce_cleared_not_from_manual);
}
