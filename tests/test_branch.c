/*
 * Group 2 tests: jumps and branches (manual 16.3, pp.385-400, 435-438).
 * Programs are placed in a big-endian test memory and run with vr4300_step().
 */
#include <string.h>

#include "test.h"

enum { OP_REGIMM = 0x01, OP_J = 0x02, OP_JAL = 0x03, OP_BEQ = 0x04, OP_BNE = 0x05,
       OP_BLEZ = 0x06, OP_BGTZ = 0x07, OP_ADDIU_ = 0x09, OP_BEQL = 0x14,
       OP_BNEL = 0x15, OP_BLEZL = 0x16, OP_BGTZL = 0x17 };
enum { RI_BLTZ = 0x00, RI_BGEZ = 0x01, RI_BLTZL = 0x02, RI_BGEZL = 0x03,
       RI_BLTZAL = 0x10, RI_BGEZAL = 0x11, RI_BLTZALL = 0x12, RI_BGEZALL = 0x13 };
enum { F_JR = 0x08, F_JALR = 0x09, F_ADD_ = 0x20 };

#define KSEG0 0xFFFFFFFF80000000ull /* 32-bit kernel address, sign-extended */
#define MEM_SIZE 0x40000u

typedef struct {
    uint64_t base;
    uint8_t bytes[MEM_SIZE];
} TestMem;

static int mem_read(void *ctx, uint64_t addr, unsigned size, uint64_t *out) {
    TestMem *m = ctx;
    if (addr < m->base || addr - m->base > MEM_SIZE - size)
        return 1; /* bus error */
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++) /* big-endian */
        v = (v << 8) | m->bytes[addr - m->base + i];
    *out = v;
    return 0;
}

static TestMem mem;
static Vr4300Bus bus = { &mem, mem_read, NULL, NULL, 0, 0, NULL, NULL, NULL }; /* fetch only */
static Vr4300 cpu;

static void put(uint64_t addr, uint32_t word) {
    uint64_t off = addr - mem.base;
    mem.bytes[off] = (uint8_t)(word >> 24);
    mem.bytes[off + 1] = (uint8_t)(word >> 16);
    mem.bytes[off + 2] = (uint8_t)(word >> 8);
    mem.bytes[off + 3] = (uint8_t)word;
}

static void setup(uint64_t base, uint32_t status, uint64_t pc) {
    memset(&mem, 0, sizeof mem);
    mem.base = base;
    vr4300_reset(&cpu);
    cpu.cp0_status = status;
    vr4300_set_pc(&cpu, pc);
}

static uint32_t addiu(unsigned rt, unsigned rs, uint16_t imm) {
    return enc_i(OP_ADDIU_, rs, rt, imm);
}
static uint32_t regimm(unsigned rt_code, unsigned rs, uint16_t off) {
    return enc_i(OP_REGIMM, rs, rt_code, off);
}
static uint32_t jtype(unsigned op, uint64_t target) {
    return (op << 26) | (uint32_t)((target >> 2) & 0x03FFFFFFu);
}

#define STEP_OK() CHECK_EQ(vr4300_step(&cpu, &bus), VR4300_OK)

/*
 * Standard layout:
 *   KSEG0+0x00  branch (offset +3 -> target KSEG0+0x10)
 *   KSEG0+0x04  ADDIU r20, r0, 1   delay slot marker
 *   KSEG0+0x08  ADDIU r21, r0, 1   fall-through marker
 *   KSEG0+0x10  ADDIU r22, r0, 1   target marker
 * kind: 0 = ordinary branch, 1 = likely, link: expect r31 = KSEG0+8.
 */
