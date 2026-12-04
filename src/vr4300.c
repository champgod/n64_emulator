/*
 * VR4300 integer instructions.
 *
 * Group 1: computational instructions (manual section 3.2.2, Tables 3-4..3-11):
 * ALU immediate, three-operand, shift, multiply/divide.
 *
 * Registers are always held as 64-bit values. Each instruction implements the
 * "64" Operation line from Chapter 16; for 32-bit-mode software (whose register
 * values are sign-extended 32-bit values) it yields the same low 32 bits as the
 * "32" line.
 *
 * All arithmetic is done on unsigned types so that wrap-around is defined C.
 */
#include "vr4300.h"

#include <fenv.h>
#include <math.h>
#include <string.h>

#define SIGN64 0x8000000000000000ull

/* ---- helpers ------------------------------------------------------------ */

static uint64_t sext32(uint32_t v) {
    /* (v31)^32 || v31...0 */
    return ((uint64_t)v ^ 0x80000000u) - 0x80000000u;
}

static uint64_t sext16(uint16_t v) {
    /* (immediate15)^48 || immediate15...0 */
    return ((uint64_t)v ^ 0x8000u) - 0x8000u;
}

static int lt_signed(uint64_t a, uint64_t b) {
    return (a ^ SIGN64) < (b ^ SIGN64);
}

/* Arithmetic right shift: (x63)^s || x63...s, for 0 <= s <= 63. */
static uint64_t sra64(uint64_t x, unsigned s) {
    uint64_t r = x >> s;
    if (x & SIGN64)
        r |= ~(~0ull >> s);
    return r;
}

static void set_gpr(Vr4300 *cpu, unsigned r, uint64_t v) {
    if (r != 0) /* "Attempts to alter the content of GPR[0] have no effect." (p.365) */
        cpu->gpr[r] = v;
}

/* 64 x 64 -> 128 unsigned multiply. */
static void mul_u128(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo) {
    uint64_t a_lo = (uint32_t)a, a_hi = a >> 32;
    uint64_t b_lo = (uint32_t)b, b_hi = b >> 32;
    uint64_t p0 = a_lo * b_lo;
    uint64_t p1 = a_lo * b_hi;
    uint64_t p2 = a_hi * b_lo;
    uint64_t p3 = a_hi * b_hi;
    uint64_t mid = (p0 >> 32) + (uint32_t)p1 + (uint32_t)p2;
    *lo = (mid << 32) | (uint32_t)p0;
    *hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
}

/*
 * Signed division on two's-complement values of width `bits` (32 or 64), done
 * on magnitudes so no C undefined behaviour is possible.
 *
 * Rounding: the manual defines "div"/"mod" only as "2's complement integer
 * division/remainder" (Table 16-1) and does not state the rounding direction.
 * This truncates toward zero (remainder takes the dividend's sign).
 *
 * Divisor zero: the manual says the result is undefined (pp.413-418). See
 * divide_by_zero() below.
 */
static void div_signed(uint64_t a, uint64_t b, uint64_t mask, uint64_t sign,
                       uint64_t *q, uint64_t *r) {
    int na = (a & sign) != 0, nb = (b & sign) != 0;
    uint64_t ma = (na ? 0 - a : a) & mask;
    uint64_t mb = (nb ? 0 - b : b) & mask;
    uint64_t uq = ma / mb, ur = ma % mb;
    *q = ((na != nb) ? 0 - uq : uq) & mask;
    *r = (na ? 0 - ur : ur) & mask;
}

/*
 * DIV by zero follows Appendix B.1.6 (see the DIV case). For DIVU, DDIV and
 * DDIVU that table gives nothing, so the following is NOT FROM THE MANUAL.
 * The instruction pages state only that the result is undefined when
 * the divisor is zero, and that no exception occurs. C division by zero is
 * undefined behaviour, so a value must be chosen. This uses the result of the
 * divide algorithm with a zero divisor (every quotient bit set, remainder =
 * dividend, then signs applied as above): quotient = -1 for a non-negative
 * dividend and +1 for a negative signed dividend; remainder = dividend.
 * nemu64-test (arithmetic/div.rs) confirms these values for DIV on
 * hardware, and DIV now uses them. DIVU/DDIV/DDIVU passed there unchanged.
 */
static void divide_by_zero(uint64_t a, int is_signed, uint64_t mask, uint64_t sign,
                           uint64_t *q, uint64_t *r) {
    *q = (is_signed && (a & sign)) ? 1 : mask;
    *r = a & mask;
}

/* ---- decode ------------------------------------------------------------- */

#define OP(i)     ((i) >> 26)
#define RS(i)     (((i) >> 21) & 31u)
#define RT(i)     (((i) >> 16) & 31u)
#define RD(i)     (((i) >> 11) & 31u)
#define SA(i)     (((i) >> 6) & 31u)
#define FUNCT(i)  ((i) & 63u)
#define IMM(i)    ((uint16_t)((i) & 0xFFFFu))

void vr4300_reset(Vr4300 *cpu) {
    *cpu = (Vr4300){0};
}

int vr4300_64bit_ops_enabled(const Vr4300 *cpu) {
    uint32_t st = cpu->cp0_status;
    unsigned ksu = (st & VR4300_STATUS_KSU_MASK) >> VR4300_STATUS_KSU_SHIFT;
    /* Kernel mode: KSU = 00, or EXL = 1, or ERL = 1. 64-bit ops always valid. */
    if (ksu == 0 || (st & (VR4300_STATUS_EXL | VR4300_STATUS_ERL)))
        return 1;
    if (ksu == 1)
        return (st & VR4300_STATUS_SX) != 0;
    if (ksu == 2)
        return (st & VR4300_STATUS_UX) != 0;
    /* KSU = 11 is not described by the manual; treat like User (conservative). */
    return (st & VR4300_STATUS_UX) != 0;
}

int vr4300_64bit_addressing(const Vr4300 *cpu) {
    uint32_t st = cpu->cp0_status;
    unsigned ksu = (st & VR4300_STATUS_KSU_MASK) >> VR4300_STATUS_KSU_SHIFT;
    if (ksu == 0 || (st & (VR4300_STATUS_EXL | VR4300_STATUS_ERL)))
        return (st & VR4300_STATUS_KX) != 0;
    if (ksu == 1)
        return (st & VR4300_STATUS_SX) != 0;
    return (st & VR4300_STATUS_UX) != 0;
}

/* In 32-bit addressing mode the PC is a 32-bit value (the "32" Operation
   lines); it is held sign-extended in the 64-bit fields. */
static inline uint64_t addr_wrap(const Vr4300 *cpu, uint64_t a) {
    /* speed: with KX = SX = UX = 0 addressing is 32-bit in every mode */
    if (!(cpu->cp0_status & (VR4300_STATUS_KX | VR4300_STATUS_SX | VR4300_STATUS_UX)))
        return sext32((uint32_t)a);
    return vr4300_64bit_addressing(cpu) ? a : sext32((uint32_t)a);
}

void vr4300_set_pc(Vr4300 *cpu, uint64_t pc) {
    cpu->pc = pc;
    cpu->next_pc = addr_wrap(cpu, pc + 4);
    cpu->in_delay_slot = 0;
    cpu->next_in_delay_slot = 0;
}

static Vr4300Result raise(Vr4300 *cpu, int code) {
    cpu->exc_code = code;
    cpu->exc_tlb_refill = 0; /* set again by tlb_exception() for a miss */
    return VR4300_EXCEPTION;
}

#define REQUIRE_64BIT()                                                      \
    do { /* speed: KSU = 00 is Kernel mode, where 64-bit ops are valid */   \
        if ((cpu->cp0_status & VR4300_STATUS_KSU_MASK) &&                    \
            !vr4300_64bit_ops_enabled(cpu))                                  \
            return raise(cpu, VR4300_EXC_RI);                                \
    } while (0)

static int kernel_mode(const Vr4300 *cpu) {
    uint32_t st = cpu->cp0_status;
    return ((st & VR4300_STATUS_KSU_MASK) == 0) ||
           (st & (VR4300_STATUS_EXL | VR4300_STATUS_ERL)) != 0;
}

/*
 * ReverseEndian (16.1, 6.3.5 "Inverting Endian", 9.3.4): 1 only in User mode
 * (KSU = 10, EXL = ERL = 0) with Status.RE set. Loads and stores then use
 * pAddr2..0 xor ReverseEndian^3 (byte, and LWL/LWR/LDL/LDR/SWL/SWR/SDL/SDR,
 * whose byte = vAddr xor BigEndianCPU becomes a little-endian access),
 * xor (ReverseEndian^2 || 0) (halfword), xor (ReverseEndian || 0^2) (word);
 * doublewords are unchanged. re_xor returns that mask for an access of
 * `size` bytes (1 for the unaligned group): 7, 6, 4 or 0.
 */
static unsigned re_xor(const Vr4300 *cpu, unsigned size) {
    uint32_t st = cpu->cp0_status;
    if (!(st & VR4300_STATUS_RE) || (st & VR4300_STATUS_KSU_MASK) != (2u << 3) ||
        (st & (VR4300_STATUS_EXL | VR4300_STATUS_ERL)))
        return 0;
    return 7u & (8u - size);
}

/*
 * Speed: the common case of translation. With the MMU on, KSU = 00 (Kernel
 * mode whatever EXL/ERL are) and KX = 0 (32-bit addressing), kseg0 and kseg1
 * are unmapped (pa = va - base), there is no reverse endian, and a
 * sign-extended va in 0xFFFFFFFF80000000..0xFFFFFFFFBFFFFFFF is valid.
 * segment() gives the same result for these; anything else takes the full
 * path.
 */
static inline int fast_kseg(const Vr4300 *cpu, uint64_t va, uint64_t *pa) {
    if (!cpu->mmu || (cpu->cp0_status & (VR4300_STATUS_KSU_MASK | VR4300_STATUS_KX)))
        return 0;
    if (va - 0xFFFFFFFF80000000ull >= 0x40000000ull)
        return 0;
    *pa = (uint32_t)va & 0x1FFFFFFFu;
    return 1;
}

static inline uint64_t fast_get(const uint8_t *p, unsigned size) {
    switch (size) {
    case 1: return p[0];
    case 2: return (uint64_t)p[0] << 8 | p[1];
    case 4: { uint32_t w; memcpy(&w, p, 4); return __builtin_bswap32(w); }
    case 8: { uint64_t d; memcpy(&d, p, 8); return __builtin_bswap64(d); }
    default: { /* 3, 5, 6, 7: the unaligned group */
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++) v = v << 8 | p[i];
        return v;
    }
    }
}

/* ---- jumps and branches (section 16.3, pp.385-400, 435-438) -------------- */

/*
 * Branch at cpu->cur_pc. target <- sext(offset || 0^2), added to the address of
 * the delay slot. The delay slot always follows; for "likely" branches that are
 * not taken it is nullified (skipped).
 */
static void branch(Vr4300 *cpu, int cond, uint16_t offset, int likely) {
    uint64_t delay_slot = addr_wrap(cpu, cpu->cur_pc + 4);
    cpu->next_in_delay_slot = 1;
    if (cond) {
        cpu->next_pc = addr_wrap(cpu, delay_slot + (sext16(offset) << 2));
    } else if (likely) {
        /* NullifyCurrentInstruction: skip the delay slot. */
        cpu->pc = cpu->next_pc;
        cpu->next_pc = addr_wrap(cpu, cpu->next_pc + 4);
        cpu->next_in_delay_slot = 0;
    }
}

/* Jump to an absolute address after the delay slot. */
static void jump(Vr4300 *cpu, uint64_t target) {
    cpu->next_pc = addr_wrap(cpu, target);
    cpu->next_in_delay_slot = 1;
}

/* GPR[31] / GPR[rd] <- PC + 8 */
static uint64_t link_addr(const Vr4300 *cpu) {
    /* NOT FROM THE MANUAL (the manual does not define a jump or branch
       placed in a delay slot): a linking jump or branch in the delay slot of
       another jump links to the instruction after the one it returns to,
       i.e. the first jump's target + 4 (nemu64-test "JAL/JALR/BGEZAL:
       Within delay slot of J/JALR"). cpu->pc already holds that target. */
    if (cpu->in_delay_slot)
        return addr_wrap(cpu, cpu->pc + 4);
    return addr_wrap(cpu, cpu->cur_pc + 8);
}

static Vr4300Result exec_regimm(Vr4300 *cpu, uint32_t instr) {
    uint64_t v = cpu->gpr[RS(instr)]; /* read before any link write */
    uint16_t off = IMM(instr);
    int neg = (v & SIGN64) != 0;      /* 64: GPR[rs]63 */

    switch (RT(instr)) {
    case 0x00: branch(cpu, neg, off, 0); return VR4300_OK;  /* BLTZ  */
    case 0x01: branch(cpu, !neg, off, 0); return VR4300_OK; /* BGEZ  */
    case 0x02: branch(cpu, neg, off, 1); return VR4300_OK;  /* BLTZL */
    case 0x03: branch(cpu, !neg, off, 1); return VR4300_OK; /* BGEZL */
    case 0x10: /* BLTZAL: link unconditionally */
        set_gpr(cpu, 31, link_addr(cpu));
        branch(cpu, neg, off, 0);
        return VR4300_OK;
    case 0x11: /* BGEZAL */
        set_gpr(cpu, 31, link_addr(cpu));
        branch(cpu, !neg, off, 0);
        return VR4300_OK;
    case 0x12: /* BLTZALL */
        set_gpr(cpu, 31, link_addr(cpu));
        branch(cpu, neg, off, 1);
        return VR4300_OK;
    case 0x13: /* BGEZALL */
        set_gpr(cpu, 31, link_addr(cpu));
        branch(cpu, !neg, off, 1);
        return VR4300_OK;
    /* -- immediate traps (pp.527-541): immediate is sign-extended -- */
    case 0x08: return lt_signed(v, sext16(off)) ? VR4300_OK : raise(cpu, VR4300_EXC_TR);  /* TGEI  */
    case 0x09: return (v < sext16(off)) ? VR4300_OK : raise(cpu, VR4300_EXC_TR);           /* TGEIU */
    case 0x0A: return lt_signed(v, sext16(off)) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK;  /* TLTI  */
    case 0x0B: return (v < sext16(off)) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK;           /* TLTIU */
    case 0x0C: return (v == sext16(off)) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK;          /* TEQI  */
    case 0x0E: return (v != sext16(off)) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK;          /* TNEI  */
    default:
        /* Codes marked reserved in Figure 16-1 (p.544). */
        return raise(cpu, VR4300_EXC_RI);
    }
}

