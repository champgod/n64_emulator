/*
 * RSP scalar unit tests. Expected values:
 *  - standard MIPS semantics: NEC VR4300 manual, 32-bit instruction pages
 *    (the n64brew wiki defers to "standard MIPS documentation");
 *  - RSP differences: n64brew "Reality Signal Processor/CPU Core";
 *  - edge cases: nemu64-test RSP tests (hardware), cited per test.
 */
#include <string.h>

#include "test.h"
#include "../src/rsp.h"

static uint8_t dmem[RSP_MEM_SIZE], imem[RSP_MEM_SIZE];
static Rsp rsp;
static unsigned breaks, cop0_writes, last_wreg;
static uint32_t cop0_regs[16], last_wval;

static uint32_t f_cop0_read(void *ctx, unsigned reg) { (void)ctx; return cop0_regs[reg]; }
static void f_cop0_write(void *ctx, unsigned reg, uint32_t v) {
    (void)ctx;
    cop0_writes++;
    last_wreg = reg;
    last_wval = v;
    cop0_regs[reg] = v;
}
static void f_brk(void *ctx) { (void)ctx; breaks++; }
static const RspBus fbus = { NULL, f_cop0_read, f_cop0_write, f_brk };

/* Encoders */
#define NOP 0u
#define BRK 0x0000000Du
static uint32_t i_(unsigned op, unsigned rs, unsigned rt, uint32_t imm) { return enc_i(op, rs, rt, (uint16_t)imm); }
static uint32_t r_(unsigned funct, unsigned rs, unsigned rt, unsigned rd, unsigned sa) { return enc_r(funct, rs, rt, rd, sa); }
enum { J = 2, JAL = 3, BEQ = 4, BNE = 5, BLEZ = 6, BGTZ = 7, ADDI = 8, ADDIU = 9, SLTI = 10, SLTIU = 11,
       ANDI = 12, ORI = 13, XORI = 14, LUI = 15, LB = 0x20, LH = 0x21, LW = 0x23, LBU = 0x24, LHU = 0x25,
       LWU = 0x27, SB = 0x28, SH = 0x29, SW = 0x2B };

static uint32_t pc_w; /* assembler cursor */
static void reset(void) {
    memset(dmem, 0, sizeof dmem);
    memset(imem, 0, sizeof imem);
    memset(cop0_regs, 0, sizeof cop0_regs);
    breaks = cop0_writes = last_wreg = 0;
    last_wval = 0;
    rsp_init(&rsp, dmem, imem, &fbus);
    pc_w = 0;
}
static void org(uint32_t a) { pc_w = a & 0xFFCu; }
static void emit(uint32_t ins) {
    imem[pc_w] = (uint8_t)(ins >> 24);
    imem[pc_w + 1] = (uint8_t)(ins >> 16);
    imem[pc_w + 2] = (uint8_t)(ins >> 8);
    imem[pc_w + 3] = (uint8_t)ins;
    pc_w = (pc_w + 4) & 0xFFCu;
}
/* Run from `start` until BREAK (at most 5000 instructions). */
static void run(uint32_t start) {
    rsp_set_pc(&rsp, start);
    unsigned b = breaks;
    for (int n = 0; n < 5000 && breaks == b; n++)
        rsp_step(&rsp);
    CHECK_EQ(breaks, b + 1);
}
static uint32_t rd32(uint32_t a) {
    return (uint32_t)dmem[a] << 24 | (uint32_t)dmem[a + 1] << 16 | (uint32_t)dmem[a + 2] << 8 | dmem[a + 3];
}
static void wr32(uint32_t a, uint32_t v) {
    dmem[a] = (uint8_t)(v >> 24); dmem[a + 1] = (uint8_t)(v >> 16);
    dmem[a + 2] = (uint8_t)(v >> 8); dmem[a + 3] = (uint8_t)v;
}
/* One instruction with rs = 1, rt = 2 preset; returns r3 (or rt for I-type). */
static uint32_t op1(uint32_t ins, uint32_t a, uint32_t b) {
    reset();
    rsp.r[1] = a;
    rsp.r[2] = b;
    rsp.r[3] = 0xDEADBEEFu;
    emit(ins);
    rsp_step(&rsp);
    CHECK_EQ(rsp.pc, 4);
    return rsp.r[3];
}

static void test_rsp_alu(void) {
    /* ADD/ADDU, SUB/SUBU (VR4300 pp.377, 379, 506, 507); no Integer
       Overflow exception on the RSP ("No traps or exceptions") */
    CHECK_EQ(op1(r_(0x20, 1, 2, 3, 0), 0x7FFFFFFFu, 1), 0x80000000u); /* ADD wraps */
    CHECK_EQ(op1(r_(0x21, 1, 2, 3, 0), 0xFFFFFFFFu, 2), 1);
    CHECK_EQ(op1(r_(0x22, 1, 2, 3, 0), 0x80000000u, 1), 0x7FFFFFFFu); /* SUB wraps */
    CHECK_EQ(op1(r_(0x23, 1, 2, 3, 0), 0, 1), 0xFFFFFFFFu);
    CHECK_EQ(op1(r_(0x24, 1, 2, 3, 0), 0xF0F0FF00u, 0x0FF0F0F0u), 0x00F0F000u); /* AND */
    CHECK_EQ(op1(r_(0x25, 1, 2, 3, 0), 0xF0F00000u, 0x0000000Fu), 0xF0F0000Fu); /* OR */
    CHECK_EQ(op1(r_(0x26, 1, 2, 3, 0), 0xFF00FF00u, 0x0FF00FF0u), 0xF0F0F0F0u); /* XOR */
    CHECK_EQ(op1(r_(0x27, 1, 2, 3, 0), 0xF0F00000u, 0x0000000Fu), 0x0F0FFFF0u); /* NOR */
    CHECK_EQ(op1(r_(0x2A, 1, 2, 3, 0), 0xFFFFFFFFu, 0), 1);  /* SLT: -1 < 0 */
    CHECK_EQ(op1(r_(0x2A, 1, 2, 3, 0), 0, 0xFFFFFFFFu), 0);
    CHECK_EQ(op1(r_(0x2B, 1, 2, 3, 0), 0xFFFFFFFFu, 0), 0);  /* SLTU */
    CHECK_EQ(op1(r_(0x2B, 1, 2, 3, 0), 0, 0xFFFFFFFFu), 1);
    CHECK_EQ(op1(r_(0x2A, 1, 2, 3, 0), 5, 5), 0);
    /* Immediates: ADDI/ADDIU/SLTI/SLTIU sign-extend, logical zero-extend */
    CHECK_EQ(op1(i_(ADDI, 1, 3, 0x8000), 0x7FFFFFFFu, 0), 0x7FFF7FFFu);
    CHECK_EQ(op1(i_(ADDI, 1, 3, 1), 0x7FFFFFFFu, 0), 0x80000000u); /* no overflow trap */
    CHECK_EQ(op1(i_(ADDIU, 1, 3, 0xFFFF), 0, 0), 0xFFFFFFFFu);
    CHECK_EQ(op1(i_(SLTI, 1, 3, 0xFFFF), 0xFFFFFFFEu, 0), 1);       /* -2 < -1 */
    CHECK_EQ(op1(i_(SLTIU, 1, 3, 0xFFFF), 0xFFFFFFFEu, 0), 1);      /* < 0xFFFFFFFF */
    CHECK_EQ(op1(i_(SLTIU, 1, 3, 0x0001), 0, 0), 1);
    CHECK_EQ(op1(i_(ANDI, 1, 3, 0xFFFF), 0xFFFFFFFFu, 0), 0xFFFFu);
    CHECK_EQ(op1(i_(ORI, 1, 3, 0x8000), 0x12340000u, 0), 0x12348000u);
    CHECK_EQ(op1(i_(XORI, 1, 3, 0xFFFF), 0x0000F0F0u, 0), 0x00000F0Fu);
    CHECK_EQ(op1(i_(LUI, 0, 3, 0x8001), 0, 0), 0x80010000u);
    /* Shifts (VR4300 pp.495-503): variable amount uses rs bits 4:0 */
    CHECK_EQ(op1(r_(0x00, 0, 2, 3, 31), 0, 1), 0x80000000u);              /* SLL */
    CHECK_EQ(op1(r_(0x02, 0, 2, 3, 4), 0, 0x80000000u), 0x08000000u);    /* SRL */
    CHECK_EQ(op1(r_(0x03, 0, 2, 3, 4), 0, 0x80000000u), 0xF8000000u);    /* SRA */
    CHECK_EQ(op1(r_(0x04, 1, 2, 3, 0), 33, 1), 2);                        /* SLLV: 33 & 31 */
    CHECK_EQ(op1(r_(0x06, 1, 2, 3, 0), 0xFFFFFFE4u, 0x80000000u), 0x08000000u); /* SRLV: 4 */
    CHECK_EQ(op1(r_(0x07, 1, 2, 3, 0), 31, 0x80000000u), 0xFFFFFFFFu);  /* SRAV */
    /* rd = rs for a variable shift (nemu64-test "SLLV (where target=shift amount)") */
    reset();
    rsp.r[1] = 4; rsp.r[2] = 3;
    emit(r_(0x04, 1, 2, 1, 0)); /* SLLV r1, r2, r1 */
    rsp_step(&rsp);
    CHECK_EQ(rsp.r[1], 48);
    /* r0 stays 0 */
    reset();
    emit(i_(ORI, 0, 0, 0x1234));
    emit(r_(0x27, 0, 0, 0, 0)); /* NOR r0 */
    emit(i_(LW, 0, 0, 0));
    wr32(0, 0xFFFFFFFFu);
    rsp_step(&rsp); rsp_step(&rsp); rsp_step(&rsp);
    CHECK_EQ(rsp.r[0], 0);
}

/* nemu64-test "RSP LW"/"RSP LWU": DMEM 0x000 BADDECAF, 0x004 01234567,
   0xFFC BCAD7E8F; addresses use bits 11:0, misaligned words are read
   byte by byte and wrap from 0xFFF to 0x000. */
static void test_rsp_loads(void) {
    static const unsigned ops[2] = { LW, LWU };
    for (unsigned k = 0; k < 2; k++) {
        static const struct { unsigned base; uint32_t off, want; } c[] = {
            { 0, 0x0000, 0xBADDECAFu }, { 0, 0x0001, 0xDDECAF01u }, { 6, 0x7FFD, 0xAF012345u },
            { 6, 0x0000, 0x45670000u }, { 0, 0x0FFC, 0xBCAD7E8Fu }, { 0, 0x1FFD, 0xAD7E8FBAu },
            { 0, 0x1FFE, 0x7E8FBADDu }, { 0, 0x7FFF, 0x8FBADDECu } };
        for (unsigned i = 0; i < sizeof c / sizeof *c; i++) {
            reset();
            wr32(0x000, 0xBADDECAFu); wr32(0x004, 0x01234567u); wr32(0xFFC, 0xBCAD7E8Fu);
            rsp.r[2] = c[i].base;
            emit(i_(ops[k], 2, 3, c[i].off));
            rsp_step(&rsp);
            CHECK_EQ(rsp.r[3], c[i].want);
        }
    }
    reset();
    wr32(0x000, 0x80FF7F01u); wr32(0xFFC, 0x00000081u);
    emit(i_(LB, 0, 3, 0)); emit(i_(LBU, 0, 4, 0)); emit(i_(LB, 0, 5, 2));
    emit(i_(LH, 0, 6, 0)); emit(i_(LHU, 0, 7, 0)); emit(i_(LH, 0, 8, 2));
    emit(i_(LH, 0, 9, 0xFFF));  /* bytes 0xFFF, 0x000: 81 80 */
    emit(i_(LHU, 0, 10, 0x0FFF));
    for (int n = 0; n < 8; n++) rsp_step(&rsp);
    CHECK_EQ(rsp.r[3], 0xFFFFFF80u);
    CHECK_EQ(rsp.r[4], 0x80u);
    CHECK_EQ(rsp.r[5], 0x7Fu);
    CHECK_EQ(rsp.r[6], 0xFFFF80FFu);
    CHECK_EQ(rsp.r[7], 0x80FFu);
    CHECK_EQ(rsp.r[8], 0x7F01u);
    CHECK_EQ(rsp.r[9], 0xFFFF8180u);
    CHECK_EQ(rsp.r[10], 0x8180u);
}

