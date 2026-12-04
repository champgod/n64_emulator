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

static void build_tables(void);
typedef void (*RspOp)(Rsp *rsp, uint32_t instr, uint32_t cur);
static RspOp rsp_decode(uint32_t w);

void rsp_init(Rsp *rsp, uint8_t *dmem, uint8_t *imem, const RspBus *bus) {
    memset(rsp, 0, sizeof *rsp);
    build_tables();
    rsp->dmem = dmem;
    rsp->imem = imem;
    rsp->bus = bus;
    for (unsigned i = 0; i < 1024; i++) rsp->dec_fn[i] = rsp_decode(0); /* dec_word 0 */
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

static inline __attribute__((always_inline)) void exec_special_k(Rsp *rsp, uint32_t instr, uint32_t cur, unsigned funct) {
    uint32_t s = rsp->r[RS(instr)], t = rsp->r[RT(instr)];
    unsigned rd = RD(instr), sa = SA(instr);
    switch (funct) {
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
/* speed: all 8 lanes of a register (big-endian bytes) at once */
static inline void lanes_get(const uint8_t *v, uint16_t out[8]) {
    uint16_t w[8];
    memcpy(w, v, 16);
    for (unsigned i = 0; i < 8; i++) out[i] = __builtin_bswap16(w[i]);
}
static inline void lanes_put(uint8_t *v, const uint16_t in[8]) {
    uint16_t w[8];
    for (unsigned i = 0; i < 8; i++) w[i] = __builtin_bswap16(in[i]);
    memcpy(v, w, 16);
}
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
static inline __attribute__((always_inline)) void exec_lwc2_k(Rsp *rsp, uint32_t instr, unsigned op) {
    unsigned vt = RT(instr), e = E(instr);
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
        unsigned n = scale[op]; /* a constant in each handler: fixed-size copy */
        if (e + n <= 16 && (a & 0xFFFu) + n <= 0x1000u) { /* speed: no wrap, same bytes */
            memcpy(v + e, rsp->dmem + (a & 0xFFFu), n);
            break;
        }
        for (unsigned i = e; i < e + n && i < 16; i++)
            v[i] = dm(rsp, a++);
        break;
    }
    case 0x04: { /* LQV: up to the end of the 16-byte block, from byte e */
        unsigned n = 16u - (a & 15u);
        if (n == 16 && e == 0) { /* speed: an aligned whole register */
            memcpy(v, rsp->dmem + (a & 0xFFFu), 16);
            break;
        }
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
static inline __attribute__((always_inline)) void exec_swc2_k(Rsp *rsp, uint32_t instr, unsigned op) {
    unsigned vt = RT(instr), e = E(instr);
    int32_t off = (int32_t)((instr & 0x7Fu) ^ 0x40u) - 0x40;
    const uint8_t *v = rsp->vr[vt];
    uint32_t base = rsp->r[RS(instr)];
    static const unsigned scale[12] = { 1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 16, 16 };
    if (op > 0x0B)
        return;
    uint32_t a = base + (uint32_t)(off * (int32_t)scale[op]);
    switch (op) {
    case 0x00: case 0x01: case 0x02: case 0x03: /* SBV, SSV, SLV, SDV */
        if (e + scale[op] <= 16 && (a & 0xFFFu) + scale[op] <= 0x1000u) { /* speed: no wrap either side */
            memcpy(rsp->dmem + (a & 0xFFFu), v + e, scale[op]);
            break;
        }
        for (unsigned i = 0; i < scale[op]; i++)
            dm_w(rsp, a + i, v[(e + i) & 15u]);
        break;
    case 0x04: { /* SQV: to the end of the 16-byte block */
        unsigned n = 16u - (a & 15u);
        if (n == 16 && e == 0) { /* speed: an aligned whole register */
            memcpy(rsp->dmem + (a & 0xFFFu), v, 16);
            break;
        }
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

/* ---- vector unit: computational instructions (step 2b) ---------------------- */

#define VE(i)  (((i) >> 21) & 15u)  /* broadcast modifier, bits 24:21 */
#define VT_(i) (((i) >> 16) & 31u)
#define VS_(i) (((i) >> 11) & 31u)
#define VD_(i) (((i) >> 6) & 31u)

static int64_t sext48(uint64_t v) { return (int64_t)(v << 16) >> 16; }
static uint64_t acc48(int64_t v) { return (uint64_t)v & 0xFFFFFFFFFFFFull; }
static int16_t clamp16(int64_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

/* Broadcast modifier (wiki table): lane i of vt reads lane sel(e, i). */
static unsigned bsel(unsigned e, unsigned i) {
    if (e < 2) return i;
    if (e < 4) return (i & ~1u) | (e & 1u);  /* 0q, 1q */
    if (e < 8) return (i & ~3u) | (e & 3u);  /* 0h..3h */
    return e & 7u;                           /* single lane */
}

/* speed: bsel(e, i) for every e and i */
static uint8_t bsel_tab[16][8];

/* Signed clamping (wiki "Clamping"): the 48-bit accumulator clamped to the
   32-bit signed range, then the requested 16-bit slice extracted. The wiki
   does not say which bits are clamped; this reading (mid slice: 0x8000 /
   0x7FFF; low slice: 0x0000 / 0xFFFF) is the one hardware shows (nemu64-test
   VMADL/VMADN; same as ares accumulatorSaturate). */
/* speed: bits 47:16 as a signed 32-bit value, which is sext48(a) >> 16
   (a holds 48 bits); 32-bit selects vectorize */
static inline int32_t acc_hi32(uint64_t a) { return (int32_t)(uint32_t)(a >> 16); }
__attribute__((unused)) static inline uint16_t clamp_mid(uint64_t a) { /* unused with NEON */
    int32_t x = acc_hi32(a);
    return (uint16_t)(x < -32768 ? -32768 : x > 32767 ? 32767 : x); /* 0x8000 / 0x7FFF */
}
__attribute__((unused)) static inline uint16_t clamp_low(uint64_t a) { /* unused with NEON */
    int32_t x = acc_hi32(a);
    return x < -32768 ? 0x0000 : x > 32767 ? 0xFFFF : (uint16_t)a;
}
/* Unsigned clamping (wiki): on bits 47:16, < 0 -> 0, > 32767 -> 65535. */
__attribute__((unused)) static inline uint16_t clamp_unsigned(uint64_t a) { /* unused with NEON */
    int32_t x = acc_hi32(a);
    return x < 0 ? 0 : x > 32767 ? 0xFFFF : (uint16_t)x;
}

/*
 * Speed: the multiply group with AArch64 NEON (the compiler does not
 * vectorize the portable form, MULOP below, which other hosts and
 * `make test-scalar` use). Same arithmetic: 16 x 16 -> 32-bit products
 * (vmull), widened to 64 bits, scaled (x2, x65536) and rounded (+0x8000)
 * as MULOP does, added to the accumulator mod 2^48; results from bits
 * 47:16 as int32: signed clamp = saturating narrow (vqmovn: [-32768,
 * 32767], i.e. 0x8000/0x7FFF), unsigned and low-slice clamps with masks.
 */
#if defined(__aarch64__) && !defined(RSP_NO_SIMD)
#include <arm_neon.h>
#define RSP_NEON 1
enum { P_SS, P_SU, P_US, P_UU16 };              /* products: S*S, S*U, U*S, (U*U) >> 16 */
enum { O_MID, O_UNS, O_LOW, O_RAWLO, O_RAWMID }; /* clamp_mid, clamp_unsigned, clamp_low,
                                                   (uint16_t)acc, (uint16_t)(acc >> 16) */
static inline __attribute__((always_inline)) void mul_neon(uint64_t *acc, const uint16_t *s, const uint16_t *t,
                                                           uint16_t *d, int pk, int sh, int rnd, int accum, int ok) {
    int32x4_t p0, p1;
    if (pk == P_SS) {
        int16x8_t S = vreinterpretq_s16_u16(vld1q_u16(s)), T = vreinterpretq_s16_u16(vld1q_u16(t));
        p0 = vmull_s16(vget_low_s16(S), vget_low_s16(T));
        p1 = vmull_high_s16(S, T);
    } else if (pk == P_SU) {
        int16x8_t S = vreinterpretq_s16_u16(vld1q_u16(s));
        uint16x8_t T = vld1q_u16(t);
        p0 = vmulq_s32(vmovl_s16(vget_low_s16(S)), vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(T))));
        p1 = vmulq_s32(vmovl_high_s16(S), vreinterpretq_s32_u32(vmovl_high_u16(T)));
    } else if (pk == P_US) {
        uint16x8_t S = vld1q_u16(s);
        int16x8_t T = vreinterpretq_s16_u16(vld1q_u16(t));
        p0 = vmulq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(S))), vmovl_s16(vget_low_s16(T)));
        p1 = vmulq_s32(vreinterpretq_s32_u32(vmovl_high_u16(S)), vmovl_high_s16(T));
    } else {
        uint16x8_t S = vld1q_u16(s), T = vld1q_u16(t);
        p0 = vreinterpretq_s32_u32(vshrq_n_u32(vmull_u16(vget_low_u16(S), vget_low_u16(T)), 16));
        p1 = vreinterpretq_s32_u32(vshrq_n_u32(vmull_high_u16(S, T), 16));
    }
    int64x2_t q[4] = { vmovl_s32(vget_low_s32(p0)), vmovl_high_s32(p0), vmovl_s32(vget_low_s32(p1)), vmovl_high_s32(p1) };
    const uint64x2_t m48 = vdupq_n_u64(0xFFFFFFFFFFFFull);
    uint64x2_t a[4];
    for (int k = 0; k < 4; k++) {
        int64x2_t x = q[k];
        if (sh == 1) x = vshlq_n_s64(x, 1);
        else if (sh == 16) x = vshlq_n_s64(x, 16);
        if (rnd) x = vaddq_s64(x, vdupq_n_s64(0x8000));
        uint64x2_t u = vreinterpretq_u64_s64(x);
        if (accum) u = vaddq_u64(u, vld1q_u64(acc + 2 * k));
        a[k] = vandq_u64(u, m48);
        vst1q_u64(acc + 2 * k, a[k]);
    }
    int32x4_t h0 = vreinterpretq_s32_u32(vcombine_u32(vshrn_n_u64(a[0], 16), vshrn_n_u64(a[1], 16)));
    int32x4_t h1 = vreinterpretq_s32_u32(vcombine_u32(vshrn_n_u64(a[2], 16), vshrn_n_u64(a[3], 16)));
    uint16x8_t out;
    if (ok == O_MID) {
        out = vreinterpretq_u16_s16(vcombine_s16(vqmovn_s32(h0), vqmovn_s32(h1)));
    } else if (ok == O_RAWMID) {
        out = vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(h0)), vmovn_u32(vreinterpretq_u32_s32(h1)));
    } else {
        uint16x8_t gt = vcombine_u16(vmovn_u32(vcgtq_s32(h0, vdupq_n_s32(32767))),
                                     vmovn_u32(vcgtq_s32(h1, vdupq_n_s32(32767))));
        if (ok == O_UNS) {
            out = vorrq_u16(vcombine_u16(vqmovun_s32(h0), vqmovun_s32(h1)), gt);
        } else {
            uint32x4_t l0 = vcombine_u32(vmovn_u64(a[0]), vmovn_u64(a[1]));
            uint32x4_t l1 = vcombine_u32(vmovn_u64(a[2]), vmovn_u64(a[3]));
            out = vcombine_u16(vmovn_u32(l0), vmovn_u32(l1));
            if (ok == O_LOW) {
                uint16x8_t lt = vcombine_u16(vmovn_u32(vcltq_s32(h0, vdupq_n_s32(-32768))),
                                             vmovn_u32(vcltq_s32(h1, vdupq_n_s32(-32768))));
                out = vbicq_u16(vorrq_u16(out, gt), lt);
            }
        }
    }
    vst1q_u16(d, out);
}
#endif

/* ---- vector unit: single-lane instructions (step 2d) ------------------------ */

/* Reciprocal and inverse square root tables (NOT FROM THE WIKI: the wiki
   names VRCP/VRSQ only). Generated as ares does (n64/rsp/rsp.cpp); nemu64-
   test "RSP RCP/RSQ (verify table)" checks this generation against
   hardware. RSQ: smallest b >= 2^17 with a * (b + 1)^2 >= 2^44, found by
   binary search (ares counts up one by one; same result). */
static uint16_t rcp_tab[512], rsq_tab[512];
static void build_tables(void) {
    for (unsigned e = 0; e < 16; e++)
        for (unsigned l = 0; l < 8; l++) bsel_tab[e][l] = (uint8_t)bsel(e, l);
    if (rcp_tab[0])
        return;
    rcp_tab[0] = 0xFFFF;
    for (uint64_t i = 1; i < 512; i++)
        rcp_tab[i] = (uint16_t)(((1ull << 34) / (i + 512) + 1) >> 8);
    for (uint64_t i = 0; i < 512; i++) {
        uint64_t a = (i + 512) >> (i & 1), lo = 1ull << 17, hi = 1ull << 21;
        while (lo < hi) { /* smallest b in [lo, hi] with a(b+1)^2 >= 2^44 */
            uint64_t mid = (lo + hi) / 2;
            if (a * (mid + 1) * (mid + 1) >= (1ull << 44)) hi = mid;
            else lo = mid + 1;
        }
        rsq_tab[i] = (uint16_t)(lo >> 1);
    }
}

/* 32-bit reciprocal (or inverse square root) of a signed input (ares). */
static uint32_t rcp_rsq(int32_t input, int rsq) {
    int32_t mask = input >> 31, data = input ^ mask;
    if (input > -32768)
        data -= mask;
    if (data == 0)
        return 0x7FFFFFFFu;
    if (input == -32768)
        return 0xFFFF0000u;
    unsigned shift = (unsigned)__builtin_clz((uint32_t)data);
    unsigned index = (unsigned)((((uint64_t)(uint32_t)data << shift) & 0x7FC00000u) >> 22);
    int32_t r = rsq ? rsq_tab[(index & 0x1FEu) | (shift & 1u)] : rcp_tab[index];
    r = (0x10000 | r) << 14;
    r = (rsq ? r >> ((31 - shift) >> 1) : r >> (31 - shift)) ^ mask;
    return (uint32_t)r;
}

/*
 * VMOV, VRCP/VRCPL/VRCPH, VRSQ/VRSQL/VRSQH (wiki "Single-lane
 * instructions"): de = vd_elem & 7, from the vs field. VMOV's source lane
 * is the wiki's se rule (the broadcast table applied at lane de). The
 * VRCP/VRSQ family reads lane e & 7 for every e (hardware, nemu64-test
 * "register and element combinations"), which CONTRADICTS the wiki's rule
 * for e < 8 (see docs/overnight.md). All of them set the accumulator low
 * slice to vt with the broadcast applied (hardware).
 */
static void exec_single_lane(Rsp *rsp, uint32_t instr) {
    unsigned op = instr & 63u, e = VE(instr), de = VS_(instr) & 7u;
    const uint8_t *vt = rsp->vr[VT_(instr)];
    uint16_t src = lane(vt, e & 7u), out;
    for (unsigned i = 0; i < 8; i++)
        rsp->acc[i] = (rsp->acc[i] & ~0xFFFFull) | lane(vt, bsel(e, i));
    switch (op) {
    case 0x33: /* VMOV */
        out = lane(vt, bsel(e, de));
        break;
    case 0x32: case 0x36: /* VRCPH, VRSQH */
        rsp->div_in = src;
        rsp->div_dp = 1;
        out = rsp->div_out;
        break;
    default: { /* VRCP, VRCPL, VRSQ, VRSQL */
        int lng = op == 0x31 || op == 0x35;
        int32_t in = lng && rsp->div_dp ? (int32_t)((uint32_t)rsp->div_in << 16 | src) : (int16_t)src;
        uint32_t r = rcp_rsq(in, op >= 0x34);
        rsp->div_dp = 0;
        rsp->div_out = (uint16_t)(r >> 16);
        out = (uint16_t)r;
        break;
    }
    }
    set_lane(rsp->vr[VD_(instr)], de, out);
}

static inline __attribute__((always_inline)) void exec_vu_k(Rsp *rsp, uint32_t instr, unsigned op) {
    unsigned e = VE(instr);
    uint16_t s[8], t[8], d[8], tr[8];
    lanes_get(rsp->vr[VS_(instr)], s);
    lanes_get(rsp->vr[VT_(instr)], tr);
    /* speed: bsel(e, i) per form, without a gather */
    if (e < 2) memcpy(t, tr, sizeof t);
    else if (e >= 8) { uint16_t x = tr[e & 7u]; for (unsigned i = 0; i < 8; i++) t[i] = x; }
    else if (e < 4) for (unsigned i = 0; i < 8; i++) t[i] = tr[(i & ~1u) | (e & 1u)];
    else for (unsigned i = 0; i < 8; i++) t[i] = tr[(i & ~3u) | (e & 3u)];
    uint64_t *acc = rsp->acc;
    switch (op) {
    /* Multiplies (wiki table; exact accumulator arithmetic per hardware,
       nemu64-test op_vm*.rs, as ares). vs is the S/U "first" operand. */
    /* speed: one loop per opcode (VMUL/VMAC selected outside the loop);
       the arithmetic is the same for each. */
    /* speed: separate passes (products, accumulate, result) vectorize; the
       16 x 16-bit products fit in 32 bits (S*S, S*U: |p| < 2^31), so they
       are formed in 32 bits and widened (NEON has no 64-bit multiply) */
#define SS32(i) ((int32_t)(int16_t)s[i] * (int32_t)(int16_t)t[i])
#define SU32(i) ((int32_t)(int16_t)s[i] * (int32_t)t[i])
#define US32(i) ((int32_t)s[i] * (int32_t)(int16_t)t[i])
#define MULOP(EXPR_P, ACCUM, OUT)                                         \
        {                                                                 \
            int64_t pr[8];                                                \
            for (unsigned i = 0; i < 8; i++) pr[i] = (EXPR_P);            \
            /* sext48(acc) + p, mod 2^48, is acc + p mod 2^48 */          \
            for (unsigned i = 0; i < 8; i++)                              \
                acc[i] = (ACCUM) ? acc48((int64_t)(acc[i] + (uint64_t)pr[i])) : acc48(pr[i]); \
            for (unsigned i = 0; i < 8; i++) d[i] = (OUT);                \
        }
#ifdef RSP_NEON
#define MULX(PK, SH, RND, ACC, OK, EXPR_P, OUT) mul_neon(acc, s, t, d, PK, SH, RND, ACC, OK); break;
#else
#define MULX(PK, SH, RND, ACC, OK, EXPR_P, OUT) MULOP(EXPR_P, ACC, OUT) break;
#endif
    case 0x00: /* VMULF */
        MULX(P_SS, 1, 1, 0, O_MID, (int64_t)SS32(i) * 2 + 0x8000, clamp_mid(acc[i]))
    case 0x01: /* VMULU */
        MULX(P_SS, 1, 1, 0, O_UNS, (int64_t)SS32(i) * 2 + 0x8000, clamp_unsigned(acc[i]))
    case 0x08: /* VMACF */
        MULX(P_SS, 1, 0, 1, O_MID, (int64_t)SS32(i) * 2, clamp_mid(acc[i]))
    case 0x09: /* VMACU */
        MULX(P_SS, 1, 0, 1, O_UNS, (int64_t)SS32(i) * 2, clamp_unsigned(acc[i]))
    case 0x04: /* VMUDL: U * U >> 16 */
        MULX(P_UU16, 0, 0, 0, O_RAWLO, (int64_t)(((uint32_t)s[i] * t[i]) >> 16), (uint16_t)acc[i])
    case 0x0C: /* VMADL */
        MULX(P_UU16, 0, 0, 1, O_LOW, (int64_t)(((uint32_t)s[i] * t[i]) >> 16), clamp_low(acc[i]))
    case 0x05: /* VMUDM: S(vs) * U(vt) */
        MULX(P_SU, 0, 0, 0, O_RAWMID, (int64_t)SU32(i), (uint16_t)(acc[i] >> 16))
    case 0x0D: /* VMADM */
        MULX(P_SU, 0, 0, 1, O_MID, (int64_t)SU32(i), clamp_mid(acc[i]))
    case 0x06: /* VMUDN: U(vs) * S(vt) */
        MULX(P_US, 0, 0, 0, O_RAWLO, (int64_t)US32(i), (uint16_t)acc[i])
    case 0x0E: /* VMADN */
        MULX(P_US, 0, 0, 1, O_LOW, (int64_t)US32(i), clamp_low(acc[i]))
    case 0x07: /* VMUDH: S * S << 16 */
        MULX(P_SS, 16, 0, 0, O_MID, (int64_t)SS32(i) * 65536, clamp_mid(acc[i]))
    case 0x0F: /* VMADH */
        MULX(P_SS, 16, 0, 1, O_MID, (int64_t)SS32(i) * 65536, clamp_mid(acc[i]))
#undef MULX
#undef MULOP
#undef SS32
#undef SU32
#undef US32
    /* NOT FROM THE WIKI (hardware: nemu64-test VMULQ, VMACQ, VRNDN, VRNDP;
       algorithm as ares). */
    case 0x03: /* VMULQ */
        for (unsigned i = 0; i < 8; i++) {
            int32_t p = (int16_t)s[i] * (int16_t)t[i];
            if (p < 0) p += 31;
            acc[i] = acc48((int64_t)p * 65536);
            d[i] = (uint16_t)(clamp16(p >> 1) & ~15);
        }
        break;
    case 0x0B: /* VMACQ: operands ignored */
        for (unsigned i = 0; i < 8; i++) {
            int32_t p = (int32_t)(uint32_t)(acc[i] >> 16);
            if (!(p & 32)) {
                if (p < 0) p += 32;
                else if (p >= 32) p -= 32;
            }
            acc[i] = (acc[i] & 0xFFFFu) | ((uint64_t)(uint32_t)p << 16);
            d[i] = (uint16_t)(clamp16(p >> 1) & ~15);
        }
        break;
    case 0x02: case 0x0A: /* VRNDP, VRNDN: vs field is a flag (odd: << 16) */
        for (unsigned i = 0; i < 8; i++) {
            int64_t p = (int16_t)t[i], a = sext48(acc[i]);
            if (VS_(instr) & 1) p *= 65536;
            if (op == 0x02 ? a >= 0 : a < 0)
                a = sext48(acc48(a + p));
            acc[i] = acc48(a);
            d[i] = (uint16_t)clamp16(a >> 16);
        }
        break;
    /* Add/subtract. "Vector add with carry" (wiki); the carry is VCO's low
       half and the exact flag/accumulator behaviour is hardware
       (nemu64-test op_vector_arithmetic.rs). Accumulator: bits 15:0 only. */
    case 0x10: case 0x11: /* VADD, VSUB: vs +/- vt +/- carry, clamped */
        for (unsigned i = 0; i < 8; i++) {
            int32_t c = (rsp->vco >> i) & 1;
            int32_t tt = op == 0x10 ? (int16_t)t[i] + c : -((int16_t)t[i] + c); /* speed: branch-free lanes */
            int32_t r = (int16_t)s[i] + tt;
            acc[i] = (acc[i] & ~0xFFFFull) | (uint16_t)r;
            d[i] = (uint16_t)clamp16(r);
        }
        rsp->vco = 0;
        break;
    case 0x13: /* VABS: vt with the sign of vs ("absolute value" when vs = vt) */
        for (unsigned i = 0; i < 8; i++) {
            int16_t sv = (int16_t)s[i];
            uint16_t r = sv < 0 ? (uint16_t)(0u - t[i]) : sv > 0 ? t[i] : 0;
            acc[i] = (acc[i] & ~0xFFFFull) | r;
            d[i] = (sv < 0 && t[i] == 0x8000) ? 0x7FFF : r;
        }
        break;
    case 0x14: case 0x15: { /* VADDC, VSUBC: unsigned, carry/borrow to VCO */
        uint16_t vco = 0;
        for (unsigned i = 0; i < 8; i++) {
            int32_t r = op == 0x14 ? (int32_t)s[i] + t[i] : (int32_t)s[i] - t[i];
            if (op == 0x14 ? r > 0xFFFF : r < 0) vco |= (uint16_t)(1u << i);
            if (op == 0x15 && r != 0) vco |= (uint16_t)(0x100u << i);
            acc[i] = (acc[i] & ~0xFFFFull) | (uint16_t)r;
            d[i] = (uint16_t)r;
        }
        rsp->vco = vco;
        break;
    }
    case 0x1D: /* VSAR: e 8/9/10 = high/mid/low slice; other e read 0
                  (NOT FROM THE WIKI: hardware, nemu64-test op_vsar.rs) */
        for (unsigned i = 0; i < 8; i++)
            d[i] = e == 8 ? (uint16_t)(acc[i] >> 32) : e == 9 ? (uint16_t)(acc[i] >> 16) : e == 10 ? (uint16_t)acc[i] : 0;
        break;
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: /* logic */
        for (unsigned i = 0; i < 8; i++) {
            uint16_t r = op < 0x2A ? s[i] & t[i] : op < 0x2C ? s[i] | t[i] : s[i] ^ t[i];
            if (op & 1) r = (uint16_t)~r;
            acc[i] = (acc[i] & ~0xFFFFull) | r;
            d[i] = r;
        }
        break;
    case 0x37: case 0x3F: /* VNOP, VNULL: nothing (hardware) */
        return;
    /* Compares and selects (step 2c). The wiki gives only one-line
       descriptions; flags and results are hardware (NOT FROM THE WIKI:
       nemu64-test op_vector_arithmetic.rs models; algorithm as ares).
       VCO/VCC/VCE bit i = lane i's low flag, bit 8 + i = its high flag. */
    case 0x20: case 0x21: case 0x22: case 0x23: { /* VLT, VEQ, VNE, VGE */
        uint16_t vcc = 0;
        for (unsigned i = 0; i < 8; i++) {
            int16_t a = (int16_t)s[i], b = (int16_t)t[i];
            int lo = (rsp->vco >> i) & 1, hi = (rsp->vco >> (8 + i)) & 1, c;
            switch (op) {
            case 0x20: c = a < b || (a == b && lo && hi); break;
            case 0x21: c = !hi && a == b; break;
            case 0x22: c = a != b || hi; break;
            default:   c = a > b || (a == b && !(lo && hi)); break;
            }
            vcc |= (uint16_t)(c << i);
            d[i] = c ? s[i] : t[i];
            acc[i] = (acc[i] & ~0xFFFFull) | d[i];
        }
        rsp->vcc = vcc; /* high half cleared */
        rsp->vco = 0;
        break;
    }
    case 0x24: { /* VCL: clip, low half (uses the flags of a previous VCH) */
        uint16_t vcc = rsp->vcc;
        for (unsigned i = 0; i < 8; i++) {
            int lo = (rsp->vco >> i) & 1, hi = (rsp->vco >> (8 + i)) & 1, ce = (rsp->vce >> i) & 1;
            uint16_t ccl = (uint16_t)(1u << i), cch = (uint16_t)(0x100u << i);
            if (lo) {
                if (!hi) {
                    uint32_t sum = (uint32_t)s[i] + t[i];
                    int zero = (uint16_t)sum == 0, carry = sum > 0xFFFF;
                    int c = ce ? (zero || !carry) : (zero && !carry);
                    vcc = (uint16_t)(c ? vcc | ccl : vcc & ~ccl);
                }
                d[i] = (vcc & ccl) ? (uint16_t)(0u - t[i]) : s[i];
            } else {
                if (!hi)
                    vcc = (uint16_t)((int32_t)s[i] - (int32_t)t[i] >= 0 ? vcc | cch : vcc & (uint16_t)~cch);
                d[i] = (vcc & cch) ? t[i] : s[i];
            }
            acc[i] = (acc[i] & ~0xFFFFull) | d[i];
        }
        rsp->vcc = vcc;
        rsp->vco = 0;
        rsp->vce = 0;
        break;
    }
    case 0x25: case 0x26: { /* VCH, VCR: clip, high half / one's complement */
        uint16_t vcc = 0, vco = 0;
        uint8_t vce = 0;
        for (unsigned i = 0; i < 8; i++) {
            int32_t a = (int16_t)s[i], b = (int16_t)t[i];
            if ((a ^ b) < 0) { /* signs differ */
                int32_t sum = a + b;
                int le = op == 0x25 ? sum <= 0 : sum + 1 <= 0;
                vcc |= (uint16_t)(le << i | (b < 0) << (8 + i));
                d[i] = le ? (op == 0x25 ? (uint16_t)(0u - t[i]) : (uint16_t)~t[i]) : s[i];
                if (op == 0x25) {
                    vco |= (uint16_t)(1u << i | (unsigned)(sum != 0 && s[i] != (uint16_t)~t[i]) << (8 + i));
                    vce |= (uint8_t)((sum == -1) << i);
                }
            } else {
                int32_t diff = a - b;
                vcc |= (uint16_t)((b < 0) << i | (diff >= 0) << (8 + i));
                d[i] = diff >= 0 ? t[i] : s[i];
                if (op == 0x25)
                    vco |= (uint16_t)((diff != 0) << (8 + i));
            }
            acc[i] = (acc[i] & ~0xFFFFull) | d[i];
        }
        rsp->vcc = vcc;
        rsp->vco = vco; /* VCR: VCO and VCE cleared */
        rsp->vce = vce;
        break;
    }
    case 0x27: /* VMRG: VCC low selects vs, else vt; VCC kept */
        for (unsigned i = 0; i < 8; i++) {
            d[i] = ((rsp->vcc >> i) & 1) ? s[i] : t[i];
            acc[i] = (acc[i] & ~0xFFFFull) | d[i];
        }
        rsp->vco = 0;
        break;
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36:
        exec_single_lane(rsp, instr);
        return;
    default:
        /* Unassigned opcodes (VSUT, VADDB..VSUM, 0x1E/0x1F, 0x2E/0x2F,
           VEXTT..VINSN, 0x3B): accumulator bits 15:0 = vs + vt, vd = 0.
           NOT FROM THE WIKI (hardware: nemu64-test "RSP VSUT" etc.). */
        for (unsigned i = 0; i < 8; i++) {
            acc[i] = (acc[i] & ~0xFFFFull) | (uint16_t)(s[i] + t[i]);
            d[i] = 0;
        }
        break;
    }
    lanes_put(rsp->vr[VD_(instr)], d);
}


static inline __attribute__((always_inline)) void exec_main_k(Rsp *rsp, uint32_t instr, uint32_t cur, unsigned opc) {
    uint32_t s = rsp->r[RS(instr)], t = rsp->r[RT(instr)];
    uint32_t addr = (s + sext16(IMM(instr))) & 0xFFFu;
    unsigned rt = RT(instr);
    switch (opc) {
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
    /* SPECIAL, COP2, LWC2, SWC2: their own handlers (rsp_decode) */
    default: break; /* see exec_special */
    }
}

/*
 * Speed: decoded-instruction cache. Each IMEM slot keeps the word it was
 * decoded from and a handler for that word's exact opcode (the code above
 * with the opcode a constant, so each handler is one case), replacing the
 * nested switches with one indirect call. A slot whose word in IMEM no
 * longer matches is decoded again before it runs, so IMEM writes by DMA,
 * the CPU or tests need no notification.
 */
#define RSP_N64(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31) X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) X(40) X(41) X(42) X(43) X(44) X(45) X(46) X(47) X(48) X(49) X(50) X(51) X(52) X(53) X(54) X(55) X(56) X(57) X(58) X(59) X(60) X(61) X(62) X(63)
#define H_MAIN(n) static void h_main_##n(Rsp *r, uint32_t i, uint32_t c) { exec_main_k(r, i, c, n); }
#define H_SPEC(n) static void h_spec_##n(Rsp *r, uint32_t i, uint32_t c) { exec_special_k(r, i, c, n); }
#define H_VU(n)   static void h_vu_##n(Rsp *r, uint32_t i, uint32_t c) { (void)c; exec_vu_k(r, i, n); }
#define H_LWC2(n) static void h_lwc2_##n(Rsp *r, uint32_t i, uint32_t c) { (void)c; exec_lwc2_k(r, i, n); }
#define H_SWC2(n) static void h_swc2_##n(Rsp *r, uint32_t i, uint32_t c) { (void)c; exec_swc2_k(r, i, n); }
RSP_N64(H_MAIN)
RSP_N64(H_SPEC)
RSP_N64(H_VU)
RSP_N64(H_LWC2)
RSP_N64(H_SWC2)
static void h_cop2_move(Rsp *r, uint32_t i, uint32_t c) { (void)c; exec_cop2_move(r, i); }
#define T_MAIN(n) h_main_##n,
#define T_SPEC(n) h_spec_##n,
#define T_VU(n)   h_vu_##n,
#define T_LWC2(n) h_lwc2_##n,
#define T_SWC2(n) h_swc2_##n,
static RspOp const main_tab[64] = { RSP_N64(T_MAIN) };
static RspOp const spec_tab[64] = { RSP_N64(T_SPEC) };
static RspOp const vu_tab[64] = { RSP_N64(T_VU) };
static RspOp const lwc2_tab[64] = { RSP_N64(T_LWC2) }; /* VOP is 5 bits: 32 used */
static RspOp const swc2_tab[64] = { RSP_N64(T_SWC2) };

static RspOp rsp_decode(uint32_t w) {
    switch (OP(w)) {
    case 0x00: return spec_tab[FUNCT(w)];
    case 0x12: return (w & (1u << 25)) ? vu_tab[w & 63u] : h_cop2_move;
    case 0x32: return lwc2_tab[VOP(w)];
    case 0x3A: return swc2_tab[VOP(w)];
    default:   return main_tab[OP(w)];
    }
}

void rsp_step(Rsp *rsp) {
    uint32_t cur = rsp->pc;
    uint32_t instr;
    memcpy(&instr, rsp->imem + cur, 4);
    instr = __builtin_bswap32(instr); /* big-endian word */
    unsigned slot = cur >> 2;
    if (rsp->dec_word[slot] != instr) {
        rsp->dec_word[slot] = instr;
        rsp->dec_fn[slot] = rsp_decode(instr);
    }
    /* "When PC reaches the last opcode (at 0xFFC), execution continues to
       the first opcode in IMEM". A branch taken by the previous instruction
       redirects after this one (its delay slot). */
    uint32_t next = (cur + 4u) & 0xFFCu;
    if (rsp->branch_pending) {
        next = rsp->branch_target;
        rsp->branch_pending = 0;
    }
    rsp->pc = next;
    rsp->dec_fn[slot](rsp, instr, cur);
}