static inline __attribute__((always_inline)) Vr4300Result exec_special_k(Vr4300 *cpu, uint32_t instr, unsigned funct) {
    unsigned rs = RS(instr), rt = RT(instr), rd = RD(instr), sa = SA(instr);
    uint64_t a = cpu->gpr[rs], b = cpu->gpr[rt];
    uint32_t a32 = (uint32_t)a, b32 = (uint32_t)b;

    switch (funct) {
    /* -- 32-bit shifts (pp.503-512) -- */
    case 0x00: /* SLL */
        set_gpr(cpu, rd, sext32(b32 << sa));
        return VR4300_OK;
    case 0x02: /* SRL */
        set_gpr(cpu, rd, sext32(b32 >> sa));
        return VR4300_OK;
    case 0x03: /* SRA. NOT the manual's formula (p.509, bit 31 shifted in):
                  hardware shifts the whole 64-bit register, then sign-extends
                  bits 31..0 (Dillon's n64-tests; differs only when rt is not
                  a sign-extended 32-bit value). Decided by the user. */
        set_gpr(cpu, rd, sext32((uint32_t)sra64(b, sa)));
        return VR4300_OK;
    case 0x04: /* SLLV */
        set_gpr(cpu, rd, sext32(b32 << (a & 31u)));
        return VR4300_OK;
    case 0x06: /* SRLV */
        set_gpr(cpu, rd, sext32(b32 >> (a & 31u)));
        return VR4300_OK;
    case 0x07: /* SRAV: 64-bit shift like SRA above (manual p.510 differs) */
        set_gpr(cpu, rd, sext32((uint32_t)sra64(b, (unsigned)(a & 31u))));
        return VR4300_OK;

    /* -- register jumps (pp.437-438) -- */
    case 0x08: /* JR */
        jump(cpu, a);
        return VR4300_OK;
    case 0x09: /* JALR: temp <- GPR[rs] is read before GPR[rd] <- PC + 8 */
        set_gpr(cpu, rd, link_addr(cpu));
        jump(cpu, a);
        return VR4300_OK;

    case 0x0C: return raise(cpu, VR4300_EXC_SYS); /* SYSCALL (p.525) */
    case 0x0D: return raise(cpu, VR4300_EXC_BP);  /* BREAK (p.401) */
    case 0x0F: return VR4300_OK;                  /* SYNC: executed as a NOP (p.524) */

    /* -- HI/LO moves (pp.472-478) -- */
    case 0x10: set_gpr(cpu, rd, cpu->hi); return VR4300_OK; /* MFHI */
    case 0x11: cpu->hi = a; return VR4300_OK;                /* MTHI */
    case 0x12: set_gpr(cpu, rd, cpu->lo); return VR4300_OK; /* MFLO */
    case 0x13: cpu->lo = a; return VR4300_OK;                /* MTLO */

    /* -- 64-bit variable shifts (pp.424, 427, 430) -- */
    case 0x14: REQUIRE_64BIT(); set_gpr(cpu, rd, b << (a & 63u)); return VR4300_OK;        /* DSLLV */
    case 0x16: REQUIRE_64BIT(); set_gpr(cpu, rd, b >> (a & 63u)); return VR4300_OK;        /* DSRLV */
    case 0x17: REQUIRE_64BIT(); set_gpr(cpu, rd, sra64(b, (unsigned)(a & 63u))); return VR4300_OK; /* DSRAV */

    /* -- multiply / divide (pp.413-418, 421-422, 479-482) -- */
    case 0x18: { /* MULT: t <- GPR[rs]31..0 * GPR[rt]31..0 (signed) */
        /* CONTRADICTS THE MANUAL (user-approved: follow hardware). The manual
           uses bits 31..0 of each operand. Hardware (nemu64-test
           arithmetic/mul.rs) multiplies rs as a 64-bit and rt as a 35-bit
           signed value, keeping the low 64 bits of the product. For
           sign-extended operands, the case the manual defines, the result
           is the same. History: was sext32(a32) * sext32(b32). */
        uint64_t rt35 = (b & 0x3FFFFFFFFull) | ((b & 0x400000000ull) ? ~0x3FFFFFFFFull : 0);
        uint64_t t = a * rt35; /* wraps mod 2^64 */
        cpu->lo = sext32((uint32_t)t);
        cpu->hi = sext32((uint32_t)(t >> 32));
        return VR4300_OK;
    }
    case 0x19: { /* MULTU */
        uint64_t t = (uint64_t)a32 * b32;
        cpu->lo = sext32((uint32_t)t);
        cpu->hi = sext32((uint32_t)(t >> 32));
        return VR4300_OK;
    }
    case 0x1A: { /* DIV (32-bit, signed) */
        uint64_t q, r;
        if (b32 == 0) {
            /* CONTRADICTS THE MANUAL (user-approved: follow hardware).
               Appendix B.1.6 (p.631), VR4300 row, gives Lo = 0x7FFFFFFF
               (dividend >= 0) or 0x80000001 (< 0). Hardware (nemu64-test
               arithmetic/div.rs) gives Lo = -1 or +1 (the table's VR4400 row);
               Hi = dividend in both. History: Appendix B values until the
               nemu64-test triage. */
            divide_by_zero(a32, 1, 0xFFFFFFFFu, 0x80000000u, &q, &r);
        } else {
            div_signed(a32, b32, 0xFFFFFFFFu, 0x80000000u, &q, &r);
        }
        cpu->lo = sext32((uint32_t)q);
        cpu->hi = sext32((uint32_t)r);
        return VR4300_OK;
    }
    case 0x1B: { /* DIVU (32-bit, unsigned) */
        uint64_t q, r;
        if (b32 == 0) {
            divide_by_zero(a32, 0, 0xFFFFFFFFu, 0x80000000u, &q, &r);
        } else {
            q = a32 / b32;
            r = a32 % b32;
        }
        cpu->lo = sext32((uint32_t)q);
        cpu->hi = sext32((uint32_t)r);
        return VR4300_OK;
    }
    case 0x1C: { /* DMULT: 128-bit signed product */
        REQUIRE_64BIT();
        uint64_t hi, lo;
        mul_u128(a, b, &hi, &lo);
        /* Convert unsigned high word to signed: subtract b if a<0, a if b<0. */
        if (a & SIGN64) hi -= b;
        if (b & SIGN64) hi -= a;
        cpu->hi = hi;
        cpu->lo = lo;
        return VR4300_OK;
    }
    case 0x1D: /* DMULTU */
        REQUIRE_64BIT();
        mul_u128(a, b, &cpu->hi, &cpu->lo);
        return VR4300_OK;
    case 0x1E: /* DDIV */
        REQUIRE_64BIT();
        if (b == 0)
            divide_by_zero(a, 1, ~0ull, SIGN64, &cpu->lo, &cpu->hi);
        else
            div_signed(a, b, ~0ull, SIGN64, &cpu->lo, &cpu->hi);
        return VR4300_OK;
    case 0x1F: /* DDIVU */
        REQUIRE_64BIT();
        if (b == 0) {
            divide_by_zero(a, 0, ~0ull, SIGN64, &cpu->lo, &cpu->hi);
        } else {
            cpu->lo = a / b;
            cpu->hi = a % b;
        }
        return VR4300_OK;

    /* -- three-operand (pp.371, 374, 375, 483, 484, 505, 508, 513, 514, 542) -- */
    case 0x20: { /* ADD: overflow if carries out of bits 30 and 31 differ */
        uint32_t r = a32 + b32;
        if (~(a32 ^ b32) & (a32 ^ r) & 0x80000000u)
            return raise(cpu, VR4300_EXC_OV); /* rd not modified */
        set_gpr(cpu, rd, sext32(r));
        return VR4300_OK;
    }
    case 0x21: set_gpr(cpu, rd, sext32(a32 + b32)); return VR4300_OK; /* ADDU */
    case 0x22: { /* SUB: rs - rt */
        uint32_t r = a32 - b32;
        if ((a32 ^ b32) & (a32 ^ r) & 0x80000000u)
            return raise(cpu, VR4300_EXC_OV);
        set_gpr(cpu, rd, sext32(r));
        return VR4300_OK;
    }
    case 0x23: set_gpr(cpu, rd, sext32(a32 - b32)); return VR4300_OK; /* SUBU */
    case 0x24: set_gpr(cpu, rd, a & b);    return VR4300_OK; /* AND */
    case 0x25: set_gpr(cpu, rd, a | b);    return VR4300_OK; /* OR  */
    case 0x26: set_gpr(cpu, rd, a ^ b);    return VR4300_OK; /* XOR */
    case 0x27: set_gpr(cpu, rd, ~(a | b)); return VR4300_OK; /* NOR */
    case 0x2A: set_gpr(cpu, rd, (uint64_t)lt_signed(a, b)); return VR4300_OK; /* SLT  */
    case 0x2B: set_gpr(cpu, rd, (uint64_t)(a < b));        return VR4300_OK; /* SLTU */
    case 0x2C: { /* DADD: overflow if carries out of bits 62 and 63 differ */
        REQUIRE_64BIT();
        uint64_t r = a + b;
        if (~(a ^ b) & (a ^ r) & SIGN64)
            return raise(cpu, VR4300_EXC_OV);
        set_gpr(cpu, rd, r);
        return VR4300_OK;
    }
    case 0x2D: REQUIRE_64BIT(); set_gpr(cpu, rd, a + b); return VR4300_OK; /* DADDU */
    case 0x2E: { /* DSUB */
        REQUIRE_64BIT();
        uint64_t r = a - b;
        if ((a ^ b) & (a ^ r) & SIGN64)
            return raise(cpu, VR4300_EXC_OV);
        set_gpr(cpu, rd, r);
        return VR4300_OK;
    }
    case 0x2F: REQUIRE_64BIT(); set_gpr(cpu, rd, a - b); return VR4300_OK; /* DSUBU */

    /* -- register traps (pp.526-540) -- */
    case 0x30: return lt_signed(a, b) ? VR4300_OK : raise(cpu, VR4300_EXC_TR); /* TGE  */
    case 0x31: return (a < b) ? VR4300_OK : raise(cpu, VR4300_EXC_TR);        /* TGEU */
    case 0x32: return lt_signed(a, b) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK; /* TLT  */
    case 0x33: return (a < b) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK;        /* TLTU */
    case 0x34: return (a == b) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK;       /* TEQ  */
    case 0x36: return (a != b) ? raise(cpu, VR4300_EXC_TR) : VR4300_OK;       /* TNE  */

    /* -- 64-bit constant shifts (pp.423, 425, 426, 428, 429, 431) -- */
    case 0x38: REQUIRE_64BIT(); set_gpr(cpu, rd, b << sa); return VR4300_OK;                 /* DSLL   */
    case 0x3A: REQUIRE_64BIT(); set_gpr(cpu, rd, b >> sa); return VR4300_OK;                 /* DSRL   */
    case 0x3B: REQUIRE_64BIT(); set_gpr(cpu, rd, sra64(b, sa)); return VR4300_OK;            /* DSRA   */
    case 0x3C: REQUIRE_64BIT(); set_gpr(cpu, rd, b << (32u + sa)); return VR4300_OK;         /* DSLL32 */
    case 0x3E: REQUIRE_64BIT(); set_gpr(cpu, rd, b >> (32u + sa)); return VR4300_OK;         /* DSRL32 */
    case 0x3F: REQUIRE_64BIT(); set_gpr(cpu, rd, sra64(b, 32u + sa)); return VR4300_OK;      /* DSRA32 */

    default:
        /* Function codes marked reserved in Figure 16-1 (p.544). */
        return raise(cpu, VR4300_EXC_RI);
    }
}

/* ---- memory management: segments and TLB (Chapter 5) --------------------- */

enum { SEG_ERROR, SEG_MAPPED, SEG_UNMAPPED };

/* VPN2 compare bits: R (63:62) and VPN2 (39:13), Figure 5-9 (64-bit). */
#define VPN2_R_MASK 0xC00000FFFFFFE000ull
#define VPN2_MASK   0x000000FFFFFFE000ull
#define ENTRYHI_WRITABLE 0xC00000FFFFFFE0FFull /* R, VPN2, ASID (Fill reads 0) */
#define PAGEMASK_WRITABLE 0x01FFE000u          /* MASK 24:13 */
#define ENTRYLO_WRITABLE 0x3FFFFFFFu           /* PFN 25:6, C, D, V, G */
#define CONTEXT_PTEBASE  (~0x7FFFFFull)        /* 63:23 (32-bit: 31:23) */
#define XCONTEXT_PTEBASE 0xFFFFFFFE00000000ull /* 63:33 */
#define ENTRYLO_V 2u
#define ENTRYLO_D 4u

/*
 * Which segment va falls in for the current mode (Tables 5-1..5-4, 5.2.4).
 * For unmapped segments *pa gets the physical address.
 */