/* nemu64-test "RSP SW (aligned)", "RSP SW (unaligned)" */
static void test_rsp_stores(void) {
    reset();
    rsp.r[8] = 0xFFFFF008u; rsp.r[9] = 0x10; rsp.r[10] = 0x1016;
    static const struct { unsigned base; uint32_t off, val, at; } a[] = {
        { 0, 0x0000, 0x12345678u, 0x00 }, { 0, 0x0004, 0x9ABCDEFFu, 0x04 },
        { 8, 0x0000, 0xEEDDCCBBu, 0x08 }, { 8, 0x1004, 0xAA998877u, 0x0C },
        { 9, 0x1000, 0x66554433u, 0x10 }, { 10, 0xFFFE, 0x22110011u, 0x14 },
        { 0, 0x1FFC, 0x94678213u, 0xFFC } };
    for (unsigned i = 0; i < sizeof a / sizeof *a; i++) {
        rsp.r[16] = a[i].val;
        org(0);
        emit(i_(SW, a[i].base, 16, a[i].off));
        rsp_set_pc(&rsp, 0);
        rsp_step(&rsp);
        CHECK_EQ(rd32(a[i].at), a[i].val);
    }
    reset();
    for (uint32_t u = 0; u <= 0x18; u += 4) wr32(u, 0xBADDECAFu);
    wr32(0xFFC, 0xBADDECAFu);
    rsp.r[17] = 0x12345678u; rsp.r[18] = 0x91827364u;
    emit(i_(SW, 0, 17, 0x5)); emit(i_(SW, 0, 17, 0xE)); emit(i_(SW, 0, 17, 0x17));
    emit(i_(SW, 0, 18, 0x7FFE));
    for (int n = 0; n < 4; n++) rsp_step(&rsp);
    CHECK_EQ(rd32(0x04), 0xBA123456u); CHECK_EQ(rd32(0x08), 0x78DDECAFu);
    CHECK_EQ(rd32(0x0C), 0xBADD1234u); CHECK_EQ(rd32(0x10), 0x5678ECAFu);
    CHECK_EQ(rd32(0x14), 0xBADDEC12u); CHECK_EQ(rd32(0x18), 0x345678AFu);
    CHECK_EQ(rd32(0xFFC), 0xBADD9182u); CHECK_EQ(rd32(0x00), 0x7364ECAFu);
    /* SH/SB: low 16/8 bits; SH at 0xFFF wraps */
    reset();
    rsp.r[1] = 0xAABBCCDDu;
    emit(i_(SB, 0, 1, 0x10)); emit(i_(SH, 0, 1, 0x21)); emit(i_(SH, 0, 1, 0xFFF));
    for (int n = 0; n < 3; n++) rsp_step(&rsp);
    CHECK_EQ(rd32(0x10), 0xDD000000u);
    CHECK_EQ(rd32(0x20), 0x00CCDD00u);
    CHECK_EQ(dmem[0xFFF], 0xCC);
    CHECK_EQ(dmem[0x000], 0xDD);
}

/* Branch at 0x10 (rs = 1, rt = 2); delay slot r4 += 1; fall-through r5 = 1;
   target (0x10 + 4 + 3*4 = 0x20) r6 = 1. Checks taken, delay slot, target. */
static void branch_case(uint32_t ins, uint32_t a, uint32_t b, int taken) {
    reset();
    rsp.r[1] = a; rsp.r[2] = b;
    org(0x10);
    emit(ins);                     /* 0x10 */
    emit(i_(ADDIU, 4, 4, 1));      /* 0x14 delay slot */
    emit(i_(ORI, 0, 5, 1));        /* 0x18 skipped if taken */
    emit(BRK);                     /* 0x1C */
    emit(i_(ORI, 0, 6, 1));        /* 0x20 target */
    emit(BRK);
    run(0x10);
    CHECK_EQ(rsp.r[4], 1);
    CHECK_EQ(rsp.r[5], (uint32_t)!taken);
    CHECK_EQ(rsp.r[6], (uint32_t)taken);
    CHECK_EQ(rsp.pc, taken ? 0x28u : 0x20u); /* after the BREAK that ran */
}

static void test_rsp_branches(void) { /* VR4300 pp.381-389; offsets relative to the delay slot */
    branch_case(i_(BEQ, 1, 2, 3), 7, 7, 1);
    branch_case(i_(BEQ, 1, 2, 3), 7, 8, 0);
    branch_case(i_(BNE, 1, 2, 3), 7, 8, 1);
    branch_case(i_(BNE, 1, 2, 3), 7, 7, 0);
    branch_case(i_(BLEZ, 1, 0, 3), 0, 0, 1);
    branch_case(i_(BLEZ, 1, 0, 3), 0x80000000u, 0, 1);
    branch_case(i_(BLEZ, 1, 0, 3), 1, 0, 0);
    branch_case(i_(BGTZ, 1, 0, 3), 1, 0, 1);
    branch_case(i_(BGTZ, 1, 0, 3), 0, 0, 0);
    branch_case(i_(BGTZ, 1, 0, 3), 0xFFFFFFFFu, 0, 0);
    branch_case(i_(1, 1, 0x00, 3), 0xFFFFFFFFu, 0, 1); /* BLTZ */
    branch_case(i_(1, 1, 0x00, 3), 0, 0, 0);
    branch_case(i_(1, 1, 0x01, 3), 0, 0, 1);           /* BGEZ */
    branch_case(i_(1, 1, 0x01, 3), 0x80000000u, 0, 0);
    branch_case(i_(1, 0, 0x01, 3), 0, 0, 1);           /* BGEZ r0 */
    /* backwards: branch at 0x20 to 0x10 */
    reset();
    org(0x10); emit(i_(ORI, 0, 7, 9)); emit(BRK);
    org(0x20); emit(i_(BEQ, 0, 0, 0xFFFB)); emit(NOP);
    run(0x20);
    CHECK_EQ(rsp.r[7], 9);
    /* BLTZAL/BGEZAL: link (branch + 8) whether or not taken; condition reads
       rs before the link is written (nemu64-test "BLTZAL (test RA)") */
    static const struct { unsigned rt; uint32_t v; int taken; } al[] = {
        { 0x10, 0, 0 }, { 0x10, 0x7FFFFFFFu, 0 }, { 0x10, 0xFFFFFFFFu, 1 }, { 0x10, 0xFFFF0000u, 1 },
        { 0x11, 0, 1 }, { 0x11, 0xFFFFFFFFu, 0 } };
    for (unsigned i = 0; i < sizeof al / sizeof *al; i++) {
        reset();
        rsp.r[31] = al[i].v;
        org(0x10);
        emit(i_(1, 31, al[i].rt, 3));
        emit(NOP); emit(i_(ORI, 0, 5, 1)); emit(BRK);
        emit(i_(ORI, 0, 6, 1)); emit(BRK);
        run(0x10);
        CHECK_EQ(rsp.r[31], 0x18);
        CHECK_EQ(rsp.r[6], (uint32_t)al[i].taken);
    }
    /* link wraps at 12 bits: BGEZAL at 0xFFC links 0x004 */
    reset();
    org(0xFFC); emit(i_(1, 0, 0x11, 1));
    org(0); emit(NOP); emit(BRK); emit(BRK);
    run(0xFFC);
    CHECK_EQ(rsp.r[31], 0x004);
    /* target wraps: branch at 0xFF8 with offset +2 -> 0xFFC + 8 = 0x004 */
    reset();
    org(0xFF8); emit(i_(BEQ, 0, 0, 2)); emit(NOP);
    org(0); emit(i_(ORI, 0, 5, 1)); emit(i_(ORI, 0, 6, 1)); emit(BRK);
    run(0xFF8);
    CHECK_EQ(rsp.r[5], 0);
    CHECK_EQ(rsp.r[6], 1);
}

/* nemu64-test "RSP J", "RSP JAL": at 0xFFC, target 0xFFFF008 with high bits
   set; the delay slot is at 0x000 after the wrap, 0x004 skipped. */
static void test_rsp_jumps(void) {
    for (int link = 0; link < 2; link++) {
        reset();
        org(0xFF4);
        emit(i_(ORI, 0, 31, 0));
        emit(i_(ORI, 0, 4, 1));
        emit(((uint32_t)(link ? JAL : J) << 26) | (0xFFFF008u >> 2));
        emit(i_(ORI, 4, 4, 2));  /* 0x000 */
        emit(i_(ORI, 4, 4, 4));  /* 0x004 skipped */
        emit(i_(ORI, 4, 4, 8));  /* 0x008 */
        emit(BRK);
        run(0xFF4);
        CHECK_EQ(rsp.r[4], 11);
        CHECK_EQ(rsp.r[31], link ? 0x004u : 0u);
    }
    /* nemu64-test "RSP JR/JALR": JR/JALR at 0xFFC to 0xFFFFF00B (-> 0x008) */
    for (int v = 0; v < 6; v++) {
        int jalr = v >= 2, change_target = v == 1 || v == 3, change_ra = v == 4, rd_is_rs = v == 5;
        unsigned rd = rd_is_rs ? 1u : 31u;
        reset();
        rsp.r[31] = 0x1234;
        rsp.r[1] = 0xFFFFF00Bu;
        org(0xFFC);
        emit(jalr ? r_(0x09, 1, 0, rd, 0) : r_(0x08, 1, 0, 0, 0));
        if (change_target) emit(i_(ORI, 0, 1, 0x0004));  /* 0x000 */
        else if (change_ra) emit(i_(ORI, 0, rd, 0x7654));
        else emit(i_(ADDIU, 16, 16, 1));
        emit(i_(ADDIU, 17, 17, 1));  /* 0x004 skipped */
        emit(i_(ADDIU, 18, 18, 1));  /* 0x008 */
        emit(BRK);
        run(0xFFC);
        CHECK_EQ(rsp.r[17], 0);
        CHECK_EQ(rsp.r[18], 1);
        if (!change_target && !change_ra) CHECK_EQ(rsp.r[16], 1);
        if (jalr) CHECK_EQ(rsp.r[rd], change_ra ? 0x7654u : 0x004u);
        else CHECK_EQ(rsp.r[31], 0x1234);
    }
}

/* BREAK: nemu64-test "RSP BREAK", "(within delay slot)", "(... not taken)",
   "RSP Wrap around". SP_PC afterwards is the next instruction. */
static void test_rsp_break_and_pc(void) {
    reset();
    emit(NOP); emit(BRK);
    run(0);
    CHECK_EQ(rsp.pc, 0x8);
    reset();
    emit(i_(BEQ, 0, 0, 6)); emit(BRK);
    run(0);
    CHECK_EQ(rsp.pc, 0x1C);
    reset();
    emit(i_(BNE, 0, 0, 6)); emit(BRK);
    run(0);
    CHECK_EQ(rsp.pc, 0x8);
    reset();
    org(0xFF8); emit(NOP); emit(NOP);
    org(0); emit(BRK);
    run(0xFF8);
    CHECK_EQ(rsp.pc, 0x4);
    /* SP_PC write masks to 0xFFC (nemu64-test "RSP PC REG") */
    rsp_set_pc(&rsp, 0xFFFFFFFFu);
    CHECK_EQ(rsp.pc, 0xFFC);
    /* and discards a pending branch ("Writes will also reset the RSP CPU
       core pipeline, so any pending writeback or branch are discarded") */
    reset();
    emit(i_(BEQ, 0, 0, 6));
    rsp_step(&rsp);
    rsp_set_pc(&rsp, 0x40);
    org(0x40); emit(i_(ORI, 0, 5, 1));
    rsp_step(&rsp);
    CHECK_EQ(rsp.pc, 0x44);
    CHECK_EQ(rsp.r[5], 1);
    /* a halt (no rsp_step) keeps a pending branch: stepping resumes in the
       delay slot ("pauses the pipeline without flushing it") */
    reset();
    emit(i_(BEQ, 0, 0, 6)); emit(i_(ORI, 0, 5, 1));
    rsp_step(&rsp);
    CHECK_EQ(rsp.pc, 0x4);
    rsp_step(&rsp);
    CHECK_EQ(rsp.pc, 0x1C);
    CHECK_EQ(rsp.r[5], 1);
}