static void check_branch(uint32_t br, uint64_t r1, uint64_t r2, int taken, int likely,
                         int link) {
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0 + 0x00, br);
    put(KSEG0 + 0x04, addiu(20, 0, 1));
    put(KSEG0 + 0x08, addiu(21, 0, 1));
    put(KSEG0 + 0x10, addiu(22, 0, 1));
    cpu.gpr[1] = r1;
    cpu.gpr[2] = r2;

    STEP_OK(); /* branch */
    if (link)
        CHECK_EQ(cpu.gpr[31], KSEG0 + 8); /* linked whether or not taken */
    else
        CHECK_EQ(cpu.gpr[31], 0);
    if (taken) {
        CHECK_EQ(cpu.pc, KSEG0 + 4);
        CHECK_EQ(cpu.next_pc, KSEG0 + 0x10);
        STEP_OK(); /* delay slot */
        CHECK_EQ(cpu.in_delay_slot, 1);
        CHECK_EQ(cpu.gpr[20], 1);
        CHECK_EQ(cpu.pc, KSEG0 + 0x10);
        STEP_OK(); /* target */
        CHECK_EQ(cpu.in_delay_slot, 0);
        CHECK_EQ(cpu.gpr[21], 0);
        CHECK_EQ(cpu.gpr[22], 1);
    } else if (likely) {
        CHECK_EQ(cpu.pc, KSEG0 + 8); /* delay slot nullified */
        STEP_OK();
        CHECK_EQ(cpu.in_delay_slot, 0);
        CHECK_EQ(cpu.gpr[20], 0);
        CHECK_EQ(cpu.gpr[21], 1);
        CHECK_EQ(cpu.gpr[22], 0);
    } else {
        CHECK_EQ(cpu.pc, KSEG0 + 4);
        CHECK_EQ(cpu.next_pc, KSEG0 + 8);
        STEP_OK(); /* delay slot still executes */
        CHECK_EQ(cpu.in_delay_slot, 1);
        CHECK_EQ(cpu.gpr[20], 1);
        STEP_OK();
        CHECK_EQ(cpu.in_delay_slot, 0);
        CHECK_EQ(cpu.gpr[21], 1);
        CHECK_EQ(cpu.gpr[22], 0);
    }
}

#define NEG1 0xFFFFFFFFFFFFFFFFull
#define MIN64 0x8000000000000000ull
#define POS32HI 0x0000000080000000ull /* bit 31 set, but positive as 64-bit */

static void test_sequential(void) {
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, addiu(1, 0, 1));
    put(KSEG0 + 4, addiu(1, 1, 1));
    STEP_OK();
    CHECK_EQ(cpu.pc, KSEG0 + 4);
    STEP_OK();
    CHECK_EQ(cpu.gpr[1], 2);
    CHECK_EQ(cpu.pc, KSEG0 + 8);
    CHECK_EQ(cpu.in_delay_slot, 0);
}

static void test_beq_bne(void) { /* pp.385, 399: full 64-bit compare */
    for (int likely = 0; likely <= 1; likely++) {
        unsigned beq = likely ? OP_BEQL : OP_BEQ, bne = likely ? OP_BNEL : OP_BNE;
        check_branch(enc_i(beq, 1, 2, 3), 5, 5, 1, likely, 0);
        check_branch(enc_i(beq, 1, 2, 3), 5, 6, 0, likely, 0);
        check_branch(enc_i(beq, 1, 2, 3), 0x100000005ull, 5, 0, likely, 0);
        check_branch(enc_i(beq, 0, 0, 3), 1, 2, 1, likely, 0); /* r0 == r0 */
        check_branch(enc_i(bne, 1, 2, 3), 5, 6, 1, likely, 0);
        check_branch(enc_i(bne, 1, 2, 3), 5, 5, 0, likely, 0);
        check_branch(enc_i(bne, 1, 2, 3), 0x100000005ull, 5, 1, likely, 0);
    }
}

