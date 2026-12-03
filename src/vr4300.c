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

/* Arithmetic right shift of a 32-bit value, for 0 <= s <= 31. */
static uint32_t sra32(uint32_t x, unsigned s) {
    uint32_t r = x >> s;
    if (x & 0x80000000u)
        r |= ~(0xFFFFFFFFu >> s);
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
 * This has NOT been verified against hardware.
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
static uint64_t addr_wrap(const Vr4300 *cpu, uint64_t a) {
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

#define REQUIRE_64BIT()                               \
    do {                                              \
        if (!vr4300_64bit_ops_enabled(cpu))           \
            return raise(cpu, VR4300_EXC_RI);         \
    } while (0)

static int kernel_mode(const Vr4300 *cpu) {
    uint32_t st = cpu->cp0_status;
    return ((st & VR4300_STATUS_KSU_MASK) == 0) ||
           (st & (VR4300_STATUS_EXL | VR4300_STATUS_ERL)) != 0;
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

static Vr4300Result exec_special(Vr4300 *cpu, uint32_t instr) {
    unsigned rs = RS(instr), rt = RT(instr), rd = RD(instr), sa = SA(instr);
    uint64_t a = cpu->gpr[rs], b = cpu->gpr[rt];
    uint32_t a32 = (uint32_t)a, b32 = (uint32_t)b;

    switch (FUNCT(instr)) {
    /* -- 32-bit shifts (pp.503-512) -- */
    case 0x00: /* SLL */
        set_gpr(cpu, rd, sext32(b32 << sa));
        return VR4300_OK;
    case 0x02: /* SRL */
        set_gpr(cpu, rd, sext32(b32 >> sa));
        return VR4300_OK;
    case 0x03: /* SRA: temp <- (GPR[rt]31)^s || GPR[rt]31...s */
        set_gpr(cpu, rd, sext32(sra32(b32, sa)));
        return VR4300_OK;
    case 0x04: /* SLLV */
        set_gpr(cpu, rd, sext32(b32 << (a & 31u)));
        return VR4300_OK;
    case 0x06: /* SRLV */
        set_gpr(cpu, rd, sext32(b32 >> (a & 31u)));
        return VR4300_OK;
    case 0x07: /* SRAV */
        set_gpr(cpu, rd, sext32(sra32(b32, (unsigned)(a & 31u))));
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
        uint64_t t = sext32(a32) * sext32(b32); /* exact: |product| < 2^63 */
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
            /* Appendix B.1.6 (p.631), VR4300 row: Lo = 0x7FFFFFFF if the
               dividend >= 0, 0x80000001 if < 0; Hi = dividend. */
            q = (a32 & 0x80000000u) ? 0x80000001u : 0x7FFFFFFFu;
            r = a32;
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
        cpu->bad_vaddr = va;
        return raise(cpu, store ? VR4300_EXC_ADES : VR4300_EXC_ADEL);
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

static void tlb_write(Vr4300 *cpu, unsigned i) { /* TLBWI / TLBWR (pp.534-535) */
    Vr4300TlbEntry *e = &cpu->tlb[i & 31u];
    e->mask = cpu->cp0_pagemask;
    e->hi = cpu->cp0_entryhi & ~(uint64_t)cpu->cp0_pagemask;
    e->lo0 = cpu->cp0_entrylo0 & ~1u;
    e->lo1 = cpu->cp0_entrylo1 & ~1u;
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
        uint64_t m = VPN2_MASK & ~(uint64_t)e->mask; /* R is not compared */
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

static Vr4300Result bus_read(Vr4300 *cpu, uint64_t pa, unsigned size, uint64_t *out) {
    if (!cpu->bus || !cpu->bus->read || cpu->bus->read(cpu->bus->ctx, pa, size, out) != 0)
        return raise(cpu, VR4300_EXC_DBE); /* BadVAddr is not set for bus errors (p.164) */
    return VR4300_OK;
}

static Vr4300Result bus_write(Vr4300 *cpu, uint64_t pa, unsigned size, uint64_t val) {
    if (!cpu->bus || !cpu->bus->write ||
        cpu->bus->write(cpu->bus->ctx, pa, size, val & low_mask(8 * size)) != 0)
        return raise(cpu, VR4300_EXC_DBE);
    return VR4300_OK;
}

/*
 * Translate the effective address ea of a load/store, then apply the Watch
 * check (6.4.17): physical address bits 31:3 equal WatchLo.PAddr0 with R (load)
 * or W (store) set. The Watch exception is not taken while EXL = 1.
 */
static Vr4300Result data_translate(Vr4300 *cpu, uint64_t ea, int store, uint64_t *pa) {
    if (vr4300_translate(cpu, ea, store ? VR4300_ACCESS_STORE : VR4300_ACCESS_LOAD, pa) != VR4300_OK)
        return VR4300_EXCEPTION;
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
    cpu->bad_vaddr = vaddr;
    return raise(cpu, store ? VR4300_EXC_ADES : VR4300_EXC_ADEL);
}

#define TRY(expr)                              \
    do {                                       \
        Vr4300Result r_ = (expr);              \
        if (r_ != VR4300_OK)                   \
            return r_;                         \
    } while (0)

static Vr4300Result exec_load(Vr4300 *cpu, uint32_t instr) {
    unsigned op = OP(instr), rt = RT(instr);
    uint64_t vaddr = addr_wrap(cpu, cpu->gpr[RS(instr)] + sext16(IMM(instr)));
    uint64_t old = cpu->gpr[rt], m, pa;
    unsigned k;

    switch (op) {
    case 0x20: /* LB */
        TRY(mem_read(cpu, vaddr, vaddr, 1, &m));
        set_gpr(cpu, rt, ((m & 0xFF) ^ 0x80) - 0x80);
        return VR4300_OK;
    case 0x24: /* LBU */
        TRY(mem_read(cpu, vaddr, vaddr, 1, &m));
        set_gpr(cpu, rt, m & 0xFF);
        return VR4300_OK;
    case 0x21: /* LH */
        if (vaddr & 1) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr, 2, &m));
        set_gpr(cpu, rt, sext16((uint16_t)m));
        return VR4300_OK;
    case 0x25: /* LHU */
        if (vaddr & 1) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr, 2, &m));
        set_gpr(cpu, rt, m & 0xFFFF);
        return VR4300_OK;
    case 0x23: /* LW */
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr, 4, &m));
        set_gpr(cpu, rt, sext32((uint32_t)m));
        return VR4300_OK;
    case 0x27: /* LWU */
        REQUIRE_64BIT();
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, vaddr, 4, &m));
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
        TRY(bus_read(cpu, pa, 4, &m));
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
        k = (unsigned)(vaddr & 3);
        TRY(mem_read(cpu, vaddr, vaddr, 4 - k, &m));
        uint32_t w = (uint32_t)(m << (8 * k)) | ((uint32_t)old & (uint32_t)low_mask(8 * k));
        set_gpr(cpu, rt, sext32(w));
        return VR4300_OK;
    }
    case 0x26: { /* LWR: start of word..vAddr -> low-order bytes of rt */
        k = (unsigned)(vaddr & 3);
        TRY(mem_read(cpu, vaddr, vaddr - k, k + 1, &m));
        uint32_t w = ((uint32_t)old & ~(uint32_t)low_mask(8 * (k + 1))) | (uint32_t)m;
        set_gpr(cpu, rt, sext32(w)); /* 64-bit Operation line: (temp31)^32 || temp */
        return VR4300_OK;
    }
    case 0x1A: /* LDL */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        TRY(mem_read(cpu, vaddr, vaddr, 8 - k, &m));
        set_gpr(cpu, rt, (m << (8 * k)) | (old & low_mask(8 * k)));
        return VR4300_OK;
    case 0x1B: /* LDR */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        TRY(mem_read(cpu, vaddr, vaddr - k, k + 1, &m));
        set_gpr(cpu, rt, (old & ~low_mask(8 * (k + 1))) | m);
        return VR4300_OK;
    default:
        return VR4300_UNIMPLEMENTED;
    }
}

