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
 * NOT FROM THE MANUAL. The manual states only that the result is undefined when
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
        if (b32 == 0)
            divide_by_zero(a32, 1, 0xFFFFFFFFu, 0x80000000u, &q, &r);
        else
            div_signed(a32, b32, 0xFFFFFFFFu, 0x80000000u, &q, &r);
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

static Vr4300Result mem_read(Vr4300 *cpu, uint64_t addr, unsigned size, uint64_t *out) {
    if (!cpu->bus || !cpu->bus->read || cpu->bus->read(cpu->bus->ctx, addr, size, out) != 0)
        return raise(cpu, VR4300_EXC_DBE); /* BadVAddr is not set for bus errors (p.164) */
    return VR4300_OK;
}

static Vr4300Result mem_write(Vr4300 *cpu, uint64_t addr, unsigned size, uint64_t val) {
    if (!cpu->bus || !cpu->bus->write ||
        cpu->bus->write(cpu->bus->ctx, addr, size, val & low_mask(8 * size)) != 0)
        return raise(cpu, VR4300_EXC_DBE);
    return VR4300_OK;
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
    uint64_t old = cpu->gpr[rt], m;
    unsigned k;

    switch (op) {
    case 0x20: /* LB */
        TRY(mem_read(cpu, vaddr, 1, &m));
        set_gpr(cpu, rt, ((m & 0xFF) ^ 0x80) - 0x80);
        return VR4300_OK;
    case 0x24: /* LBU */
        TRY(mem_read(cpu, vaddr, 1, &m));
        set_gpr(cpu, rt, m & 0xFF);
        return VR4300_OK;
    case 0x21: /* LH */
        if (vaddr & 1) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, 2, &m));
        set_gpr(cpu, rt, sext16((uint16_t)m));
        return VR4300_OK;
    case 0x25: /* LHU */
        if (vaddr & 1) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, 2, &m));
        set_gpr(cpu, rt, m & 0xFFFF);
        return VR4300_OK;
    case 0x23: /* LW */
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, 4, &m));
        set_gpr(cpu, rt, sext32((uint32_t)m));
        return VR4300_OK;
    case 0x27: /* LWU */
        REQUIRE_64BIT();
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, 4, &m));
        set_gpr(cpu, rt, m & 0xFFFFFFFFu);
        return VR4300_OK;
    case 0x37: /* LD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, 8, &m));
        set_gpr(cpu, rt, m);
        return VR4300_OK;
    case 0x30: /* LL */
        if (vaddr & 3) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, 4, &m));
        set_gpr(cpu, rt, sext32((uint32_t)m));
        cpu->ll_bit = 1;
        cpu->ll_addr = vaddr;
        return VR4300_OK;
    case 0x34: /* LLD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 0);
        TRY(mem_read(cpu, vaddr, 8, &m));
        set_gpr(cpu, rt, m);
        cpu->ll_bit = 1;
        cpu->ll_addr = vaddr;
        return VR4300_OK;
    case 0x22: { /* LWL: bytes vAddr..end of word -> high-order bytes of rt */
        k = (unsigned)(vaddr & 3);
        TRY(mem_read(cpu, vaddr, 4 - k, &m));
        uint32_t w = (uint32_t)(m << (8 * k)) | ((uint32_t)old & (uint32_t)low_mask(8 * k));
        set_gpr(cpu, rt, sext32(w));
        return VR4300_OK;
    }
    case 0x26: { /* LWR: start of word..vAddr -> low-order bytes of rt */
        k = (unsigned)(vaddr & 3);
        TRY(mem_read(cpu, vaddr - k, k + 1, &m));
        uint32_t w = ((uint32_t)old & ~(uint32_t)low_mask(8 * (k + 1))) | (uint32_t)m;
        set_gpr(cpu, rt, sext32(w)); /* 64-bit Operation line: (temp31)^32 || temp */
        return VR4300_OK;
    }
    case 0x1A: /* LDL */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        TRY(mem_read(cpu, vaddr, 8 - k, &m));
        set_gpr(cpu, rt, (m << (8 * k)) | (old & low_mask(8 * k)));
        return VR4300_OK;
    case 0x1B: /* LDR */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        TRY(mem_read(cpu, vaddr - k, k + 1, &m));
        set_gpr(cpu, rt, (old & ~low_mask(8 * (k + 1))) | m);
        return VR4300_OK;
    default:
        return VR4300_UNIMPLEMENTED;
    }
}

