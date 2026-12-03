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

/* ---- vector unit: moves, loads and stores (step 2a) ------------------------- */

#define E(i)     (((i) >> 7) & 15u)      /* element field, bits 10:7 */
#define VOP(i)   (((i) >> 11) & 31u)     /* LWC2/SWC2 opcode, bits 15:11 */

static uint8_t dm(const Rsp *rsp, uint32_t a) { return rsp->dmem[a & 0xFFFu]; }
static void dm_w(Rsp *rsp, uint32_t a, uint8_t v) { rsp->dmem[a & 0xFFFu] = v; }

static uint16_t lane(const uint8_t *v, unsigned i) { return (uint16_t)(v[2 * i] << 8 | v[2 * i + 1]); }
static void set_lane(uint8_t *v, unsigned i, uint16_t x) {
    v[2 * i] = (uint8_t)(x >> 8);
    v[2 * i + 1] = (uint8_t)x;
}

/*
 * MFC2/MTC2/CFC2/CTC2 (wiki "VU/SU Moves"; nemu64-test rsp/op_mfc2_mtc2.rs,
 * op_cfc2_ctc2.rs). MTC2 at e = 15 writes only byte 15 (wiki); MFC2 at e = 15
 * takes its low byte from byte 0 (wiki). Control register = rd & 3, with 3
 * also VCE, and VCE is 8 bits, never sign-extended (NOT FROM THE WIKI:
 * nemu64-test "CFC2/CTC2 (index higher than three)").
 */
static void exec_cop2_move(Rsp *rsp, uint32_t instr) {
    unsigned rt = RT(instr), vs = RD(instr), e = E(instr), c = RD(instr) & 3u;
    uint8_t *v = rsp->vr[vs];
    switch (RS(instr)) {
    case 0x00: /* MFC2 */
        set_r(rsp, rt, sext16((uint32_t)v[e] << 8 | v[(e + 1) & 15u]));
        break;
    case 0x02: /* CFC2 */
        set_r(rsp, rt, c == 0 ? sext16(rsp->vco) : c == 1 ? sext16(rsp->vcc) : rsp->vce);
        break;
    case 0x04: /* MTC2 */
        v[e] = (uint8_t)(rsp->r[rt] >> 8);
        if (e != 15)
            v[e + 1] = (uint8_t)rsp->r[rt];
        break;
    case 0x06: /* CTC2 */
        if (c == 0) rsp->vco = (uint16_t)rsp->r[rt];
        else if (c == 1) rsp->vcc = (uint16_t)rsp->r[rt];
        else rsp->vce = (uint8_t)rsp->r[rt];
        break;
    default: break;
    }
}

/*
 * LWC2 (wiki "Loads and stores"). Address = GPR[base] + offset * size, where
 * offset is the signed 7-bit field and size 1/2/4/8/16 per instruction; DMEM
 * bytes wrap at 0xFFF. Scalar loads and LQV/LRV follow the wiki's
 * descriptions; LPV/LUV/LHV/LFV/LTV, which the wiki only names, follow
 * hardware (NOT FROM THE WIKI; nemu64-test rsp/op_vector_loads.rs and its
 * findings, algorithm as ares). LWV "doesn't exist - it does nothing"
 * (nemu64-test). Unassigned opcodes: no-op (NOT FROM THE WIKI, untested).
 */
