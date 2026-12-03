/*
 * FPU (CP1) tests: Chapters 7, 8 and 17.
 *
 * Expected values come from the manual's rules: IEEE754 rounding as defined
 * in Table 7-3, default results (Table 8-1), flushed values (Table 7-2),
 * Cause/Enable/Flag behaviour and unimplemented-operation cases (7.2.4,
 * Table 8-2, 8.2.7, B.1.5), compare predicates (Table 17-2), and each
 * instruction's Operation section. Bit patterns of the operands and results
 * were worked out by hand from the formats of Figures 7-5 and 7-6.
 */
#include "testmem.h"

static Vr4300 cpu;

#define S 16u
#define D 17u
#define W 20u
#define L 21u

static uint32_t cop1(unsigned fmt, unsigned ft, unsigned fs, unsigned fd, unsigned funct) {
    return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct;
}
#define MFC1(rt, fs)  cop1(0, rt, fs, 0, 0)
#define DMFC1(rt, fs) cop1(1, rt, fs, 0, 0)
#define CFC1(rt, fs)  cop1(2, rt, fs, 0, 0)
#define MTC1(rt, fs)  cop1(4, rt, fs, 0, 0)
#define DMTC1(rt, fs) cop1(5, rt, fs, 0, 0)
#define CTC1(rt, fs)  cop1(6, rt, fs, 0, 0)
#define BC1(code, off) ((0x11u << 26) | (8u << 21) | ((code) << 16) | (off))
#define BC1F(off)  BC1(0u, off)
#define BC1T(off)  BC1(1u, off)
#define BC1FL(off) BC1(2u, off)
#define BC1TL(off) BC1(3u, off)
#define LWC1(ft, base, off) enc_i(0x31, base, ft, off)
#define LDC1(ft, base, off) enc_i(0x35, base, ft, off)
#define SWC1(ft, base, off) enc_i(0x39, base, ft, off)
#define SDC1(ft, base, off) enc_i(0x3D, base, ft, off)

enum { F_ADD = 0, F_SUB = 1, F_MUL = 2, F_DIV = 3, F_SQRT = 4, F_ABS = 5, F_MOV = 6, F_NEG = 7,
       F_ROUND_L = 8, F_TRUNC_L = 9, F_CEIL_L = 10, F_FLOOR_L = 11,
       F_ROUND_W = 12, F_TRUNC_W = 13, F_CEIL_W = 14, F_FLOOR_W = 15,
       F_CVT_S = 32, F_CVT_D = 33, F_CVT_W = 36, F_CVT_L = 37, F_C = 48 };

#define I_ VR4300_FPX_I
#define U_ VR4300_FPX_U
#define O_ VR4300_FPX_O
#define Z_ VR4300_FPX_Z
#define V_ VR4300_FPX_V
#define E_ VR4300_FPX_E

enum { RN = 0, RZ = 1, RP = 2, RM = 3 };

/* single */
#define S_ONE   0x3F800000u
#define S_TWO   0x40000000u
#define S_THREE 0x40400000u
#define S_HALF  0x3F000000u
#define S_MONE  0xBF800000u
#define S_ZERO  0x00000000u
#define S_NZERO 0x80000000u
#define S_INF   0x7F800000u
#define S_NINF  0xFF800000u
#define S_MAX   0x7F7FFFFFu
#define S_MIN   0x00800000u /* 2^-126, smallest normal */
#define S_DEN   0x00000001u /* denormalized */
#define S_QNAN  0x7F800001u /* fraction MSB clear: quiet (7.3) */
#define S_SNAN  0x7FC00000u /* fraction MSB set: signaling */
/* double */
#define D_ONE   0x3FF0000000000000ull
#define D_TWO   0x4000000000000000ull
#define D_THREE 0x4008000000000000ull
#define D_HALF  0x3FE0000000000000ull
#define D_INF   0x7FF0000000000000ull
#define D_MAX   0x7FEFFFFFFFFFFFFFull
#define D_MIN   0x0010000000000000ull
#define D_DEN   0x0000000000000001ull
#define D_QNAN  0x7FF0000000000001ull
#define D_SNAN  0x7FF8000000000000ull

static void setup(uint32_t status) {
    vr4300_reset(&cpu);
    cpu.cp0_status = status | VR4300_STATUS_CU1;
    cpu.fcr31 = 0;
}

/* Put values in FPRs following the register layout of Figure 7-1, on the
   physical registers cpu.fgr[] (see vr4300.c): with FR = 0 an odd 32-bit
   FGR is the high half of the even register. History: until the hardware
   register model, fgr[] held the 32-bit FGRs themselves with FR = 0. */
static void set_s(unsigned r, uint32_t v) {
    if ((cpu.cp0_status & VR4300_STATUS_FR) || !(r & 1u))
        cpu.fgr[r] = (cpu.fgr[r] & ~0xFFFFFFFFull) | v;
    else
        cpu.fgr[r & ~1u] = (cpu.fgr[r & ~1u] & 0xFFFFFFFFull) | ((uint64_t)v << 32);
}
static void set_d(unsigned r, uint64_t v) {
    cpu.fgr[(cpu.cp0_status & VR4300_STATUS_FR) ? r : r & ~1u] = v;
}
static uint32_t get_s(unsigned r) {
    if ((cpu.cp0_status & VR4300_STATUS_FR) || !(r & 1u))
        return (uint32_t)cpu.fgr[r];
    return (uint32_t)(cpu.fgr[r & ~1u] >> 32);
}
static uint64_t get_d(unsigned r) {
    return cpu.fgr[(cpu.cp0_status & VR4300_STATUS_FR) ? r : r & ~1u];
}

static unsigned cause(void) { return (cpu.fcr31 >> VR4300_FCR31_CAUSE_SHIFT) & 0x3Fu; }
static unsigned flags(void) { return (cpu.fcr31 >> VR4300_FCR31_FLAG_SHIFT) & 0x1Fu; }
static void set_rm(unsigned rm) { cpu.fcr31 = (cpu.fcr31 & ~3u) | rm; }
static void enable(unsigned x) { cpu.fcr31 |= x << VR4300_FCR31_ENABLE_SHIFT; }

#define SENT_S 0x5EEDF00Du
#define SENT_D 0x5EEDF00D5EEDF00Dull

/* fd(f0) <- op(fs = f2, ft = f4), single. Returns f0. Checks cause. */
static uint32_t op_s(unsigned funct, uint32_t a, uint32_t b, unsigned rm, unsigned exp_cause) {
    setup(ST_KERNEL);
    set_rm(rm);
    set_s(2, a);
    set_s(4, b);
    set_s(0, SENT_S);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, funct)), VR4300_OK);
    CHECK_EQ(cause(), exp_cause);
    CHECK_EQ(flags(), exp_cause & 0x1Fu);
    return get_s(0);
}

static uint64_t op_d(unsigned funct, uint64_t a, uint64_t b, unsigned rm, unsigned exp_cause) {
    setup(ST_KERNEL);
    set_rm(rm);
    set_d(2, a);
    set_d(4, b);
    set_d(0, SENT_D);
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 4, 2, 0, funct)), VR4300_OK);
    CHECK_EQ(cause(), exp_cause);
    CHECK_EQ(flags(), exp_cause & 0x1Fu);
    return get_d(0);
}

/* Expect a Floating-Point exception with the given Cause; fd untouched. */
static void trap_s(uint32_t fcr31, unsigned fmt, unsigned funct, uint64_t a, uint64_t b, unsigned exp_cause) {
    setup(ST_KERNEL);
    cpu.fcr31 = fcr31;
    if (fmt == D || fmt == L) { /* 64-bit operand formats */
        set_d(2, a);
        set_d(4, b);
        set_d(0, SENT_D);
    } else {
        set_s(2, (uint32_t)a);
        set_s(4, (uint32_t)b);
        set_s(0, SENT_S);
    }
    CHECK_EQ(vr4300_execute(&cpu, cop1(fmt, 4, 2, 0, funct)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_FPE);
    CHECK_EQ(cause(), exp_cause);
    CHECK_EQ(flags(), (fcr31 >> VR4300_FCR31_FLAG_SHIFT) & 0x1Fu); /* Flags unchanged */
    if (fmt == D || fmt == L)
        CHECK_EQ(get_d(0), SENT_D);
    else
        CHECK_EQ(get_s(0), SENT_S);
}

/* Quiet NaN per 7.3: exponent all ones, fraction nonzero with MSB clear. */
static int is_qnan_s(uint32_t b) {
    return (b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu) && !(b & 0x400000u);
}
static int is_qnan_d(uint64_t b) {
    return (b & D_INF) == D_INF && (b & 0xFFFFFFFFFFFFFull) && !(b & (1ull << 51));
}

/* ---- transfers, loads, stores --------------------------------------------- */

static void test_mtc1_mfc1(void) { /* pp.594, 596, 582-583 */
    setup(ST_KERNEL);
    cpu.gpr[1] = 0x0123456789ABCDEFull;
    CHECK_EQ(vr4300_execute(&cpu, MTC1(1, 5)), VR4300_OK);
    CHECK_EQ(get_s(5), 0x89ABCDEFu);
    CHECK_EQ(vr4300_execute(&cpu, MFC1(2, 5)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFFFFFFFF89ABCDEFull); /* (data31)^32 || data */
    cpu.gpr[1] = 0x7FFFFFFF;
    CHECK_EQ(vr4300_execute(&cpu, MTC1(1, 6)), VR4300_OK);
    CHECK_EQ(vr4300_execute(&cpu, MFC1(2, 6)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x7FFFFFFF);
    CHECK_EQ(vr4300_execute(&cpu, MFC1(0, 6)), VR4300_OK);
    CHECK_EQ(cpu.gpr[0], 0);
    /* FR = 0: DMTC1/DMFC1 use the even/odd pair, high word in the odd FGR */
    cpu.gpr[1] = 0x0123456789ABCDEFull;
    CHECK_EQ(vr4300_execute(&cpu, DMTC1(1, 8)), VR4300_OK);
    CHECK_EQ(get_s(8), 0x89ABCDEFu);
    CHECK_EQ(get_s(9), 0x01234567u);
    CHECK_EQ(vr4300_execute(&cpu, MFC1(3, 9)), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 0x01234567u);
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(4, 8)), VR4300_OK);
    CHECK_EQ(cpu.gpr[4], 0x0123456789ABCDEFull);
    /* FR = 1: one 64-bit FGR each, odd numbers valid */
    setup(ST_KERNEL | VR4300_STATUS_FR);
    cpu.gpr[1] = 0xFEDCBA9876543210ull;
    CHECK_EQ(vr4300_execute(&cpu, DMTC1(1, 7)), VR4300_OK);
    CHECK_EQ(cpu.fgr[7], 0xFEDCBA9876543210ull);
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 7)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0xFEDCBA9876543210ull);
    CHECK_EQ(vr4300_execute(&cpu, MFC1(3, 7)), VR4300_OK); /* FGR[fs]31...0 */
    CHECK_EQ(cpu.gpr[3], 0x0000000076543210ull);
    cpu.gpr[1] = 0x11111111AAAAAAAAull;
    CHECK_EQ(vr4300_execute(&cpu, MTC1(1, 7)), VR4300_OK);
    CHECK_EQ((uint32_t)cpu.fgr[7], 0xAAAAAAAAu);
    /* DMFC1/DMTC1 are MIPS III: RI in 32-bit User/Supervisor, fine with UX */
    setup(ST_USER);
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    CHECK_EQ(vr4300_execute(&cpu, DMTC1(2, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
    setup(ST_SUPERVISOR);
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 0)), VR4300_EXCEPTION);
    setup(ST_USER | VR4300_STATUS_UX);
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 0)), VR4300_OK);
    setup(ST_USER);
    CHECK_EQ(vr4300_execute(&cpu, MFC1(2, 0)), VR4300_OK); /* MFC1 is fine */
}

