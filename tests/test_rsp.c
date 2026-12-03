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
    reset();
    emit(0x4A000000u); emit(0xC8000000u); emit(0xE8000000u); /* COP2, LWC2, SWC2 */
    for (int n = 0; n < 3; n++) rsp_step(&rsp);
    CHECK_EQ(rsp.vu_unimplemented, 3);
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
}