static int segment(const Vr4300 *cpu, uint64_t va, uint64_t *pa) {
    uint32_t st = cpu->cp0_status;
    int kernel = kernel_mode(cpu);
    int super = !kernel && ((st & VR4300_STATUS_KSU_MASK) >> VR4300_STATUS_KSU_SHIFT) == 1;

    if (!vr4300_64bit_addressing(cpu)) {
        uint32_t a = (uint32_t)va; /* held sign-extended (addr_wrap) */
        if (a < 0x80000000u) { /* useg / suseg / kuseg */
            if (kernel && (st & VR4300_STATUS_ERL)) { /* kuseg unmapped when ERL = 1 */
                *pa = a;
                return SEG_UNMAPPED;
            }
            return SEG_MAPPED;
        }
        if (kernel) {
            if (a < 0xA0000000u) { *pa = a - 0x80000000u; return SEG_UNMAPPED; } /* kseg0 */
            if (a < 0xC0000000u) { *pa = a - 0xA0000000u; return SEG_UNMAPPED; } /* kseg1 */
            return SEG_MAPPED;                                                   /* ksseg, kseg3 */
        }
        if (super && a >= 0xC0000000u && a < 0xE0000000u)
            return SEG_MAPPED; /* sseg */
        return SEG_ERROR;
    }

    switch (va >> 62) {
    case 0: /* xuseg / xsuseg / xkuseg: A(63:40) = 0 */
        if (va >> 40)
            return SEG_ERROR;
        if (kernel && (st & VR4300_STATUS_ERL) && va < 0x80000000u) {
            *pa = va; /* "user address area is a 2 GB area ... without TLB mapping" */
            return SEG_UNMAPPED;
        }
        return SEG_MAPPED;
    case 1: /* xsseg / xksseg: 0x4000000000000000..0x400000FFFFFFFFFF */
        if (!kernel && !super)
            return SEG_ERROR;
        return ((va & 0x3FFFFFFFFFFFFFFFull) >> 40) ? SEG_ERROR : SEG_MAPPED;
    case 2: /* xkphys: bits 58:32 must be 0; PA = va(31:0) */
        if (!kernel || (va & 0x07FFFFFF00000000ull))
            return SEG_ERROR;
        *pa = (uint32_t)va;
        return SEG_UNMAPPED;
    default: /* 3 */
        if (va >= 0xFFFFFFFF80000000ull) { /* ckseg0, ckseg1, cksseg/csseg, ckseg3 */
            uint32_t a = (uint32_t)va;
            if (kernel) {
                if (a < 0xA0000000u) { *pa = a - 0x80000000u; return SEG_UNMAPPED; }
                if (a < 0xC0000000u) { *pa = a - 0xA0000000u; return SEG_UNMAPPED; }
                return SEG_MAPPED;
            }
            return (super && a < 0xE0000000u && a >= 0xC0000000u) ? SEG_MAPPED : SEG_ERROR;
        }
        /* xkseg: 0xC000000000000000..0xC00000FF7FFFFFFF */
        return (kernel && va <= 0xC00000FF7FFFFFFFull) ? SEG_MAPPED : SEG_ERROR;
    }
}

/* Set BadVAddr, Context, XContext and EntryHi for a TLB exception (6.4.8). */
static Vr4300Result tlb_exception(Vr4300 *cpu, uint64_t va, int code, int refill) {
    cpu->bad_vaddr = va;
    cpu->cp0_context = (cpu->cp0_context & CONTEXT_PTEBASE) | (((va >> 13) & 0x7FFFFu) << 4);
    cpu->cp0_xcontext = (cpu->cp0_xcontext & XCONTEXT_PTEBASE) | ((va >> 62) << 31) |
                        (((va >> 13) & 0x7FFFFFFu) << 4);
    cpu->cp0_entryhi = (va & VPN2_R_MASK) | (cpu->cp0_entryhi & 0xFFu);
    raise(cpu, code);
    cpu->exc_tlb_refill = refill;
    return VR4300_EXCEPTION;
}

/*
 * Address Error exception (AdEL/AdES). The manual sets only BadVAddr
 * (6.4.7). NOT FROM THE MANUAL: hardware also loads Context, XContext and
 * EntryHi from the bad address exactly as for a TLB exception: BadVPN2 =
 * VA(31:13) / VA(39:13), R = VA(63:62), ASID kept (nemu64-test
 * address_error_exception/mod.rs, tlb64/exceptions.rs).
 */
static Vr4300Result address_error(Vr4300 *cpu, uint64_t va, int store) {
    tlb_exception(cpu, va, store ? VR4300_EXC_ADES : VR4300_EXC_ADEL, 0);
    return VR4300_EXCEPTION;
}

/* Lowest page-offset bit that selects the odd page: 0x1000 for 4 KB pages. */
static uint64_t odd_page_bit(uint32_t mask) {
    return ((uint64_t)(mask >> 1) | 0xFFFu) + 1;
}

Vr4300Result vr4300_translate(Vr4300 *cpu, uint64_t va, int access, uint64_t *pa) {
    int store = access == VR4300_ACCESS_STORE;
    if (!cpu->mmu) {
        *pa = va;
        return VR4300_OK;
    }
    switch (segment(cpu, va, pa)) {
    case SEG_ERROR:
        return address_error(cpu, va, store);
    case SEG_UNMAPPED:
        return VR4300_OK;
    default:
        break;
    }

    /* TLB lookup (5.4.9): VPN2 (and R) under the entry's mask, and G or ASID. */
    unsigned asid = (unsigned)(cpu->cp0_entryhi & 0xFFu);
    int hit = -1, matches = 0;
    for (int i = 0; i < VR4300_TLB_ENTRIES; i++) {
        const Vr4300TlbEntry *e = &cpu->tlb[i];
        uint64_t m = VPN2_R_MASK & ~(uint64_t)e->mask;
        if (((va ^ e->hi) & m) == 0 && (e->g || (e->hi & 0xFFu) == asid)) {
            if (hit < 0)
                hit = i;
            matches++;
        }
    }
    if (matches > 1) /* 5.1: TS is set when more than one entry matches */
        cpu->cp0_status |= VR4300_STATUS_TS;
    if (hit < 0)
        return tlb_exception(cpu, va, store ? VR4300_EXC_TLBS : VR4300_EXC_TLBL, 1);

    const Vr4300TlbEntry *e = &cpu->tlb[hit];
    uint64_t odd = odd_page_bit(e->mask);
    uint32_t lo = (va & odd) ? e->lo1 : e->lo0;
    if (!(lo & ENTRYLO_V))
        return tlb_exception(cpu, va, store ? VR4300_EXC_TLBS : VR4300_EXC_TLBL, 0);
    if (store && !(lo & ENTRYLO_D))
        return tlb_exception(cpu, va, VR4300_EXC_MOD, 0);
    uint64_t pfn = (lo >> 6) & 0xFFFFFu;
    *pa = ((pfn << 12) & ~(odd - 1)) | (va & (odd - 1)); /* PFN || Offset */
    return VR4300_OK;
}

/*
 * NOT FROM THE MANUAL (Figure 5-12 lists only the valid PageMask values):
 * the TLB keeps one bit per pair of PageMask bits, the upper one, so a pair
 * reads back as 00 or 11 (nemu64-test "PageMask after TLBWI/TLBR", e.g.
 * 0x2000 -> 0, 0x4000 -> 0x6000).
 */
static uint32_t tlb_pagemask(uint32_t m) {
    uint32_t hi = m & 0x01554000u; /* upper bit of each pair: 14, 16, ... 24 */
    return hi | (hi >> 1);
}

static void tlb_write(Vr4300 *cpu, unsigned i) { /* TLBWI / TLBWR (pp.534-535) */
    Vr4300TlbEntry *e = &cpu->tlb[i & 31u];
    e->mask = tlb_pagemask(cpu->cp0_pagemask);
    e->hi = cpu->cp0_entryhi & ~(uint64_t)e->mask;
    /* NOT FROM THE MANUAL: the TLB holds PFN 25:6, C, D and V (EntryLo bits
       29:26 are not stored), so TLBR reads them back as 0 (nemu64-test
       "EntryLo0/1/Hi after TLBWI/TLBR": 0x3FFFFFFF -> 0x03FFFFFE). */
    e->lo0 = cpu->cp0_entrylo0 & 0x03FFFFFEu;
    e->lo1 = cpu->cp0_entrylo1 & 0x03FFFFFEu;
    e->g = (int)(cpu->cp0_entrylo0 & cpu->cp0_entrylo1 & 1u);
}

static void tlb_read(Vr4300 *cpu) { /* TLBR (p.533) */
    const Vr4300TlbEntry *e = &cpu->tlb[cpu->cp0_index & 31u];
    cpu->cp0_pagemask = e->mask;
    cpu->cp0_entryhi = e->hi & ~(uint64_t)e->mask;
    cpu->cp0_entrylo1 = e->lo1 | (uint32_t)e->g;
    cpu->cp0_entrylo0 = e->lo0 | (uint32_t)e->g;
}

static void tlb_probe(Vr4300 *cpu) { /* TLBP (p.532), 64-bit Operation line */
    cpu->cp0_index = 0x80000000u;
    unsigned asid = (unsigned)(cpu->cp0_entryhi & 0xFFu);
    for (unsigned i = 0; i < VR4300_TLB_ENTRIES; i++) {
        const Vr4300TlbEntry *e = &cpu->tlb[i];
        /* CONTRADICTS THE MANUAL (user-approved: follow hardware). The
           64-bit Operation compares only VPN2 and ASID; hardware also
           compares R, EntryHi 63:62 (nemu64-test "TLB: Use and match via
           TLBP", incorrect R gives no match). History: R was not compared. */
        uint64_t m = (VPN2_MASK | 0xC000000000000000ull) & ~(uint64_t)e->mask;
        if (((e->hi ^ cpu->cp0_entryhi) & m) == 0 && (e->g || (e->hi & 0xFFu) == asid))
            cpu->cp0_index = i; /* loop has no exit: the last match wins */
    }
}

/* ---- timer and interrupts (6.3.3, 6.3.4, Chapter 14) ----------------------- */

void vr4300_add_pclocks(Vr4300 *cpu, uint64_t n) {
    while (n--) {
        cpu->count_phase ^= 1u;
        if (cpu->count_phase == 0) { /* half PClock */
            cpu->cp0_count++;
            if (cpu->cp0_count == cpu->cp0_compare)
                cpu->cp0_cause |= VR4300_CAUSE_IP7;
        }
    }
}

static void update_external_ip(Vr4300 *cpu) {
    unsigned ip = (cpu->int_pins | cpu->int_reg) & 0x1Fu;
    cpu->cp0_cause = (cpu->cp0_cause & ~VR4300_CAUSE_IP_EXT) | ((uint32_t)ip << VR4300_CAUSE_IP_EXT_SHIFT);
}

void vr4300_set_int_pins(Vr4300 *cpu, unsigned pins) {
    cpu->int_pins = pins & 0x1Fu;
    update_external_ip(cpu);
}

void vr4300_external_interrupt_write(Vr4300 *cpu, uint32_t sysad) {
    unsigned enables = (sysad >> 16) & 0x1Fu;
    cpu->int_reg = (cpu->int_reg & ~enables) | (sysad & enables);
    update_external_ip(cpu);
    if ((sysad & (1u << 22)) && (sysad & (1u << 6)))
        vr4300_nmi(cpu);
}

/* 6.4.18: IE = 1, EXL = 0, ERL = 0, and some IP bit with its IM bit set. */
static int interrupt_pending(const Vr4300 *cpu) {
    uint32_t st = cpu->cp0_status;
    return (st & VR4300_STATUS_IE) && !(st & (VR4300_STATUS_EXL | VR4300_STATUS_ERL)) &&
           (cpu->cp0_cause & st & VR4300_STATUS_IM_MASK) != 0;
}
int vr4300_interrupt_pending(const Vr4300 *cpu) { return interrupt_pending(cpu); }

/* ---- loads and stores (16.2, pp.439-523) -------------------------------- */

/*
 * Big-endian only: BigEndianMem = 1, and the Status.RE (reverse endian in User
 * mode) bit is not implemented. The bus is given untranslated virtual
 * addresses; partial-word accesses use the access types of Figure 3-2
 * (1..8 bytes inside one aligned doubleword).
 */
static uint64_t low_mask(unsigned bits) {
    return bits >= 64 ? ~0ull : (1ull << bits) - 1;
}

static inline int guard_ok(const uint64_t *g, const uint64_t *done, uint64_t pa) {
    return !g || g[pa >> VR4300_GUARD_SHIFT] <= __atomic_load_n(done, __ATOMIC_ACQUIRE);
}

static Vr4300Result bus_read(Vr4300 *cpu, uint64_t pa, unsigned size, uint64_t *out) {
    const Vr4300Bus *b = cpu->bus;
    if (b && b->fast_ram && pa + size <= b->fast_ram_size && guard_ok(b->guard_w, b->guard_done, pa)) {
        *out = fast_get(b->fast_ram + pa, size);
        return VR4300_OK;
    }
    if (!cpu->bus || !cpu->bus->read || cpu->bus->read(cpu->bus->ctx, pa, size, out) != 0)
        return raise(cpu, VR4300_EXC_DBE); /* BadVAddr is not set for bus errors (p.164) */
    return VR4300_OK;
}

static Vr4300Result bus_write(Vr4300 *cpu, uint64_t pa, unsigned size, uint64_t val) {
    const Vr4300Bus *b = cpu->bus;
    if (b && b->fast_ram && b->fast_ram_writes && pa + size <= b->fast_ram_size && guard_ok(b->guard_rw, b->guard_done, pa)) {
        for (unsigned i = size; i-- > 0; val >>= 8) b->fast_ram[pa + i] = (uint8_t)val;
        return VR4300_OK;
    }
    if (!cpu->bus || !cpu->bus->write ||
        cpu->bus->write(cpu->bus->ctx, pa, size, val) != 0) /* unmasked: see Vr4300Bus */
        return raise(cpu, VR4300_EXC_DBE);
    return VR4300_OK;
}