static void test_fp_loads_stores(void) { /* pp.590-592, 603, 607 */
    setup(ST_KERNEL);
    tmem_reset(KSEG0);
    cpu.bus = &tbus;
    uint8_t bytes[8] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
    tmem_put_bytes(KSEG0 + 0x100, bytes, 8);
    cpu.gpr[1] = KSEG0 + 0x100;
    /* LWC1: big-endian word */
    CHECK_EQ(vr4300_execute(&cpu, LWC1(3, 1, 4)), VR4300_OK);
    CHECK_EQ(get_s(3), 0x89ABCDEFu);
    /* LDC1, FR = 0: FGR[ft+1] <- data63..32, FGR[ft] <- data31..0 */
    CHECK_EQ(vr4300_execute(&cpu, LDC1(4, 1, 0)), VR4300_OK);
    CHECK_EQ(get_s(5), 0x01234567u);
    CHECK_EQ(get_s(4), 0x89ABCDEFu);
    /* SWC1 / SDC1 */
    CHECK_EQ(vr4300_execute(&cpu, SWC1(3, 1, 8)), VR4300_OK);
    CHECK_EQ(tmem_peek64(KSEG0 + 0x108) >> 32, 0x89ABCDEFu);
    CHECK_EQ(vr4300_execute(&cpu, SDC1(4, 1, 0x10)), VR4300_OK);
    CHECK_EQ(tmem_peek64(KSEG0 + 0x110), 0x0123456789ABCDEFull);
    /* FR = 1: whole doubleword in one (odd) FGR */
    cpu.cp0_status |= VR4300_STATUS_FR;
    CHECK_EQ(vr4300_execute(&cpu, LDC1(7, 1, 0)), VR4300_OK);
    CHECK_EQ(cpu.fgr[7], 0x0123456789ABCDEFull);
    cpu.fgr[9] = 0xA1B2C3D4E5F60718ull;
    CHECK_EQ(vr4300_execute(&cpu, SDC1(9, 1, 0x18)), VR4300_OK);
    CHECK_EQ(tmem_peek64(KSEG0 + 0x118), 0xA1B2C3D4E5F60718ull);
    CHECK_EQ(vr4300_execute(&cpu, SWC1(9, 1, 0x20)), VR4300_OK); /* FGR[ft]31...0 */
    CHECK_EQ(tmem_peek64(KSEG0 + 0x120) >> 32, 0xE5F60718u);
    CHECK_EQ(vr4300_execute(&cpu, LWC1(11, 1, 0)), VR4300_OK);
    CHECK_EQ((uint32_t)cpu.fgr[11], 0x01234567u);
    /* Alignment: word / doubleword boundary (17.3) */
    cpu.fgr[12] = 0x77;
    CHECK_EQ(vr4300_execute(&cpu, LWC1(12, 1, 2)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADEL);
    CHECK_EQ(cpu.bad_vaddr, KSEG0 + 0x102);
    CHECK_EQ(cpu.fgr[12], 0x77);
    CHECK_EQ(vr4300_execute(&cpu, LDC1(12, 1, 4)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADEL);
    CHECK_EQ(vr4300_execute(&cpu, SWC1(12, 1, 1)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADES);
    CHECK_EQ(vr4300_execute(&cpu, SDC1(12, 1, 4)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_ADES);
    /* Loads/stores never touch FCR31 */
    cpu.fcr31 = 0x0001F07Cu; /* cause and flag bits, no enables */
    CHECK_EQ(vr4300_execute(&cpu, LWC1(3, 1, 0)), VR4300_OK);
    CHECK_EQ(cpu.fcr31, 0x0001F07Cu);
}

static void test_cp1_usability(void) { /* CU1, Coprocessor Unusable with CE = 1 */
    const uint32_t ops[] = { MFC1(1, 0), MTC1(1, 0), CFC1(1, 31), CTC1(0, 31), BC1T(1),
                             cop1(S, 0, 0, 0, F_ADD), cop1(D, 0, 0, 0, F_MOV),
                             LWC1(1, 0, 0), LDC1(1, 0, 0), SWC1(1, 0, 0), SDC1(1, 0, 0),
                             cop1(3, 0, 0, 0, 0) };
    for (unsigned i = 0; i < sizeof ops / sizeof ops[0]; i++) {
        vr4300_reset(&cpu);
        cpu.cp0_status = ST_KERNEL; /* Kernel mode does not make CP1 usable */
        CHECK_EQ(vr4300_execute(&cpu, ops[i]), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_CPU);
        CHECK_EQ(cpu.exc_ce, 1);
    }
    /* CpU has priority over RI (DMFC1 in 32-bit User) and address errors */
    vr4300_reset(&cpu);
    cpu.cp0_status = ST_USER;
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_CPU);
    vr4300_reset(&cpu);
    cpu.gpr[1] = 1;
    CHECK_EQ(vr4300_execute(&cpu, LWC1(1, 1, 0)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_CPU);
    /* CE reaches Cause through exception processing */
    tmem_reset(KSEG0);
    vr4300_reset(&cpu);
    cpu.bus = &tbus;
    vr4300_set_pc(&cpu, KSEG0 + 0x400);
    tmem_put32(KSEG0 + 0x400, MFC1(1, 0));
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ((cpu.cp0_cause & VR4300_CAUSE_EXC_MASK) >> VR4300_CAUSE_EXC_SHIFT, VR4300_EXC_CPU);
    CHECK_EQ((cpu.cp0_cause & VR4300_CAUSE_CE_MASK) >> VR4300_CAUSE_CE_SHIFT, 1);
}

static void test_cfc1_ctc1(void) { /* pp.571-572, Figure 7-2 */
    setup(ST_KERNEL);
    CHECK_EQ(vr4300_execute(&cpu, CFC1(1, 0)), VR4300_OK);
    /* FCR0 Imp. CONTRADICTS THE MANUAL (user-approved: follow hardware).
       Figure 7-4 gives 0x0B; hardware reads 0x0A (nemu64-test).
       History: expected 0x0B. */
    CHECK_EQ(cpu.gpr[1], 0x0A00);
    /* writable: FS, C, Cause, Enables, Flags, RM; bits 31:25 and 22:18 read 0 */
    cpu.gpr[2] = 0xFFFC0FFFu; /* no Cause bits set */
    CHECK_EQ(vr4300_execute(&cpu, CTC1(2, 31)), VR4300_OK);
    CHECK_EQ(cpu.fcr31, 0x01800FFFu);
    CHECK_EQ(vr4300_execute(&cpu, CFC1(3, 31)), VR4300_OK);
    CHECK_EQ(cpu.gpr[3], 0x01800FFFu);
    /* Cause bits without their Enables: no exception */
    cpu.gpr[2] = 0x0001F000u;
    CHECK_EQ(vr4300_execute(&cpu, CTC1(2, 31)), VR4300_OK);
    CHECK_EQ(cpu.fcr31, 0x0001F000u);
    /* Cause and Enable both set: register written, then the exception */
    cpu.gpr[2] = (Z_ << 12) | (Z_ << 7);
    CHECK_EQ(vr4300_execute(&cpu, CTC1(2, 31)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_FPE);
    CHECK_EQ(cpu.fcr31, (Z_ << 12) | (Z_ << 7));
    /* Cause E has no Enable bit and always raises the exception */
    setup(ST_KERNEL);
    cpu.gpr[2] = E_ << 12;
    CHECK_EQ(vr4300_execute(&cpu, CTC1(2, 31)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.exc_code, VR4300_EXC_FPE);
    /* All ones: masked value is stored, and E causes the exception */
    setup(ST_KERNEL);
    cpu.gpr[2] = ~0ull;
    CHECK_EQ(vr4300_execute(&cpu, CTC1(2, 31)), VR4300_EXCEPTION);
    CHECK_EQ(cpu.fcr31, VR4300_FCR31_WRITABLE);
    /* FCR0 is read-only */
    setup(ST_KERNEL);
    cpu.gpr[2] = 0;
    CHECK_EQ(vr4300_execute(&cpu, CTC1(2, 0)), VR4300_OK);
    CHECK_EQ(vr4300_execute(&cpu, CFC1(1, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[1] >> 8, 0x0A); /* history: 0x0B (manual), see above */
    /* Flags can be cleared by CTC1 */
    cpu.fcr31 = 0x7Cu;
    cpu.gpr[2] = 0;
    CHECK_EQ(vr4300_execute(&cpu, CTC1(2, 31)), VR4300_OK);
    CHECK_EQ(flags(), 0);
}

/* ---- arithmetic ------------------------------------------------------------ */

static void test_arith_exact(void) { /* pp.560, 581, 597, 605, 606 */
    CHECK_EQ(op_s(F_ADD, 0x3FC00000u, 0x40100000u, RN, 0), 0x40700000u); /* 1.5 + 2.25 = 3.75 */
    CHECK_EQ(op_s(F_SUB, S_THREE, S_ONE, RN, 0), S_TWO);
    CHECK_EQ(op_s(F_SUB, S_ONE, S_THREE, RN, 0), 0xC0000000u);           /* fs - ft */
    CHECK_EQ(op_s(F_MUL, 0x3FC00000u, S_TWO, RN, 0), S_THREE);
    CHECK_EQ(op_s(F_DIV, S_THREE, S_TWO, RN, 0), 0x3FC00000u);           /* fs / ft */
    CHECK_EQ(op_s(F_SQRT, 0x40800000u, 0, RN, 0), S_TWO);                /* sqrt 4 */
    CHECK_EQ(op_s(F_SQRT, S_ZERO, 0, RN, 0), S_ZERO);
    CHECK_EQ(op_s(F_SQRT, S_NZERO, 0, RN, 0), S_NZERO);                  /* sqrt(-0) = -0 */
    CHECK_EQ(op_s(F_SQRT, S_INF, 0, RN, 0), S_INF);
    CHECK_EQ(op_d(F_ADD, 0x3FF8000000000000ull, 0x4002000000000000ull, RN, 0), 0x400E000000000000ull);
    CHECK_EQ(op_d(F_SUB, D_ONE, D_THREE, RN, 0), 0xC000000000000000ull);
    CHECK_EQ(op_d(F_MUL, 0x3FF8000000000000ull, D_TWO, RN, 0), D_THREE);
    CHECK_EQ(op_d(F_DIV, D_THREE, D_TWO, RN, 0), 0x3FF8000000000000ull);
    CHECK_EQ(op_d(F_SQRT, 0x4010000000000000ull, 0, RN, 0), D_TWO);
    /* Signed zeros (IEEE754): x - x is +0, except -0 in RM */
    CHECK_EQ(op_s(F_SUB, S_ONE, S_ONE, RN, 0), S_ZERO);
    CHECK_EQ(op_s(F_SUB, S_ONE, S_ONE, RZ, 0), S_ZERO);
    CHECK_EQ(op_s(F_SUB, S_ONE, S_ONE, RP, 0), S_ZERO);
    CHECK_EQ(op_s(F_SUB, S_ONE, S_ONE, RM, 0), S_NZERO);
    CHECK_EQ(op_s(F_ADD, S_NZERO, S_NZERO, RN, 0), S_NZERO);
    CHECK_EQ(op_s(F_MUL, S_NZERO, S_TWO, RN, 0), S_NZERO);
    /* Infinity arithmetic that is exact */
    CHECK_EQ(op_s(F_ADD, S_INF, S_ONE, RN, 0), S_INF);
    CHECK_EQ(op_s(F_MUL, S_NINF, S_TWO, RN, 0), S_NINF);
    CHECK_EQ(op_s(F_DIV, S_ONE, S_INF, RN, 0), S_ZERO);
    CHECK_EQ(op_d(F_ADD, D_INF, D_INF, RN, 0), D_INF);
    /* fd may equal a source */
    setup(ST_KERNEL);
    set_s(2, S_ONE);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 2, 2, 2, F_ADD)), VR4300_OK);
    CHECK_EQ(get_s(2), S_TWO);
}

static void test_rounding_modes(void) { /* Table 7-3 */
    /* 1 + 2^-24: exactly halfway between 1 and 1 + 2^-23 */
    CHECK_EQ(op_s(F_ADD, S_ONE, 0x33800000u, RN, I_), 0x3F800000u); /* tie: even */
    CHECK_EQ(op_s(F_ADD, S_ONE, 0x33800000u, RZ, I_), 0x3F800000u);
    CHECK_EQ(op_s(F_ADD, S_ONE, 0x33800000u, RP, I_), 0x3F800001u);
    CHECK_EQ(op_s(F_ADD, S_ONE, 0x33800000u, RM, I_), 0x3F800000u);
    CHECK_EQ(op_s(F_SUB, S_MONE, 0x33800000u, RN, I_), 0xBF800000u);
    CHECK_EQ(op_s(F_SUB, S_MONE, 0x33800000u, RZ, I_), 0xBF800000u);
    CHECK_EQ(op_s(F_SUB, S_MONE, 0x33800000u, RP, I_), 0xBF800000u);
    CHECK_EQ(op_s(F_SUB, S_MONE, 0x33800000u, RM, I_), 0xBF800001u);
    /* (1 + 2^-23) + 2^-24: halfway, odd below -> RN rounds up to even */
    CHECK_EQ(op_s(F_ADD, 0x3F800001u, 0x33800000u, RN, I_), 0x3F800002u);
    /* 1/3 */
    CHECK_EQ(op_s(F_DIV, S_ONE, S_THREE, RN, I_), 0x3EAAAAABu);
    CHECK_EQ(op_s(F_DIV, S_ONE, S_THREE, RZ, I_), 0x3EAAAAAAu);
    CHECK_EQ(op_s(F_DIV, S_ONE, S_THREE, RP, I_), 0x3EAAAAABu);
    CHECK_EQ(op_s(F_DIV, S_ONE, S_THREE, RM, I_), 0x3EAAAAAAu);
    CHECK_EQ(op_s(F_DIV, S_MONE, S_THREE, RP, I_), 0xBEAAAAAAu);
    CHECK_EQ(op_s(F_DIV, S_MONE, S_THREE, RM, I_), 0xBEAAAAABu);
    CHECK_EQ(op_d(F_DIV, D_ONE, D_THREE, RN, I_), 0x3FD5555555555555ull);
    CHECK_EQ(op_d(F_DIV, D_ONE, D_THREE, RZ, I_), 0x3FD5555555555555ull);
    CHECK_EQ(op_d(F_DIV, D_ONE, D_THREE, RP, I_), 0x3FD5555555555556ull);
    CHECK_EQ(op_d(F_DIV, D_ONE, D_THREE, RM, I_), 0x3FD5555555555555ull);
    /* sqrt 2 = 1.0110101000001001111001100110011...b */
    CHECK_EQ(op_s(F_SQRT, S_TWO, 0, RN, I_), 0x3FB504F3u);
    CHECK_EQ(op_s(F_SQRT, S_TWO, 0, RZ, I_), 0x3FB504F3u);
    CHECK_EQ(op_s(F_SQRT, S_TWO, 0, RP, I_), 0x3FB504F4u);
    /* MUL: (1 + 2^-23)^2 = 1 + 2^-22 + 2^-46 */
    CHECK_EQ(op_s(F_MUL, 0x3F800001u, 0x3F800001u, RN, I_), 0x3F800002u);
    CHECK_EQ(op_s(F_MUL, 0x3F800001u, 0x3F800001u, RP, I_), 0x3F800003u);
}

static void test_default_results(void) { /* Table 8-1, Table 8-2 (exceptions disabled) */
    /* Division by zero: properly signed infinity */
    CHECK_EQ(op_s(F_DIV, S_ONE, S_ZERO, RN, Z_), S_INF);
    CHECK_EQ(op_s(F_DIV, S_MONE, S_ZERO, RN, Z_), S_NINF);
    CHECK_EQ(op_s(F_DIV, S_ONE, S_NZERO, RN, Z_), S_NINF);
    CHECK_EQ(op_d(F_DIV, D_ONE, 0, RN, Z_), D_INF);
    /* Invalid: 0/0, inf - inf, 0 * inf, inf / inf, sqrt(negative): Q-NaN */
    CHECK_EQ(is_qnan_s(op_s(F_DIV, S_ZERO, S_ZERO, RN, V_)), 1);
    CHECK_EQ(is_qnan_s(op_s(F_SUB, S_INF, S_INF, RN, V_)), 1);
    CHECK_EQ(is_qnan_s(op_s(F_ADD, S_INF, S_NINF, RN, V_)), 1);
    CHECK_EQ(is_qnan_s(op_s(F_MUL, S_ZERO, S_INF, RN, V_)), 1);
    CHECK_EQ(is_qnan_s(op_s(F_DIV, S_INF, S_NINF, RN, V_)), 1);
    CHECK_EQ(is_qnan_s(op_s(F_SQRT, S_MONE, 0, RN, V_)), 1);
    CHECK_EQ(is_qnan_d(op_d(F_DIV, 0, 0, RN, V_)), 1);
    CHECK_EQ(is_qnan_d(op_d(F_SQRT, 0xBFF0000000000000ull, 0, RN, V_)), 1);
    /* Overflow: O and I; result by rounding mode */
    CHECK_EQ(op_s(F_MUL, S_MAX, S_TWO, RN, O_ | I_), S_INF);
    CHECK_EQ(op_s(F_MUL, S_MAX, S_TWO, RZ, O_ | I_), S_MAX);
    CHECK_EQ(op_s(F_MUL, S_MAX, S_TWO, RP, O_ | I_), S_INF);
    CHECK_EQ(op_s(F_MUL, S_MAX, S_TWO, RM, O_ | I_), S_MAX);
    CHECK_EQ(op_s(F_MUL, S_MAX | 0x80000000u, S_TWO, RN, O_ | I_), S_NINF);
    CHECK_EQ(op_s(F_MUL, S_MAX | 0x80000000u, S_TWO, RZ, O_ | I_), S_MAX | 0x80000000u);
    CHECK_EQ(op_s(F_MUL, S_MAX | 0x80000000u, S_TWO, RP, O_ | I_), S_MAX | 0x80000000u);
    CHECK_EQ(op_s(F_MUL, S_MAX | 0x80000000u, S_TWO, RM, O_ | I_), S_NINF);
    CHECK_EQ(op_s(F_ADD, S_MAX, S_MAX, RN, O_ | I_), S_INF);
    CHECK_EQ(op_d(F_MUL, D_MAX, D_TWO, RN, O_ | I_), D_INF);
    CHECK_EQ(op_d(F_MUL, D_MAX, D_TWO, RZ, O_ | I_), D_MAX);
    /* Flags accumulate; Cause reflects only the last operation */
    setup(ST_KERNEL);
    set_s(2, S_ONE);
    set_s(4, S_ZERO);
    set_s(6, S_THREE);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_DIV)), VR4300_OK); /* Z */
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 6, 2, 0, F_DIV)), VR4300_OK); /* I */
    CHECK_EQ(cause(), I_);
    CHECK_EQ(flags(), Z_ | I_);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 2, 2, 0, F_ADD)), VR4300_OK); /* exact */
    CHECK_EQ(cause(), 0);
    CHECK_EQ(flags(), Z_ | I_);
}