static void test_blez_bgtz(void) { /* pp.391-394: 64-bit sign is bit 63 */
    for (int likely = 0; likely <= 1; likely++) {
        unsigned blez = likely ? OP_BLEZL : OP_BLEZ, bgtz = likely ? OP_BGTZL : OP_BGTZ;
        check_branch(enc_i(blez, 1, 0, 3), 0, 0, 1, likely, 0);
        check_branch(enc_i(blez, 1, 0, 3), NEG1, 0, 1, likely, 0);
        check_branch(enc_i(blez, 1, 0, 3), MIN64, 0, 1, likely, 0);
        check_branch(enc_i(blez, 1, 0, 3), 1, 0, 0, likely, 0);
        check_branch(enc_i(blez, 1, 0, 3), POS32HI, 0, 0, likely, 0);
        check_branch(enc_i(blez, 1, 0, 3), 0x100000000ull, 0, 0, likely, 0);
        check_branch(enc_i(bgtz, 1, 0, 3), 1, 0, 1, likely, 0);
        check_branch(enc_i(bgtz, 1, 0, 3), POS32HI, 0, 1, likely, 0);
        check_branch(enc_i(bgtz, 1, 0, 3), 0x100000000ull, 0, 1, likely, 0);
        check_branch(enc_i(bgtz, 1, 0, 3), 0, 0, 0, likely, 0);
        check_branch(enc_i(bgtz, 1, 0, 3), NEG1, 0, 0, likely, 0);
        check_branch(enc_i(bgtz, 1, 0, 3), MIN64, 0, 0, likely, 0);
    }
}

static void test_bltz_bgez(void) { /* pp.387, 390, 395, 398 */
    for (int likely = 0; likely <= 1; likely++) {
        unsigned bltz = likely ? RI_BLTZL : RI_BLTZ, bgez = likely ? RI_BGEZL : RI_BGEZ;
        check_branch(regimm(bltz, 1, 3), NEG1, 0, 1, likely, 0);
        check_branch(regimm(bltz, 1, 3), MIN64, 0, 1, likely, 0);
        check_branch(regimm(bltz, 1, 3), 0, 0, 0, likely, 0);
        check_branch(regimm(bltz, 1, 3), POS32HI, 0, 0, likely, 0);
        check_branch(regimm(bgez, 1, 3), 0, 0, 1, likely, 0);
        check_branch(regimm(bgez, 1, 3), 1, 0, 1, likely, 0);
        check_branch(regimm(bgez, 1, 3), POS32HI, 0, 1, likely, 0);
        check_branch(regimm(bgez, 1, 3), NEG1, 0, 0, likely, 0);
        check_branch(regimm(bgez, 1, 3), MIN64, 0, 0, likely, 0);
    }
}

static void test_branch_and_link(void) { /* pp.388, 389, 396, 397: r31 always written */
    for (int likely = 0; likely <= 1; likely++) {
        unsigned bltzal = likely ? RI_BLTZALL : RI_BLTZAL;
        unsigned bgezal = likely ? RI_BGEZALL : RI_BGEZAL;
        check_branch(regimm(bltzal, 1, 3), NEG1, 0, 1, likely, 1);
        check_branch(regimm(bltzal, 1, 3), 0, 0, 0, likely, 1);
        check_branch(regimm(bgezal, 1, 3), 0, 0, 1, likely, 1);
        check_branch(regimm(bgezal, 1, 3), NEG1, 0, 0, likely, 1);
        check_branch(regimm(bgezal, 0, 3), 0, 0, 1, likely, 1); /* BAL: r0 >= 0 */
    }
}

/* Condition is computed from GPR[rs] before GPR[31] <- PC + 8 (Operation order). */
static void test_link_with_rs_r31(void) {
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, regimm(RI_BLTZAL, 31, 3));
    cpu.gpr[31] = NEG1; /* old value negative; link value KSEG0+8 is also negative */
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], KSEG0 + 8);
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x10);

    setup(KSEG0, ST_KERNEL | VR4300_STATUS_KX, 0x1000);
    mem.base = 0x1000;
    put(0x1000, regimm(RI_BGEZAL, 31, 3));
    cpu.gpr[31] = NEG1; /* old value negative -> not taken, though link (0x1008) is positive */
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], 0x1008);
    CHECK_EQ(cpu.next_pc, 0x1008);
}