/*
 * Translate the effective address ea of a load/store, then apply the Watch
 * check (6.4.17): physical address bits 31:3 equal WatchLo.PAddr0 with R (load)
 * or W (store) set. The Watch exception is not taken while EXL = 1.
 */
static Vr4300Result data_translate(Vr4300 *cpu, uint64_t ea, int store, uint64_t *pa) {
    /* CONTRADICTS THE MANUAL (user-approved: follow hardware). Every
       load/store page says "In the 32-bit Kernel mode, the high-order 32
       bits are ignored during virtual address creation". Hardware computes
       the 64-bit sum base + offset and, with 32-bit addressing, raises
       AdEL/AdES when it is not a sign-extended 32-bit value, with the full
       64-bit address in BadVAddr (nemu64-test "LW/SW with address not
       sign extended"). History: the sum was wrapped to sext32. */
    if (!fast_kseg(cpu, ea, pa)) {
        if (!vr4300_64bit_addressing(cpu) && ea != sext32((uint32_t)ea))
            return address_error(cpu, ea, store);
        if (vr4300_translate(cpu, ea, store ? VR4300_ACCESS_STORE : VR4300_ACCESS_LOAD, pa) != VR4300_OK)
            return VR4300_EXCEPTION;
    }
    if (!(cpu->cp0_status & VR4300_STATUS_EXL) && (cpu->cp0_watchlo & (store ? 1u : 2u)) &&
        (((uint32_t)*pa ^ cpu->cp0_watchlo) & 0xFFFFFFF8u) == 0)
        return raise(cpu, VR4300_EXC_WATCH);
    return VR4300_OK;
}

/* Access `size` bytes at addr, which lies in the same doubleword as the
   instruction's effective address ea (ea is what is translated/reported). */
static Vr4300Result mem_read(Vr4300 *cpu, uint64_t ea, uint64_t addr, unsigned size, uint64_t *out) {
    uint64_t pa;
    if (data_translate(cpu, ea, 0, &pa) != VR4300_OK)
        return VR4300_EXCEPTION;
    return bus_read(cpu, pa + (addr - ea), size, out);
}

static Vr4300Result mem_write(Vr4300 *cpu, uint64_t ea, uint64_t addr, unsigned size, uint64_t val) {
    uint64_t pa;
    if (data_translate(cpu, ea, 1, &pa) != VR4300_OK)
        return VR4300_EXCEPTION;
    return bus_write(cpu, pa + (addr - ea), size, val);
}

static Vr4300Result addr_error(Vr4300 *cpu, uint64_t vaddr, int store) {
    return address_error(cpu, vaddr, store);
}

#define TRY(expr)                              \
    do {                                       \
        Vr4300Result r_ = (expr);              \
        if (r_ != VR4300_OK)                   \
            return r_;                         \
    } while (0)

static Vr4300Result exec_load(Vr4300 *cpu, uint32_t instr) {
    unsigned op = OP(instr), rt = RT(instr);
    uint64_t vaddr = cpu->gpr[RS(instr)] + sext16(IMM(instr)) /* checked in data_translate */;
    uint64_t old = cpu->gpr[rt], m, pa, ra;
    unsigned k;

    switch (op) {
    case 0x20: /* LB */
        TRY(mem_read(cpu, vaddr, vaddr ^ re_xor(cpu, 1), 1, &m));
        set_gpr(cpu, rt, ((m & 0xFF) ^ 0x80) - 0x80);
        return VR4300_OK;
    case 0x24: /* LBU */
        TRY(mem_read(cpu, vaddr, vaddr ^ re_xor(cpu, 1), 1, &m));
        set_gpr(cpu, rt, m & 0xFF);
        return VR4300_OK;
    case 0x21: /* LH */
        if (vaddr & 1) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr ^ re_xor(cpu, 2), 2, &m));
        set_gpr(cpu, rt, sext16((uint16_t)m));
        return VR4300_OK;
    case 0x25: /* LHU */
        if (vaddr & 1) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr ^ re_xor(cpu, 2), 2, &m));
        set_gpr(cpu, rt, m & 0xFFFF);
        return VR4300_OK;
    case 0x23: /* LW */
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr ^ re_xor(cpu, 4), 4, &m));
        set_gpr(cpu, rt, sext32((uint32_t)m));
        return VR4300_OK;
    case 0x27: /* LWU */
        REQUIRE_64BIT();
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr ^ re_xor(cpu, 4), 4, &m));
        set_gpr(cpu, rt, m & 0xFFFFFFFFu);
        return VR4300_OK;
    case 0x37: /* LD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr, 8, &m));
        set_gpr(cpu, rt, m);
        return VR4300_OK;
    case 0x30: /* LL */
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(data_translate(cpu, vaddr, 0, &pa));
        TRY(bus_read(cpu, pa ^ re_xor(cpu, 4), 4, &m));
        set_gpr(cpu, rt, sext32((uint32_t)m));
        cpu->ll_bit = 1;
        cpu->ll_addr = vaddr;
        cpu->cp0_lladdr = (uint32_t)(pa >> 4) & 0x0FFFFFFFu; /* PA(31:4), Figure 5-17 */
        return VR4300_OK;
    case 0x34: /* LLD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 0);
        TRY(data_translate(cpu, vaddr, 0, &pa));
        TRY(bus_read(cpu, pa, 8, &m));
        set_gpr(cpu, rt, m);
        cpu->ll_bit = 1;
        cpu->ll_addr = vaddr;
        cpu->cp0_lladdr = (uint32_t)(pa >> 4) & 0x0FFFFFFFu; /* PA(31:4), Figure 5-17 */
        return VR4300_OK;
    case 0x22: { /* LWL: bytes vAddr..end of word -> high-order bytes of rt */
        ra = vaddr ^ re_xor(cpu, 1);
        k = (unsigned)(ra & 3);
        TRY(mem_read(cpu, vaddr, ra, 4 - k, &m));
        uint32_t w = (uint32_t)(m << (8 * k)) | ((uint32_t)old & (uint32_t)low_mask(8 * k));
        set_gpr(cpu, rt, sext32(w));
        return VR4300_OK;
    }
    case 0x26: { /* LWR: start of word..vAddr -> low-order bytes of rt */
        ra = vaddr ^ re_xor(cpu, 1);
        k = (unsigned)(ra & 3);
        TRY(mem_read(cpu, vaddr, ra - k, k + 1, &m));
        uint32_t w = ((uint32_t)old & ~(uint32_t)low_mask(8 * (k + 1))) | (uint32_t)m;
        /* CONTRADICTS THE MANUAL (user-approved: follow hardware). The
           manual's 64-bit Operation sign-extends: (temp31)^32 || temp.
           Hardware (nemu64-test tlb64/mod.rs, rdram/mod.rs; ares) does so
           only when the whole word is loaded (vAddr & 3 == 3). A partial
           LWR keeps bits 63..32 of rt. History: was always sext32(w). */
        if (k == 3)
            set_gpr(cpu, rt, sext32(w));
        else
            set_gpr(cpu, rt, (old & 0xFFFFFFFF00000000ull) | w);
        return VR4300_OK;
    }
    case 0x1A: /* LDL */
        REQUIRE_64BIT();
        ra = vaddr ^ re_xor(cpu, 1);
        k = (unsigned)(ra & 7);
        TRY(mem_read(cpu, vaddr, ra, 8 - k, &m));
        set_gpr(cpu, rt, (m << (8 * k)) | (old & low_mask(8 * k)));
        return VR4300_OK;
    case 0x1B: /* LDR */
        REQUIRE_64BIT();
        ra = vaddr ^ re_xor(cpu, 1);
        k = (unsigned)(ra & 7);
        TRY(mem_read(cpu, vaddr, ra - k, k + 1, &m));
        set_gpr(cpu, rt, (old & ~low_mask(8 * (k + 1))) | m);
        return VR4300_OK;
    default:
        return VR4300_UNIMPLEMENTED;
    }
}

static Vr4300Result exec_store(Vr4300 *cpu, uint32_t instr) {
    unsigned op = OP(instr), rt = RT(instr);
    uint64_t vaddr = cpu->gpr[RS(instr)] + sext16(IMM(instr)) /* checked in data_translate */;
    uint64_t v = cpu->gpr[rt], pa, ra = vaddr ^ re_xor(cpu, 1);
    unsigned k;

    switch (op) {
    case 0x28: return mem_write(cpu, vaddr, vaddr ^ re_xor(cpu, 1), 1, v); /* SB */
    case 0x29: /* SH */
        if (vaddr & 1) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr ^ re_xor(cpu, 2), 2, v);
    case 0x2B: /* SW */
        if (vaddr & 3) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr ^ re_xor(cpu, 4), 4, v);
    case 0x3F: /* SD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr, 8, v);
    case 0x38: /* SC: store only if LLbit; rt <- LLbit */
        if (vaddr & 3) return addr_error(cpu, vaddr, 1); /* exception takes precedence */
        TRY(data_translate(cpu, vaddr, 1, &pa)); /* AddressTranslation precedes "if LLbit" */
        if (cpu->ll_bit)
            TRY(bus_write(cpu, pa ^ re_xor(cpu, 4), 4, v));
        set_gpr(cpu, rt, (uint64_t)(cpu->ll_bit != 0));
        return VR4300_OK;
    case 0x3C: /* SCD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 1);
        TRY(data_translate(cpu, vaddr, 1, &pa)); /* AddressTranslation precedes "if LLbit" */
        if (cpu->ll_bit)
            TRY(bus_write(cpu, pa, 8, v));
        set_gpr(cpu, rt, (uint64_t)(cpu->ll_bit != 0));
        return VR4300_OK;
    case 0x2A: /* SWL: high-order bytes of rt -> vAddr..end of word */
        k = (unsigned)(ra & 3);
        return mem_write(cpu, vaddr, ra, 4 - k, (uint32_t)v >> (8 * k));
    case 0x2E: /* SWR: low-order bytes of rt -> start of word..vAddr */
        k = (unsigned)(ra & 3);
        return mem_write(cpu, vaddr, ra - k, k + 1, v);
    case 0x2C: /* SDL */
        REQUIRE_64BIT();
        k = (unsigned)(ra & 7);
        return mem_write(cpu, vaddr, ra, 8 - k, v >> (8 * k));
    case 0x2D: /* SDR */
        REQUIRE_64BIT();
        k = (unsigned)(ra & 7);
        return mem_write(cpu, vaddr, ra - k, k + 1, v);
    default:
        return VR4300_UNIMPLEMENTED;
    }
}

/* ---- CP0 (pp.419-420, 434, 469, 474) -------------------------------------- */

/* "CP0 is always usable when in Kernel mode, regardless of the setting of the
   CU0 bit" (p.166); otherwise CU0 decides. */
static int cp0_usable(const Vr4300 *cpu) {
    return kernel_mode(cpu) || (cpu->cp0_status & VR4300_STATUS_CU0) != 0;
}

static uint64_t cp0_read(const Vr4300 *cpu, unsigned r) {
    switch (r) {
    case VR4300_CP0_INDEX:    return cpu->cp0_index;
    case VR4300_CP0_RANDOM:   return cpu->cp0_random;
    case VR4300_CP0_ENTRYLO0: return cpu->cp0_entrylo0;
    case VR4300_CP0_ENTRYLO1: return cpu->cp0_entrylo1;
    case VR4300_CP0_CONTEXT:  return cpu->cp0_context;
    case VR4300_CP0_PAGEMASK: return cpu->cp0_pagemask;
    case VR4300_CP0_WIRED:    return cpu->cp0_wired;
    case VR4300_CP0_BADVADDR: return cpu->bad_vaddr;
    case VR4300_CP0_COUNT:    return cpu->cp0_count;
    case VR4300_CP0_ENTRYHI:  return cpu->cp0_entryhi;
    case VR4300_CP0_COMPARE:  return cpu->cp0_compare;
    case VR4300_CP0_STATUS:   return cpu->cp0_status;
    case VR4300_CP0_CAUSE:    return cpu->cp0_cause;
    case VR4300_CP0_EPC:      return cpu->cp0_epc;
    case VR4300_CP0_PRID:     return cpu->cp0_prid;
    case VR4300_CP0_CONFIG:   return cpu->cp0_config;
    case VR4300_CP0_LLADDR:   return cpu->cp0_lladdr;
    case VR4300_CP0_WATCHLO:  return cpu->cp0_watchlo;
    case VR4300_CP0_WATCHHI:  return cpu->cp0_watchhi;
    case VR4300_CP0_XCONTEXT: return cpu->cp0_xcontext;
    case VR4300_CP0_ERROREPC: return cpu->cp0_errorepc;
    case 26: case 27: case 28: case 29: return cpu->cp0_other[r]; /* PErr, CacheErr, TagLo, TagHi */
    default:                  return cpu->cp0_latch; /* unused: 7, 21-25, 31 */
    }
}

/* Register formats: sections 5.4.1-5.4.7, 6.3.1-6.3.12. Bits shown as "0"
   (RFU) read as zero; read-only registers ignore writes. */