static void test_enabled_exceptions(void) { /* 7.2.4 Enable bits, 8.2.2-8.2.5 */
    trap_s(Z_ << 7, S, F_DIV, S_ONE, S_ZERO, Z_);
    trap_s(V_ << 7, S, F_DIV, S_ZERO, S_ZERO, V_);
    trap_s(V_ << 7, S, F_SQRT, S_MONE, 0, V_);
    trap_s(I_ << 7, S, F_DIV, S_ONE, S_THREE, I_);
    trap_s(O_ << 7, S, F_MUL, S_MAX, S_TWO, O_ | I_);
    trap_s(I_ << 7, S, F_MUL, S_MAX, S_TWO, O_ | I_); /* overflow also signals I */
    trap_s(Z_ << 7, D, F_DIV, D_ONE, 0, Z_);
    /* Flags stay as they were when trapping */
    trap_s((Z_ << 7) | (V_ << 2), S, F_DIV, S_ONE, S_ZERO, Z_);
    /* Enabled but not signaled: no trap */
    setup(ST_KERNEL);
    enable(Z_ | V_ | O_);
    set_s(2, S_ONE);
    set_s(4, S_THREE);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_DIV)), VR4300_OK); /* only I */
    CHECK_EQ(cause(), I_);
    enable(I_);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 4, 0, F_DIV)), VR4300_OK); /* 3/3 exact */
    CHECK_EQ(cause(), 0);
    CHECK_EQ(get_s(0), S_ONE);

    /* Through exception processing: ExcCode 15, EPC, general vector */
    tmem_reset(KSEG0);
    setup(ST_KERNEL);
    enable(Z_);
    cpu.bus = &tbus;
    set_s(2, S_ONE);
    vr4300_set_pc(&cpu, KSEG0 + 0x400);
    tmem_put32(KSEG0 + 0x400, cop1(S, 4, 2, 0, F_DIV));
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ((cpu.cp0_cause & VR4300_CAUSE_EXC_MASK) >> VR4300_CAUSE_EXC_SHIFT, VR4300_EXC_FPE);
    CHECK_EQ(cpu.cp0_epc, KSEG0 + 0x400);
    CHECK_EQ(cpu.pc, VR4300_VECTOR_GENERAL);
    CHECK_EQ(cause(), Z_);
    /* in a delay slot: EPC = branch, BD */
    tmem_reset(KSEG0);
    setup(ST_KERNEL);
    enable(Z_);
    cpu.bus = &tbus;
    set_s(2, S_ONE);
    vr4300_set_pc(&cpu, KSEG0 + 0x400);
    tmem_put32(KSEG0 + 0x400, enc_i(0x04, 0, 0, 4)); /* BEQ r0, r0 */
    tmem_put32(KSEG0 + 0x404, cop1(S, 4, 2, 0, F_DIV));
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(vr4300_step_and_handle(&cpu, &tbus), VR4300_EXCEPTION);
    CHECK_EQ(cpu.cp0_epc, KSEG0 + 0x400);
    CHECK_EQ(cpu.cp0_cause & VR4300_CAUSE_BD, VR4300_CAUSE_BD);
}