/* MFC0/MTC0: c0-c7 SP, c8-c15 DP (Interface page) */
static void test_rsp_cop0(void) {
    reset();
    for (unsigned r = 0; r < 16; r++) cop0_regs[r] = 0x100u + r;
    for (unsigned r = 0; r < 16; r++) emit(enc_r(0, 0, 1 + (r & 15u), r, 0) | (0x10u << 26)); /* MFC0 */
    for (int n = 0; n < 16; n++) rsp_step(&rsp);
    for (unsigned r = 0; r < 15; r++) CHECK_EQ(rsp.r[1 + r], 0x100u + r);
    reset();
    rsp.r[5] = 0xCAFE0004u;
    emit((0x10u << 26) | (4u << 21) | (5u << 16) | (4u << 11)); /* MTC0 r5, c4 */
    rsp_step(&rsp);
    CHECK_EQ(cop0_writes, 1);
    CHECK_EQ(last_wreg, 4);
    CHECK_EQ(last_wval, 0xCAFE0004u);
    /* NOT FROM THE WIKI: rd 16-31 use rd & 15 */
    reset();
    cop0_regs[3] = 0x33;
    emit((0x10u << 26) | (0u << 21) | (6u << 16) | (19u << 11)); /* MFC0 r6, c19 */
    rsp_step(&rsp);
    CHECK_EQ(rsp.r[6], 0x33);
}

/* NOT FROM THE WIKI: instructions the RSP lacks run as no-ops; the VU is
   counted until step 2 implements it. */
static void test_rsp_missing_ops_not_from_wiki(void) {
    static const uint32_t ops[] = {
        0x00220018u, /* MULT */ 0x0022001Au, /* DIV */ 0x00001810u, /* MFHI r3 */
        0x0022182Du, /* DADDU r3 */ 0x00221814u, /* DSLLV r3 */
        0x0000000Cu, /* SYSCALL */ 0x00220030u, /* TGE */ 0x5021FFFFu, /* BEQL r1,r1 */
        0x6421FFFFu, /* DADDIU */ 0x88220000u, /* LWL */ 0xDC220000u, /* LD */
        0xBC000000u, /* CACHE */ 0x44220000u, /* COP1 */ };
    for (unsigned i = 0; i < sizeof ops / sizeof *ops; i++) {
        reset();
        for (unsigned r = 1; r < 32; r++) rsp.r[r] = 0x1000u * r;
        Rsp before = rsp;
        emit(ops[i]);
        rsp_step(&rsp);
        CHECK_EQ(memcmp(rsp.r, before.r, sizeof rsp.r), 0);
        CHECK_EQ(rsp.pc, 4);
        CHECK_EQ(rsp.branch_pending, 0);
    }
    /* History: in step 1 all three below were counted (expected 3). Since
       step 2a LWC2/SWC2 execute (LBV/SBV here); only vector computational
       ops (COP2 with bit 25) are counted until step 2b. Since step 2b
       VMULF executes too (expected 1 before); only compares/selects (2c)
       and the VRCP group (2d) are counted, so VLT is added (expected 1).
       Since step 2c VLT executes; VRCP (0x30) is the pending op. Since
       step 2d every vector instruction executes and the counter is gone,
       so the check is now that all four run: VMULF sets each accumulator
       lane to 0x8000 (rounding), LBV/SBV move byte 0, and VRCP of 0 gives
       0x7FFFFFFF (lane 0 = 0xFFFF, high half latched) and sets the
       accumulator low slice to vt (0). */
    reset();
    dmem[0] = 0;
    emit(0x4A000000u); emit(0xC8000000u); emit(0xE8000000u); /* VMULF, LBV, SBV */
    for (int n = 0; n < 3; n++) rsp_step(&rsp);
    for (unsigned i = 0; i < 8; i++) CHECK_EQ(rsp.acc[i], 0x8000u);
    emit(0x4A000030u);                                       /* VRCP */
    rsp_step(&rsp);
    CHECK_EQ(rsp.vr[0][0], 0xFF); CHECK_EQ(rsp.vr[0][1], 0xFF);
    CHECK_EQ(rsp.div_out, 0x7FFF);
    for (unsigned i = 0; i < 8; i++) CHECK_EQ(rsp.acc[i], 0);
}


/* ==== Vector unit: moves, loads, stores (step 2a) ============================
 * Expected values come from nemu64-test's own models of the hardware
 * (rsp/op_vector_loads.rs, op_vector_stores.rs, op_mfc2_mtc2.rs,
 * op_cfc2_ctc2.rs), ported here as independent oracles and swept over the
 * same misalignments and elements. The implementation follows ares. */

static uint32_t lwc2(unsigned op, unsigned base, unsigned vt, unsigned e, int off) {
    return (0x32u << 26) | (base << 21) | (vt << 16) | (op << 11) | (e << 7) | ((uint32_t)off & 0x7Fu);
}
static uint32_t swc2(unsigned op, unsigned base, unsigned vt, unsigned e, int off) {
    return (0x3Au << 26) | (base << 21) | (vt << 16) | (op << 11) | (e << 7) | ((uint32_t)off & 0x7Fu);
}
static uint16_t vlane(const uint8_t *v, unsigned i) { return (uint16_t)(v[2 * i] << 8 | v[2 * i + 1]); }
static void vset(uint8_t *v, unsigned i, uint16_t x) { v[2 * i] = (uint8_t)(x >> 8); v[2 * i + 1] = (uint8_t)x; }
static void exec1(uint32_t ins) { org(0); emit(ins); rsp_set_pc(&rsp, 0); rsp_step(&rsp); }
static unsigned umin(unsigned a, unsigned b) { return a < b ? a : b; }

enum { LBV = 0, LSV, LLV, LDV, LQV, LRV, LPV, LUV, LHV, LFV, LWV, LTV };
static const unsigned vscale[12] = { 1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 16, 16 };

/* nemu64 load harness: DMEM[base + i] = i (256 bytes, wrapping); V1 starts
   as data[0..15]; load from base + mis with a 0x20-byte offset. */
static void load_case(unsigned op, uint32_t base, unsigned mis, unsigned e, const uint8_t want[16]) {
    reset();
    for (unsigned i = 0; i < 256; i++) dmem[(base + i) & 0xFFFu] = (uint8_t)i;
    for (unsigned i = 0; i < 16; i++) { rsp.vr[1][i] = (uint8_t)i; rsp.vr[0][i] = rsp.vr[2][i] = (uint8_t)i; }
    rsp.r[4] = base + mis;
    exec1(lwc2(op, 4, 1, e, (int)(0x20u / vscale[op])));
    CHECK_EQ(memcmp(rsp.vr[1], want, 16), 0);
    for (unsigned i = 0; i < 16; i++) { CHECK_EQ(rsp.vr[0][i], i); CHECK_EQ(rsp.vr[2][i], i); }
}

static const unsigned L_MIS[11] = { 0, 1, 6, 7, 8, 10, 11, 12, 13, 14, 15 };
static const unsigned L_E[9] = { 0, 1, 4, 5, 6, 8, 12, 14, 15 };

static void test_rsp_vector_loads(void) {
    uint8_t w[16];
    for (unsigned mi = 0; mi < 11; mi++)
        for (unsigned ei = 0; ei < 9; ei++) {
            unsigned mis = L_MIS[mi], e = L_E[ei];
            /* test_simple: LBV/LSV/LLV/LDV (also at 0xFD0: overflow), LQV */
            static const struct { unsigned op; uint32_t base; } simple[] = {
                { LBV, 0x1000 }, { LSV, 0x1000 }, { LSV, 0xFD0 }, { LLV, 0x1000 }, { LLV, 0xFD0 },
                { LDV, 0x1000 }, { LDV, 0xFD0 }, { LQV, 0x1000 }, { LQV, 0xFD0 } };
            for (unsigned k = 0; k < sizeof simple / sizeof *simple; k++) {
                unsigned op = simple[k].op, maxb = op == LQV ? 16 - (mis & 15) : vscale[op];
                for (unsigned i = 0; i < 16; i++) w[i] = (uint8_t)i;
                for (unsigned i = 0; i < umin(16 - e, maxb); i++) w[e + i] = (uint8_t)(mis + i + 0x20);
                load_case(op, simple[k].base, mis, e, w);
            }
            /* LRV (also at 0xFE0: start of DMEM) */
            for (unsigned b = 0; b < 2; b++) {
                for (unsigned i = 0; i < 16; i++) w[i] = (uint8_t)i;
                for (unsigned i = 16 - (mis & 15); i < 16 && e + i <= 15; i++) w[e + i] = (uint8_t)(16 + mis + i);
                load_case(LRV, b ? 0xFE0 : 0x1000, mis, e, w);
            }
            /* test_unpack: LPV <<8 x1, LUV <<7 x1, LHV <<7 x2 (and at 0xFD0) */
            static const struct { unsigned op, sh, f; } up[] = { { LPV, 8, 1 }, { LUV, 7, 1 }, { LHV, 7, 2 } };
            for (unsigned k = 0; k < 3; k++)
                for (unsigned b = 0; b < 2; b++) {
                    for (unsigned i = 0; i < 8; i++) {
                        unsigned eo = (16 - e + i * up[k].f + (mis & 7)) & 15;
                        vset(w, i, (uint16_t)((0x20 + (mis & ~7u) + eo) << up[k].sh));
                    }
                    load_case(up[k].op, b ? 0xFD0 : 0x1000, mis, e, w);
                }
            /* LFV (nemu64 model; base 0) */
            {
                uint8_t t[16];
                unsigned ad = 0x20 + mis, al = ad & ~7u, m = ad & 7;
                static const int off[8] = { 0, 4, 8, 12, 8, 12, 0, 4 };
                for (unsigned i = 0; i < 8; i++) {
                    unsigned idx = i == 0 ? (m + e) & 15 : (unsigned)((int)m + off[i] - (int)e) & 15;
                    vset(t, i, (uint16_t)((al + idx) << 7));
                }
                for (unsigned i = 0; i < 16; i++) w[i] = (uint8_t)i;
                for (unsigned i = e; i < e + umin(8, 16 - e); i++) w[i] = t[i];
                load_case(LFV, 0, mis, e, w);
            }
            /* LWV: does nothing */
            for (unsigned i = 0; i < 16; i++) w[i] = (uint8_t)i;
            load_case(LWV, 0, mis, e, w);
        }
    /* LTV: transpose into the group vt & ~7 (nemu64 model) */
    static const unsigned TE[8] = { 0, 1, 2, 7, 8, 9, 14, 15 }, TO[8] = { 0, 1, 2, 7, 8, 14, 15, 16 },
                          TV[9] = { 0, 1, 2, 7, 8, 9, 18, 25, 31 };
    for (unsigned oi = 0; oi < 8; oi++)
        for (unsigned vi = 0; vi < 9; vi++)
            for (unsigned ei = 0; ei < 8; ei++) {
                unsigned off = TO[oi], vt = TV[vi], e = TE[ei];
                reset();
                for (unsigned i = 0; i < 256; i++) dmem[i] = (uint8_t)i;
                uint8_t want[32][16];
                for (unsigned r = 0; r < 32; r++)
                    for (unsigned i = 0; i < 16; i++) rsp.vr[r][i] = want[r][i] = (uint8_t)i;
                rsp.r[4] = off;
                exec1(lwc2(LTV, 4, vt, e, 2));
                unsigned g = vt & ~7u, odd = (off & 8) ? 8 : 0, ba = 0x20 + (off & ~7u);
                for (unsigned i = 0; i < 8; i++) {
                    unsigned ro = ((e >> 1) + i) & 7;
                    want[g + ro][i * 2] = (uint8_t)(ba + ((odd + e + i * 2) & 15));
                    want[g + ro][i * 2 + 1] = (uint8_t)(ba + ((odd + e + i * 2 + 1) & 15));
                }
                CHECK_EQ(memcmp(rsp.vr, want, sizeof want), 0);
            }
    /* Wiki examples: "lqv $v08,e(2), 0x08,a0 // read bytes 0x08(a0) -
       0x0F(a0) into VPR[vt][4..11]"; "lrv $v08,e(2), 0x18,a0 // read bytes
       0x10(a0) - 0x13(a0) into VPR[vt][12..15]" (e(2) = byte 4). The wiki's
       offsets are byte offsets: 0x08 is not a multiple of 16, so a0 + 8 is
       placed in the base register here. */
    reset();
    for (unsigned i = 0; i < 0x40; i++) dmem[0x100 + i] = (uint8_t)(0x80 + i);
    rsp.r[4] = 0x108;
    exec1(lwc2(LQV, 4, 8, 4, 0));
    for (unsigned i = 0; i < 4; i++) CHECK_EQ(rsp.vr[8][i], 0);
    for (unsigned i = 4; i < 12; i++) CHECK_EQ(rsp.vr[8][i], 0x80 + 0x08 + (i - 4));
    for (unsigned i = 12; i < 16; i++) CHECK_EQ(rsp.vr[8][i], 0);
    rsp.r[4] = 0x118;
    exec1(lwc2(LRV, 4, 8, 4, 0));
    for (unsigned i = 4; i < 12; i++) CHECK_EQ(rsp.vr[8][i], 0x80 + 0x08 + (i - 4));
    for (unsigned i = 12; i < 16; i++) CHECK_EQ(rsp.vr[8][i], 0x80 + 0x10 + (i - 12));
    /* offset field: signed 7 bits, scaled by the access size */
    reset();
    dmem[0x100 - 16] = 0xAB;
    rsp.r[4] = 0x100;
    exec1(lwc2(LBV, 4, 3, 0, -16));
    CHECK_EQ(rsp.vr[3][0], 0xAB);
    exec1(lwc2(LQV, 4, 3, 0, -1)); /* 0x100 - 16 */
    CHECK_EQ(rsp.vr[3][0], 0xAB);
    dmem[0x100 + 63 * 8] = 0xCD;
    exec1(lwc2(LDV, 4, 3, 0, 63));
    CHECK_EQ(rsp.vr[3][0], 0xCD);
}