static void cp0_write(Vr4300 *cpu, unsigned r, uint64_t v) {
    uint32_t v32 = (uint32_t)v;
    cpu->cp0_latch = v; /* NOT FROM THE MANUAL, see Vr4300.cp0_latch */
    switch (r) {
    case VR4300_CP0_INDEX:    cpu->cp0_index = v32 & 0x8000003Fu; break; /* P, Index 5:0 */
    case VR4300_CP0_RANDOM:   break; /* read-only (5.4.2) */
    case VR4300_CP0_ENTRYLO0: cpu->cp0_entrylo0 = v32 & ENTRYLO_WRITABLE; break;
    case VR4300_CP0_ENTRYLO1: cpu->cp0_entrylo1 = v32 & ENTRYLO_WRITABLE; break;
    case VR4300_CP0_CONTEXT: /* only PTEBase is software-writable */
        cpu->cp0_context = (v & CONTEXT_PTEBASE) | (cpu->cp0_context & ~CONTEXT_PTEBASE);
        break;
    case VR4300_CP0_PAGEMASK: cpu->cp0_pagemask = v32 & PAGEMASK_WRITABLE; break;
    case VR4300_CP0_WIRED: /* writing Wired sets Random to its upper bound (5.4.4) */
        cpu->cp0_wired = v32 & 0x3Fu;
        cpu->cp0_random = 31;
        cpu->random_hold = 1;
        break;
    case VR4300_CP0_BADVADDR: break; /* read-only (p.164) */
    case VR4300_CP0_COUNT:    cpu->cp0_count = v32; break;
    case VR4300_CP0_ENTRYHI:  cpu->cp0_entryhi = v & ENTRYHI_WRITABLE; break;
    case VR4300_CP0_COMPARE: /* writing Compare clears the timer interrupt (6.3.4) */
        cpu->cp0_compare = v32;
        cpu->cp0_cause &= ~VR4300_CAUSE_IP7;
        break;
    case VR4300_CP0_STATUS: { /* TS read-only; RFU bits read as zero (pp.166-167) */
        uint32_t keep = cpu->cp0_status & VR4300_STATUS_TS;
        cpu->cp0_status = (v32 & ~(VR4300_STATUS_TS | VR4300_STATUS_RFU)) | keep;
        break;
    }
    case VR4300_CP0_CAUSE: /* only IP1, IP0 writable (p.171) */
        cpu->cp0_cause = (cpu->cp0_cause & ~VR4300_CAUSE_IP_SW) | (v32 & VR4300_CAUSE_IP_SW);
        break;
    case VR4300_CP0_EPC:      cpu->cp0_epc = v; break;
    case VR4300_CP0_PRID:     break; /* read-only (5.4.5) */
    case VR4300_CP0_CONFIG: /* EC read-only; fixed bits (Figure 5-16) */
        cpu->cp0_config = (v32 & VR4300_CONFIG_WRITABLE) | (cpu->cp0_config & 0x70000000u) |
                          VR4300_CONFIG_FIXED;
        break;
    case VR4300_CP0_LLADDR:   cpu->cp0_lladdr = v32; break;
    case VR4300_CP0_WATCHLO:  cpu->cp0_watchlo = v32 & 0xFFFFFFFBu; break; /* PAddr0 31:3, R, W */
    case VR4300_CP0_WATCHHI:  cpu->cp0_watchhi = v32 & 0xFu; break;        /* PAddr1 3:0 */
    case VR4300_CP0_XCONTEXT: /* only PTEBase is software-writable */
        cpu->cp0_xcontext = (v & XCONTEXT_PTEBASE) | (cpu->cp0_xcontext & ~XCONTEXT_PTEBASE);
        break;
    case VR4300_CP0_ERROREPC: cpu->cp0_errorepc = v; break;
    case 26: cpu->cp0_other[26] = v32 & 0xFFu; break; /* PErr: Diagnostic 7:0 (Figure 6-11) */
    case 27: break;                                    /* CacheErr: read-only, 0 (Figure 6-12) */
    case 28: /* TagLo */
        /* CONTRADICTS THE MANUAL (user-approved: follow hardware). Figure
           5-18: PTagLo 27:8, PState 7:6, the rest RFU reading 0 (mask
           0x0FFFFFC0). Hardware keeps all 32 bits (nemu64-test "TagLo
           (masking)": f123456789abcdef reads back 89abcdef). History: was
           masked with 0x0FFFFFC0. */
        cpu->cp0_other[28] = v32;
        break;
    case 29: break;                                    /* TagHi: all RFU, reads 0 (Figure 5-18) */
    default: break;                                    /* unused: only the latch */
    }
}

static Vr4300Result exec_cop0(Vr4300 *cpu, uint32_t instr) {
    unsigned rt = RT(instr), rd = RD(instr);
    if (!cp0_usable(cpu)) {
        cpu->exc_ce = 0;
        return raise(cpu, VR4300_EXC_CPU);
    }
    switch (RS(instr)) {
    case 0x00: /* MFC0: (data31)^32 || data31...0 */
        set_gpr(cpu, rt, sext32((uint32_t)cp0_read(cpu, rd)));
        return VR4300_OK;
    case 0x01: /* DMFC0 */
        REQUIRE_64BIT();
        set_gpr(cpu, rt, cp0_read(cpu, rd));
        return VR4300_OK;
    case 0x04: /* MTC0: CPR[0,rd] <- GPR[rt] */
        cp0_write(cpu, rd, cpu->gpr[rt]);
        return VR4300_OK;
    case 0x05: /* DMTC0 */
        REQUIRE_64BIT();
        cp0_write(cpu, rd, cpu->gpr[rt]);
        return VR4300_OK;
    default:
        break;
    }
    if (RS(instr) & 0x10) { /* CO */
        if (FUNCT(instr) == 0x18) { /* ERET: no delay slot */
            uint64_t target;
            if (cpu->cp0_status & VR4300_STATUS_ERL) {
                target = cpu->cp0_errorepc;
                cpu->cp0_status &= ~VR4300_STATUS_ERL;
            } else {
                target = cpu->cp0_epc;
                cpu->cp0_status &= ~VR4300_STATUS_EXL;
            }
            cpu->ll_bit = 0;
            cpu->pc = addr_wrap(cpu, target);
            cpu->next_pc = addr_wrap(cpu, cpu->pc + 4);
            cpu->next_in_delay_slot = 0;
            return VR4300_OK;
        }
        switch (FUNCT(instr)) { /* CP0 Function table, Figure 16-1 (2/2) */
        case 0x01: tlb_read(cpu); return VR4300_OK;                  /* TLBR  */
        case 0x02: tlb_write(cpu, cpu->cp0_index); return VR4300_OK; /* TLBWI */
        case 0x06: tlb_write(cpu, cpu->cp0_random); return VR4300_OK; /* TLBWR */
        case 0x08: tlb_probe(cpu); return VR4300_OK;                 /* TLBP  */
        case 0x10: return raise(cpu, VR4300_EXC_RI); /* xi: RI on the VR4300 */
        default:
            /* phi: "invalid but do not cause reserved instruction exceptions";
               no operation is defined, so nothing is done. */
            return VR4300_OK;
        }
    }
    /* CFC0 (2), CTC0 (6), BC0 (8): Figure 16-1 lists CF, CT and BC as COPz
       encodings, not gamma, but defines no CP0 operation for them.
       NOT FROM THE MANUAL: on hardware they do nothing and raise no exception
       (nemu64-test "COP0 CFC0/CTC0/BC0 are recognised (no RI)"). */
    if (RS(instr) == 0x02 || RS(instr) == 0x06 || RS(instr) == 0x08)
        return VR4300_OK;
    return raise(cpu, VR4300_EXC_RI); /* gamma: reserved rs codes */
}

/* ---- FPU: CP1 (Chapters 7, 8, 17) ----------------------------------------- */

/*
 * IEEE754 arithmetic itself (rounding of +, -, *, /, sqrt and conversions in
 * the four rounding modes) is done by the host's IEEE754 hardware through
 * <fenv.h>. Operands go through volatile objects so that the operation is
 * performed after fesetround()/feclearexcept() and before fetestexcept().
 * Everything VR4300-specific (unimplemented-operation cases, underflow
 * handling, flush, Cause/Enable/Flag bookkeeping, NaN encoding) is done here.
 */

#define FX_I VR4300_FPX_I
#define FX_U VR4300_FPX_U
#define FX_O VR4300_FPX_O
#define FX_Z VR4300_FPX_Z
#define FX_V VR4300_FPX_V
#define FX_E VR4300_FPX_E
#define FCR31_CAUSE_MASK (0x3Fu << VR4300_FCR31_CAUSE_SHIFT)

enum { FMT_S = 16, FMT_D = 17, FMT_W = 20, FMT_L = 21 };

/*
 * NOT FROM THE MANUAL: the bit pattern of the default Q-NaN. The manual says
 * only "Supply a Quiet Not a Number" (Table 8-1) and that a NaN is quiet when
 * the most-significant fraction bit is 0 (7.3). These are the patterns with
 * that bit clear and every other fraction bit set.
 */
#define QNAN_S 0x7FBFFFFFull
#define QNAN_D 0x7FF7FFFFFFFFFFFFull

static int fp_fr(const Vr4300 *cpu) { return (cpu->cp0_status & VR4300_STATUS_FR) != 0; }
static int fmt64(unsigned fmt) { return fmt == FMT_D || fmt == FMT_L; }

/*
 * FPU registers. cpu->fgr[] holds the 32 physical 64-bit registers. With
 * FR = 1 they are the 32 FPRs (Figure 7-1). With FR = 0 the manual's 32-bit
 * FGRs map onto them: an even FGR is the low half of fgr[n], an odd one the
 * high half of fgr[n - 1], so the even/odd pair holds a double (Figure 7-1,
 * "high-order bits in the odd register").
 *
 * The manual leaves undefined an odd register number in an operation with
 * FR = 0, and the upper half of a register after a 32-bit result. NOT FROM
 * THE MANUAL: in those cases this follows hardware (nemu64-test cop1 "odd
 * index", "half mode", "Upper bits of 32 bit operation"), as modelled by
 * ares (cpu/interpreter-fpu.cpp):
 * - fs operands use fgr[fs & ~1] with FR = 0 (low half for S/W);
 * - ft operands use fgr[ft] (low half for S/W);
 * - fd results go to fgr[fd]; a 32-bit result zeroes the upper half.
 */
static unsigned fpr_index(const Vr4300 *cpu, unsigned r) { return fp_fr(cpu) ? r : r & ~1u; }

/* fs operand */
static uint64_t fpr_read(const Vr4300 *cpu, unsigned r, unsigned fmt) {
    uint64_t v = cpu->fgr[fpr_index(cpu, r)];
    return fmt64(fmt) ? v : (uint32_t)v;
}

/* ft operand */
static uint64_t fpr_read_t(const Vr4300 *cpu, unsigned r, unsigned fmt) {
    return fmt64(fmt) ? cpu->fgr[r] : (uint32_t)cpu->fgr[r];
}

/* fd result */
static void fpr_write(Vr4300 *cpu, unsigned r, unsigned fmt, uint64_t v) {
    cpu->fgr[r] = fmt64(fmt) ? v : (uint32_t)v;
}

/* 32-bit FGR as MFC1/MTC1/LWC1/SWC1 see it (Figure 7-1). */
static uint32_t fgr32_get(const Vr4300 *cpu, unsigned r) {
    if (fp_fr(cpu) || !(r & 1u))
        return (uint32_t)cpu->fgr[r];
    return (uint32_t)(cpu->fgr[r & ~1u] >> 32);
}
static void fgr32_set(Vr4300 *cpu, unsigned r, uint32_t v) {
    if (fp_fr(cpu) || !(r & 1u))
        cpu->fgr[r] = (cpu->fgr[r] & ~0xFFFFFFFFull) | v;
    else
        cpu->fgr[r & ~1u] = (cpu->fgr[r & ~1u] & 0xFFFFFFFFull) | ((uint64_t)v << 32);
}

/* 64-bit FPR as DMFC1/DMTC1/LDC1/SDC1 see it: with FR = 0 the even/odd
   pair; an odd number (undefined) uses the pair it belongs to. */
static uint64_t fgr64_get(const Vr4300 *cpu, unsigned r) { return cpu->fgr[fpr_index(cpu, r)]; }
static void fgr64_set(Vr4300 *cpu, unsigned r, uint64_t v) { cpu->fgr[fpr_index(cpu, r)] = v; }

typedef struct {
    int nan, snan, inf, zero, denorm, neg;
} FpClass;

/* Table 7-4; a NaN is signaling when the fraction MSB is set (7.3). */
static FpClass fp_class(uint64_t b, int dbl) {
    FpClass c;
    uint64_t exp, frac, emax, qbit;
    if (dbl) {
        exp = (b >> 52) & 0x7FF; frac = b & 0xFFFFFFFFFFFFFull; emax = 0x7FF; qbit = 1ull << 51;
        c.neg = (int)(b >> 63);
    } else {
        exp = (b >> 23) & 0xFF; frac = b & 0x7FFFFF; emax = 0xFF; qbit = 1ull << 22;
        c.neg = (int)((b >> 31) & 1);
    }
    c.nan = exp == emax && frac != 0;
    c.snan = c.nan && (frac & qbit) != 0;
    c.inf = exp == emax && frac == 0;
    c.zero = exp == 0 && frac == 0;
    c.denorm = exp == 0 && frac != 0;
    return c;
}

/* Source operand of an arithmetic operation (Table 8-2, 8.2.7): S-NaN -> V,
   Q-NaN -> E, denormalized -> E. */
static unsigned src_exc(uint64_t b, int dbl) {
    FpClass c = fp_class(b, dbl);
    if (c.nan)
        return c.snan ? FX_V : FX_E;
    return c.denorm ? FX_E : 0;
}

static int host_rounding(unsigned rm) {
    switch (rm & 3u) {
    case 0:  return FE_TONEAREST;  /* RN */
    case 1:  return FE_TOWARDZERO; /* RZ */
    case 2:  return FE_UPWARD;     /* RP */
    default: return FE_DOWNWARD;   /* RM */
    }
}

static unsigned host_exc(int fe) {
    unsigned x = 0;
    if (fe & FE_INEXACT)   x |= FX_I;
    if (fe & FE_OVERFLOW)  x |= FX_O | FX_I; /* VR4300 sets O and I (Table 8-2 *1) */
    if (fe & FE_DIVBYZERO) x |= FX_Z;
    if (fe & FE_INVALID)   x |= FX_V;
    return x; /* underflow is decided by fp_commit from the result */
}