static void test_underflow(void) { /* 7.2.4 FS bit, Table 7-2, 8.2.6, Table 8-2 *2 */
    /* 2^-126 * 0.5 = 2^-127: denormalized result */
    /* FS = 0: unimplemented operation */
    trap_s(0, S, F_MUL, S_MIN, S_HALF, E_);
    trap_s(RN, D, F_MUL, D_MIN, D_HALF, E_);
    /* FS = 1 but U or I enabled: still E */
    trap_s(VR4300_FCR31_FS | (U_ << 7), S, F_MUL, S_MIN, S_HALF, E_);
    trap_s(VR4300_FCR31_FS | (I_ << 7), S, F_MUL, S_MIN, S_HALF, E_);
    /* FS = 1, U and I disabled: flushed, Cause/Flag U and I */
    static const struct { unsigned rm; uint32_t pos, neg; } flush[4] = {
        { RN, S_ZERO, S_NZERO },
        { RZ, S_ZERO, S_NZERO },
        { RP, S_MIN, S_NZERO },             /* +2^Emin / -0 */
        { RM, S_ZERO, S_MIN | 0x80000000u } /* +0 / -2^Emin */
    };
    for (unsigned i = 0; i < 4; i++) {
        setup(ST_KERNEL);
        cpu.fcr31 = VR4300_FCR31_FS | flush[i].rm;
        set_s(2, S_MIN);
        set_s(4, S_HALF);
        CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_MUL)), VR4300_OK);
        CHECK_EQ(get_s(0), flush[i].pos);
        CHECK_EQ(cause(), U_ | I_);
        CHECK_EQ(flags(), U_ | I_);
        set_s(2, S_MIN | 0x80000000u);
        CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_MUL)), VR4300_OK);
        CHECK_EQ(get_s(0), flush[i].neg);
    }
    /* double */
    setup(ST_KERNEL);
    cpu.fcr31 = VR4300_FCR31_FS | RP;
    set_d(2, D_MIN);
    set_d(4, D_HALF);
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 4, 2, 0, F_MUL)), VR4300_OK);
    CHECK_EQ(get_d(0), D_MIN);
    CHECK_EQ(cause(), U_ | I_);
    /* Underflow all the way to zero (inexact) is also an underflow */
    trap_s(0, S, F_MUL, S_MIN, S_MIN, E_);
    setup(ST_KERNEL);
    cpu.fcr31 = VR4300_FCR31_FS | RN;
    set_s(2, S_MIN);
    set_s(4, S_MIN);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_MUL)), VR4300_OK);
    CHECK_EQ(get_s(0), S_ZERO);
    CHECK_EQ(cause(), U_ | I_);
    /* Subtraction landing in the denormal range */
    trap_s(0, S, F_SUB, 0x00800001u, S_MIN, E_);
    /* An exact zero result is not an underflow */
    CHECK_EQ(op_s(F_SUB, S_MIN, S_MIN, RN, 0), S_ZERO);
    /* Smallest normal result is not an underflow */
    CHECK_EQ(op_s(F_MUL, 0x01000000u, S_HALF, RN, 0), S_MIN);
}


/* 8.2.6: tininess "after rounding" = the result rounded as though the
   exponent range were unbounded lies strictly between +-2^Emin. Results that
   round to exactly +-2^Emin in the format can still be tiny. Vectors checked
   with exact rational arithmetic; the DIV.S cases are nemu64-test
   "COP1: DIV.S" (1.1754944e-38 / 1.0000001, RP and RM -> U, I).
   History: added after the nemu64-test triage showed the check missed them. */