static void exec_lwc2(Rsp *rsp, uint32_t instr) {
    unsigned vt = RT(instr), e = E(instr), op = VOP(instr);
    int32_t off = (int32_t)((instr & 0x7Fu) ^ 0x40u) - 0x40;
    uint8_t *v = rsp->vr[vt];
    uint32_t base = rsp->r[RS(instr)];
    static const unsigned scale[12] = { 1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 16, 16 };
    if (op > 0x0B || op == 0x0A)
        return;
    uint32_t a = base + (uint32_t)(off * (int32_t)scale[op]);
    switch (op) {
    case 0x00: case 0x01: case 0x02: case 0x03: { /* LBV, LSV, LLV, LDV */
        /* "When element+access_size is bigger than 15, fewer bytes are
           processed" */
        unsigned n = scale[op];
        for (unsigned i = e; i < e + n && i < 16; i++)
            v[i] = dm(rsp, a++);
        break;
    }
    case 0x04: { /* LQV: up to the end of the 16-byte block, from byte e */
        unsigned n = 16u - (a & 15u);
        for (unsigned i = e; i < e + n && i < 16; i++)
            v[i] = dm(rsp, a++);
        break;
    }
    case 0x05: { /* LRV: the block's bytes before the address, ending at byte 15 */
        unsigned start = 16u - (a & 15u) + e;
        a &= ~15u;
        for (unsigned i = start; i < 16; i++)
            v[i] = dm(rsp, a++);
        break;
    }
    case 0x06: case 0x07: case 0x08: { /* LPV (<< 8), LUV (<< 7), LHV (every other byte, << 7) */
        uint32_t idx = (a & 7u) - e, al = a & ~7u;
        unsigned step = op == 0x08 ? 2u : 1u, sh = op == 0x06 ? 8u : 7u;
        for (unsigned i = 0; i < 8; i++)
            set_lane(v, i, (uint16_t)(dm(rsp, al + ((idx + i * step) & 15u)) << sh));
        break;
    }
    case 0x09: { /* LFV: four bytes, every fourth, into lanes; bytes e..e+7 written */
        /* NOT FROM THE WIKI: lane 0 uses (misalignment - e) as ares does;
           nemu64-test's model uses (misalignment + e), which its data cannot
           tell apart (see docs/overnight.md). */
        uint32_t idx = (a & 7u) - e, al = a & ~7u;
        uint8_t tmp[16];
        for (unsigned i = 0; i < 4; i++) {
            set_lane(tmp, i, (uint16_t)(dm(rsp, al + ((idx + i * 4u) & 15u)) << 7));
            set_lane(tmp, i + 4, (uint16_t)(dm(rsp, al + ((idx + i * 4u + 8u) & 15u)) << 7));
        }
        for (unsigned i = e; i < e + 8 && i < 16; i++)
            v[i] = tmp[i];
        break;
    }
    case 0x0B: { /* LTV: transpose into the group of 8 registers vt & ~7 */
        uint32_t begin = a & ~7u, p = begin + ((e + (a & 8u)) & 15u);
        unsigned group = vt & ~7u, r = e >> 1;
        for (unsigned i = 0; i < 8; i++) {
            for (unsigned j = 0; j < 2; j++) {
                rsp->vr[group + r][2 * i + j] = dm(rsp, p++);
                if (p == begin + 16)
                    p = begin;
            }
            r = (r + 1) & 7u;
        }
        break;
    }
    default: break;
    }
}

/*
 * SWC2: stores wrap within the register ("the element access wraps within
 * the vector and a full-size store is always performed", wiki, scalar
 * stores; nemu64-test rsp/op_vector_stores.rs findings for the others).
 */
