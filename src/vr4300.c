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
    default:
        return VR4300_UNIMPLEMENTED; /* traps (group 3), reserved codes */
    }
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

    /* -- 64-bit constant shifts (pp.423, 425, 426, 428, 429, 431) -- */
    case 0x38: REQUIRE_64BIT(); set_gpr(cpu, rd, b << sa); return VR4300_OK;                 /* DSLL   */
    case 0x3A: REQUIRE_64BIT(); set_gpr(cpu, rd, b >> sa); return VR4300_OK;                 /* DSRL   */
    case 0x3B: REQUIRE_64BIT(); set_gpr(cpu, rd, sra64(b, sa)); return VR4300_OK;            /* DSRA   */
    case 0x3C: REQUIRE_64BIT(); set_gpr(cpu, rd, b << (32u + sa)); return VR4300_OK;         /* DSLL32 */
    case 0x3E: REQUIRE_64BIT(); set_gpr(cpu, rd, b >> (32u + sa)); return VR4300_OK;         /* DSRL32 */
    case 0x3F: REQUIRE_64BIT(); set_gpr(cpu, rd, sra64(b, 32u + sa)); return VR4300_OK;      /* DSRA32 */

    default:
        /* SYSCALL, BREAK, SYNC, traps, reserved codes: later groups. */
        return VR4300_UNIMPLEMENTED;
    }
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
    default:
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