static void test_tininess_at_min_normal(void) {
    /* DIV.S 2^-126 / (1 + 2^-23), RP: rounds to 2^-126 in the format, tiny unbounded */
    trap_s(RP, S, F_DIV, S_MIN, 0x3F800001u, E_); /* FS = 0: unimplemented */
    setup(ST_KERNEL);
    cpu.fcr31 = VR4300_FCR31_FS | RP;
    set_s(2, S_MIN);
    set_s(4, 0x3F800001u);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_DIV)), VR4300_OK);
    CHECK_EQ(get_s(0), S_MIN); /* flushed: +2^Emin in RP */
    CHECK_EQ(cause(), U_ | I_);
    CHECK_EQ(flags(), U_ | I_);
    setup(ST_KERNEL);
    cpu.fcr31 = VR4300_FCR31_FS | RM;
    set_s(2, S_MIN | 0x80000000u);
    set_s(4, 0x3F800001u);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_DIV)), VR4300_OK);
    CHECK_EQ(get_s(0), S_MIN | 0x80000000u);
    CHECK_EQ(cause(), U_ | I_);
    /* MUL.S (1 - 2^-23) * 2^-126 (1 + 2^-23) = 2^-126 (1 - 2^-46): rounds to
       2^-126 both ways, not tiny: only I */
    CHECK_EQ(op_s(F_MUL, 0x3F7FFFFEu, 0x00800001u, RN, I_), S_MIN);
    CHECK_EQ(op_s(F_MUL, 0x3F7FFFFEu, 0x00800001u, RP, I_), S_MIN);
    /* MUL.S (1 - 4000 * 2^-24) * 2^-126 (1 + 2000 * 2^-23): in RN rounds to
       2^-126 in the format but below it unbounded (tiny); in RP not tiny */
    trap_s(RN, S, F_MUL, 0x3F7FF060u, 0x008007D0u, E_);
    CHECK_EQ(op_s(F_MUL, 0x3F7FF060u, 0x008007D0u, RP, I_), S_MIN);
    /* the same with the operands swapped (other scaling branch) */
    trap_s(RN, S, F_MUL, 0x008007D0u, 0x3F7FF060u, E_);
    /* CVT.S.D of 2^-126 (1 - 2^-25 - 2^-40): RN rounds to 2^-126 in the
       format, tiny unbounded. 2^-126 (1 - 2^-26): not tiny. */
    trap_s(RN, D, F_CVT_S, 0x380FFFFFEFFFE000ull, 0, E_);
    setup(ST_KERNEL);
    set_d(2, 0x380FFFFFF8000000ull);
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 0, 2, 0, F_CVT_S)), VR4300_OK);
    CHECK_EQ(get_s(0), S_MIN);
    CHECK_EQ(cause(), I_);
    /* double: DIV.D 2^-1022 / (1 + 2^-52), RP: rounds to 2^-1022, tiny */
    trap_s(RP, D, F_DIV, D_MIN, 0x3FF0000000000001ull, E_);
}

static void test_unimplemented_operation(void) { /* 8.2.7, Table 8-2, B.1.5 */
    /* Denormalized source */
    trap_s(0, S, F_ADD, S_DEN, S_ONE, E_);
    trap_s(0, S, F_ADD, S_ONE, S_DEN, E_);
    trap_s(0, S, F_SQRT, S_DEN, 0, E_);
    trap_s(0, D, F_MUL, D_DEN, D_ONE, E_);
    /* Q-NaN source */
    trap_s(0, S, F_ADD, S_QNAN, S_ONE, E_);
    trap_s(0, D, F_DIV, D_ONE, D_QNAN, E_);
    /* E is reported alone (B.1.5) even if the other operand is an S-NaN */
    trap_s(V_ << 7, S, F_ADD, S_QNAN, S_SNAN, E_);
    /* E cannot be disabled; enables do not matter */
    trap_s(0x1Fu << 7, S, F_MUL, S_DEN, S_TWO, E_);
    /* S-NaN source: Invalid operation; Q-NaN result when V is disabled */
    CHECK_EQ(is_qnan_s(op_s(F_ADD, S_SNAN, S_ONE, RN, V_)), 1);
    CHECK_EQ(is_qnan_s(op_s(F_SQRT, S_SNAN, 0, RN, V_)), 1);
    CHECK_EQ(is_qnan_d(op_d(F_MUL, D_ONE, D_SNAN, RN, V_)), 1);
    trap_s(V_ << 7, S, F_ADD, S_SNAN, S_ONE, V_);

    /* Formats not valid for the operation (Table 17-1 "R"/blank) */
    trap_s(0, W, F_ADD, 1, 2, E_);
    trap_s(0, W, F_MUL, 1, 2, E_);
    trap_s(0, W, F_SQRT, 1, 0, E_);
    trap_s(0, W, F_ABS, 1, 0, E_);
    trap_s(0, W, F_MOV, 1, 0, E_);
    trap_s(0, W, F_NEG, 1, 0, E_);
    trap_s(0, W, F_C + 2, 1, 1, E_);
    trap_s(0, L, F_ADD, 1, 2, E_);
    trap_s(0, W, F_CVT_W, 1, 0, E_);
    trap_s(0, W, F_ROUND_W, 1, 0, E_);
    trap_s(0, S, F_CVT_S, S_ONE, 0, E_); /* CVT.S.S: "invalid format" */
    trap_s(0, D, F_CVT_D, D_ONE, 0, E_);
    trap_s(0, L, F_CVT_L, 1, 0, E_);
    /* gamma function codes */
    const unsigned gamma_funct[] = { 16, 23, 31, 34, 35, 38, 47 };
    for (unsigned i = 0; i < sizeof gamma_funct / sizeof gamma_funct[0]; i++)
        trap_s(0, S, gamma_funct[i], S_ONE, S_ONE, E_);
    /* gamma sub-opcodes (rs field) */
    const unsigned gamma_rs[] = { 3, 7, 9, 15, 18, 19, 22, 31 };
    for (unsigned i = 0; i < sizeof gamma_rs / sizeof gamma_rs[0]; i++)
        trap_s(0, gamma_rs[i], 0, 0, 0, E_);
    /* BC with an rt code marked "*" in Figure 17-3. CONTRADICTS THE MANUAL
       (user-approved: follow hardware). The manual reads this as Reserved
       Instruction; hardware raises FPE with Cause E, an unimplemented
       operation (nemu64-test reserved.rs, words 0x45040000..0x451F0000).
       History: expected exc_code RI and cause() 0. */
    for (unsigned code = 4; code < 32; code++) {
        setup(ST_KERNEL);
        uint64_t pc = cpu.pc;
        CHECK_EQ(vr4300_execute(&cpu, BC1(code, 1)), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_FPE);
        CHECK_EQ(cause(), E_);
        CHECK_EQ(flags(), 0);
        CHECK_EQ(cpu.pc != pc + 8, 1); /* not taken as a branch */
    }
}

static void test_abs_neg_mov(void) { /* pp.559, 595, 598 */
    CHECK_EQ(op_s(F_ABS, 0xC0000000u, 0, RN, 0), S_TWO);
    CHECK_EQ(op_s(F_ABS, S_NZERO, 0, RN, 0), S_ZERO);
    CHECK_EQ(op_s(F_ABS, S_NINF, 0, RN, 0), S_INF);
    CHECK_EQ(op_s(F_NEG, S_TWO, 0, RN, 0), 0xC0000000u);
    CHECK_EQ(op_s(F_NEG, S_ZERO, 0, RN, 0), S_NZERO);
    CHECK_EQ(op_s(F_NEG, S_INF, 0, RN, 0), S_NINF);
    CHECK_EQ(op_d(F_ABS, 0xC000000000000000ull, 0, RN, 0), D_TWO);
    CHECK_EQ(op_d(F_NEG, D_ONE, 0, RN, 0), 0xBFF0000000000000ull);
    /* ABS/NEG are arithmetic: NaN and denormal checks apply */
    trap_s(0, S, F_ABS, S_QNAN, 0, E_);
    trap_s(0, S, F_NEG, S_DEN, 0, E_);
    trap_s(0, D, F_NEG, D_QNAN, 0, E_);
    CHECK_EQ(is_qnan_s(op_s(F_NEG, S_SNAN, 0, RN, V_)), 1);
    trap_s(V_ << 7, S, F_ABS, S_SNAN, 0, V_);
    /* MOV is a transfer: copies anything, no exception, FCR31 unchanged */
    const uint32_t mov_s[] = { S_QNAN, S_SNAN, S_DEN, S_NINF, 0x12345678u };
    for (unsigned i = 0; i < 5; i++) {
        setup(ST_KERNEL);
        cpu.fcr31 = (Z_ << 12) | (Z_ << 2) | (V_ << 7) | RM;
        set_s(2, mov_s[i]);
        CHECK_EQ(vr4300_execute(&cpu, cop1(S, 0, 2, 0, F_MOV)), VR4300_OK);
        CHECK_EQ(get_s(0), mov_s[i]);
        CHECK_EQ(cpu.fcr31, (Z_ << 12) | (Z_ << 2) | (V_ << 7) | RM);
    }
    setup(ST_KERNEL);
    set_d(2, D_SNAN);
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 0, 2, 4, F_MOV)), VR4300_OK);
    CHECK_EQ(get_d(4), D_SNAN);
}

/* ---- conversions ----------------------------------------------------------- */

static uint64_t cvt(unsigned fmt, unsigned funct, uint64_t src, uint32_t fcr31, unsigned exp_cause) {
    setup(ST_KERNEL);
    cpu.fcr31 = fcr31;
    if (fmt == D || fmt == L)
        set_d(2, src);
    else
        set_s(2, (uint32_t)src);
    set_d(0, SENT_D);
    CHECK_EQ(vr4300_execute(&cpu, cop1(fmt, 0, 2, 0, funct)), VR4300_OK);
    CHECK_EQ(cause(), exp_cause);
    return get_d(0);
}
#define LOW32(x) ((uint32_t)(x))


/* CONTRADICTS THE MANUAL (user-approved: follow hardware). nemu64-test
   "COP1: CVT.S.fmt" / "CVT.D.fmt": infinity converts with no flags; an
   S-NaN (fraction MSB set; nemu64 calls these "quiet", IEEE-2008 naming)
   gives the default Q-NaN with V. Manual 8.2.7: both E. */