static void test_branch_offsets(void) {
    /* offset -1: target = delay slot - 4 = the branch itself */
    setup(KSEG0, ST_KERNEL, KSEG0 + 0x100);
    put(KSEG0 + 0x100, enc_i(OP_BEQ, 0, 0, 0xFFFF));
    STEP_OK();
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x100);

    /* backward: offset -2 from 0x100 -> 0x104 - 8 = 0xFC */
    setup(KSEG0, ST_KERNEL, KSEG0 + 0x100);
    put(KSEG0 + 0x100, enc_i(OP_BEQ, 0, 0, 0xFFFE));
    STEP_OK();
    CHECK_EQ(cpu.next_pc, KSEG0 + 0xFC);

    /* offset 0: target = delay slot + 0 = the delay slot address */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_i(OP_BEQ, 0, 0, 0));
    put(KSEG0 + 4, addiu(20, 20, 1));
    STEP_OK();
    STEP_OK(); /* delay slot */
    CHECK_EQ(cpu.pc, KSEG0 + 4);
    STEP_OK(); /* same instruction again, now as the target */
    CHECK_EQ(cpu.gpr[20], 2);
    CHECK_EQ(cpu.in_delay_slot, 0);

    /* largest positive offset 0x7FFF: delay slot + 0x1FFFC */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_i(OP_BEQ, 0, 0, 0x7FFF));
    put(KSEG0 + 0x20000, addiu(22, 0, 7));
    STEP_OK();
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x20000);
    STEP_OK();
    STEP_OK();
    CHECK_EQ(cpu.gpr[22], 7);

    /* most negative offset 0x8000: delay slot - 0x20000 */
    setup(KSEG0, ST_KERNEL, KSEG0 + 0x20000);
    put(KSEG0 + 0x20000, enc_i(OP_BEQ, 0, 0, 0x8000));
    STEP_OK();
    CHECK_EQ(cpu.next_pc, KSEG0 + 4);
}

static void test_j_jal(void) { /* pp.435-436 */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, jtype(OP_J, KSEG0 + 0x40));
    put(KSEG0 + 4, addiu(20, 0, 1));
    put(KSEG0 + 0x40, addiu(22, 0, 1));
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], 0); /* J does not link */
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x40);
    STEP_OK();
    CHECK_EQ(cpu.gpr[20], 1);
    CHECK_EQ(cpu.in_delay_slot, 1);
    STEP_OK();
    CHECK_EQ(cpu.gpr[22], 1);

    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, jtype(OP_JAL, KSEG0 + 0x40));
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], KSEG0 + 8);
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x40);
}

/* High four bits come from the DELAY SLOT address, not the jump's own address. */
static void test_j_region_from_delay_slot(void) {
    const uint64_t j_addr = 0xFFFFFFFF8FFFFFFCull;
    setup(0xFFFFFFFF8FFF0000ull, ST_KERNEL, j_addr);
    put(j_addr, jtype(OP_J, 0x100)); /* index field = 0x40 */
    STEP_OK();
    CHECK_EQ(cpu.next_pc, 0xFFFFFFFF90000100ull);
    CHECK_EQ(cpu.pc, 0xFFFFFFFF90000000ull);
}


/* NOT FROM THE MANUAL (manual does not define a jump in a delay slot).
   Hardware: a linking jump/branch in the delay slot of another jump links
   to the first jump's target + 4 (nemu64-test "JAL: Within delay slot of
   J", "JALR: Within delay slot of JALR", "BGEZAL: Within delay slot of J,
   but not taken"). */
