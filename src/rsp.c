/*
 * RSP scalar unit. See rsp.h for the sources. Wiki quotes are from n64brew
 * "Reality Signal Processor/CPU Core" unless noted.
 */
#include "rsp.h"

#include <string.h>

#define OP(i)    ((i) >> 26)
#define RS(i)    (((i) >> 21) & 31u)
#define RT(i)    (((i) >> 16) & 31u)
#define RD(i)    (((i) >> 11) & 31u)
#define SA(i)    (((i) >> 6) & 31u)
#define FUNCT(i) ((i) & 63u)
#define IMM(i)   ((i) & 0xFFFFu)

static uint32_t sext16(uint32_t v) { return (uint32_t)(int32_t)(int16_t)(uint16_t)v; }

void rsp_init(Rsp *rsp, uint8_t *dmem, uint8_t *imem, const RspBus *bus) {
    memset(rsp, 0, sizeof *rsp);
    rsp->dmem = dmem;
    rsp->imem = imem;
    rsp->bus = bus;
}

/* "The PC register is 12-bit" (wiki); SP_PC bits 1:0 read 0 (Interface). */
void rsp_set_pc(Rsp *rsp, uint32_t pc) {
    rsp->pc = pc & 0xFFCu;
    rsp->branch_pending = 0;
}

/*
 * DMEM access: "All accesses to DMEM are performed using the lowest 12 bits
 * of the address ... the RSP can correctly perform misaligned memory
 * accesses" (wiki). Bytes past 0xFFF wrap to 0x000 (nemu64-test "RSP LW":
 * LW at 0xFFD reads 0xFFD, 0xFFE, 0xFFF, 0x000).
 */
static uint32_t dmem_read(const Rsp *rsp, uint32_t addr, unsigned size) {
    uint32_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v = (v << 8) | rsp->dmem[(addr + i) & 0xFFFu];
    return v;
}

static void dmem_write(Rsp *rsp, uint32_t addr, unsigned size, uint32_t v) {
    for (unsigned i = 0; i < size; i++)
        rsp->dmem[(addr + i) & 0xFFFu] = (uint8_t)(v >> (8 * (size - 1 - i)));
}

static void set_r(Rsp *rsp, unsigned r, uint32_t v) {
    if (r)
        rsp->r[r] = v;
}

/* Branch/jump taken: the delay slot runs, then the target. Targets and
   links are 12-bit ("All higher address bits in branch / call instructions
   are thus ignored"; nemu64-test "RSP JAL" at 0xFFC links 0x004). */
static void take(Rsp *rsp, uint32_t target) {
    rsp->branch_target = target & 0xFFCu;
    rsp->branch_pending = 1;
}

static void branch(Rsp *rsp, uint32_t cur, int cond, uint32_t instr) {
    if (cond)
        take(rsp, cur + 4u + (sext16(IMM(instr)) << 2));
}

static void exec_special(Rsp *rsp, uint32_t instr, uint32_t cur) {
    uint32_t s = rsp->r[RS(instr)], t = rsp->r[RT(instr)];
    unsigned rd = RD(instr), sa = SA(instr);
    switch (FUNCT(instr)) {
    case 0x00: set_r(rsp, rd, t << sa); break;                                  /* SLL */
    case 0x02: set_r(rsp, rd, t >> sa); break;                                  /* SRL */
    case 0x03: set_r(rsp, rd, (uint32_t)((int32_t)t >> sa)); break;             /* SRA */
    case 0x04: set_r(rsp, rd, t << (s & 31u)); break;                           /* SLLV */
    case 0x06: set_r(rsp, rd, t >> (s & 31u)); break;                           /* SRLV */
    case 0x07: set_r(rsp, rd, (uint32_t)((int32_t)t >> (s & 31u))); break;      /* SRAV */
    case 0x08: take(rsp, s); break;                                             /* JR */
    case 0x09: take(rsp, s); set_r(rsp, rd, (cur + 8u) & 0xFFFu); break;        /* JALR: target read first */
    case 0x0D: rsp->bus->brk(rsp->bus->ctx); break;                             /* BREAK */
    /* "No traps or exceptions": ADD/SUB cannot raise Integer Overflow, so
       they behave as ADDU/SUBU (nemu64-test "RSP ADD/ADDU", "SUB/SUBU"). */
    case 0x20: case 0x21: set_r(rsp, rd, s + t); break;                         /* ADD, ADDU */
    case 0x22: case 0x23: set_r(rsp, rd, s - t); break;                         /* SUB, SUBU */
    case 0x24: set_r(rsp, rd, s & t); break;                                    /* AND */
    case 0x25: set_r(rsp, rd, s | t); break;                                    /* OR */
    case 0x26: set_r(rsp, rd, s ^ t); break;                                    /* XOR */
    case 0x27: set_r(rsp, rd, ~(s | t)); break;                                 /* NOR */
    case 0x2A: set_r(rsp, rd, (int32_t)s < (int32_t)t); break;                  /* SLT */
    case 0x2B: set_r(rsp, rd, s < t); break;                                    /* SLTU */
    /* NOT FROM THE WIKI: the opcodes the wiki lists as missing (MULT/DIV
       family, traps, SYSCALL, 64-bit) and other encodings are executed as
       no-ops. No hardware test covers them; see docs/overnight.md. */
    default: break;
    }
}