static void test_cvt_inf_snan_hardware(void) {
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, D_INF, RN, 0)), S_INF);
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, D_INF | (1ull << 63), RN, 0)), S_INF | 0x80000000u);
    CHECK_EQ(cvt(S, F_CVT_D, S_INF, RN, 0), D_INF);
    CHECK_EQ(cvt(S, F_CVT_D, S_INF | 0x80000000u, RZ, 0), D_INF | (1ull << 63));
    /* nemu64 vectors: 0x7FF8000000000000, 0x7FFFFFFFFFFFFFFF, 0xFFF8..., 0xFFFF... */
    static const uint64_t dn[] = { 0x7FF8000000000000ull, 0x7FFFFFFFFFFFFFFFull,
                                   0xFFF8000000000000ull, 0xFFFFFFFFFFFFFFFFull };
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(LOW32(cvt(D, F_CVT_S, dn[i], RN, V_)), 0x7FBFFFFFu);
    static const uint32_t sn[] = { 0x7FC00000u, 0x7FFFFFFFu, 0xFFC00000u, 0xFFFFFFFFu };
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(cvt(S, F_CVT_D, sn[i], RN, V_), 0x7FF7FFFFFFFFFFFFull);
    /* V enabled: trap, fd unchanged */
    trap_s(V_ << 7, D, F_CVT_S, D_SNAN, 0, V_);
    trap_s(V_ << 7, S, F_CVT_D, S_SNAN, 0, V_);
}

static void test_convert_float_formats(void) { /* CVT.S, CVT.D (pp.573-578) */
    CHECK_EQ(cvt(S, F_CVT_D, 0x3FC00000u, RN, 0), 0x3FF8000000000000ull); /* 1.5, exact */
    CHECK_EQ(cvt(S, F_CVT_D, S_NZERO, RN, 0), 0x8000000000000000ull);
    CHECK_EQ(cvt(S, F_CVT_D, S_MAX, RN, 0), 0x47EFFFFFE0000000ull);
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0x3FF8000000000000ull, RN, 0)), 0x3FC00000u);
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0x3FD5555555555555ull, RN, I_)), 0x3EAAAAABu); /* 1/3 */
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0x3FD5555555555555ull, RZ, I_)), 0x3EAAAAAAu);
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0x3FD5555555555555ull, RP, I_)), 0x3EAAAAABu);
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0xBFD5555555555555ull, RM, I_)), 0xBEAAAAABu);
    /* overflow (1e300) */
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0x7E37E43C8800759Cull, RN, O_ | I_)), S_INF);
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0x7E37E43C8800759Cull, RZ, O_ | I_)), S_MAX);
    /* underflow: 2^-140 is denormal in single */
    trap_s(0, D, F_CVT_S, 0x3730000000000000ull, 0, E_);
    CHECK_EQ(LOW32(cvt(D, F_CVT_S, 0x3730000000000000ull, VR4300_FCR31_FS | RP, U_ | I_)), S_MIN);
    /* Restrictions (8.2.7): NaN, infinity, denormal source -> E. Q-NaN and
       denormal: still E on hardware. CONTRADICTS THE MANUAL (user-approved:
       follow hardware) for infinity and S-NaN: see
       test_cvt_inf_snan_hardware. History: these lines were here,
           trap_s(0, S, F_CVT_D, S_INF, 0, E_);
           trap_s(0, S, F_CVT_D, S_SNAN, 0, E_);
           trap_s(0, D, F_CVT_S, D_INF, 0, E_); */
    trap_s(0, S, F_CVT_D, S_QNAN, 0, E_);
    trap_s(0, S, F_CVT_D, S_DEN, 0, E_);
    trap_s(0, D, F_CVT_S, D_QNAN, 0, E_);
    trap_s(0, D, F_CVT_S, D_DEN, 0, E_);
    trap_s(0, D, F_CVT_S, 0x7FF7FFFFFFFFFFFFull, 0, E_); /* largest Q-NaN (nemu64: "signalling") */
    trap_s(0, S, F_CVT_D, 0xFFBFFFFFu, 0, E_);
}

static void test_convert_from_fixed(void) { /* CVT.S/D.W/L; 7.5.2 */
    CHECK_EQ(LOW32(cvt(W, F_CVT_S, 3, RN, 0)), S_THREE);
    CHECK_EQ(LOW32(cvt(W, F_CVT_S, 0xFFFFFFFFu, RN, 0)), S_MONE);
    CHECK_EQ(LOW32(cvt(W, F_CVT_S, 0x80000000u, RN, 0)), 0xCF000000u); /* -2^31 */
    CHECK_EQ(LOW32(cvt(W, F_CVT_S, 0, RN, 0)), S_ZERO);
    /* 2^24 + 1 is not representable: rounded */
    CHECK_EQ(LOW32(cvt(W, F_CVT_S, 0x01000001u, RN, I_)), 0x4B800000u);
    CHECK_EQ(LOW32(cvt(W, F_CVT_S, 0x01000001u, RP, I_)), 0x4B800001u);
    CHECK_EQ(cvt(W, F_CVT_D, 0x80000000u, RN, 0), 0xC1E0000000000000ull); /* exact */
    CHECK_EQ(cvt(W, F_CVT_D, 7, RN, 0), 0x401C000000000000ull);
    CHECK_EQ(cvt(L, F_CVT_D, 3, RN, 0), D_THREE);
    CHECK_EQ(LOW32(cvt(L, F_CVT_S, 3, RN, 0)), S_THREE);
    /* bits 63:55 all zero / all one: accepted */
    CHECK_EQ(cvt(L, F_CVT_D, 0x007FFFFFFFFFFFFFull, RN, I_), 0x4360000000000000ull); /* 2^55-1 */
    CHECK_EQ(cvt(L, F_CVT_D, 0x007FFFFFFFFFFFFFull, RZ, I_), 0x435FFFFFFFFFFFFFull);
    CHECK_EQ(cvt(L, F_CVT_D, 0xFF80000000000000ull, RN, 0), 0xC360000000000000ull); /* -2^55 */
    CHECK_EQ(cvt(L, F_CVT_D, 0xFFFFFFFFFFFFFFFFull, RN, 0), 0xBFF0000000000000ull);
    /* otherwise: unimplemented operation */
    trap_s(0, L, F_CVT_D, 0x0080000000000000ull, 0, E_);
    trap_s(0, L, F_CVT_S, 0x0080000000000000ull, 0, E_);
    trap_s(0, L, F_CVT_D, 0xFF00000000000000ull, 0, E_);
    trap_s(0, L, F_CVT_D, 0x8000000000000000ull, 0, E_);
    trap_s(0, L, F_CVT_D, 0x7FFFFFFFFFFFFFFFull, 0, E_);
}

static void test_convert_to_fixed(void) { /* CVT.W/L, ROUND, TRUNC, CEIL, FLOOR */
    /* CVT.W uses the current rounding mode: 2.5 and -2.5 */
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0x40200000u, RN, I_)), 2);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0x40200000u, RZ, I_)), 2);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0x40200000u, RP, I_)), 3);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0x40200000u, RM, I_)), 2);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0xC0200000u, RN, I_)), 0xFFFFFFFEu);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0xC0200000u, RM, I_)), 0xFFFFFFFDu);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0x40600000u, RN, I_)), 4);  /* 3.5: tie to even */
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0x40E00000u, RN, 0)), 7);   /* exact */
    CHECK_EQ(LOW32(cvt(D, F_CVT_W, 0x401C000000000000ull, RN, 0)), 7);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, S_NZERO, RN, 0)), 0);
    CHECK_EQ(LOW32(cvt(S, F_CVT_W, 0xCF000000u, RN, 0)), 0x80000000u); /* -2^31 fits */
    /* ROUND/TRUNC/CEIL/FLOOR ignore the RM field (set to RP here) */
    CHECK_EQ(LOW32(cvt(S, F_ROUND_W, 0x40200000u, RP, I_)), 2);          /* 2.5 */
    CHECK_EQ(LOW32(cvt(S, F_ROUND_W, 0x40600000u, RP, I_)), 4);          /* 3.5 */
    CHECK_EQ(LOW32(cvt(S, F_ROUND_W, 0xBF000000u, RP, I_)), 0);          /* -0.5 */
    CHECK_EQ(LOW32(cvt(S, F_TRUNC_W, 0xC0300000u, RP, I_)), 0xFFFFFFFEu); /* -2.75 */
    CHECK_EQ(LOW32(cvt(S, F_TRUNC_W, 0x40300000u, RP, I_)), 2);          /* 2.75 */
    CHECK_EQ(LOW32(cvt(S, F_CEIL_W, 0x40100000u, RM, I_)), 3);           /* 2.25 */
    CHECK_EQ(LOW32(cvt(S, F_CEIL_W, 0xC0100000u, RM, I_)), 0xFFFFFFFEu); /* -2.25 */
    CHECK_EQ(LOW32(cvt(S, F_FLOOR_W, 0xC0100000u, RP, I_)), 0xFFFFFFFDu); /* -2.25 */
    CHECK_EQ(LOW32(cvt(S, F_FLOOR_W, 0x40300000u, RP, I_)), 2);          /* 2.75 */
    CHECK_EQ(LOW32(cvt(D, F_FLOOR_W, 0xC002000000000000ull, RN, I_)), 0xFFFFFFFDu);
    /* 64-bit results */
    CHECK_EQ(cvt(D, F_CVT_L, 0x433FFFFFFFFFFFFFull, RN, 0), 0x001FFFFFFFFFFFFFull); /* 2^53-1 */
    CHECK_EQ(cvt(D, F_CVT_L, 0xC33FFFFFFFFFFFFFull, RN, 0), 0xFFE0000000000001ull);
    CHECK_EQ(cvt(S, F_ROUND_L, 0x40600000u, RN, I_), 4);
    CHECK_EQ(cvt(D, F_TRUNC_L, 0xC006000000000000ull, RN, I_), 0xFFFFFFFFFFFFFFFEull);
    CHECK_EQ(cvt(D, F_CEIL_L, 0x4002000000000000ull, RN, I_), 3);
    CHECK_EQ(cvt(D, F_FLOOR_L, 0xC002000000000000ull, RN, I_), 0xFFFFFFFFFFFFFFFDull);
    /* Inexact enabled: traps */
    trap_s(I_ << 7, S, F_CVT_W, 0x40200000u, 0, I_);
    /* Restrictions: out of range, infinity, NaN -> E (no V default) */
    trap_s(0, S, F_CVT_W, 0x4F000000u, 0, E_);       /* 2^31 */
    trap_s(0, S, F_TRUNC_W, 0xD0000000u, 0, E_);     /* -2^33 */
    trap_s(0, D, F_CVT_W, 0x41E0000000000000ull, 0, E_);
    /* Upper boundary: 2^31 - 1 fits; 2^31 - 0.5 rounds (RN, tie to even)
       to 2^31 and does not, but truncates to 2^31 - 1 */
    CHECK_EQ(LOW32(cvt(D, F_CVT_W, 0x41DFFFFFFFC00000ull, RN, 0)), 0x7FFFFFFFu);
    trap_s(RN, D, F_CVT_W, 0x41DFFFFFFFE00000ull, 0, E_);
    CHECK_EQ(LOW32(cvt(D, F_CVT_W, 0x41DFFFFFFFE00000ull, RZ, I_)), 0x7FFFFFFFu);
    CHECK_EQ(LOW32(cvt(D, F_TRUNC_W, 0x41DFFFFFFFE00000ull, RN, I_)), 0x7FFFFFFFu);
    trap_s(0, S, F_CVT_W, S_INF, 0, E_);
    trap_s(0, S, F_ROUND_W, S_NINF, 0, E_);
    trap_s(0, S, F_CEIL_W, S_QNAN, 0, E_);
    trap_s(0, S, F_FLOOR_W, S_SNAN, 0, E_);
    trap_s(0, S, F_CVT_W, S_DEN, 0, E_);
    trap_s(0, D, F_CVT_L, 0x4340000000000000ull, 0, E_); /* 2^53: bit 53 set */
    trap_s(0, D, F_CVT_L, 0x43E0000000000000ull, 0, E_); /* 2^63 */
    trap_s(0, D, F_TRUNC_L, D_INF, 0, E_);
    trap_s(0, D, F_ROUND_L, D_QNAN, 0, E_);
    /* The W result occupies a 32-bit FPR (fmt W) */
    setup(ST_KERNEL | VR4300_STATUS_FR);
    cpu.fgr[0] = 0xAAAAAAAA00000000ull;
    set_s(2, 0x40E00000u);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 0, 2, 0, F_CVT_W)), VR4300_OK);
    CHECK_EQ((uint32_t)cpu.fgr[0], 7);
}