enum { HOP_ADD, HOP_SUB, HOP_MUL, HOP_DIV, HOP_SQRT, HOP_TO_S, HOP_TO_D, HOP_RINT,
       HOP_W_TO_S, HOP_L_TO_S, HOP_L_TO_D };

/*
 * Run one host IEEE operation in rounding mode rm. a/b are raw bit patterns
 * of format dbl (for HOP_*_TO_* the source format is given by the op).
 * Returns the raw result in the destination format.
 */
static uint64_t host_op(int op, uint64_t a, uint64_t b, int dbl, int rm, unsigned *exc) {
    uint64_t out = 0;
    /* speed: the host stays in round-to-nearest between operations (every
       change below is undone), so that mode needs no switch */
    int saved = FE_TONEAREST;
    if (rm != FE_TONEAREST) { saved = fegetround(); fesetround(rm); }
    feclearexcept(FE_ALL_EXCEPT);
    if (op == HOP_W_TO_S || op == HOP_L_TO_S) {
        volatile int64_t vi = op == HOP_W_TO_S ? (int64_t)(int32_t)(uint32_t)a : (int64_t)a;
        volatile float vr = (float)vi;
        float r = vr;
        uint32_t u;
        memcpy(&u, &r, 4);
        out = u;
    } else if (op == HOP_L_TO_D) {
        volatile int64_t vi = (int64_t)a;
        volatile double vr = (double)vi;
        double r = vr;
        memcpy(&out, &r, 8);
    } else if (dbl) {
        double x, y;
        memcpy(&x, &a, 8);
        memcpy(&y, &b, 8);
        volatile double vx = x, vy = y;
        if (op == HOP_TO_S) {
            volatile float vr = (float)vx;
            float r = vr;
            uint32_t u;
            memcpy(&u, &r, 4);
            out = u;
        } else {
            volatile double vr;
            switch (op) {
            case HOP_ADD:  vr = vx + vy; break;
            case HOP_SUB:  vr = vx - vy; break;
            case HOP_MUL:  vr = vx * vy; break;
            case HOP_DIV:  vr = vx / vy; break;
            case HOP_SQRT: vr = sqrt(vx); break;
            default:       vr = rint(vx); break; /* HOP_RINT */
            }
            double r = vr;
            memcpy(&out, &r, 8);
        }
    } else {
        float x, y;
        uint32_t ua = (uint32_t)a, ub = (uint32_t)b;
        memcpy(&x, &ua, 4);
        memcpy(&y, &ub, 4);
        volatile float vx = x, vy = y;
        if (op == HOP_TO_D) {
            volatile double vr = (double)vx;
            double r = vr;
            memcpy(&out, &r, 8);
        } else {
            volatile float vr;
            switch (op) {
            case HOP_ADD:  vr = vx + vy; break;
            case HOP_SUB:  vr = vx - vy; break;
            case HOP_MUL:  vr = vx * vy; break;
            case HOP_DIV:  vr = vx / vy; break;
            case HOP_SQRT: vr = sqrtf(vx); break;
            default:       vr = rintf(vx); break;
            }
            float r = vr;
            uint32_t u;
            memcpy(&u, &r, 4);
            out = u;
        }
    }
    *exc = host_exc(fetestexcept(FE_ALL_EXCEPT));
    if (rm != FE_TONEAREST) fesetround(saved);
    return out;
}

/* Flushed value for a tiny result (Table 7-2). */
static uint64_t flush_value(int neg, unsigned rm, int dbl) {
    uint64_t sign = neg ? (dbl ? 1ull << 63 : 1ull << 31) : 0;
    uint64_t min_normal = dbl ? 0x0010000000000000ull : 0x00800000ull; /* 2^Emin */
    switch (rm & 3u) {
    case 2:  return neg ? sign : min_normal;           /* RP: +2^Emin / -0 */
    case 3:  return neg ? sign | min_normal : 0;       /* RM: +0 / -2^Emin */
    default: return sign;                              /* RN, RZ: signed 0 */
    }
}

static Vr4300Result fp_trap_cause(Vr4300 *cpu, unsigned cause) {
    cpu->fcr31 = (cpu->fcr31 & ~FCR31_CAUSE_MASK) | (cause << VR4300_FCR31_CAUSE_SHIFT);
    return raise(cpu, VR4300_EXC_FPE);
}

/*
 * Finish an operation (8.2): tiny results become E unless FS = 1 and U, I are
 * disabled, in which case they are flushed with U and I set; E alone is
 * reported when it occurs (B.1.5); an enabled cause traps without changing
 * fd or the Flags; otherwise fd is written and the Flags accumulate.
 */
static Vr4300Result fp_commit(Vr4300 *cpu, unsigned exc, int tiny, unsigned fd, unsigned fmt,
                              uint64_t result) {
    uint32_t f = cpu->fcr31;
    unsigned enables = (f >> VR4300_FCR31_ENABLE_SHIFT) & 0x1Fu;
    if (!(exc & FX_E) && tiny) {
        if (!(f & VR4300_FCR31_FS) || (enables & (FX_U | FX_I))) {
            exc = FX_E;
        } else {
            int dbl = fmt64(fmt);
            result = flush_value(fp_class(result, dbl).neg, f & VR4300_FCR31_RM_MASK, dbl);
            exc |= FX_U | FX_I;
        }
    }
    if (exc & FX_E)
        return fp_trap_cause(cpu, FX_E);
    if (exc & enables)
        return fp_trap_cause(cpu, exc);
    cpu->fcr31 = (f & ~FCR31_CAUSE_MASK) | (exc << VR4300_FCR31_CAUSE_SHIFT) |
                 ((exc & 0x1Fu) << VR4300_FCR31_FLAG_SHIFT);
    fpr_write(cpu, fd, fmt, result);
    return VR4300_OK;
}

/* A result is tiny when it is denormalized, or a zero produced by rounding a
   nonzero value (inexact). See fp_tiny_op for the min-normal case. */
static int fp_tiny(uint64_t r, int dbl, unsigned exc) {
    FpClass c = fp_class(r, dbl);
    return c.denorm || (c.zero && (exc & FX_I));
}

static unsigned fp_expfield(uint64_t v, int dbl) {
    return dbl ? (unsigned)((v >> 52) & 0x7FFu) : (unsigned)((v >> 23) & 0xFFu);
}

/* 2v for a normal v whose double stays finite (exact). */
static uint64_t fp_scale2(uint64_t v, int dbl) {
    return dbl ? v + (1ull << 52) : (uint64_t)(uint32_t)((uint32_t)v + (1u << 23));
}

/*
 * 8.2.6: "The MIPS architecture detects an underflow after rounding (when a
 * nonzero result, computed as though the exponent range were unbounded,
 * would lie strictly between +-2^Emin)". A result that rounds up to exactly
 * +-2^Emin in the format can still be below 2^Emin when rounded with an
 * unbounded exponent (one more bit of precision there). To tell, redo the
 * operation with the exact value doubled: then the result is normal, where
 * the format's rounding is the unbounded one, and v is tiny iff
 * |round(2v)| < 2^(Emin+1). Only MUL, DIV and conversions can round to the
 * boundary; a sum that small is exact. History: before the nemu64-test
 * triage only denormal/zero results were treated as tiny (fp_tiny), which
 * missed this (DIV.S of min-normal by 1.0000001 in RP: U and I).
 */
static int fp_tiny_op(int op, uint64_t a, uint64_t b, int src_dbl, int dst_dbl, int rm,
                      uint64_t r, unsigned exc) {
    if (fp_tiny(r, dst_dbl, exc))
        return 1;
    if (!(exc & FX_I) || fp_expfield(r, dst_dbl) != 1u ||
        (r & (dst_dbl ? 0xFFFFFFFFFFFFFull : 0x7FFFFFull)) != 0)
        return 0; /* not exactly +-2^Emin from an inexact operation */
    /* Doubling the smaller-exponent factor (MUL), the dividend (DIV: a
       quotient near 2^Emin needs a dividend far below the format maximum)
       or the source (CVT) is exact and cannot overflow here. */
    if (op == HOP_MUL) {
        if (fp_expfield(a, src_dbl) <= fp_expfield(b, src_dbl)) a = fp_scale2(a, src_dbl);
        else b = fp_scale2(b, src_dbl);
    } else if (op == HOP_DIV || op == HOP_TO_S || op == HOP_TO_D) {
        a = fp_scale2(a, src_dbl);
    } else {
        return 0;
    }
    unsigned ignored = 0;
    uint64_t r2 = host_op(op, a, b, src_dbl, rm, &ignored);
    return fp_expfield(r2, dst_dbl) <= 1u;
}

static uint64_t qnan(int dbl) { return dbl ? QNAN_D : QNAN_S; }

/* ADD, SUB, MUL, DIV, SQRT (pp.560, 581, 597, 605, 606). */
static Vr4300Result fp_arith(Vr4300 *cpu, int op, unsigned fmt, unsigned fs, unsigned ft, unsigned fd) {
    int dbl = fmt == FMT_D;
    uint64_t a = fpr_read(cpu, fs, fmt), b = 0, r;
    unsigned exc = src_exc(a, dbl);
    if (op != HOP_SQRT) {
        b = fpr_read_t(cpu, ft, fmt);
        exc |= src_exc(b, dbl);
    }
    if (exc & FX_E)
        return fp_commit(cpu, FX_E, 0, fd, fmt, 0);
    if (exc & FX_V) /* S-NaN operand: Q-NaN result */
        return fp_commit(cpu, FX_V, 0, fd, fmt, qnan(dbl));
    r = host_op(op, a, b, dbl, host_rounding(cpu->fcr31), &exc);
    if (exc & FX_V)
        r = qnan(dbl);
    return fp_commit(cpu, exc,
                     !(exc & FX_V) && fp_tiny_op(op, a, b, dbl, dbl, host_rounding(cpu->fcr31), r, exc),
                     fd, fmt, r);
}

/* ABS, NEG (pp.559, 598): arithmetic, so NaN/denormal checks apply. */
static Vr4300Result fp_sign_op(Vr4300 *cpu, int neg, unsigned fmt, unsigned fs, unsigned fd) {
    int dbl = fmt == FMT_D;
    uint64_t a = fpr_read(cpu, fs, fmt), sign = dbl ? 1ull << 63 : 1ull << 31;
    unsigned exc = src_exc(a, dbl);
    if (exc)
        return fp_commit(cpu, exc, 0, fd, fmt, qnan(dbl));
    return fp_commit(cpu, 0, 0, fd, fmt, neg ? a ^ sign : a & ~sign);
}

/* Float -> fixed (CVT.W/L, ROUND, TRUNC, CEIL, FLOOR): NaN, infinity or a
   result out of range give E (8.2.7 Restrictions). For L the result must fit
   in 53 bits plus sign ("bits 53 to 62"). */
static Vr4300Result fp_to_fixed(Vr4300 *cpu, unsigned fmt, unsigned to, int rm, unsigned fs, unsigned fd) {
    int dbl = fmt == FMT_D;
    uint64_t a = fpr_read(cpu, fs, fmt);
    FpClass c = fp_class(a, dbl);
    unsigned exc;
    if (c.nan || c.inf || c.denorm)
        return fp_commit(cpu, FX_E, 0, fd, to, 0);
    uint64_t rb = host_op(HOP_RINT, a, 0, dbl, rm, &exc);
    double r;
    if (dbl) {
        memcpy(&r, &rb, 8);
    } else {
        float rf;
        uint32_t u = (uint32_t)rb;
        memcpy(&rf, &u, 4);
        r = rf;
    }
    exc &= FX_I;
    if (to == FMT_W) {
        if (r < -2147483648.0 || r > 2147483647.0)
            return fp_commit(cpu, FX_E, 0, fd, to, 0);
        return fp_commit(cpu, exc, 0, fd, to, (uint32_t)(int32_t)r);
    }
    if (r <= -9007199254740992.0 || r >= 9007199254740992.0) /* |r| >= 2^53 */
        return fp_commit(cpu, FX_E, 0, fd, to, 0);
    return fp_commit(cpu, exc, 0, fd, to, (uint64_t)(int64_t)r);
}

/* CVT.S / CVT.D (pp.573-578). */
static Vr4300Result fp_cvt_float(Vr4300 *cpu, unsigned fmt, unsigned to, unsigned fs, unsigned fd) {
    uint64_t a = fpr_read(cpu, fs, fmt), r;
    unsigned exc = 0;
    int rm = host_rounding(cpu->fcr31);
    if (fmt == FMT_S || fmt == FMT_D) {
        FpClass c = fp_class(a, fmt == FMT_D);
        /* CONTRADICTS THE MANUAL (user-approved: follow hardware). 8.2.7
           lists an infinity or NaN operand of CVT.S.D / CVT.D.S as an
           unimplemented operation (E). Hardware (nemu64-test "COP1:
           CVT.S.fmt" / "CVT.D.fmt"): infinity converts to the same
           infinity with no flags; an S-NaN (fraction MSB set; nemu64 names
           these "quiet", IEEE-2008 style) gives the default Q-NaN with V;
           a Q-NaN (MSB clear) and a denormal are still E, as in the manual.
           History: all NaNs and infinities raised E. */
        if (c.inf)
            return fp_commit(cpu, 0, 0, fd, to, to == FMT_D ? (c.neg ? 0xFFF0000000000000ull : 0x7FF0000000000000ull)
                                                           : (c.neg ? 0xFF800000ull : 0x7F800000ull));
        if (c.snan)
            return fp_commit(cpu, FX_V, 0, fd, to, to == FMT_D ? QNAN_D : QNAN_S);
        if (c.nan || c.denorm) /* 8.2.7 Restrictions */
            return fp_commit(cpu, FX_E, 0, fd, to, 0);
        r = host_op(to == FMT_S ? HOP_TO_S : HOP_TO_D, a, 0, fmt == FMT_D, rm, &exc);
        return fp_commit(cpu, exc,
                         fp_tiny_op(to == FMT_S ? HOP_TO_S : HOP_TO_D, a, 0, fmt == FMT_D, to == FMT_D,
                                    rm, r, exc),
                         fd, to, r);
    } else if (fmt == FMT_W) {
        if (to == FMT_S) {
            r = host_op(HOP_W_TO_S, a, 0, 0, rm, &exc);
        } else {
            double d = (double)(int32_t)(uint32_t)a; /* exact */
            memcpy(&r, &d, 8);
        }
    } else { /* FMT_L: bits 63:55 must be all zeroes or all ones (7.5.2) */
        uint64_t top = a >> 55;
        if (top != 0 && top != 0x1FF)
            return fp_commit(cpu, FX_E, 0, fd, to, 0);
        r = host_op(to == FMT_S ? HOP_L_TO_S : HOP_L_TO_D, a, 0, 0, rm, &exc);
    }
    return fp_commit(cpu, exc, fp_tiny(r, to == FMT_D, exc), fd, to, r);
}