static void test_link_in_delay_slot_not_from_manual(void) {
    /* JAL in the delay slot of J */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, jtype(OP_J, KSEG0 + 0x100));
    put(KSEG0 + 4, jtype(OP_JAL, KSEG0 + 0x200));
    STEP_OK();
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], KSEG0 + 0x104);
    /* BGEZAL (not taken) in the delay slot of J: still links */
    setup(KSEG0, ST_KERNEL, KSEG0);
    cpu.gpr[1] = 0xFFFFFFFFFFFFFFFFull;
    put(KSEG0, jtype(OP_J, KSEG0 + 0x100));
    put(KSEG0 + 4, regimm(0x11, 1, 0x10)); /* BGEZAL r1 */
    STEP_OK();
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], KSEG0 + 0x104);
    CHECK_EQ(cpu.pc, KSEG0 + 0x100);
    /* JALR in the delay slot of JALR */
    setup(KSEG0, ST_KERNEL, KSEG0);
    cpu.gpr[1] = KSEG0 + 0x180;
    cpu.gpr[2] = KSEG0 + 0x280;
    put(KSEG0, enc_r(F_JALR, 1, 0, 5, 0));
    put(KSEG0 + 4, enc_r(F_JALR, 2, 0, 6, 0));
    STEP_OK();
    CHECK_EQ(cpu.gpr[5], KSEG0 + 8); /* outside a delay slot: PC + 8 */
    STEP_OK();
    CHECK_EQ(cpu.gpr[6], KSEG0 + 0x184);
}

static void test_jr_jalr(void) { /* pp.437-438 */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_r(F_JR, 1, 0, 0, 0));
    put(KSEG0 + 4, addiu(20, 0, 1));
    put(KSEG0 + 0x80, addiu(22, 0, 1));
    cpu.gpr[1] = KSEG0 + 0x80;
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], 0);
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x80);
    STEP_OK();
    CHECK_EQ(cpu.gpr[20], 1);
    STEP_OK();
    CHECK_EQ(cpu.gpr[22], 1);

    /* JALR rd = 5 */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_r(F_JALR, 1, 0, 5, 0));
    cpu.gpr[1] = KSEG0 + 0x80;
    STEP_OK();
    CHECK_EQ(cpu.gpr[5], KSEG0 + 8);
    CHECK_EQ(cpu.gpr[31], 0);
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x80);

    /* JALR rd = 31 (assembler default) */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_r(F_JALR, 1, 0, 31, 0));
    cpu.gpr[1] = KSEG0 + 0x80;
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], KSEG0 + 8);

    /* JALR rd = 0: link discarded, jump still happens */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_r(F_JALR, 1, 0, 0, 0));
    cpu.gpr[1] = KSEG0 + 0x80;
    STEP_OK();
    CHECK_EQ(cpu.gpr[0], 0);
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x80);
}

/* Misaligned JR/JALR target: address error when the target is fetched,
   i.e. after the delay slot has executed (16.3, p.437-438). */
static void test_jr_misaligned(void) {
    for (unsigned low = 1; low <= 3; low++) {
        setup(KSEG0, ST_KERNEL, KSEG0);
        put(KSEG0, enc_r(F_JR, 1, 0, 0, 0));
        put(KSEG0 + 4, addiu(20, 0, 1));
        cpu.gpr[1] = KSEG0 + 0x80 + low;
        STEP_OK(); /* JR itself: no exception */
        STEP_OK(); /* delay slot executes */
        CHECK_EQ(cpu.gpr[20], 1);
        CHECK_EQ(vr4300_step(&cpu, &bus), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_ADEL);
        CHECK_EQ(cpu.bad_vaddr, KSEG0 + 0x80 + low);
        CHECK_EQ(cpu.pc, KSEG0 + 0x80 + low);
        CHECK_EQ(cpu.in_delay_slot, 0);
    }
    /* JALR links even though the target will fault */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_r(F_JALR, 1, 0, 31, 0));
    cpu.gpr[1] = KSEG0 + 0x82;
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], KSEG0 + 8);
    STEP_OK();
    CHECK_EQ(vr4300_step(&cpu, &bus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADEL);
}

/* An exception in a delay slot reports in_delay_slot = 1 and leaves the
   delay-slot instruction current (EPC/BD handling comes with group 3). */