static void test_mips3_gating(void) { /* eta: RI in 32-bit User/Supervisor */
    const uint32_t eta[] = { cop1(S, 0, 2, 0, F_CVT_L), cop1(D, 0, 2, 0, F_ROUND_L),
                             cop1(D, 0, 2, 0, F_TRUNC_L), cop1(S, 0, 2, 0, F_CEIL_L),
                             cop1(D, 0, 2, 0, F_FLOOR_L), cop1(L, 0, 2, 0, F_CVT_S),
                             cop1(L, 0, 2, 0, F_CVT_D) };
    for (unsigned i = 0; i < sizeof eta / sizeof eta[0]; i++) {
        setup(ST_USER);
        set_s(2, S_ONE);
        CHECK_EQ(vr4300_execute(&cpu, eta[i]), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
        setup(ST_SUPERVISOR);
        CHECK_EQ(vr4300_execute(&cpu, eta[i]), VR4300_EXCEPTION);
        CHECK_EQ(cpu.exc_code, VR4300_EXC_RI);
        setup(ST_USER | VR4300_STATUS_UX);
        set_s(2, S_ONE);
        set_d(2, D_ONE);
        CHECK_EQ(vr4300_execute(&cpu, eta[i]) != VR4300_EXCEPTION || cpu.exc_code != VR4300_EXC_RI, 1);
    }
    /* W forms are fine in 32-bit User mode */
    setup(ST_USER);
    set_s(2, S_THREE);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 0, 2, 0, F_CVT_W)), VR4300_OK);
    CHECK_EQ(get_s(0), 3);
}

/* ---- compare and branch ----------------------------------------------------- */

static int compare_s(unsigned cond, uint32_t a, uint32_t b, unsigned exp_cause) {
    setup(ST_KERNEL);
    set_s(2, a);
    set_s(4, b);
    cpu.fcr31 = (cond & 1) ? 0 : VR4300_FCR31_C; /* start opposite-ish */
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_C + cond)), VR4300_OK);
    CHECK_EQ(cause(), exp_cause);
    return (cpu.fcr31 & VR4300_FCR31_C) != 0;
}

static int compare_d(unsigned cond, uint64_t a, uint64_t b, unsigned exp_cause) {
    setup(ST_KERNEL);
    set_d(2, a);
    set_d(4, b);
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 4, 2, 0, F_C + cond)), VR4300_OK);
    CHECK_EQ(cause(), exp_cause);
    return (cpu.fcr31 & VR4300_FCR31_C) != 0;
}

static void test_compare(void) { /* p.565-566, Table 17-2 */
    for (unsigned cond = 0; cond < 16; cond++) {
        int lt = (cond >> 2) & 1, eq = (cond >> 1) & 1, un = cond & 1;
        unsigned v_if_unordered = (cond & 8) ? V_ : 0;
        CHECK_EQ(compare_s(cond, S_ONE, S_TWO, 0), lt);   /* less */
        CHECK_EQ(compare_s(cond, S_TWO, S_TWO, 0), eq);   /* equal */
        CHECK_EQ(compare_s(cond, S_TWO, S_ONE, 0), 0);    /* greater: never true */
        CHECK_EQ(compare_s(cond, S_QNAN, S_ONE, v_if_unordered), un);
        CHECK_EQ(compare_s(cond, S_ONE, S_QNAN, v_if_unordered), un);
        CHECK_EQ(compare_s(cond, S_ZERO, S_NZERO, 0), eq); /* sign of 0 ignored */
        CHECK_EQ(compare_s(cond, S_DEN, S_MIN, 0), lt);    /* denormals compared, no E */
        CHECK_EQ(compare_s(cond, S_NINF, S_INF, 0), lt);
        CHECK_EQ(compare_d(cond, D_ONE, D_TWO, 0), lt);
        CHECK_EQ(compare_d(cond, D_TWO, D_TWO, 0), eq);
        CHECK_EQ(compare_d(cond, D_THREE, D_TWO, 0), 0);
        CHECK_EQ(compare_d(cond, D_QNAN, D_ONE, v_if_unordered), un);
        /* S-NaN signals invalid for every predicate */
        CHECK_EQ(compare_s(cond, S_SNAN, S_ONE, V_), un);
    }
    /* V enabled: trap, C unchanged */
    setup(ST_KERNEL);
    cpu.fcr31 = (V_ << 7) | VR4300_FCR31_C;
    set_s(2, S_QNAN);
    set_s(4, S_ONE);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_C + 12)), VR4300_EXCEPTION); /* C.LT */
    CHECK_EQ(cpu.exc_code, VR4300_EXC_FPE);
    CHECK_EQ(cause(), V_);
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, VR4300_FCR31_C);
    /* ... but no trap for a quiet predicate (C.ULT) */
    setup(ST_KERNEL);
    cpu.fcr31 = V_ << 7;
    set_s(2, S_QNAN);
    set_s(4, S_ONE);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_C + 5)), VR4300_OK);
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, VR4300_FCR31_C);
    /* V disabled: Flag V set */
    setup(ST_KERNEL);
    set_s(2, S_QNAN);
    set_s(4, S_ONE);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 2, 0, F_C + 8)), VR4300_OK);
    CHECK_EQ(flags(), V_);
    /* Compare never overflows / is never inexact */
    CHECK_EQ(compare_s(2, S_MAX, S_MAX, 0), 1);
    /* fmt FR = 1, odd register */
    setup(ST_KERNEL | VR4300_STATUS_FR);
    cpu.fgr[3] = D_ONE;
    cpu.fgr[5] = D_ONE;
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 5, 3, 0, F_C + 2)), VR4300_OK);
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, VR4300_FCR31_C);
}

#define PROG (KSEG0 + 0x400)

static void branch_case(uint32_t br, int c_bit, int exp_taken, int exp_slot_runs) {
    tmem_reset(KSEG0);
    setup(ST_KERNEL);
    cpu.bus = &tbus;
    cpu.fcr31 = c_bit ? VR4300_FCR31_C : 0;
    vr4300_set_pc(&cpu, PROG);
    tmem_put32(PROG, br);                     /* offset 4 -> PROG + 4 + 16 */
    tmem_put32(PROG + 4, enc_i(0x09, 0, 5, 1)); /* ADDIU r5, r0, 1 (delay slot) */
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    if (exp_slot_runs) {
        CHECK_EQ(cpu.pc, PROG + 4);
        CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    }
    CHECK_EQ(cpu.gpr[5], (uint64_t)exp_slot_runs);
    CHECK_EQ(cpu.pc, exp_taken ? PROG + 4 + 16 : PROG + 8);
}