static void exec_regimm(Rsp *rsp, uint32_t instr, uint32_t cur) {
    int32_t s = (int32_t)rsp->r[RS(instr)];
    switch (RT(instr)) {
    case 0x00: branch(rsp, cur, s < 0, instr); break;   /* BLTZ */
    case 0x01: branch(rsp, cur, s >= 0, instr); break;  /* BGEZ */
    /* BLTZAL/BGEZAL link whether or not taken (MIPS), after reading rs
       (nemu64-test "RSP BLTZAL (test RA)" with rs = ra). */
    case 0x10: branch(rsp, cur, s < 0, instr); set_r(rsp, 31, (cur + 8u) & 0xFFFu); break;  /* BLTZAL */
    case 0x11: branch(rsp, cur, s >= 0, instr); set_r(rsp, 31, (cur + 8u) & 0xFFFu); break; /* BGEZAL */
    default: break; /* likely branches and traps do not exist: no-op (see exec_special) */
    }
}

static void exec_cop0(Rsp *rsp, uint32_t instr) {
    /* c0-c7 SP registers, c8-c15 DP command registers (Interface page).
       NOT FROM THE WIKI: rd 16-31 use rd & 15. */
    unsigned reg = RD(instr) & 15u;
    switch (RS(instr)) {
    case 0x00: set_r(rsp, RT(instr), rsp->bus->cop0_read(rsp->bus->ctx, reg)); break; /* MFC0 */
    case 0x04: rsp->bus->cop0_write(rsp->bus->ctx, reg, rsp->r[RT(instr)]); break;   /* MTC0 */
    default: break;
    }
}

void rsp_step(Rsp *rsp) {
    uint32_t cur = rsp->pc;
    uint32_t instr = (uint32_t)rsp->imem[cur] << 24 | (uint32_t)rsp->imem[cur + 1] << 16 |
                     (uint32_t)rsp->imem[cur + 2] << 8 | rsp->imem[cur + 3];
    /* "When PC reaches the last opcode (at 0xFFC), execution continues to
       the first opcode in IMEM". A branch taken by the previous instruction
       redirects after this one (its delay slot). */
    uint32_t next = (cur + 4u) & 0xFFCu;
    if (rsp->branch_pending) {
        next = rsp->branch_target;
        rsp->branch_pending = 0;
    }
    rsp->pc = next;

    uint32_t s = rsp->r[RS(instr)], t = rsp->r[RT(instr)];
    uint32_t addr = (s + sext16(IMM(instr))) & 0xFFFu;
    unsigned rt = RT(instr);
    switch (OP(instr)) {
    case 0x00: exec_special(rsp, instr, cur); break;
    case 0x01: exec_regimm(rsp, instr, cur); break;
    case 0x02: take(rsp, (instr & 0x03FFFFFFu) << 2); break;                         /* J */
    case 0x03: take(rsp, (instr & 0x03FFFFFFu) << 2); set_r(rsp, 31, (cur + 8u) & 0xFFFu); break; /* JAL */
    case 0x04: branch(rsp, cur, s == t, instr); break;                               /* BEQ */
    case 0x05: branch(rsp, cur, s != t, instr); break;                               /* BNE */
    case 0x06: branch(rsp, cur, (int32_t)s <= 0, instr); break;                      /* BLEZ */
    case 0x07: branch(rsp, cur, (int32_t)s > 0, instr); break;                       /* BGTZ */
    case 0x08: case 0x09: set_r(rsp, rt, s + sext16(IMM(instr))); break;             /* ADDI, ADDIU */
    case 0x0A: set_r(rsp, rt, (int32_t)s < (int32_t)sext16(IMM(instr))); break;      /* SLTI */
    case 0x0B: set_r(rsp, rt, s < sext16(IMM(instr))); break;                        /* SLTIU */
    case 0x0C: set_r(rsp, rt, s & IMM(instr)); break;                                /* ANDI */
    case 0x0D: set_r(rsp, rt, s | IMM(instr)); break;                                /* ORI */
    case 0x0E: set_r(rsp, rt, s ^ IMM(instr)); break;                                /* XORI */
    case 0x0F: set_r(rsp, rt, IMM(instr) << 16); break;                              /* LUI */
    case 0x10: exec_cop0(rsp, instr); break;                                         /* COP0 */
    case 0x20: set_r(rsp, rt, (uint32_t)(int32_t)(int8_t)dmem_read(rsp, addr, 1)); break;   /* LB */
    case 0x21: set_r(rsp, rt, sext16(dmem_read(rsp, addr, 2))); break;               /* LH */
    /* LWU exists and "seems to do the same thing as LW" (nemu64-test "RSP
       LWU"; registers are 32 bits). NOT FROM THE WIKI. */
    case 0x23: case 0x27: set_r(rsp, rt, dmem_read(rsp, addr, 4)); break;            /* LW, LWU */
    case 0x24: set_r(rsp, rt, dmem_read(rsp, addr, 1)); break;                       /* LBU */
    case 0x25: set_r(rsp, rt, dmem_read(rsp, addr, 2)); break;                       /* LHU */
    case 0x28: dmem_write(rsp, addr, 1, t); break;                                   /* SB */
    case 0x29: dmem_write(rsp, addr, 2, t); break;                                   /* SH */
    case 0x2B: dmem_write(rsp, addr, 4, t); break;                                   /* SW */
    case 0x12: case 0x32: case 0x3A: rsp->vu_unimplemented++; break;                 /* COP2, LWC2, SWC2: step 2 */
    default: break; /* see exec_special */
    }
}