static void test_exception_in_delay_slot(void) {
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_i(OP_BEQ, 0, 0, 3));
    put(KSEG0 + 4, enc_r(F_ADD_, 1, 1, 3, 0)); /* overflows */
    cpu.gpr[1] = 0x7FFFFFFF;
    cpu.gpr[3] = 0x1234;
    STEP_OK();
    CHECK_EQ(vr4300_step(&cpu, &bus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_OV);
    CHECK_EQ(cpu.in_delay_slot, 1);
    CHECK_EQ(cpu.pc, KSEG0 + 4);
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x10);
    CHECK_EQ(cpu.next_in_delay_slot, 1);
    CHECK_EQ(cpu.gpr[3], 0x1234);

    /* Same instruction outside a delay slot */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_r(F_ADD_, 1, 1, 3, 0));
    cpu.gpr[1] = 0x7FFFFFFF;
    CHECK_EQ(vr4300_step(&cpu, &bus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.in_delay_slot, 0);
    CHECK_EQ(cpu.pc, KSEG0);
    CHECK_EQ(cpu.next_pc, KSEG0 + 4);

    /* Likely branch not taken: the nullified slot cannot raise its exception */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_i(OP_BNEL, 0, 0, 3));
    put(KSEG0 + 4, enc_r(F_ADD_, 1, 1, 3, 0));
    put(KSEG0 + 8, addiu(21, 0, 1));
    cpu.gpr[1] = 0x7FFFFFFF;
    STEP_OK();
    STEP_OK();
    CHECK_EQ(cpu.gpr[21], 1);
    CHECK_EQ(cpu.gpr[3], 0);
}

static void test_fetch_bus_error(void) { /* 6.4.9: IBE on instruction fetch */
    setup(KSEG0, ST_KERNEL, KSEG0 + MEM_SIZE); /* just past the end */
    CHECK_EQ(vr4300_step(&cpu, &bus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_IBE);
    CHECK_EQ(cpu.pc, KSEG0 + MEM_SIZE);

    /* Branch in the last word: its delay slot faults, flagged as in a delay slot */
    setup(KSEG0, ST_KERNEL, KSEG0 + MEM_SIZE - 4);
    put(KSEG0 + MEM_SIZE - 4, enc_i(OP_BEQ, 0, 0, 3));
    STEP_OK();
    CHECK_EQ(vr4300_step(&cpu, &bus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_IBE);
    CHECK_EQ(cpu.in_delay_slot, 1);
    CHECK_EQ(cpu.pc, KSEG0 + MEM_SIZE);
}

/* 32-bit vs 64-bit addressing: "32" Operation lines use a 32-bit PC (pp.385-438). */
static void test_32_vs_64bit_pc(void) {
    /* JAL at 0x7FFFFFF8: PC + 8 = 0x80000000 */
    setup(0x7FFF0000, ST_KERNEL, 0x7FFFFFF8);
    put(0x7FFFFFF8, jtype(OP_JAL, 0x7FFF0100));
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], 0xFFFFFFFF80000000ull); /* 32-bit, held sign-extended */
    CHECK_EQ(cpu.next_pc, 0x7FFF0100);

    setup(0x7FFF0000, ST_KERNEL | VR4300_STATUS_KX, 0x7FFFFFF8);
    put(0x7FFFFFF8, jtype(OP_JAL, 0x7FFF0100));
    STEP_OK();
    CHECK_EQ(cpu.gpr[31], 0x0000000080000000ull); /* 64-bit */

    /* Sequential fetch across 0x7FFFFFFC */
    setup(0x7FFF0000, ST_KERNEL, 0x7FFFFFFC);
    STEP_OK(); /* NOP */
    CHECK_EQ(cpu.pc, 0xFFFFFFFF80000000ull);
    setup(0x7FFF0000, ST_KERNEL | VR4300_STATUS_KX, 0x7FFFFFFC);
    STEP_OK();
    CHECK_EQ(cpu.pc, 0x0000000080000000ull);

    /* Branch target across the boundary */
    setup(0x7FFF0000, ST_KERNEL, 0x7FFFFFF8);
    put(0x7FFFFFF8, enc_i(OP_BEQ, 0, 0, 1)); /* delay slot 0x7FFFFFFC + 4 */
    STEP_OK();
    CHECK_EQ(cpu.next_pc, 0xFFFFFFFF80000000ull);

    /* JR in 32-bit mode uses the low 32 bits of the register */
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0, enc_r(F_JR, 1, 0, 0, 0));
    cpu.gpr[1] = 0x0000000080000040ull;
    STEP_OK();
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x40);

    /* ... and the full register in 64-bit mode */
    setup(KSEG0, ST_KERNEL | VR4300_STATUS_KX, KSEG0);
    put(KSEG0, enc_r(F_JR, 1, 0, 0, 0));
    cpu.gpr[1] = 0x0000000080000040ull;
    STEP_OK();
    CHECK_EQ(cpu.next_pc, 0x0000000080000040ull);

    /* User mode: addressing width follows UX */
    setup(KSEG0, ST_USER, KSEG0);
    put(KSEG0, enc_r(F_JR, 1, 0, 0, 0));
    cpu.gpr[1] = 0x0000000080000040ull;
    STEP_OK();
    CHECK_EQ(cpu.next_pc, KSEG0 + 0x40);
    setup(KSEG0, ST_USER | VR4300_STATUS_UX, KSEG0);
    put(KSEG0, enc_r(F_JR, 1, 0, 0, 0));
    cpu.gpr[1] = 0x0000000080000040ull;
    STEP_OK();
    CHECK_EQ(cpu.next_pc, 0x0000000080000040ull);
}