static void test_bc1(void) { /* pp.561-564 */
    branch_case(BC1T(4), 1, 1, 1);
    branch_case(BC1T(4), 0, 0, 1);
    branch_case(BC1F(4), 0, 1, 1);
    branch_case(BC1F(4), 1, 0, 1);
    branch_case(BC1TL(4), 1, 1, 1);
    branch_case(BC1TL(4), 0, 0, 0); /* not taken: delay slot nullified */
    branch_case(BC1FL(4), 0, 1, 1);
    branch_case(BC1FL(4), 1, 0, 0);
    /* negative offset */
    tmem_reset(KSEG0);
    setup(ST_KERNEL);
    cpu.bus = &tbus;
    cpu.fcr31 = VR4300_FCR31_C;
    vr4300_set_pc(&cpu, PROG);
    tmem_put32(PROG, BC1T(0xFFFF));
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.pc, PROG);
    /* Compare, one instruction, then branch on the result */
    tmem_reset(KSEG0);
    setup(ST_KERNEL);
    cpu.bus = &tbus;
    set_s(2, S_ONE);
    set_s(4, S_TWO);
    vr4300_set_pc(&cpu, PROG);
    tmem_put32(PROG, cop1(S, 4, 2, 0, F_C + 12)); /* C.LT.S f2, f4 -> true */
    tmem_put32(PROG + 4, 0);
    tmem_put32(PROG + 8, BC1T(8));
    tmem_put32(PROG + 12, 0);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(vr4300_step(&cpu, &tbus), VR4300_OK);
    CHECK_EQ(cpu.pc, PROG + 12 + 32);
    /* CTC1 sets C too (COC[1] <- FCR31 bit 23) */
    setup(ST_KERNEL);
    cpu.gpr[1] = VR4300_FCR31_C;
    CHECK_EQ(vr4300_execute(&cpu, CTC1(1, 31)), VR4300_OK);
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, VR4300_FCR31_C);
}

static void test_fr_register_modes(void) { /* 7.2.1, 7.2.2, Figure 7-1 */
    /* FR = 0: double operands live in even/odd pairs */
    setup(ST_KERNEL);
    /* (History: these wrote/read cpu.fgr[] as 32-bit FGRs; now through the
       Figure 7-1 helpers on the physical registers. Same values.) */
    set_s(2, 0x00000000u);           /* 1.5 = 0x3FF8000000000000 */
    set_s(3, 0x3FF80000u);
    set_s(4, 0x00000000u);           /* 2.25 = 0x4002000000000000 */
    set_s(5, 0x40020000u);
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 4, 2, 6, F_ADD)), VR4300_OK);
    CHECK_EQ(get_s(6), 0x00000000u);
    CHECK_EQ(get_s(7), 0x400E0000u); /* 3.75 */
    /* single operands use the even register's 32 bits */
    set_s(8, S_ONE);
    set_s(10, S_TWO);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 10, 8, 12, F_ADD)), VR4300_OK);
    CHECK_EQ(get_s(12), S_THREE);
    /* FR = 1: 32 independent 64-bit registers, odd numbers valid */
    setup(ST_KERNEL | VR4300_STATUS_FR);
    cpu.fgr[1] = 0x3FF8000000000000ull;
    cpu.fgr[3] = 0x4002000000000000ull;
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 3, 1, 5, F_ADD)), VR4300_OK);
    CHECK_EQ(cpu.fgr[5], 0x400E000000000000ull);
    CHECK_EQ(cpu.fgr[4], 0);
    CHECK_EQ(cpu.fgr[6], 0);
    cpu.fgr[7] = S_ONE;
    cpu.fgr[9] = S_TWO;
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 9, 7, 11, F_ADD)), VR4300_OK);
    CHECK_EQ((uint32_t)cpu.fgr[11], S_THREE);
}


/* NOT FROM THE MANUAL (undefined there: odd registers with FR = 0, the upper
   half after a 32-bit result, a change of FR). Hardware register model,
   nemu64-test cop1/full_vs_half_mode.rs; see fpr_read in vr4300.c. */
static void test_fpu_register_model_not_from_manual(void) {
    const uint32_t FR = VR4300_STATUS_FR;
    /* A 32-bit result zeroes the upper half (FR = 1): "DMFC1 after ADD.S" */
    setup(ST_KERNEL | FR);
    cpu.fgr[0] = 0x0000111122223333ull;
    cpu.fgr[28] = 0x01234567C1200000ull; /* -10.0f, junk above */
    cpu.fgr[30] = 0x0123456741800000ull; /* 16.0f */
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 30, 28, 0, F_ADD)), VR4300_OK);
    CHECK_EQ(cpu.fgr[0], 0x40C00000ull); /* 6.0f, upper half 0 */
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 0, 28, 2, F_CVT_W)), VR4300_OK);
    CHECK_EQ(cpu.fgr[2], 0xFFFFFFF6ull); /* W result: upper half 0 too */
    /* MOV.S copies all 64 bits */
    cpu.fgr[31] = 0x01234567C1800000ull;
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 0, 31, 7, F_MOV)), VR4300_OK);
    CHECK_EQ(cpu.fgr[7], 0x01234567C1800000ull);
    /* FR = 0: fs drops its low bit, ft does not ("Comparisons in half mode
       with odd register indices") */
    setup(ST_KERNEL);
    cpu.fgr[4] = 0x2222222212345678ull;
    cpu.fgr[5] = 0x2222222222345678ull;
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 4, 5, 0, F_C + 2)), VR4300_OK); /* C.EQ.S $5, $4 */
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, VR4300_FCR31_C);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 5, 4, 0, F_C + 2)), VR4300_OK); /* C.EQ.S $4, $5 */
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, 0);
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 5, 5, 0, F_C + 2)), VR4300_OK); /* $5 vs $5: unequal */
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, 0);
    /* upper 32 bits are not compared */
    cpu.fgr[0] = 0x0000000022223333ull;
    cpu.fgr[2] = 0x1111111122223333ull;
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 2, 0, 0, F_C + 2)), VR4300_OK);
    CHECK_EQ(cpu.fcr31 & VR4300_FCR31_C, VR4300_FCR31_C);
    /* FR = 0, S result to an odd fd: written to that physical register's low
       half (not visible to MFC1 with FR = 0), upper half zeroed */
    cpu.fgr[3] = 0xAAAAAAAABBBBBBBBull;
    cpu.fgr[28] = 0xC1200000ull;
    cpu.fgr[30] = 0x41800000ull;
    CHECK_EQ(vr4300_execute(&cpu, cop1(S, 30, 28, 3, F_ADD)), VR4300_OK);
    CHECK_EQ(cpu.fgr[3], 0x40C00000ull);
    /* D operation, FR = 0: odd fs uses the even register, odd ft its own */
    cpu.fgr[28] = 0xC024000000000000ull; /* -10.0 */
    cpu.fgr[29] = 0x4024000000000000ull; /* 10.0 */
    cpu.fgr[30] = 0x4030000000000000ull; /* 16.0 */
    cpu.fgr[31] = 0xC030000000000000ull; /* -16.0 */
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 30, 29, 1, F_ADD)), VR4300_OK); /* ADD.D $1, $29, $30 */
    CHECK_EQ(cpu.fgr[1], 0x4018000000000000ull); /* -10 + 16 = 6, into physical 1 */
    CHECK_EQ(vr4300_execute(&cpu, cop1(D, 31, 28, 2, F_ADD)), VR4300_OK); /* ft = 31 itself */
    CHECK_EQ(cpu.fgr[2], 0xC03A000000000000ull); /* -10 + -16 = -26 */
    /* A change of FR keeps the physical registers ("Move To/From in Mixed
       Mode", "MTC1 with odd index in 32 bit mode") */
    setup(ST_KERNEL | FR);
    cpu.gpr[1] = 0x0000111122223333ull;
    CHECK_EQ(vr4300_execute(&cpu, DMTC1(1, 0)), VR4300_OK);
    cpu.gpr[1] = 0x4444555566667777ull;
    CHECK_EQ(vr4300_execute(&cpu, DMTC1(1, 1)), VR4300_OK);
    cpu.cp0_status &= ~FR;
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x0000111122223333ull);
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 1)), VR4300_OK); /* odd: the pair of 0 */
    CHECK_EQ(cpu.gpr[2], 0x0000111122223333ull);
    CHECK_EQ(vr4300_execute(&cpu, MFC1(2, 1)), VR4300_OK);  /* odd FGR: high half of 0 */
    CHECK_EQ(cpu.gpr[2], 0x1111u);
    cpu.gpr[1] = 0x01234567u;
    CHECK_EQ(vr4300_execute(&cpu, MTC1(1, 1)), VR4300_OK);
    cpu.cp0_status |= FR;
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 0)), VR4300_OK);
    CHECK_EQ(cpu.gpr[2], 0x0123456722223333ull);
    CHECK_EQ(vr4300_execute(&cpu, DMFC1(2, 1)), VR4300_OK); /* physical 1 untouched */
    CHECK_EQ(cpu.gpr[2], 0x4444555566667777ull);
}

/* NOT FROM THE MANUAL: pins the default Q-NaN encoding chosen in vr4300.c
   (the manual only requires a quiet NaN: see is_qnan_s/is_qnan_d). */
static void test_default_qnan_not_from_manual(void) {
    CHECK_EQ(op_s(F_DIV, S_ZERO, S_ZERO, RN, V_), 0x7FBFFFFFu);
    CHECK_EQ(op_d(F_DIV, 0, 0, RN, V_), 0x7FF7FFFFFFFFFFFFull);
}

void run_fpu_tests(void) {
    RUN(test_mtc1_mfc1);
    RUN(test_fp_loads_stores);
    RUN(test_cp1_usability);
    RUN(test_cfc1_ctc1);
    RUN(test_arith_exact);
    RUN(test_rounding_modes);
    RUN(test_default_results);
    RUN(test_enabled_exceptions);
    RUN(test_underflow);
    RUN(test_tininess_at_min_normal);
    RUN(test_unimplemented_operation);
    RUN(test_abs_neg_mov);
    RUN(test_convert_float_formats);
    RUN(test_cvt_inf_snan_hardware);
    RUN(test_convert_from_fixed);
    RUN(test_convert_to_fixed);
    RUN(test_mips3_gating);
    RUN(test_compare);
    RUN(test_bc1);
    RUN(test_fr_register_modes);
    RUN(test_fpu_register_model_not_from_manual);
    RUN(test_default_qnan_not_from_manual);
}