static Vr4300Result exec_store(Vr4300 *cpu, uint32_t instr) {
    unsigned op = OP(instr), rt = RT(instr);
    uint64_t vaddr = addr_wrap(cpu, cpu->gpr[RS(instr)] + sext16(IMM(instr)));
    uint64_t v = cpu->gpr[rt];
    unsigned k;

    switch (op) {
    case 0x28: return mem_write(cpu, vaddr, 1, v); /* SB */
    case 0x29: /* SH */
        if (vaddr & 1) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, 2, v);
    case 0x2B: /* SW */
        if (vaddr & 3) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, 4, v);
    case 0x3F: /* SD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 1);
        return mem_write(cpu, vaddr, 8, v);
    case 0x38: /* SC: store only if LLbit; rt <- LLbit */
        if (vaddr & 3) return addr_error(cpu, vaddr, 1); /* exception takes precedence */
        if (cpu->ll_bit)
            TRY(mem_write(cpu, vaddr, 4, v));
        set_gpr(cpu, rt, (uint64_t)(cpu->ll_bit != 0));
        return VR4300_OK;
    case 0x3C: /* SCD */
        REQUIRE_64BIT();
        if (vaddr & 7) return addr_error(cpu, vaddr, 1);
        if (cpu->ll_bit)
            TRY(mem_write(cpu, vaddr, 8, v));
        set_gpr(cpu, rt, (uint64_t)(cpu->ll_bit != 0));
        return VR4300_OK;
    case 0x2A: /* SWL: high-order bytes of rt -> vAddr..end of word */
        k = (unsigned)(vaddr & 3);
        return mem_write(cpu, vaddr, 4 - k, (uint32_t)v >> (8 * k));
    case 0x2E: /* SWR: low-order bytes of rt -> start of word..vAddr */
        k = (unsigned)(vaddr & 3);
        return mem_write(cpu, vaddr - k, k + 1, v);
    case 0x2C: /* SDL */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        return mem_write(cpu, vaddr, 8 - k, v >> (8 * k));
    case 0x2D: /* SDR */
        REQUIRE_64BIT();
        k = (unsigned)(vaddr & 7);
        return mem_write(cpu, vaddr - k, k + 1, v);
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
    case VR4300_CP0_BADVADDR: return cpu->bad_vaddr;
    case VR4300_CP0_STATUS:   return cpu->cp0_status;
    case VR4300_CP0_CAUSE:    return cpu->cp0_cause;
    case VR4300_CP0_EPC:      return cpu->cp0_epc;
    case VR4300_CP0_ERROREPC: return cpu->cp0_errorepc;
    default:                  return cpu->cp0_other[r];
    }
}

static void cp0_write(Vr4300 *cpu, unsigned r, uint64_t v) {
    switch (r) {
    case VR4300_CP0_BADVADDR: /* read-only (p.164) */
        break;
    case VR4300_CP0_STATUS: { /* TS read-only; RFU bits read as zero (pp.166-167) */
        uint32_t keep = cpu->cp0_status & VR4300_STATUS_TS;
        cpu->cp0_status = ((uint32_t)v & ~(VR4300_STATUS_TS | VR4300_STATUS_RFU)) | keep;
        break;
    }
    case VR4300_CP0_CAUSE: /* only IP1, IP0 writable (p.171) */
        cpu->cp0_cause = (cpu->cp0_cause & ~VR4300_CAUSE_IP_SW) | ((uint32_t)v & VR4300_CAUSE_IP_SW);
        break;
    case VR4300_CP0_EPC:      cpu->cp0_epc = v; break;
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
        return VR4300_UNIMPLEMENTED; /* TLBR/TLBWI/TLBWR/TLBP and phi codes */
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

Vr4300Result vr4300_step(Vr4300 *cpu, const Vr4300Bus *bus) {
    uint64_t cur = cpu->pc, saved_next = cpu->next_pc;
    int saved_next_ds = cpu->next_in_delay_slot;
    uint64_t word;

    cpu->in_delay_slot = saved_next_ds;
    cpu->bus = bus;

    /* Instruction fetch: must be word aligned (16.3, 6.4.7). */
    if (cur & 3) {
        cpu->bad_vaddr = cur;
        cpu->exc_code = VR4300_EXC_ADEL;
        return VR4300_EXCEPTION;
    }
    if (bus->read(bus->ctx, cur, 4, &word) != 0) {
        cpu->exc_code = VR4300_EXC_IBE;
        return VR4300_EXCEPTION;
    }

    cpu->cur_pc = cur;
    cpu->pc = saved_next;
    cpu->next_pc = addr_wrap(cpu, saved_next + 4);
    cpu->next_in_delay_slot = 0;

    Vr4300Result res = vr4300_execute(cpu, (uint32_t)word);
    if (res != VR4300_OK) {
        /* Leave the faulting instruction as the current one. */
        cpu->pc = cur;
        cpu->next_pc = saved_next;
        cpu->next_in_delay_slot = saved_next_ds;
    }
    return res;
}

/* ---- exception processing (6.4, Figure 6-14 p.201) ------------------------ */

void vr4300_take_exception(Vr4300 *cpu) {
    uint32_t cause = cpu->cp0_cause & ~(VR4300_CAUSE_EXC_MASK);
    cause |= (uint32_t)cpu->exc_code << VR4300_CAUSE_EXC_SHIFT;
    if (cpu->exc_code == VR4300_EXC_CPU)
        cause = (cause & ~VR4300_CAUSE_CE_MASK) | ((uint32_t)cpu->exc_ce << VR4300_CAUSE_CE_SHIFT);

    if (!(cpu->cp0_status & VR4300_STATUS_EXL)) {
        /* cpu->pc is the faulting instruction (see vr4300_step). */
        if (cpu->in_delay_slot) {
            cause |= VR4300_CAUSE_BD;
            cpu->cp0_epc = addr_wrap(cpu, cpu->pc - 4);
        } else {
            cause &= ~VR4300_CAUSE_BD;
            cpu->cp0_epc = cpu->pc;
        }
    }
    cpu->cp0_cause = cause;
    cpu->cp0_status |= VR4300_STATUS_EXL; /* Kernel mode, interrupts disabled */

    vr4300_set_pc(cpu, (cpu->cp0_status & VR4300_STATUS_BEV) ? VR4300_VECTOR_GENERAL_BEV
                                                             : VR4300_VECTOR_GENERAL);
}

Vr4300Result vr4300_step_and_handle(Vr4300 *cpu, const Vr4300Bus *bus) {
    Vr4300Result res = vr4300_step(cpu, bus);
    if (res == VR4300_EXCEPTION)
        vr4300_take_exception(cpu);
    return res;
}