/* nemu64 store harness: V1 = REGISTER_DATA; PREVIOUS_DATA at base - 0x10
   (4 vectors); store to base + mis (A0 = that - 0x10, offset 0x10 bytes);
   `offset` in the models is 0x10 + mis, relative to base - 0x10. */
static const uint16_t REGDATA[8] = { 0x1776, 0x8378, 0xE1FE, 0x138F, 0xA42F, 0x156D, 0xCF20, 0x18E2 };
static const uint16_t PREV[4][8] = {
    { 0x1111, 0x1221, 0x1331, 0x1441, 0x1551, 0x1661, 0x1771, 0x1881 },
    { 0x2112, 0x2222, 0x2332, 0x2442, 0x2552, 0x2662, 0x2772, 0x2882 },
    { 0x3113, 0x3223, 0x3333, 0x3443, 0x3553, 0x3663, 0x3773, 0x3883 },
    { 0x4114, 0x4224, 0x4334, 0x4444, 0x4554, 0x4664, 0x4774, 0x4884 } };
enum { SBV = 0, SSV, SLV, SDV, SQV, SRV, SPV, SUV, SHV, SFV, SWV, STV };

static void store_case(unsigned op, uint32_t base, unsigned mis, unsigned e, uint8_t want[4][16]) {
    reset();
    for (unsigned k = 0; k < 4; k++)
        for (unsigned i = 0; i < 8; i++) {
            uint32_t a = (base - 0x10 + 16 * k + 2 * i) & 0xFFFu;
            dmem[a] = (uint8_t)(PREV[k][i] >> 8);
            dmem[(a + 1) & 0xFFFu] = (uint8_t)PREV[k][i];
        }
    for (unsigned i = 0; i < 8; i++) { vset(rsp.vr[1], i, REGDATA[i]); vset(rsp.vr[0], i, 0xBADB); vset(rsp.vr[2], i, 0xBADB); }
    rsp.r[4] = base + mis - 0x10;
    exec1(swc2(op, 4, 1, e, (int)(0x10u / vscale[op])));
    for (unsigned k = 0; k < 4; k++)
        for (unsigned i = 0; i < 16; i++)
            CHECK_EQ(dmem[(base - 0x10 + 16 * k + i) & 0xFFFu], want[k][i]);
}

static void prev_bytes(uint8_t r[4][16]) {
    for (unsigned k = 0; k < 4; k++) for (unsigned i = 0; i < 8; i++) vset(r[k], i, PREV[k][i]);
}

static void test_rsp_vector_stores(void) {
    uint8_t src[16], w[4][16];
    for (unsigned i = 0; i < 8; i++) vset(src, i, REGDATA[i]);
    for (unsigned mis = 0; mis < 16; mis++)
        for (unsigned e = 0; e < 16; e++) {
            unsigned off = 0x10 + mis;
            /* test_simple */
            static const unsigned simple[5] = { SBV, SSV, SLV, SDV, SQV };
            for (unsigned k = 0; k < 5; k++) {
                unsigned op = simple[k], n = op == SQV ? 16 - (off & 15) : vscale[op];
                prev_bytes(w);
                for (unsigned i = 0; i < n; i++) w[(off + i) >> 4][(off + i) & 15] = src[(e + i) & 15];
                store_case(op, 0x1000, mis, e, w);
            }
            /* SRV at 0x1000, 0xFF0, 0xFE0 */
            static const uint32_t srvb[3] = { 0x1000, 0xFF0, 0xFE0 };
            for (unsigned b = 0; b < 3; b++) {
                prev_bytes(w);
                for (unsigned i = 16 - (off & 15); i < 16; i++)
                    w[(off - 16 + i) >> 4][(off + i) & 15] = src[(e + i) & 15];
                store_case(SRV, srvb[b], mis, e, w);
            }
            /* test_pack: SPV (8, 7), SUV (7, 8) */
            for (unsigned k = 0; k < 2; k++) {
                unsigned s1 = k ? 7 : 8, s2 = k ? 8 : 7;
                prev_bytes(w);
                for (unsigned i = 0; i < 8; i++) {
                    unsigned ei = e + i, sh = (ei & 8) ? s2 : s1;
                    w[(off + i) >> 4][(off + i) & 15] = (uint8_t)(vlane(src, ei & 7) >> sh);
                }
                store_case(k ? SUV : SPV, 0x1000, mis, e, w);
            }
            /* SHV */
            prev_bytes(w);
            for (unsigned i = 0; i < 8; i++) {
                unsigned ei = e + (i << 1), a = off & 7, b = off - a;
                uint16_t d = (uint16_t)(src[ei & 15] << 8 | src[(ei + 1) & 15]);
                unsigned ad = b + ((a + (i << 1)) & 15);
                w[ad >> 4][ad & 15] = (uint8_t)(d >> 7);
            }
            store_case(SHV, 0x1000, mis, e, w);
            /* SFV */
            {
                static const int sel[16][4] = { { 0, 1, 2, 3 }, { 6, 7, 4, 5 }, { -1 }, { -1 }, { 1, 2, 3, 0 },
                    { 7, 4, 5, 6 }, { -1 }, { -1 }, { 4, 5, 6, 7 }, { -1 }, { -1 }, { 3, 0, 1, 2 },
                    { 5, 6, 7, 4 }, { -1 }, { -1 }, { 0, 1, 2, 3 } };
                prev_bytes(w);
                for (unsigned i = 0; i < 4; i++) {
                    unsigned a = off & 7, b = off - a, ad = b + ((a + (i << 2)) & 15);
                    w[ad >> 4][ad & 15] = sel[e][0] < 0 ? 0 : (uint8_t)(vlane(src, (unsigned)sel[e][i]) >> 7);
                }
                store_case(SFV, 0x1000, mis, e, w);
            }
            /* SWV */
            prev_bytes(w);
            for (unsigned i = 0; i < 16; i++) {
                unsigned ad = (off & ~7u) + (((off & 7) + i) & 15);
                w[ad >> 4][ad & 15] = src[(e + i) & 15];
            }
            store_case(SWV, 0x1000, mis, e, w);
        }
    /* STV (nemu64 model): registers r = 16 r + j as bytes */
    static const unsigned TE[8] = { 0, 1, 2, 7, 8, 9, 14, 15 }, TO[10] = { 0, 1, 2, 3, 7, 8, 14, 15, 16, 23 },
                          TV[9] = { 0, 1, 2, 7, 8, 9, 18, 25, 31 };
    static const uint16_t P00[8] = { 0xFFEE, 0xEEDD, 0xDDCC, 0xCCBB, 0xBBCC, 0xCCDD, 0xDDEE, 0xEEFF },
                          P10[8] = { 0xBBAA, 0xAA99, 0x9988, 0x8877, 0x7788, 0x8899, 0x99AA, 0xAABB };
    for (unsigned oi = 0; oi < 10; oi++)
        for (unsigned vi = 0; vi < 9; vi++)
            for (unsigned ei = 0; ei < 8; ei++) {
                unsigned off = TO[oi], vt = TV[vi], e = TE[ei];
                reset();
                uint8_t want[32];
                for (unsigned i = 0; i < 8; i++) { vset(want, i, P00[i]); vset(want + 16, i, P10[i]); }
                memcpy(dmem, want, 32);
                for (unsigned r = 0; r < 32; r++) for (unsigned j = 0; j < 16; j++) rsp.vr[r][j] = (uint8_t)(r * 16 + j);
                rsp.r[4] = off - 0x10;
                exec1(swc2(STV, 4, vt, e, 1));
                unsigned g = vt & ~7u, ao = off & ~7u;
                for (unsigned i = 0; i < 16; i++) {
                    unsigned sr = g + ((((i >> 1) - (ao >> 1)) + (e >> 1)) & 7);
                    unsigned se = (i + ao) & 15, ad = ao + ((off + i) & 15);
                    want[ad] = (uint8_t)(sr * 16 + se);
                }
                CHECK_EQ(memcmp(dmem, want, 32), 0);
            }
}

/* nemu64-test "RSP MTC2" / "RSP MFC2" / "CTC2/CFC2" (+ weird indexes) */
static void test_rsp_vector_moves(void) {
    static const uint16_t CLR[8] = { 0xAABB, 0xCCDD, 0xEEFF, 0xABBA, 0xBCCB, 0xCDDC, 0xEFFE, 0xACCA };
    for (unsigned e = 0; e < 16; e++) {
        reset();
        for (unsigned i = 0; i < 8; i++) { vset(rsp.vr[e], i, CLR[i]); vset(rsp.vr[e + 1], i, CLR[i]); }
        rsp.r[1] = 0x12345678u;
        exec1((0x12u << 26) | (4u << 21) | (1u << 16) | (e << 11) | (e << 7)); /* MTC2 at, v(e)[e] */
        uint8_t want[16];
        for (unsigned i = 0; i < 8; i++) vset(want, i, CLR[i]);
        want[e] = 0x56;
        if (e != 15) want[e + 1] = 0x78; /* no wrap-around */
        CHECK_EQ(memcmp(rsp.vr[e], want, 16), 0);
        for (unsigned i = 0; i < 8; i++) CHECK_EQ(vlane(rsp.vr[e + 1], i), CLR[i]);
    }
    static const uint16_t T1[8] = { 0x1122, 0x3344, 0x5566, 0x7788, 0x9887, 0x7665, 0x5443, 0x3221 };
    for (unsigned e = 0; e < 16; e++) {
        reset();
        for (unsigned i = 0; i < 8; i++) { vset(rsp.vr[5], i, T1[i]); vset(rsp.vr[6], i, 0xDEAD); }
        rsp.r[7] = 0xEEEEEEEEu;
        exec1((0x12u << 26) | (0u << 21) | (7u << 16) | (5u << 11) | (e << 7)); /* MFC2 */
        int16_t x = (int16_t)(uint16_t)(rsp.vr[5][e] << 8 | rsp.vr[5][(e + 1) & 15]); /* wraps */
        CHECK_EQ(rsp.r[7], (uint32_t)(int32_t)x);
        exec1((0x12u << 26) | (0u << 21) | (0u << 16) | (5u << 11) | (e << 7)); /* MFC2 r0 */
        CHECK_EQ(rsp.r[0], 0);
    }
    /* CTC2/CFC2: VCO, VCC 16 bits sign-extended; VCE 8 bits, zero-extended */
    static const struct { uint32_t vco, vcc, vce, rvco, rvcc, rvce; } cc[2] = {
        { 0x12345678u, 0x87654321u, 0x11223344u, 0x00005678u, 0x00004321u, 0x44u },
        { 0x12348678u, 0x87658321u, 0x11223384u, 0xFFFF8678u, 0xFFFF8321u, 0x84u } };
    for (unsigned k = 0; k < 2; k++) {
        reset();
        rsp.r[1] = cc[k].vco; rsp.r[4] = cc[k].vcc; rsp.r[5] = cc[k].vce;
        exec1((0x12u << 26) | (6u << 21) | (1u << 16) | (0u << 11));
        exec1((0x12u << 26) | (6u << 21) | (4u << 16) | (1u << 11));
        exec1((0x12u << 26) | (6u << 21) | (5u << 16) | (2u << 11));
        exec1((0x12u << 26) | (2u << 21) | (16u << 16) | (0u << 11));
        exec1((0x12u << 26) | (2u << 21) | (17u << 16) | (1u << 11));
        exec1((0x12u << 26) | (2u << 21) | (18u << 16) | (2u << 11));
        CHECK_EQ(rsp.r[16], cc[k].rvco); CHECK_EQ(rsp.r[17], cc[k].rvcc); CHECK_EQ(rsp.r[18], cc[k].rvce);
    }
    /* index & 3; 3 is VCE (CFC2 0..31, CTC2 0..31) */
    reset();
    rsp.vco = 0x8678; rsp.vcc = 0x8321; rsp.vce = 0x84;
    for (unsigned i = 0; i < 32; i++) {
        exec1((0x12u << 26) | (2u << 21) | (16u << 16) | (i << 11));
        CHECK_EQ(rsp.r[16], (i & 3) == 0 ? 0xFFFF8678u : (i & 3) == 1 ? 0xFFFF8321u : 0x84u);
    }
    for (unsigned i = 0; i < 32; i++) {
        rsp.r[16] = i;
        exec1((0x12u << 26) | (6u << 21) | (16u << 16) | (i << 11));
        exec1((0x12u << 26) | (2u << 21) | (17u << 16) | ((i & 3) << 11));
        CHECK_EQ(rsp.r[17], i);
    }
}