static void exec_swc2(Rsp *rsp, uint32_t instr) {
    unsigned vt = RT(instr), e = E(instr), op = VOP(instr);
    int32_t off = (int32_t)((instr & 0x7Fu) ^ 0x40u) - 0x40;
    const uint8_t *v = rsp->vr[vt];
    uint32_t base = rsp->r[RS(instr)];
    static const unsigned scale[12] = { 1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 16, 16 };
    if (op > 0x0B)
        return;
    uint32_t a = base + (uint32_t)(off * (int32_t)scale[op]);
    switch (op) {
    case 0x00: case 0x01: case 0x02: case 0x03: /* SBV, SSV, SLV, SDV */
        for (unsigned i = 0; i < scale[op]; i++)
            dm_w(rsp, a + i, v[(e + i) & 15u]);
        break;
    case 0x04: { /* SQV: to the end of the 16-byte block */
        unsigned n = 16u - (a & 15u);
        for (unsigned i = 0; i < n; i++)
            dm_w(rsp, a + i, v[(e + i) & 15u]);
        break;
    }
    case 0x05: { /* SRV: the block's bytes before the address */
        unsigned n = a & 15u, b = 16u - n;
        a &= ~15u;
        for (unsigned i = 0; i < n; i++)
            dm_w(rsp, a + i, v[(e + b + i) & 15u]);
        break;
    }
    case 0x06: case 0x07: /* SPV, SUV: lanes (e + i) & 7, >> 8 or >> 7 by half */
        for (unsigned i = 0; i < 8; i++) {
            unsigned k = e + i, hi = (k & 8u) != 0;
            unsigned sh = (op == 0x06) == !hi ? 8u : 7u;
            dm_w(rsp, a + i, (uint8_t)(lane(v, k & 7u) >> sh));
        }
        break;
    case 0x08: { /* SHV: bytes e + 2i, e + 2i + 1 >> 7, to every other byte */
        uint32_t idx = a & 7u, al = a & ~7u;
        for (unsigned i = 0; i < 8; i++) {
            unsigned b = e + 2 * i;
            uint16_t x = (uint16_t)(v[b & 15u] << 8 | v[(b + 1) & 15u]);
            dm_w(rsp, al + ((idx + 2 * i) & 15u), (uint8_t)(x >> 7));
        }
        break;
    }
    case 0x09: { /* SFV: four lanes >> 7 to every fourth byte; lanes by e, 0 otherwise */
        static const signed char sel[16][4] = {
            [0] = { 0, 1, 2, 3 }, [1] = { 6, 7, 4, 5 }, [4] = { 1, 2, 3, 0 }, [5] = { 7, 4, 5, 6 },
            [8] = { 4, 5, 6, 7 }, [11] = { 3, 0, 1, 2 }, [12] = { 5, 6, 7, 4 }, [15] = { 0, 1, 2, 3 } };
        static const unsigned char valid[16] = { [0] = 1, [1] = 1, [4] = 1, [5] = 1, [8] = 1, [11] = 1, [12] = 1, [15] = 1 };
        uint32_t idx = a & 7u, al = a & ~7u;
        for (unsigned i = 0; i < 4; i++)
            dm_w(rsp, al + ((idx + 4 * i) & 15u),
                 valid[e] ? (uint8_t)(lane(v, (unsigned)sel[e][i]) >> 7) : 0);
        break;
    }
    case 0x0A: { /* SWV: all 16 bytes from byte e, rotating within the 16-byte block */
        uint32_t idx = a & 7u, al = a & ~7u;
        for (unsigned i = 0; i < 16; i++)
            dm_w(rsp, al + ((idx + i) & 15u), v[(e + i) & 15u]);
        break;
    }
    case 0x0B: { /* STV: two bytes from each of the 8 registers vt & ~7 */
        unsigned group = vt & ~7u, el = 16u - (e & ~1u);
        uint32_t b = (a & 7u) - (e & ~1u), al = a & ~7u;
        for (unsigned r = 0; r < 8; r++)
            for (unsigned j = 0; j < 2; j++)
                dm_w(rsp, al + (b++ & 15u), rsp->vr[group + r][el++ & 15u]);
        break;
    }
    default: break;
    }
}

static void exec_cop2(Rsp *rsp, uint32_t instr) {
    if (instr & (1u << 25))
        rsp->vu_unimplemented++; /* vector computational: step 2b */
    else
        exec_cop2_move(rsp, instr);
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
    case 0x12: exec_cop2(rsp, instr); break;                                         /* COP2 */
    case 0x32: exec_lwc2(rsp, instr); break;                                         /* LWC2 */
    case 0x3A: exec_swc2(rsp, instr); break;                                         /* SWC2 */
    default: break; /* see exec_special */
    }
}