/* C.cond.fmt (pp.565-566, Table 17-2). Q-NaN and denormalized operands are
   compared normally; any NaN with cond3 set, or an S-NaN, signals V. */
static Vr4300Result fp_compare(Vr4300 *cpu, unsigned cond, unsigned fmt, unsigned fs, unsigned ft) {
    int dbl = fmt == FMT_D;
    uint64_t a = fpr_read(cpu, fs, fmt), b = fpr_read_t(cpu, ft, fmt);
    FpClass ca = fp_class(a, dbl), cb = fp_class(b, dbl);
    int less = 0, equal = 0, unordered = 0;
    unsigned exc = 0;
    if (ca.nan || cb.nan) {
        unordered = 1;
        if ((cond & 8u) || ca.snan || cb.snan)
            exc = FX_V;
    } else {
        double x, y;
        if (dbl) {
            memcpy(&x, &a, 8);
            memcpy(&y, &b, 8);
        } else {
            float fx, fy;
            uint32_t ua = (uint32_t)a, ub = (uint32_t)b;
            memcpy(&fx, &ua, 4);
            memcpy(&fy, &ub, 4);
            x = fx;
            y = fy;
        }
        less = x < y;
        equal = x == y; /* +0 = -0 */
    }
    unsigned enables = (cpu->fcr31 >> VR4300_FCR31_ENABLE_SHIFT) & 0x1Fu;
    if (exc & enables)
        return fp_trap_cause(cpu, exc);
    int condition = ((cond & 4u) && less) || ((cond & 2u) && equal) || ((cond & 1u) && unordered);
    uint32_t f = (cpu->fcr31 & ~(FCR31_CAUSE_MASK | VR4300_FCR31_C)) |
                 (exc << VR4300_FCR31_CAUSE_SHIFT) | (exc << VR4300_FCR31_FLAG_SHIFT);
    cpu->fcr31 = condition ? f | VR4300_FCR31_C : f;
    return VR4300_OK;
}

/* Instructions of the fmt sub-opcodes S, D, W, L (Figure 17-3, Table 17-1).
   Combinations not marked valid, and gamma codes, are unimplemented (E). */
static Vr4300Result exec_fp_op(Vr4300 *cpu, uint32_t instr) {
    unsigned fmt = RS(instr), ft = RT(instr), fs = RD(instr), fd = SA(instr), funct = FUNCT(instr);
    int is_float = fmt == FMT_S || fmt == FMT_D;
    static const int to_fixed_rm[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };

    if (funct >= 0x30) {
        if (!is_float)
            return fp_commit(cpu, FX_E, 0, 0, FMT_S, 0);
        return fp_compare(cpu, funct & 15u, fmt, fs, ft);
    }
    switch (funct) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x04:
        if (!is_float)
            break;
        return fp_arith(cpu, (int)funct, fmt, fs, ft, fd); /* HOP_ADD..HOP_SQRT match funct */
    case 0x05: /* ABS */
    case 0x07: /* NEG */
        if (!is_float)
            break;
        return fp_sign_op(cpu, funct == 0x07, fmt, fs, fd);
    case 0x06: /* MOV: a transfer; no exceptions, FCR31 unchanged */
        if (!is_float)
            break;
        /* NOT FROM THE MANUAL: hardware copies all 64 bits for MOV.S as
           well (ares FMOV_S = FMOV_D) */
        cpu->fgr[fd] = cpu->fgr[fpr_index(cpu, fs)];
        return VR4300_OK;
    case 0x08: case 0x09: case 0x0A: case 0x0B: /* ROUND/TRUNC/CEIL/FLOOR.L (eta) */
        REQUIRE_64BIT();
        if (!is_float)
            break;
        return fp_to_fixed(cpu, fmt, FMT_L, to_fixed_rm[funct & 3u], fs, fd);
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: /* ROUND/TRUNC/CEIL/FLOOR.W */
        if (!is_float)
            break;
        return fp_to_fixed(cpu, fmt, FMT_W, to_fixed_rm[funct & 3u], fs, fd);
    case 0x20: /* CVT.S from D, W, L */
        if (fmt == FMT_S)
            break;
        return fp_cvt_float(cpu, fmt, FMT_S, fs, fd);
    case 0x21: /* CVT.D from S, W, L */
        if (fmt == FMT_D)
            break;
        return fp_cvt_float(cpu, fmt, FMT_D, fs, fd);
    case 0x24: /* CVT.W from S, D */
        if (!is_float)
            break;
        return fp_to_fixed(cpu, fmt, FMT_W, host_rounding(cpu->fcr31), fs, fd);
    case 0x25: /* CVT.L from S, D (eta) */
        REQUIRE_64BIT();
        if (!is_float)
            break;
        return fp_to_fixed(cpu, fmt, FMT_L, host_rounding(cpu->fcr31), fs, fd);
    default:
        break;
    }
    return fp_commit(cpu, FX_E, 0, 0, FMT_S, 0); /* unimplemented operation */
}

/*
 * NOT FROM THE MANUAL. COP2 instructions with CU2 = 1 (the manual describes
 * only CU2 = 0). Behaviour from nemu64-test (cop_unusable: COP2Usable*,
 * COP2MFCBehavior, run on hardware) and the ares emulator: one 64-bit latch;
 * MTC2/DMTC2/CTC2 store GPR[rt] (all 64 bits), MFC2/CFC2 return it
 * sign-extended from bit 31, DMFC2 returns all 64 bits; every other COP2
 * encoding raises Reserved Instruction with Cause.CE = 2. LWC2/LDC2/SWC2/SDC2
 * with CU2 = 1 are poorly understood on hardware: left unimplemented.
 */
static Vr4300Result exec_cop2_usable(Vr4300 *cpu, uint32_t instr) {
    unsigned rt = RT(instr);
    if (OP(instr) != 0x12)
        return VR4300_UNIMPLEMENTED;
    switch (RS(instr)) {
    case 0x00: case 0x02: set_gpr(cpu, rt, sext32((uint32_t)cpu->cop2_latch)); return VR4300_OK;
    case 0x01: set_gpr(cpu, rt, cpu->cop2_latch); return VR4300_OK;
    case 0x04: case 0x05: case 0x06: cpu->cop2_latch = cpu->gpr[rt]; return VR4300_OK;
    default:
        cpu->exc_ce = 2;
        return raise(cpu, VR4300_EXC_RI);
    }
}

static int cp1_usable(Vr4300 *cpu) {
    if (cpu->cp0_status & VR4300_STATUS_CU1)
        return 1;
    cpu->exc_ce = 1;
    return 0;
}

static Vr4300Result exec_cop1(Vr4300 *cpu, uint32_t instr) {
    unsigned rt = RT(instr), fs = RD(instr);
    if (!cp1_usable(cpu))
        return raise(cpu, VR4300_EXC_CPU);
    switch (RS(instr)) {
    case 0x00: /* MFC1: (data31)^32 || FGR[fs]31...0 */
        set_gpr(cpu, rt, sext32(fgr32_get(cpu, fs)));
        return VR4300_OK;
    case 0x01: /* DMFC1 */
        REQUIRE_64BIT();
        set_gpr(cpu, rt, fgr64_get(cpu, fs));
        return VR4300_OK;
    case 0x02: /* CFC1: defined for fs = 0, 31 */
        set_gpr(cpu, rt, sext32(fs == 31 ? cpu->fcr31 : fs == 0 ? VR4300_FCR0 : 0));
        return VR4300_OK;
    case 0x04: /* MTC1 */
        fgr32_set(cpu, fs, (uint32_t)cpu->gpr[rt]);
        return VR4300_OK;
    case 0x05: /* DMTC1 */
        REQUIRE_64BIT();
        fgr64_set(cpu, fs, cpu->gpr[rt]);
        return VR4300_OK;
    case 0x06: /* CTC1: FCR31 written, then FPE if a Cause bit is enabled (or E) */
        if (fs == 31) {
            cpu->fcr31 = (uint32_t)cpu->gpr[rt] & VR4300_FCR31_WRITABLE;
            unsigned cause = (cpu->fcr31 >> VR4300_FCR31_CAUSE_SHIFT) & 0x3Fu;
            unsigned enables = (cpu->fcr31 >> VR4300_FCR31_ENABLE_SHIFT) & 0x1Fu;
            if ((cause & FX_E) || (cause & enables))
                return raise(cpu, VR4300_EXC_FPE);
        }
        return VR4300_OK; /* FCR0 is read-only; other FCRs undefined */
    case 0x08: { /* BC1F, BC1T, BC1FL, BC1TL (pp.561-564) */
        /* rt codes 4..31 are "*" in Figure 17-3, which means Reserved Instruction.
           CONTRADICTS THE MANUAL (user-approved: follow hardware). The FPU
           decodes them and raises an unimplemented operation, FPE with Cause
           E (nemu64-test exception_instructions/reserved.rs). History: was RI. */
        if (rt > 3)
            return fp_commit(cpu, FX_E, 0, 0, FMT_S, 0);
        int c = (cpu->fcr31 & VR4300_FCR31_C) != 0;
        branch(cpu, (rt & 1u) ? c : !c, IMM(instr), (rt & 2u) != 0);
        return VR4300_OK;
    }
    case FMT_L:
        REQUIRE_64BIT(); /* eta */
        return exec_fp_op(cpu, instr);
    case FMT_S: case FMT_D: case FMT_W:
        return exec_fp_op(cpu, instr);
    default: /* gamma: unimplemented operation */
        return fp_commit(cpu, FX_E, 0, 0, FMT_S, 0);
    }
}

/* LWC1, LDC1, SWC1, SDC1 (pp.590-592, 603, 607). */
static Vr4300Result exec_cop1_mem(Vr4300 *cpu, uint32_t instr) {
    unsigned op = OP(instr), ft = RT(instr);
    if (!cp1_usable(cpu))
        return raise(cpu, VR4300_EXC_CPU);
    uint64_t vaddr = cpu->gpr[RS(instr)] + sext16(IMM(instr)) /* checked in data_translate */, m;
    switch (op) {
    case 0x31: /* LWC1 */
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr ^ re_xor(cpu, 4), 4, &m));
        fgr32_set(cpu, ft, (uint32_t)m);
        return VR4300_OK;
    case 0x35: /* LDC1 */
        if (vaddr & 7) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr, 8, &m));
        fgr64_set(cpu, ft, m);
        return VR4300_OK;
    case 0x39: /* SWC1 */
        if (vaddr & 3) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr ^ re_xor(cpu, 4), 4, fgr32_get(cpu, ft));
    default: /* 0x3D SDC1 */
        if (vaddr & 7) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr, 8, fgr64_get(cpu, ft));
    }
}