/* ==== Vector unit: computational instructions (step 2b) ==================== */

#include "rsp_vu_hw_tables.h"

static uint32_t vop(unsigned op, unsigned vd, unsigned vs, unsigned vt, unsigned e) {
    return (0x12u << 26) | (1u << 25) | (e << 21) | (vt << 16) | (vs << 11) | (vd << 6) | op;
}
static uint16_t dm16(uint32_t a) { return (uint16_t)(dmem[a] << 8 | dmem[a + 1]); }
static void vload(unsigned r, const uint16_t v[8]) { for (unsigned i = 0; i < 8; i++) vset(rsp.vr[r], i, v[i]); }
static int veq(unsigned r, const uint16_t v[8]) {
    for (unsigned i = 0; i < 8; i++) if (vlane(rsp.vr[r], i) != v[i]) return 0;
    return 1;
}

/* nemu64-test op_vm*.rs: hardware-captured tables (generated header). Each
   case runs nemu64's own program end to end: result at 0x100, accumulator
   high/mid/low at 0x110..0x130, and the two aliased runs (vd = vs, vd = vt)
   at 0x140/0x150 must match the result. */
static void test_rsp_vu_multiply_hardware_tables(void) {
    for (unsigned c = 0; c < sizeof vu_hw_cases / sizeof *vu_hw_cases; c++) {
        const VuHwCase *k = &vu_hw_cases[c];
        reset();
        for (unsigned i = 0; i < 8; i++) {
            dmem[2 * i] = (uint8_t)(k->in0[i] >> 8); dmem[2 * i + 1] = (uint8_t)k->in0[i];
            dmem[16 + 2 * i] = (uint8_t)(k->in1[i] >> 8); dmem[16 + 2 * i + 1] = (uint8_t)k->in1[i];
        }
        org(0);
        for (unsigned n = 0; n < k->n; n++) emit(k->prog[n] | (k->eslot[n] ? k->e << 21 : 0));
        run(0);
        unsigned bad = 0;
        for (unsigned i = 0; i < 8; i++) {
            bad += dm16(0x100 + 2 * i) != k->res[i];
            bad += dm16(0x110 + 2 * i) != k->hi[i];
            bad += dm16(0x120 + 2 * i) != k->mid[i];
            bad += dm16(0x130 + 2 * i) != k->lo[i];
            bad += dm16(0x140 + 2 * i) != k->res[i];
            bad += dm16(0x150 + 2 * i) != k->res[i];
        }
        if (bad) printf("    case %s\n", k->name);
        CHECK_EQ(bad, 0);
    }
}

/* Accumulator overflow wraps at 48 bits: nemu64-test "RSP VMADH
   (accumulator itself overflowed)", values copied from the test. */
static void test_rsp_vu_accumulator_wraps(void) {
    static const uint16_t a[8] = { 0x8000, 0x7FFF }, b[8] = { 0x8000, 0x8000 };
    static const uint16_t r1[8] = { 0x8000, 0x8000 }, h1[8] = { 0x8000, 0x8000 }, m1[8] = { 0x8000, 0x8001 },
                          r2[8] = { 0x8000, 0x7FFF }, h2[8] = { 0xC000, 0x4001 }, m2[8] = { 0x8000, 1 },
                          l[8] = { 0x8000, 0x8000, 0x8000, 0x8000, 0x8000, 0x8000, 0x8000, 0x8000 };
    reset();
    vload(0, a); vload(1, b);
    org(0);
    emit(vop(0x00, 2, 1, 0, 0)); /* VMULF v2, v1(vs), v0(vt) */
    emit(vop(0x0F, 2, 1, 0, 0)); emit(vop(0x0F, 2, 1, 0, 0));
    emit(vop(0x1D, 3, 0, 0, 8)); emit(vop(0x1D, 4, 0, 0, 9)); emit(vop(0x1D, 5, 0, 0, 10));
    emit(0x0D);
    run(0);
    CHECK_EQ(veq(2, r1), 1); CHECK_EQ(veq(3, h1), 1); CHECK_EQ(veq(4, m1), 1); CHECK_EQ(veq(5, l), 1);
    org(0);
    emit(vop(0x0F, 2, 1, 0, 0));
    emit(vop(0x1D, 3, 0, 0, 8)); emit(vop(0x1D, 4, 0, 0, 9)); emit(vop(0x1D, 5, 0, 0, 10));
    emit(0x0D);
    run(0);
    CHECK_EQ(veq(2, r2), 1); CHECK_EQ(veq(3, h2), 1); CHECK_EQ(veq(4, m2), 1); CHECK_EQ(veq(5, l), 1);
    /* representation (rsp.h): the 48 bits are held with bits 63:48 zero,
       also after wrapping (added with the speed change to the accumulate
       step, whose missing mask no other check saw) */
    for (unsigned i = 0; i < 8; i++) CHECK_EQ(rsp.acc[i] >> 48, 0);
    /* 0 + (-1 * 1) << 16 wraps below zero: 0xFFFFFFFF0000 in 48 bits */
    static const uint16_t one[8] = { 1, 1, 1, 1, 1, 1, 1, 1 },
                          neg[8] = { 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF };
    reset();
    vload(0, one); vload(1, neg);
    exec1(vop(0x0F, 2, 1, 0, 0)); /* VMADH v2, v1(vs), v0(vt) */
    for (unsigned i = 0; i < 8; i++) CHECK_EQ(rsp.acc[i], 0xFFFFFFFF0000ull);
}

/* Broadcast modifier: the wiki's table, lane by lane (VOR with vs = 0
   copies vt as broadcast). */
static const unsigned lanes[16][8] = {
        { 0, 1, 2, 3, 4, 5, 6, 7 }, { 0, 1, 2, 3, 4, 5, 6, 7 }, { 0, 0, 2, 2, 4, 4, 6, 6 }, { 1, 1, 3, 3, 5, 5, 7, 7 },
        { 0, 0, 0, 0, 4, 4, 4, 4 }, { 1, 1, 1, 1, 5, 5, 5, 5 }, { 2, 2, 2, 2, 6, 6, 6, 6 }, { 3, 3, 3, 3, 7, 7, 7, 7 },
        { 0, 0, 0, 0, 0, 0, 0, 0 }, { 1, 1, 1, 1, 1, 1, 1, 1 }, { 2, 2, 2, 2, 2, 2, 2, 2 }, { 3, 3, 3, 3, 3, 3, 3, 3 },
        { 4, 4, 4, 4, 4, 4, 4, 4 }, { 5, 5, 5, 5, 5, 5, 5, 5 }, { 6, 6, 6, 6, 6, 6, 6, 6 }, { 7, 7, 7, 7, 7, 7, 7, 7 } };
static unsigned bsel_test(unsigned e, unsigned i) { return lanes[e][i]; }
static void test_rsp_vu_broadcast_wiki_table(void) {
    for (unsigned e = 0; e < 16; e++) {
        reset();
        for (unsigned i = 0; i < 8; i++) vset(rsp.vr[7], i, (uint16_t)(0x1100 * (i + 1)));
        exec1(vop(0x2A, 9, 0, 7, e)); /* VOR v9, v0, v7[e] */
        for (unsigned i = 0; i < 8; i++) CHECK_EQ(vlane(rsp.vr[9], i), 0x1100 * (lanes[e][i] + 1));
    }
}

/* Clamping (wiki "Clamping"): signed for VMUDH (mid slice), unsigned for
   VMACU; the accumulator itself is never clamped. */
static void test_rsp_vu_clamping_wiki(void) {
    static const struct { int64_t acc; uint16_t sgn, uns; } c[] = {
        { 0, 0, 0 }, { 32767 * 65536LL, 0x7FFF, 0x7FFF }, { 32768 * 65536LL, 0x7FFF, 0xFFFF },
        { -32768 * 65536LL, 0x8000, 0 }, { -32769 * 65536LL, 0x8000, 0 }, { -1 * 65536LL, 0xFFFF, 0 },
        { 0x7FFFFFFFFFFFLL, 0x7FFF, 0xFFFF }, { -0x800000000000LL, 0x8000, 0 } };
    for (unsigned k = 0; k < sizeof c / sizeof *c; k++) {
        reset();
        for (unsigned i = 0; i < 8; i++) rsp.acc[i] = (uint64_t)c[k].acc & 0xFFFFFFFFFFFFull;
        exec1(vop(0x0F, 2, 0, 0, 0)); /* VMADH + 0 * 0: signed clamp */
        exec1(vop(0x09, 3, 0, 0, 0)); /* VMACU + 0 * 0: unsigned clamp */
        for (unsigned i = 0; i < 8; i++) {
            CHECK_EQ(vlane(rsp.vr[2], i), c[k].sgn);
            CHECK_EQ(vlane(rsp.vr[3], i), c[k].uns);
            CHECK_EQ(rsp.acc[i], (uint64_t)c[k].acc & 0xFFFFFFFFFFFFull);
        }
    }
    /* Low slice (VMADN/VMADL; the reading in rsp.c, hardware per nemu64-test
       VMADL/VMADN): bits 47:16 < -32768 -> 0x0000, > 32767 -> 0xFFFF, else
       bits 15:0. Added with the NEON multiply code: no check had bits 15:0
       nonzero below the range, so dropping the low bound went unseen. */
    static const struct { int64_t acc; uint16_t low; } lc[] = {
        { 0x1234, 0x1234 }, { -32768 * 65536LL + 0x1234, 0x1234 }, { -32769 * 65536LL + 0x1234, 0 },
        { 32767 * 65536LL + 0x5678, 0x5678 }, { 32768 * 65536LL + 0x5678, 0xFFFF }, { -0x800000000000LL + 0x9ABC, 0 } };
    for (unsigned k = 0; k < sizeof lc / sizeof *lc; k++) {
        for (unsigned op = 0x0C; op <= 0x0E; op += 2) { /* VMADL, VMADN: + 0 * 0 */
            reset();
            for (unsigned i = 0; i < 8; i++) rsp.acc[i] = (uint64_t)lc[k].acc & 0xFFFFFFFFFFFFull;
            exec1(vop(op, 2, 0, 0, 0));
            for (unsigned i = 0; i < 8; i++) CHECK_EQ(vlane(rsp.vr[2], i), lc[k].low);
        }
    }
}

/* nemu64-test op_vector_arithmetic.rs: its per-lane models, ported as
   oracles, over all 16 elements, 16 flag settings, the five register
   aliasing configurations and vt broadcast from lane 0. */
typedef struct { uint16_t s1, s2, tgt, acc; int col, coh, ccl, cch, ce; } Lane;
enum { M_VADD, M_VSUB, M_VABS, M_VADDC, M_VSUBC, M_AND, M_NAND, M_OR, M_NOR, M_XOR, M_NXOR, M_ZERO, M_NOP,
       M_VLT, M_VEQ, M_VNE, M_VGE, M_VMRG, M_VCL, M_VCH, M_VCR };