/* A small loop: sum 1..10 using a backward BNE with an ADDIU in the delay slot. */
static void test_loop_program(void) {
    setup(KSEG0, ST_KERNEL, KSEG0);
    put(KSEG0 + 0x00, addiu(1, 0, 10));          /* r1 = 10 (counter) */
    put(KSEG0 + 0x04, addiu(2, 0, 0));           /* r2 = 0 (sum) */
    put(KSEG0 + 0x08, enc_r(0x21, 2, 1, 2, 0));  /* loop: ADDU r2, r2, r1 */
    put(KSEG0 + 0x0C, enc_i(OP_BNE, 1, 3, 0xFFFE)); /* BNE r1, r3, loop  (r3 = 1) */
    put(KSEG0 + 0x10, addiu(1, 1, 0xFFFF));      /* delay slot: r1 -= 1 */
    put(KSEG0 + 0x14, addiu(4, 0, 0x55));        /* after loop */
    cpu.gpr[3] = 1;
    int steps = 0;
    while (cpu.pc != KSEG0 + 0x18 && steps < 100) {
        STEP_OK();
        steps++;
    }
    CHECK_EQ(cpu.gpr[2], 55); /* 10+9+...+1 */
    CHECK_EQ(cpu.gpr[1], 0);
    CHECK_EQ(cpu.gpr[4], 0x55);
    CHECK_EQ(steps, 2 + 10 * 3 + 1);
}

void run_branch_tests(void) {
    RUN(test_sequential);
    RUN(test_beq_bne);
    RUN(test_blez_bgtz);
    RUN(test_bltz_bgez);
    RUN(test_branch_and_link);
    RUN(test_link_with_rs_r31);
    RUN(test_branch_offsets);
    RUN(test_j_jal);
    RUN(test_j_region_from_delay_slot);
    RUN(test_jr_jalr);
    RUN(test_link_in_delay_slot_not_from_manual);
    RUN(test_jr_misaligned);
    RUN(test_exception_in_delay_slot);
    RUN(test_fetch_bus_error);
    RUN(test_32_vs_64bit_pc);
    RUN(test_loop_program);
}