static Vr4300Result exec_store(Vr4300 *cpu, uint32_t instr) {
    unsigned op = OP(instr), rt = RT(instr);
    uint64_t vaddr = addr_wrap(cpu, cpu->gpr[RS(instr)] + sext16(IMM(instr)));
    uint64_t v = cpu->gpr[rt], pa;
    unsigned k;

    switch (op) {
    case 0x28: return mem_write(cpu, vaddr, vaddr, 1, v); /* SB */
    case 0x29: /* SH */
        if (vaddr & 1) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr, 2, v);
    case 0x2B: /* SW */
        if (vaddr & 3) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr, 4, v);
    case 0x3F: /* SD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, vaddr, 8, v);
    case 0x38: /* SC: store only if LLbit; rt <- LLbit */
        if (vaddr & 3) return addr_error(cpu, vaddr, 1); /* exception takes precedence */
        TRY(data_translate(cpu, vaddr, 1, &pa)); /* AddressTranslation precedes "if LLbit" */
        if (cpu->ll_bit)
            TRY(bus_write(cpu, pa, 4, v));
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
        k = (unsigned)(vaddr & 3);
        return mem_write(cpu, vaddr, vaddr, 4 - k, (uint32_t)v >> (8 * k));
    case 0x2E: /* SWR: low-order bytes of rt -> start of word..vAddr */
        k = (unsigned)(vaddr & 3);
        return mem_write(cpu, vaddr, vaddr - k, k + 1, v);
    case 0x2C: /* SDL */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        return mem_write(cpu, vaddr, vaddr, 8 - k, v >> (8 * k));
    case 0x2D: /* SDR */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        return mem_write(cpu, vaddr, vaddr - k, k + 1, v);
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
    default:                  return cpu->cp0_other[r];
    }
}