static void model(int m, Lane *l) {
    switch (m) {
    case M_VADD: case M_VSUB: {
        int32_t u = m == M_VADD ? (int16_t)l->s1 + (int16_t)l->s2 + l->col : (int16_t)l->s2 - (int16_t)l->s1 - l->col;
        l->tgt = (uint16_t)(u < -32768 ? -32768 : u > 32767 ? 32767 : u);
        l->acc = (uint16_t)u; l->col = l->coh = 0;
        break;
    }
    case M_VABS:
        if ((int16_t)l->s2 < 0) {
            if (l->s1 == 0x8000) { l->acc = 0x8000; l->tgt = 0x7FFF; }
            else { l->acc = (uint16_t)(-(int16_t)l->s1); l->tgt = l->acc; }
        } else if (l->s2 == 0) { l->acc = 0; l->tgt = 0; }
        else { l->acc = l->s1; l->tgt = l->s1; }
        break;
    case M_VADDC: {
        uint32_t sum = (uint32_t)l->s1 + l->s2;
        l->col = (uint16_t)sum != sum; l->coh = 0; l->tgt = l->acc = (uint16_t)sum;
        break;
    }
    case M_VSUBC: {
        int32_t r = (int32_t)l->s2 - (int32_t)l->s1;
        l->coh = r != 0; l->col = r < 0; l->tgt = l->acc = (uint16_t)r;
        break;
    }
    case M_AND: l->tgt = l->acc = l->s1 & l->s2; break;
    case M_NAND: l->tgt = l->acc = (uint16_t)~(l->s1 & l->s2); break;
    case M_OR: l->tgt = l->acc = l->s1 | l->s2; break;
    case M_NOR: l->tgt = l->acc = (uint16_t)~(l->s1 | l->s2); break;
    case M_XOR: l->tgt = l->acc = l->s1 ^ l->s2; break;
    case M_NXOR: l->tgt = l->acc = (uint16_t)~(l->s1 ^ l->s2); break;
    case M_ZERO: l->acc = (uint16_t)(l->s1 + l->s2); l->tgt = 0; break;
    /* nemu64-test op_vector_arithmetic.rs, VLT..VCR (s1 = vt[e], s2 = vs) */
    case M_VLT: case M_VGE: {
        int16_t a = (int16_t)l->s2, b = (int16_t)l->s1;
        l->cch = 0;
        if (m == M_VLT) l->ccl = a < b || (l->s1 == l->s2 && (l->coh && l->col));
        else l->ccl = a > b || (l->s1 == l->s2 && !(l->coh && l->col));
        l->col = l->coh = 0;
        l->tgt = l->acc = l->ccl ? l->s2 : l->s1;
        break;
    }
    case M_VEQ:
        l->cch = 0; l->ccl = l->s1 == l->s2 && !l->coh; l->col = l->coh = 0;
        l->tgt = l->acc = l->s1;
        break;
    case M_VNE:
        l->cch = 0; l->ccl = l->s1 != l->s2 || l->coh; l->col = l->coh = 0;
        l->tgt = l->acc = l->s2;
        break;
    case M_VMRG:
        l->tgt = l->acc = l->ccl ? l->s2 : l->s1;
        l->col = l->coh = 0;
        break;
    case M_VCL:
        if (l->col) {
            uint32_t full = (uint32_t)l->s2 + l->s1;
            int sum0 = (uint16_t)full == 0, carry = full > 0xFFFF;
            if (!l->coh) l->ccl = (sum0 && !carry) || (l->ce && (sum0 || !carry));
            l->tgt = l->ccl ? (uint16_t)(-(int16_t)l->s1) : l->s2;
        } else {
            if (!l->coh) l->cch = l->s2 >= l->s1;
            l->tgt = l->cch ? l->s1 : l->s2;
        }
        l->acc = l->tgt; l->col = l->coh = l->ce = 0;
        break;
    case M_VCH: {
        int32_t i1 = (int16_t)l->s1, i2 = (int16_t)l->s2;
        l->col = (i1 ^ i2) < 0;
        if (l->col) {
            l->cch = i1 < 0;
            int32_t sum = i1 + i2;
            l->ccl = sum <= 0; l->ce = sum == -1;
            l->coh = sum != 0 && i1 != ~i2;
            l->tgt = (uint16_t)(l->ccl ? -i1 : i2);
        } else {
            l->ccl = i1 < 0;
            int32_t diff = i2 - i1;
            l->cch = diff >= 0; l->ce = 0; l->coh = diff != 0;
            l->tgt = (uint16_t)(l->cch ? i1 : i2);
        }
        l->acc = l->tgt;
        break;
    }
    case M_VCR: {
        int32_t i1 = (int16_t)l->s1, i2 = (int16_t)l->s2;
        if ((i1 ^ i2) < 0) {
            l->cch = i1 < 0; l->ccl = i1 + i2 < 0;
            l->tgt = (uint16_t)(l->ccl ? ~i1 : i2);
        } else {
            l->ccl = i1 < 0; l->cch = i2 - i1 >= 0;
            l->tgt = (uint16_t)(l->cch ? i1 : i2);
        }
        l->acc = l->tgt; l->col = l->coh = l->ce = 0;
        break;
    }
    default: break;
    }
}

static void arith_case(int m, unsigned op, const uint16_t v1[8], const uint16_t v2[8]) {
    static const uint16_t AH[8] = { 0x3FFF, 0xFFFF, 0x0007, 0x0000, 0xFFFF, 0x0000, 0x3FFF, 0x3FFF },
                          AM[8] = { 0x4000, 0xFFFF, 0xFFF7, 0x0000, 0xFFFF, 0x0000, 0x4000, 0xC000 },
                          AL[8] = { 0x0001, 0x8001, 0xFFF0, 0x0000, 0xFFFF, 0x0001, 0x0001, 0x0000 },
                          TD[8] = { 0xFFFF, 0x8001, 0xFFFF, 0, 0xFFFF, 0x0001, 0xFFFF, 0xFFFF };
    static const unsigned cfg[5][3] = { { 2, 4, 5 }, { 6, 6, 7 }, { 8, 9, 8 }, { 10, 11, 11 }, { 12, 12, 12 } };
    static const uint16_t VCO[4] = { 0x0000, 0x00FF, 0xFF00, 0xFFFF };
    static const uint16_t VCC[4] = { 0x0F33, 0, 0xFFFF, 0xFFFF };
    static const uint8_t VCE[4] = { 0xA9, 0, 0xFF, 0 };
    for (unsigned e = 0; e < 16; e++)
        for (unsigned f = 0; f < 16; f++)
            for (unsigned c = 0; c < 5; c++) {
                unsigned vd = cfg[c][0], vt = cfg[c][1], vs = cfg[c][2];
                const uint16_t *src2 = vt == vs ? v1 : v2;
                reset();
                vload(vd, TD);
                vload(vs, src2);
                vload(vt, v1);
                for (unsigned i = 0; i < 8; i++)
                    rsp.acc[i] = (uint64_t)AH[i] << 32 | (uint64_t)AM[i] << 16 | AL[i];
                rsp.vco = VCO[f >> 2]; rsp.vcc = VCC[f & 3]; rsp.vce = VCE[f & 3];
                uint8_t before[16];
                memcpy(before, rsp.vr[vd], 16);
                exec1(vop(op, vd, vs, vt, e));
                uint16_t vco = 0, vcc = 0; uint8_t vce = 0;
                for (unsigned i = 0; i < 8; i++) {
                    Lane l = { v1[bsel_test(e, i)], src2[i], vlane(before, i), AL[i],
                               (VCO[f >> 2] >> i) & 1, (VCO[f >> 2] >> (8 + i)) & 1,
                               (VCC[f & 3] >> i) & 1, (VCC[f & 3] >> (8 + i)) & 1, (VCE[f & 3] >> i) & 1 };
                    model(m, &l);
                    CHECK_EQ(vlane(rsp.vr[vd], i), l.tgt);
                    CHECK_EQ(rsp.acc[i], (uint64_t)AH[i] << 32 | (uint64_t)AM[i] << 16 | l.acc);
                    vco |= (uint16_t)(l.col << i | l.coh << (8 + i));
                    vcc |= (uint16_t)(l.ccl << i | l.cch << (8 + i));
                    vce |= (uint8_t)(l.ce << i);
                }
                CHECK_EQ(rsp.vco, vco); CHECK_EQ(rsp.vcc, vcc); CHECK_EQ(rsp.vce, vce);
            }
}

static void arith_both(int m, unsigned op, const uint16_t v1[8], const uint16_t v2[8], int vary) {
    arith_case(m, op, v1, v2);
    if (vary) {
        uint16_t b[8];
        for (unsigned i = 0; i < 8; i++) b[i] = v2[0];
        arith_case(m, op, v1, b);
    }
}

static void test_rsp_vu_add_sub(void) {
    { static const uint16_t a[8] = { 0, 1, 0x8000, 0xFFFF, 0x7fff, 0x8001, 0x8000, 0x0001 }, b[8] = { 0, 2, 0x7FFF, 0x7FFF, 0x7fff, 0x8001, 0xFFFF, 0xFFFF };
      arith_both(M_VADD, 0x10, a, b, 1); }
    { static const uint16_t a[8] = { 0, 1, 0x0010, 0xFFFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x8000 }, b[8] = { 0, 2, 0x7FFF, 0x7FFF, 0x0000, 0xFFFF, 0xFFFE, 0x7FFF };
      arith_both(M_VSUB, 0x11, a, b, 1); }
    { static const uint16_t a[8] = { 0x1234, 0x1234, 0x8765, 0x0001, 0xFFFF, 0x0000, 0x7FFF, 0x8000 }, b[8] = { 0x0000, 0x0002, 0x0002, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF };
      arith_both(M_VABS, 0x13, a, b, 1); }
    { static const uint16_t a[8] = { 0x0001, 0x7FFF, 0xF000, 0xF000, 0xFFFF, 0x8000, 0xFFFF, 0xFFFF }, b[8] = { 0x0001, 0x7FFF, 0x1000, 0xF001, 0xFFFF, 0xFFFF, 0x8000, 0x0001 };
      arith_both(M_VADDC, 0x14, a, b, 1); }
    { static const uint16_t a[8] = { 0x0001, 0x0002, 0xFFFF, 0x0000, 0xFFFF, 0x0050, 0x0050, 0x0050 }, b[8] = { 0x0003, 0x0003, 0x0000, 0xFFFF, 0xFFFF, 0x004F, 0x0050, 0x0051 };
      arith_both(M_VSUBC, 0x15, a, b, 1); }
}

static void test_rsp_vu_logic(void) {
    static const uint16_t a[8] = { 0x1111, 0x1245, 0x3333, 0x4444, 0xB0C5, 0x6666, 0x0000, 0xFFFF },
                          b[8] = { 0xFF0F, 0xEF20, 0x0000, 0xFFFF, 0x3312, 0x0000, 0xEFEF, 0xEFEF };
    for (int m = M_AND; m <= M_NXOR; m++) arith_both(m, 0x28u + (unsigned)(m - M_AND), a, b, 0);
}

/* Compares and selects: nemu64-test's models (above) as oracles, with
   nemu64's input vectors; VLT..VMRG also with vs broadcast from lane 0. */
static void test_rsp_vu_compare_select_not_from_wiki(void) {
    static const uint16_t c1[8] = { 0x1234, 0x1234, 0x1234, 0xF234, 0xF234, 0xF234, 0xF234, 0x1234 },
                          c2[8] = { 0x1234, 0x1233, 0x1235, 0xF233, 0xF234, 0xF235, 0x1234, 0xF234 },
                          m1[8] = { 0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666, 0x7777, 0x8888 },
                          m2[8] = { 0xAAAA, 0xBBBB, 0xCCCC, 0xDDDD, 0xEEEE, 0xFFFF, 0xEFEF, 0xEFEF },
                          k1[8] = { 0x0000, 0x0001, 0x7FFE, 0x7FFF, 0x8000, 0xFFFE, 0xFFFF, 0x0000 },
                          k2[8] = { 0x8000, 0xFFFE, 0xFFFF, 0x0000, 0x0000, 0x0001, 0x7FFE, 0x7FFF };
    arith_both(M_VLT, 0x20, c1, c2, 1);
    arith_both(M_VEQ, 0x21, c1, c2, 1);
    arith_both(M_VNE, 0x22, c1, c2, 1);
    arith_both(M_VGE, 0x23, c1, c2, 1);
    arith_both(M_VMRG, 0x27, m1, m2, 1);
    arith_both(M_VCL, 0x24, k1, k2, 0);
    arith_both(M_VCH, 0x25, k1, k2, 0);
    arith_both(M_VCR, 0x26, k1, k2, 0);
    /* Extra sweep beyond nemu64's vectors: every pairing of edge values
       (both operand orders) through the same models, e = 0. */
    static const uint16_t ev[8] = { 0x0000, 0x0001, 0x7FFF, 0x8000, 0x8001, 0xFFFF, 0x1234, 0xEDCB };
    for (unsigned j = 0; j < 8; j++) {
        uint16_t a[8], b[8];
        for (unsigned i = 0; i < 8; i++) { a[i] = ev[i]; b[i] = ev[(i + j) & 7]; }
        for (int m = M_VLT; m <= M_VCR; m++) {
            static const unsigned opn[8] = { 0x20, 0x21, 0x22, 0x23, 0x27, 0x24, 0x25, 0x26 };
            arith_both(m, opn[m - M_VLT], a, b, 0);
        }
    }
}