static inline __attribute__((always_inline)) Vr4300Result exec_k(Vr4300 *cpu, uint32_t instr, unsigned opc) {
    unsigned rs = RS(instr), rt = RT(instr);
    uint64_t a = cpu->gpr[rs];
    uint16_t imm = IMM(instr);
    Vr4300Result res;

    cpu->exc_ce = 0; /* see take_exception: CE is written on every exception */

    switch (opc) {
    case 0x00:
        res = exec_special_k(cpu, instr, FUNCT(instr));
        break;
    case 0x01:
        res = exec_regimm(cpu, instr);
        break;
    case 0x02: /* J: PC63...28 of the delay slot || target || 0^2 */
    case 0x03: { /* JAL */
        uint64_t delay_slot = addr_wrap(cpu, cpu->cur_pc + 4);
        if (OP(instr) == 0x03)
            set_gpr(cpu, 31, link_addr(cpu));
        jump(cpu, (delay_slot & ~0x0FFFFFFFull) | ((uint64_t)(instr & 0x03FFFFFFu) << 2));
        res = VR4300_OK;
        break;
    }
    case 0x04: branch(cpu, a == cpu->gpr[rt], imm, 0); res = VR4300_OK; break; /* BEQ */
    case 0x05: branch(cpu, a != cpu->gpr[rt], imm, 0); res = VR4300_OK; break; /* BNE */
    /* BLEZ: (GPR[rs]63 = 1) or (GPR[rs] = 0). The manual's 64-bit line prints
       "and", which can never be true; the 32-bit line and text say "or". */
    case 0x06: branch(cpu, (a & SIGN64) || a == 0, imm, 0); res = VR4300_OK; break;
    case 0x07: branch(cpu, !(a & SIGN64) && a != 0, imm, 0); res = VR4300_OK; break; /* BGTZ */
    case 0x14: branch(cpu, a == cpu->gpr[rt], imm, 1); res = VR4300_OK; break; /* BEQL */
    case 0x15: branch(cpu, a != cpu->gpr[rt], imm, 1); res = VR4300_OK; break; /* BNEL */
    case 0x16: branch(cpu, (a & SIGN64) || a == 0, imm, 1); res = VR4300_OK; break; /* BLEZL */
    case 0x17: branch(cpu, !(a & SIGN64) && a != 0, imm, 1); res = VR4300_OK; break; /* BGTZL */
    case 0x08: { /* ADDI */
        uint32_t a32 = (uint32_t)a, b32 = (uint32_t)sext16(imm);
        uint32_t r = a32 + b32;
        if (~(a32 ^ b32) & (a32 ^ r) & 0x80000000u) {
            res = raise(cpu, VR4300_EXC_OV); /* rt not modified */
            break;
        }
        set_gpr(cpu, rt, sext32(r));
        res = VR4300_OK;
        break;
    }
    case 0x09: /* ADDIU */
        set_gpr(cpu, rt, sext32((uint32_t)(a + sext16(imm))));
        res = VR4300_OK;
        break;
    case 0x0A: /* SLTI */
        set_gpr(cpu, rt, (uint64_t)lt_signed(a, sext16(imm)));
        res = VR4300_OK;
        break;
    case 0x0B: /* SLTIU: immediate is sign-extended, then compared unsigned */
        set_gpr(cpu, rt, (uint64_t)(a < sext16(imm)));
        res = VR4300_OK;
        break;
    case 0x0C: set_gpr(cpu, rt, a & imm); res = VR4300_OK; break; /* ANDI (zero-extended) */
    case 0x0D: set_gpr(cpu, rt, a | imm); res = VR4300_OK; break; /* ORI  */
    case 0x0E: set_gpr(cpu, rt, a ^ imm); res = VR4300_OK; break; /* XORI */
    case 0x0F: /* LUI: (immediate15)^32 || immediate || 0^16 */
        set_gpr(cpu, rt, sext32((uint32_t)imm << 16));
        res = VR4300_OK;
        break;
    case 0x18: { /* DADDI */
        if (!vr4300_64bit_ops_enabled(cpu)) {
            res = raise(cpu, VR4300_EXC_RI);
            break;
        }
        uint64_t b = sext16(imm), r = a + b;
        if (~(a ^ b) & (a ^ r) & SIGN64) {
            res = raise(cpu, VR4300_EXC_OV);
            break;
        }
        set_gpr(cpu, rt, r);
        res = VR4300_OK;
        break;
    }
    case 0x19: /* DADDIU */
        if (!vr4300_64bit_ops_enabled(cpu)) {
            res = raise(cpu, VR4300_EXC_RI);
            break;
        }
        set_gpr(cpu, rt, a + sext16(imm));
        res = VR4300_OK;
        break;
    case 0x10: /* COP0 */
        res = exec_cop0(cpu, instr);
        break;
    case 0x1A: case 0x1B: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24:
    case 0x25: case 0x26: case 0x27: case 0x30: case 0x34: case 0x37:
        res = exec_load(cpu, instr);
        break;
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E:
    case 0x38: case 0x3C: case 0x3F:
        res = exec_store(cpu, instr);
        break;
    case 0x2F: /* CACHE: caches are not emulated; usability and alignment only */
        if (!cp0_usable(cpu)) {
            cpu->exc_ce = 0;
            res = raise(cpu, VR4300_EXC_CPU);
        } else {
            /* NOT FROM THE MANUAL: an address not word-aligned raises AdEL
               (nemu64-test "Unaligned CACHE (data/instruction) address");
               the manual lists Address Error for CACHE without the rule. */
            uint64_t va = addr_wrap(cpu, cpu->gpr[RS(instr)] + sext16(IMM(instr)));
            res = (va & 3u) ? address_error(cpu, va, 0) : VR4300_OK;
        }
        break;
    /* Opcodes marked reserved in Figure 16-1 (p.544). */
    case 0x13: case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x33: case 0x3B:
        res = raise(cpu, VR4300_EXC_RI);
        break;
    case 0x11: /* COP1 */
        res = exec_cop1(cpu, instr);
        break;
    case 0x31: case 0x35: case 0x39: case 0x3D: /* LWC1, LDC1, SWC1, SDC1 */
        res = exec_cop1_mem(cpu, instr);
        break;
    case 0x12: case 0x32: case 0x36: case 0x3A: case 0x3E: /* COP2, LWC2, LDC2, SWC2, SDC2 */
        /* 6.4.12: CU2 = 0 -> Coprocessor Unusable, CE = 2. The VR4300 has no
           CP2; what these do with CU2 = 1 is not described: not modelled. */
        if (!(cpu->cp0_status & VR4300_STATUS_CU2)) {
            cpu->exc_ce = 2;
            res = raise(cpu, VR4300_EXC_CPU);
        } else {
            res = exec_cop2_usable(cpu, instr);
        }
        break;
    default:
        res = VR4300_UNIMPLEMENTED; /* every primary opcode is handled above */
        break;
    }
    return res;
}

/*
 * Speed: dispatch through one table of per-opcode handlers (the code above
 * with the opcode, or SPECIAL's function, a constant, so each handler is
 * one case) instead of nested switches: entries 0-63 by opcode, 64-127 by
 * SPECIAL function. vr4300_execute is the only entry point.
 */
typedef Vr4300Result (*Vr4300Op)(Vr4300 *cpu, uint32_t instr);
#define VR_N64(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31) X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) X(40) X(41) X(42) X(43) X(44) X(45) X(46) X(47) X(48) X(49) X(50) X(51) X(52) X(53) X(54) X(55) X(56) X(57) X(58) X(59) X(60) X(61) X(62) X(63)
#define H_MAIN(n) static Vr4300Result h_main_##n(Vr4300 *c, uint32_t i) { return exec_k(c, i, n); }
#define H_SPEC(n) static Vr4300Result h_spec_##n(Vr4300 *c, uint32_t i) { c->exc_ce = 0; return exec_special_k(c, i, n); }
VR_N64(H_MAIN)
VR_N64(H_SPEC)
#define T_MAIN(n) h_main_##n,
#define T_SPEC(n) h_spec_##n,
static Vr4300Op const op_tab[128] = { VR_N64(T_MAIN) VR_N64(T_SPEC) };

Vr4300Result vr4300_execute(Vr4300 *cpu, uint32_t instr) {
    unsigned op = OP(instr);
    return op_tab[op ? op : 64u + FUNCT(instr)](cpu, instr);
}

static Vr4300Result step_instruction(Vr4300 *cpu, const Vr4300Bus *bus) {
    uint64_t cur = cpu->pc, saved_next = cpu->next_pc, pa;
    int saved_next_ds = cpu->next_in_delay_slot;
    uint64_t word;

    cpu->in_delay_slot = saved_next_ds;
    cpu->bus = bus;
    cpu->exc_ce = 0; /* interrupts and fetch errors: CE = 0 */

    /* Interrupts are sampled at the instruction boundary (6.4.18): the
       instruction at pc is not executed and EPC will point at it. */
    if (interrupt_pending(cpu))
        return raise(cpu, VR4300_EXC_INT);

    /* Instruction fetch: must be word aligned (16.3, 6.4.7), then translated. */
    if (cur & 3)
        return address_error(cpu, cur, 0);
    if (fast_kseg(cpu, cur, &pa) && bus->fast_ram && pa + 4 <= bus->fast_ram_size && guard_ok(bus->guard_w, bus->guard_done, pa)) {
        word = fast_get(bus->fast_ram + pa, 4); /* speed: same as below for this case */
    } else {
        if (vr4300_translate(cpu, cur, VR4300_ACCESS_FETCH, &pa) != VR4300_OK)
            return VR4300_EXCEPTION;
        /* Reverse endian in User mode (9.3.4) also applies to fetches: a word
           access, pAddr xor (ReverseEndian || 0^2). The manual states it for
           "the User mode" in general; nemu64-test "RE user mode execute"
           confirms instructions are fetched swapped. */
        if (bus->read(bus->ctx, pa ^ re_xor(cpu, 4), 4, &word) != 0)
            return raise(cpu, VR4300_EXC_IBE);
    }

    cpu->cur_pc = cur;
    cpu->pc = saved_next;
    cpu->next_pc = addr_wrap(cpu, saved_next + 4);
    cpu->next_in_delay_slot = 0;
    cpu->random_hold = 0;

    Vr4300Result res = vr4300_execute(cpu, (uint32_t)word);
    if (res != VR4300_OK) {
        /* Leave the faulting instruction as the current one. */
        cpu->pc = cur;
        cpu->next_pc = saved_next;
        cpu->next_in_delay_slot = saved_next_ds;
    } else if (!cpu->random_hold) {
        /* Random decrements per executed instruction within [Wired, 31] (5.4.2). */
        /* Manual: within [Wired, 31]. NOT FROM THE MANUAL (Wired > 31 is not
           covered): hardware counts down modulo 64 and reloads 31 on
           reaching Wired, so Random takes 0..63 when Wired > 31 (nemu64-test
           "Wired OOB/Random"). Same as the manual when Wired <= 31. */
        cpu->cp0_random = (cpu->cp0_random == cpu->cp0_wired) ? 31u : (cpu->cp0_random - 1u) & 63u;
    }
    return res;
}

Vr4300Result vr4300_step(Vr4300 *cpu, const Vr4300Bus *bus) {
    Vr4300Result res = step_instruction(cpu, bus);
    /* timing model: one PClock per step (vr4300_add_pclocks(cpu, 1)) */
    cpu->count_phase ^= 1u;
    if (cpu->count_phase == 0 && ++cpu->cp0_count == cpu->cp0_compare)
        cpu->cp0_cause |= VR4300_CAUSE_IP7;
    return res;
}

/* ---- exception processing (6.4, Figures 6-14 and 6-15) --------------------- */

void vr4300_take_exception(Vr4300 *cpu) {
    uint32_t cause = cpu->cp0_cause & ~(VR4300_CAUSE_EXC_MASK);
    int exl_was_set = (cpu->cp0_status & VR4300_STATUS_EXL) != 0;
    int wide = vr4300_64bit_addressing(cpu); /* mode of the faulting reference */
    uint64_t offset = 0x180;

    cause |= (uint32_t)cpu->exc_code << VR4300_CAUSE_EXC_SHIFT;
    /* CE: the manual defines it only for Coprocessor Unusable ("undefined"
       otherwise). NOT FROM THE MANUAL: hardware writes it on every exception,
       0 unless a coprocessor is involved (nemu64-test exception tests expect
       CE = 0; ares does the same). */
    cause = (cause & ~VR4300_CAUSE_CE_MASK) | ((uint32_t)cpu->exc_ce << VR4300_CAUSE_CE_SHIFT);

    if (!exl_was_set) {
        /* cpu->pc is the faulting instruction (see vr4300_step). */
        if (cpu->in_delay_slot) {
            cause |= VR4300_CAUSE_BD;
            cpu->cp0_epc = addr_wrap(cpu, cpu->pc - 4);
        } else {
            cause &= ~VR4300_CAUSE_BD;
            cpu->cp0_epc = cpu->pc;
        }
        /* TLB/XTLB miss vectors are used only when EXL was 0 (6.4.8). */
        if (cpu->exc_tlb_refill)
            offset = wide ? 0x080 : 0x000;
    }
    cpu->cp0_cause = cause;
    cpu->cp0_status |= VR4300_STATUS_EXL; /* Kernel mode, interrupts disabled */
    cpu->exc_tlb_refill = 0;

    vr4300_set_pc(cpu, ((cpu->cp0_status & VR4300_STATUS_BEV) ? VR4300_VECTOR_BASE_BEV
                                                               : VR4300_VECTOR_BASE) + offset);
}

Vr4300Result vr4300_step_and_handle(Vr4300 *cpu, const Vr4300Bus *bus) {
    Vr4300Result res = vr4300_step(cpu, bus);
    if (res == VR4300_EXCEPTION)
        vr4300_take_exception(cpu);
    return res;
}

/* ---- reset and NMI (6.4.4-6.4.6, Figure 6-16) ------------------------------ */

void vr4300_cold_reset(Vr4300 *cpu, unsigned ec) {
    vr4300_reset(cpu);
    cpu->mmu = 1;
    cpu->cp0_status = VR4300_STATUS_ERL | VR4300_STATUS_BEV; /* TS = SR = RP = 0 */
    cpu->cp0_random = 31;
    cpu->cp0_wired = 0;
    cpu->cp0_config = ((uint32_t)(ec & 7u) << 28) | VR4300_CONFIG_BE | VR4300_CONFIG_FIXED; /* EP = 0 */
    /* Imp = 0x0B (5.4.5). Rev is not given by the manual. NOT FROM THE MANUAL:
       0x22, which hardware reads (nemu64-test accepts 0x0B22 or 0x0B10). */
    cpu->cp0_prid = 0x0B22u;
    vr4300_set_pc(cpu, VR4300_VECTOR_RESET);
}

/* Address to resume at: the instruction at pc, or the branch before it when
   pc is a delay slot (6.3.12; no BD indication for ErrorEPC). */
static uint64_t restart_pc(const Vr4300 *cpu) {
    return cpu->next_in_delay_slot ? addr_wrap(cpu, cpu->pc - 4) : cpu->pc;
}

static void reset_like(Vr4300 *cpu, int save_pc) {
    if (save_pc)
        cpu->cp0_errorepc = restart_pc(cpu);
    cpu->cp0_status &= ~VR4300_STATUS_TS;
    cpu->cp0_status |= VR4300_STATUS_ERL | VR4300_STATUS_SR | VR4300_STATUS_BEV;
    vr4300_set_pc(cpu, VR4300_VECTOR_RESET);
}

void vr4300_soft_reset(Vr4300 *cpu) {
    cpu->cp0_status &= ~VR4300_STATUS_RP;
    reset_like(cpu, !(cpu->cp0_status & VR4300_STATUS_ERL));
}

void vr4300_nmi(Vr4300 *cpu) {
    reset_like(cpu, 1);
}