/* Register formats: sections 5.4.1-5.4.7, 6.3.1-6.3.12. Bits shown as "0"
   (RFU) read as zero; read-only registers ignore writes. */
static void cp0_write(Vr4300 *cpu, unsigned r, uint64_t v) {
    uint32_t v32 = (uint32_t)v;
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
    default:                  cpu->cp0_other[r] = v; break;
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
    return raise(cpu, VR4300_EXC_RI); /* gamma: reserved rs codes */
}

Vr4300Result vr4300_execute(Vr4300 *cpu, uint32_t instr) {
    unsigned rs = RS(instr), rt = RT(instr);
    uint64_t a = cpu->gpr[rs];
    uint16_t imm = IMM(instr);
    Vr4300Result res;

    switch (OP(instr)) {
    case 0x00:
        res = exec_special(cpu, instr);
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
    case 0x2F: /* CACHE: caches are not emulated; only the CP0 usability check */
        if (!cp0_usable(cpu)) {
            cpu->exc_ce = 0;
            res = raise(cpu, VR4300_EXC_CPU);
        } else {
            res = VR4300_OK;
        }
        break;
    /* Opcodes marked reserved in Figure 16-1 (p.544). */
    case 0x13: case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x33: case 0x3B:
        res = raise(cpu, VR4300_EXC_RI);
        break;
    default:
        /* COP1/COP2 and LWCz/SWCz/LDCz/SDCz: coprocessor (FPU) work, not integer. */
        res = VR4300_UNIMPLEMENTED;
        break;
    }
    return res;
}

static Vr4300Result step_instruction(Vr4300 *cpu, const Vr4300Bus *bus) {
    uint64_t cur = cpu->pc, saved_next = cpu->next_pc, pa;
    int saved_next_ds = cpu->next_in_delay_slot;
    uint64_t word;

    cpu->in_delay_slot = saved_next_ds;
    cpu->bus = bus;

    /* Interrupts are sampled at the instruction boundary (6.4.18): the
       instruction at pc is not executed and EPC will point at it. */
    if (interrupt_pending(cpu))
        return raise(cpu, VR4300_EXC_INT);

    /* Instruction fetch: must be word aligned (16.3, 6.4.7), then translated. */
    if (cur & 3) {
        cpu->bad_vaddr = cur;
        return raise(cpu, VR4300_EXC_ADEL);
    }
    if (vr4300_translate(cpu, cur, VR4300_ACCESS_FETCH, &pa) != VR4300_OK)
        return VR4300_EXCEPTION;
    if (bus->read(bus->ctx, pa, 4, &word) != 0)
        return raise(cpu, VR4300_EXC_IBE);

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
        cpu->cp0_random = (cpu->cp0_random <= cpu->cp0_wired) ? 31u : cpu->cp0_random - 1;
    }
    return res;
}

Vr4300Result vr4300_step(Vr4300 *cpu, const Vr4300Bus *bus) {
    Vr4300Result res = step_instruction(cpu, bus);
    vr4300_add_pclocks(cpu, 1); /* timing model: one PClock per step */
    return res;
}

/* ---- exception processing (6.4, Figures 6-14 and 6-15) --------------------- */

void vr4300_take_exception(Vr4300 *cpu) {
    uint32_t cause = cpu->cp0_cause & ~(VR4300_CAUSE_EXC_MASK);
    int exl_was_set = (cpu->cp0_status & VR4300_STATUS_EXL) != 0;
    int wide = vr4300_64bit_addressing(cpu); /* mode of the faulting reference */
    uint64_t offset = 0x180;

    cause |= (uint32_t)cpu->exc_code << VR4300_CAUSE_EXC_SHIFT;
    if (cpu->exc_code == VR4300_EXC_CPU)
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
    cpu->cp0_prid = 0x0B00u; /* Imp = 0x0B (5.4.5); Rev not given by the manual */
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