/* Unassigned opcodes behave alike (hardware): vd = 0, accumulator low =
   vs + vt. VNOP and VNULL change nothing. */
static void test_rsp_vu_unassigned_and_nop_not_from_wiki(void) {
    static const uint16_t a[8] = { 0, 1, 0x0010, 0xFFFF, 0x7FFF, 0x7FFF, 0x7FFF, 0xFFFF },
                          b[8] = { 0, 2, 0x7FFF, 0x7FFF, 0x0000, 0xFFFF, 0xFFFE, 0xFFFF };
    static const unsigned zero_ops[] = { 0x12, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1E, 0x1F, 0x2E, 0x2F,
                                         0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E };
    for (unsigned k = 0; k < sizeof zero_ops / sizeof *zero_ops; k++) arith_both(M_ZERO, zero_ops[k], a, b, 1);
    arith_both(M_NOP, 0x37, a, b, 1);
    arith_both(M_NOP, 0x3F, a, b, 1);
}

/* VSAR: e = 8, 9, 10 read the high, mid, low slices; any other e reads 0
   and the accumulator is unchanged (nemu64-test op_vsar.rs). */
static void test_rsp_vu_vsar(void) {
    for (unsigned e = 0; e < 16; e++) {
        reset();
        for (unsigned i = 0; i < 8; i++) { rsp.acc[i] = 0x123456789ABCull + i; vset(rsp.vr[4], i, 0xBEEF); }
        exec1(vop(0x1D, 4, 5, 6, e));
        for (unsigned i = 0; i < 8; i++) {
            uint16_t w = e == 8 ? 0x1234 : e == 9 ? 0x5678 : e == 10 ? (uint16_t)(0x9ABC + i) : 0;
            CHECK_EQ(vlane(rsp.vr[4], i), w);
            CHECK_EQ(rsp.acc[i], 0x123456789ABCull + i);
        }
    }
}

/* VMACQ: nemu64-test's simulate() ported as the oracle, over a sweep of
   accumulator values (each lane independent; vs/vt ignored). */
static void vmacq_model(uint64_t in, uint16_t *res, uint64_t *out) {
    int64_t a = (int64_t)(in << 16) >> 16, o = a;
    if (!(a & 0x200000)) {
        int32_t up = (int32_t)(a >> 22);
        if (up < 0) o = a + 0x200000;
        else if (up > 0) o = a - 0x200000;
    }
    uint16_t cs = o < 0 ? (((~o) >> 32) != 0 ? 0x8000 : (uint16_t)(o >> 17))
                        : ((o >> 32) != 0 ? 0x7FFF : (uint16_t)(o >> 17));
    *res = cs & 0xFFF0;
    *out = (uint64_t)o & 0xFFFFFFFFFFFFull;
}
static void test_rsp_vu_vmacq(void) {
    static const uint64_t seeds[] = { 0, 1, 0x1F0000, 0x200000, 0x3FFFFF, 0x400000, 0x5FFFFF, 0x600000,
        0x7FFFFFFFFFFF, 0x800000000000, 0xFFFFFFFFFFFF, 0xFFFFFFC00000, 0xFFFFFFBFFFFF, 0xFFFFFFE00000,
        0x0000FFFFFFFF, 0x000100000000, 0xFFFF00000000, 0xFFFEFFFFFFFF, 0x00007FFF0000, 0x123456789ABC };
    uint64_t x = 0x9E3779B97F4A7C15ull;
    for (unsigned n = 0; n < 2000; n++) {
        reset();
        uint64_t in[8];
        for (unsigned i = 0; i < 8; i++) {
            if (n < sizeof seeds / sizeof *seeds) in[i] = (seeds[n] + i * 0x200000ull) & 0xFFFFFFFFFFFFull;
            else { x ^= x << 13; x ^= x >> 7; x ^= x << 17; in[i] = x & 0xFFFFFFFFFFFFull; }
            rsp.acc[i] = in[i];
        }
        exec1(vop(0x0B, 3, (n * 7) & 31, (n * 11) & 31, n & 15));
        for (unsigned i = 0; i < 8; i++) {
            uint16_t r; uint64_t o;
            vmacq_model(in[i], &r, &o);
            CHECK_EQ(vlane(rsp.vr[3], i), r);
            CHECK_EQ(rsp.acc[i], o);
        }
    }
}

/* VRNDN/VRNDP: nemu64-test's tables, for every even and every odd vs
   (vs is a flag: odd shifts vt << 16). The accumulator is first set by
   VMUDH + VMADL on nemu64's data, as there. */
static void vrnd_case(unsigned op, unsigned e, unsigned vs, unsigned vt, const uint16_t w[4][8]) {
    static const uint16_t A0[8] = { 0x0000, 0x0001, 0x0001, 0x7FFF, 0xFFFF, 0x7FFF, 0x3FFF, 0x8000 },
                          A1[8] = { 0x0000, 0x0001, 0xFFFF, 0xFFFF, 0xFFFF, 0x7FFF, 0x7FFF, 0x7FFF },
                          IN[8] = { 0x0000, 0x0001, 0x0002, 0x7FFF, 0xFFFF, 0x8000, 0x8001, 0x8002 };
    reset();
    vload(0, A0); vload(1, A1);
    org(0);
    emit(vop(0x07, 2, 1, 0, 0)); emit(vop(0x0C, 2, 1, 0, 0)); emit(0x0D);
    run(0);
    if (vs != vt) for (unsigned i = 0; i < 8; i++) vset(rsp.vr[vs], i, (uint16_t)(0x4D2 * (i + 1)));
    vload(vt, IN);
    exec1(vop(op, 2, vs, vt, e));
    CHECK_EQ(veq(2, w[0]), 1);
    for (unsigned i = 0; i < 8; i++) {
        CHECK_EQ((uint16_t)(rsp.acc[i] >> 32), w[1][i]);
        CHECK_EQ((uint16_t)(rsp.acc[i] >> 16), w[2][i]);
        CHECK_EQ((uint16_t)rsp.acc[i], w[3][i]);
    }
}
static void test_rsp_vu_vrnd_not_from_wiki(void) {
    static const uint16_t NE[4][8] = { { 0, 1, 0xFFFF, 0x8001, 1, 0x7FFF, 0x7fff, 0x8000 }, { 0, 0, 0xffff, 0xffff, 0, 0x3fff, 0x1fff, 0xc000 },
                                       { 0, 1, 0xffff, 0x8001, 1, 1, 0x4001, 0x7fff }, { 0, 0, 2, 0xfffd, 0xfffe, 0x3fff, 0x1fff, 0xc001 } },
                          NO[4][8] = { { 0, 1, 1, 0, 1, 0x7fff, 0x7fff, 0x8000 }, { 0, 0, 0, 0, 0, 0x3fff, 0x1fff, 0xc000 },
                                       { 0, 1, 1, 0, 1, 1, 0x4001, 2 }, { 0, 0, 0, 0x7ffe, 0xfffe, 0x3fff, 0x1fff, 0x3fff } },
                          NH[4][8] = { { 0, 1, 0xffff, 0x8001, 1, 0x7fff, 0x7fff, 0x8000 }, { 0, 0, 0xffff, 0xffff, 0, 0x3fff, 0x1fff, 0xc000 },
                                       { 0, 1, 0xffff, 0x8001, 1, 1, 0x4001, 0x7fff }, { 0, 0, 0, 0x7ffe, 0xfffe, 0x3fff, 0x1fff, 0x3fff } };
    for (unsigned i = 0; i < 32; i += 2) vrnd_case(0x0A, 0, i, i == 0 ? 1 : 0, NE);
    for (unsigned i = 1; i < 32; i += 2) vrnd_case(0x0A, 0, i, 0, NO);
    vrnd_case(0x0A, 4, 1, 2, NH);
    static const uint16_t PE[4][8] = { { 0, 1, 0xFFFF, 0x8001, 1, 0x7FFF, 0x7fff, 0x8000 }, { 0, 0, 0xffff, 0xffff, 0, 0x3fff, 0x1fff, 0xc000 },
                                       { 0, 1, 0xffff, 0x8001, 1, 0, 0x4000, 0x8000 }, { 0, 1, 0, 0x7ffe, 0xfffd, 0xbfff, 0xa000, 0x3fff } },
                          PO[4][8] = { { 0, 2, 0xFFFF, 0x8001, 0, 0x7FFF, 0x7fff, 0x8000 }, { 0, 0, 0xffff, 0xffff, 0, 0x3ffe, 0x1ffe, 0xc000 },
                                       { 0, 2, 0xffff, 0x8001, 0, 0x8001, 0xc002, 0x8000 }, { 0, 0, 0, 0x7ffe, 0xfffe, 0x3fff, 0x1fff, 0x3fff } },
                          PH[4][8] = { { 0, 1, 0xffff, 0x8001, 0, 0x7fff, 0x7fff, 0x8000 }, { 0, 0, 0xffff, 0xffff, 0, 0x3fff, 0x1fff, 0xc000 },
                                       { 0, 1, 0xffff, 0x8001, 0, 0, 0x4000, 0x8000 }, { 0, 0, 0, 0x7ffe, 0xfffe, 0x3fff, 0x1fff, 0x3fff } };
    for (unsigned i = 0; i < 32; i += 2) vrnd_case(0x02, 0, i, i == 0 ? 1 : 0, PE);
    for (unsigned i = 1; i < 32; i += 2) vrnd_case(0x02, 0, i, 0, PO);
    vrnd_case(0x02, 4, 1, 2, PH);
    /* Accumulator exactly 0: VRNDN adds only to a negative accumulator,
       VRNDP to a non-negative one (as ares; NO HARDWARE EVIDENCE: nemu64's
       zero lane also has vt = 0; see docs/overnight.md). */
    for (unsigned k = 0; k < 2; k++) {
        reset();
        for (unsigned i = 0; i < 8; i++) vset(rsp.vr[4], i, 0x0100);
        exec1(vop(k ? 0x02u : 0x0Au, 2, 0, 4, 0));
        for (unsigned i = 0; i < 8; i++) {
            CHECK_EQ(rsp.acc[i], k ? 0x100u : 0u);
            CHECK_EQ(vlane(rsp.vr[2], i), 0);
        }
    }
}


/* ==== Vector unit: single-lane instructions (step 2d) ======================= */

/* The wiki's pseudo-code for the source lane, literally:
     de(2..0) = vd_elem(2..0); msb = highest_set_bit(vt_elem)
     se(2..0) = vd_elem(2..msb) || vt_elem(msb-1..0)
   (vt_elem = 0 has no set bit: every bit comes from vd_elem.) */
static unsigned wiki_se(unsigned vt_elem, unsigned vd_elem) {
    int msb = -1;
    for (int b = 3; b >= 0; b--) if (vt_elem >> b & 1) { msb = b; break; }
    if (msb < 0) return vd_elem & 7;
    unsigned low = vt_elem & ((1u << msb) - 1u), keep = ~((1u << msb) - 1u) & 7u;
    return (vd_elem & keep) | low;
}

/* nemu64-test op_vmov_vrcp.rs: its own table generation and rcp()/rsq()
   (a different formulation from the implementation's, ares-style one). */
static uint16_t n_rcp_tab[512], n_rsq_tab[512];
static void n_tables(void) {
    n_rcp_tab[0] = 0xFFFF;
    for (uint64_t i = 1; i < 512; i++) n_rcp_tab[i] = (uint16_t)((((1ull << 34) / (i + 512)) + 1) >> 8);
    for (uint64_t i = 0; i < 512; i++) {
        uint64_t a = i < 256 ? i + 256 : ((i - 256) << 1) + 512, b = 1ull << 17;
        for (uint64_t inc = 512; inc; inc >>= 1)
            while (a * (b + inc) * (b + inc) < (1ull << 44)) b += inc;
        n_rsq_tab[i] = (uint16_t)(b >> 1);
    }
}
static uint32_t n_rcp_rsq(uint32_t v, int rsq) {
    if (v == 0) return 0x7FFFFFFFu;
    if (v == 0xFFFF8000u) return 0xFFFF0000u;
    uint32_t adj = v > 0xFFFF8000u ? v - 1 : v;
    int neg = (int32_t)adj < 0;
    uint32_t pos = neg ? ~adj : adj;
    unsigned shift = (unsigned)__builtin_clz(pos) + 1;
    uint32_t sh = pos << (shift & 31u), r; /* Rust wrapping_shl masks the amount */
    if (rsq) {
        unsigned idx = (sh >> 24) | ((shift & 1u) << 8);
        r = (0x40000000u | (uint32_t)n_rsq_tab[idx] << 14) >> ((32 - shift) >> 1);
    } else {
        unsigned idx = sh >> 23;
        r = (0x40000000u | (uint32_t)n_rcp_tab[idx] << 14) >> (32 - shift);
    }
    return neg ? ~r : r;
}

static uint32_t sl(unsigned op, unsigned vd, unsigned de, unsigned vt, unsigned e) {
    return (0x12u << 26) | (1u << 25) | (e << 21) | (vt << 16) | (de << 11) | (vd << 6) | op;
}

/* Every single-lane op, every e, every vd_elem (0..31): only lane de of vd
   changes; accumulator low = vt with the broadcast applied, high and mid
   unchanged (nemu64-test run_test). VMOV's source lane is the wiki's se;
   the VRCP/VRSQ family's is e & 7 (hardware; contradicts the wiki for
   e < 8, see docs/overnight.md). */
static void test_rsp_vu_single_lane_lanes(void) {
    static const uint16_t VT[8] = { 0x0880, 0x0990, 0xFAA0, 0x0BB0, 0x8000, 0x0DD0, 0xFFFF, 0x0001 },
                          VD[8] = { 0x0000, 0x1001, 0x2002, 0x3003, 0x4004, 0x5005, 0x6006, 0x7007 };
    static const unsigned ops[5] = { 0x33, 0x30, 0x34, 0x31, 0x35 };
    for (unsigned k = 0; k < 5; k++)
        for (unsigned e = 0; e < 16; e++)
            for (unsigned de = 0; de < 32; de++) {
                reset();
                vload(1, VT); vload(2, VD);
                for (unsigned i = 0; i < 8; i++) rsp.acc[i] = 0x0123456789ABull;
                exec1(sl(ops[k], 2, de, 1, e));
                unsigned src = ops[k] == 0x33 ? wiki_se(e, de) : (e & 7);
                uint16_t want = ops[k] == 0x33 ? VT[src] : (uint16_t)n_rcp_rsq((uint32_t)(int32_t)(int16_t)VT[src], ops[k] >= 0x34);
                for (unsigned i = 0; i < 8; i++) {
                    CHECK_EQ(vlane(rsp.vr[2], i), i == (de & 7) ? want : VD[i]);
                    CHECK_EQ(rsp.acc[i], 0x012345670000ull | VT[lanes[e][i]]);
                }
            }
    /* VRCPH/VRSQH: lane de = high half of the last result; same source lane
       and accumulator rules. */
    for (unsigned e = 0; e < 16; e++)
        for (unsigned de = 0; de < 32; de += 3) {
            reset();
            vload(1, VT); vload(2, VD);
            exec1(sl(0x30, 3, 0, 1, e));
            exec1(sl(e & 1 ? 0x32u : 0x36u, 2, de, 1, e));
            uint32_t r = n_rcp_rsq((uint32_t)(int32_t)(int16_t)VT[e & 7], 0);
            for (unsigned i = 0; i < 8; i++) {
                CHECK_EQ(vlane(rsp.vr[2], i), i == (de & 7) ? (uint16_t)(r >> 16) : VD[i]);
                CHECK_EQ(rsp.acc[i] & 0xFFFF, VT[lanes[e][i]]);
            }
            CHECK_EQ(rsp.div_in, VT[e & 7]);
            CHECK_EQ(rsp.div_dp, 1);
        }
}

/* Every 16-bit input (nemu64-test "all 16 bit values"), both halves. */
static void test_rsp_vu_rcp_rsq_all_16bit(void) {
    for (unsigned rq = 0; rq < 2; rq++)
        for (uint32_t v = 0; v < 65536; v++) {
            reset();
            vset(rsp.vr[0], 0, (uint16_t)v);
            exec1(sl(rq ? 0x34u : 0x30u, 1, 0, 0, 8));
            exec1(sl(rq ? 0x36u : 0x32u, 2, 0, 0, 8));
            uint32_t w = n_rcp_rsq((uint32_t)(int32_t)(int16_t)v, (int)rq);
            CHECK_EQ(vlane(rsp.vr[1], 0), (uint16_t)w);
            CHECK_EQ(vlane(rsp.vr[2], 0), (uint16_t)(w >> 16));
        }
}

/* 32-bit inputs through VRCPH/VRCPL/VRCPH (nemu64-test "(32 bit)"): its
   32 values plus 20000 pseudo-random ones. */
static void test_rsp_vu_rcp_rsq_32bit(void) {
    static const uint32_t T[32] = { 0, 1, 2, 0x2000, 0x7FFF, 0x8000, 0x8001, 0xFFFF, 0x7FFFFFFE, 0x7FFFFFFF,
        0x80000000, 0x80000001, 0x80000002, 0x80400000, 0xC0000000, 0xC0000002, 0xDEADF00D, 0xFFFEFFFF,
        0xFFFF0000, 0xFFFF0001, 0xFFFF0012, 0xFFFF7FFF, 0xFFFF8000, 0xFFFF8001, 0xFFFF801E, 0xFFFF801F,
        0xFFFF8020, 0xFFFF8021, 0xFFFF8040, 0xFFFFFFFD, 0xFFFFFFFE, 0xFFFFFFFF };
    uint32_t x = 0x12345678u;
    for (unsigned rq = 0; rq < 2; rq++)
        for (unsigned n = 0; n < 20032; n++) {
            uint32_t v;
            if (n < 32) v = T[n];
            else { x ^= x << 13; x ^= x >> 17; x ^= x << 5; v = x; }
            reset();
            vset(rsp.vr[0], 0, (uint16_t)(v >> 16)); vset(rsp.vr[0], 1, (uint16_t)v);
            exec1(sl(rq ? 0x36u : 0x32u, 0, 2, 0, 8));
            exec1(sl(rq ? 0x35u : 0x31u, 0, 3, 0, 9));
            exec1(sl(rq ? 0x36u : 0x32u, 0, 2, 0, 8));
            uint32_t got = (uint32_t)vlane(rsp.vr[0], 2) << 16 | vlane(rsp.vr[0], 3);
            CHECK_EQ(got, n_rcp_rsq(v, (int)rq));
        }
}

/* The hidden input register: set by VRCPH/VRSQH, read and cleared by
   VRCPL/VRSQL, cleared by VRCP/VRSQ; the result's high half is shared.
   Values copied from nemu64-test "VRCPH sets input for VRCPL" and "read
   high ..." (input 0xE834 in every lane). */
static void test_rsp_vu_rcp_hidden_registers_not_from_wiki(void) {
    for (unsigned i = 0; i < 32; i++) {
        reset();
        for (unsigned l = 0; l < 8; l++) vset(rsp.vr[0], l, 0xE834);
        unsigned seth = (i & 1) ? 0x32 : 0x36, rdl = (i & 2) ? 0x31 : 0x35;
        exec1(sl(seth, 31, 0, 0, 8)); exec1(sl(seth, 30, 0, 0, 8));
        exec1(sl(rdl, 2, 0, 0, 8)); exec1(sl(rdl, 3, 0, 0, 8));
        exec1(sl((i & 4) ? 0x32u : 0x36u, 31, 0, 0, 8));
        exec1(sl((i & 8) ? 0x30u : 0x34u, 31, 0, 0, 8));
        exec1(sl((i & 16) ? 0x31u : 0x35u, 4, 0, 0, 8));
        CHECK_EQ(vlane(rsp.vr[2], 0), (i & 2) ? 0xFFFA : 0x5BC2);
        CHECK_EQ(vlane(rsp.vr[3], 0), (i & 2) ? 0x9E1B : 0xC2FF);
        CHECK_EQ(vlane(rsp.vr[4], 0), (i & 16) ? 0x9E1B : 0xC2FF);
    }
    static const struct { unsigned op; uint16_t hi; } h[4] = { { 0x30, 0xFFFA }, { 0x31, 0xFFFF }, { 0x34, 0xFE5B }, { 0x35, 0xFFFE } };
    for (unsigned k = 0; k < 4; k++) {
        reset();
        for (unsigned l = 0; l < 8; l++) vset(rsp.vr[0], l, 0xE834);
        /* On hardware these four tests run in a row and each ends with
           VRSQH (latching 0xE834 as a valid high input), so VRCPL/VRSQL see
           the 32-bit 0xE834E834. Reproduce that state. */
        exec1(sl(0x36, 5, 0, 0, 8));
        exec1(sl(h[k].op, 1, 0, 0, 0));
        exec1(sl(0x32, 2, 0, 0, 8)); exec1(sl(0x32, 3, 0, 0, 8));
        exec1(sl(0x36, 4, 0, 0, 8)); exec1(sl(0x36, 5, 0, 0, 8));
        for (unsigned r = 2; r <= 5; r++) CHECK_EQ(vlane(rsp.vr[r], 0), h[k].hi);
    }
    /* VRCP/VRSQ ignore a latched high half (16-bit input). Hardware: in
       nemu64-test "VRCPH register combinations" every run ends with VRCPH
       (latch valid) and the next run's VRCP still gives the 16-bit result. */
    for (unsigned k = 0; k < 2; k++) {
        reset();
        vset(rsp.vr[0], 0, 0x0001); vset(rsp.vr[0], 1, 0x0002);
        exec1(sl(0x32, 31, 0, 0, 8));
        exec1(sl(k ? 0x34u : 0x30u, 2, 0, 0, 9));
        CHECK_EQ(vlane(rsp.vr[2], 0), (uint16_t)n_rcp_rsq(2, (int)k));
        CHECK_EQ(rsp.div_out, (uint16_t)(n_rcp_rsq(2, (int)k) >> 16));
        CHECK_EQ(rsp.div_dp, 0);
    }
    /* "Valid" is a separate flag, not a special value: after VRCPH with
       high half 0, VRCPL of 0x8000 is the 32-bit 0x00008000, and the next
       VRCPL (flag cleared) is the 16-bit -32768. */
    reset();
    vset(rsp.vr[0], 0, 0x0000); vset(rsp.vr[0], 1, 0x8000);
    exec1(sl(0x32, 31, 0, 0, 8));
    exec1(sl(0x31, 2, 0, 0, 9));
    exec1(sl(0x31, 3, 0, 0, 9));
    CHECK_EQ(vlane(rsp.vr[2], 0), (uint16_t)n_rcp_rsq(0x8000u, 0));
    CHECK_EQ(vlane(rsp.vr[3], 0), (uint16_t)n_rcp_rsq(0xFFFF8000u, 0));
    CHECK_EQ(rsp.div_out, 0xFFFF);
}

void run_rsp_tests(void) {
    RUN(test_rsp_alu);
    RUN(test_rsp_loads);
    RUN(test_rsp_stores);
    RUN(test_rsp_branches);
    RUN(test_rsp_jumps);
    RUN(test_rsp_break_and_pc);
    RUN(test_rsp_cop0);
    RUN(test_rsp_missing_ops_not_from_wiki);
    RUN(test_rsp_vector_moves);
    RUN(test_rsp_vector_loads);
    RUN(test_rsp_vector_stores);
    RUN(test_rsp_vu_broadcast_wiki_table);
    RUN(test_rsp_vu_clamping_wiki);
    RUN(test_rsp_vu_multiply_hardware_tables);
    RUN(test_rsp_vu_accumulator_wraps);
    RUN(test_rsp_vu_add_sub);
    RUN(test_rsp_vu_logic);
    RUN(test_rsp_vu_compare_select_not_from_wiki);
    RUN(test_rsp_vu_unassigned_and_nop_not_from_wiki);
    RUN(test_rsp_vu_vsar);
    RUN(test_rsp_vu_vmacq);
    RUN(test_rsp_vu_vrnd_not_from_wiki);
    n_tables();
    RUN(test_rsp_vu_single_lane_lanes);
    RUN(test_rsp_vu_rcp_rsq_all_16bit);
    RUN(test_rsp_vu_rcp_rsq_32bit);
    RUN(test_rsp_vu_rcp_hidden_registers_not_from_wiki);
}
