/*
 * NEC VR4300 CPU core (integer unit).
 *
 * Reference: NEC "VR4300, VR4305, VR4310 64-Bit Microprocessor User's Manual",
 * document U10504EJ7V0UM00. Page numbers in comments refer to that manual.
 */
#ifndef VR4300_H
#define VR4300_H

#include <stdint.h>

/* Cause.ExcCode values, Table 6-2 (p.172). Only those raised so far. */
enum {
    VR4300_EXC_ADEL = 4,  /* Address Error (load or instruction fetch) */
    VR4300_EXC_ADES = 5,  /* Address Error (store) */
    VR4300_EXC_IBE  = 6,  /* Bus Error (instruction fetch) */
    VR4300_EXC_DBE  = 7,  /* Bus Error (data load or store) */
    VR4300_EXC_SYS  = 8,  /* Syscall */
    VR4300_EXC_BP   = 9,  /* Breakpoint */
    VR4300_EXC_RI   = 10, /* Reserved Instruction */
    VR4300_EXC_CPU  = 11, /* Coprocessor Unusable */
    VR4300_EXC_OV   = 12, /* Arithmetic (integer) Overflow */
    VR4300_EXC_TR   = 13  /* Trap */
};

/* Cause register fields, Figure 6-7 (p.171). */
#define VR4300_CAUSE_EXC_SHIFT 2
#define VR4300_CAUSE_EXC_MASK  (0x1Fu << 2)
#define VR4300_CAUSE_IP_SW     (3u << 8) /* IP1..IP0: the only writable bits */
#define VR4300_CAUSE_CE_SHIFT  28
#define VR4300_CAUSE_CE_MASK   (3u << 28)
#define VR4300_CAUSE_BD        (1u << 31)

/* CP0 register numbers used so far. */
enum {
    VR4300_CP0_BADVADDR = 8,
    VR4300_CP0_STATUS   = 12,
    VR4300_CP0_CAUSE    = 13,
    VR4300_CP0_EPC      = 14,
    VR4300_CP0_LLADDR   = 17,
    VR4300_CP0_ERROREPC = 30
};

/* Exception vectors (Table 6-3/6-4, p.181), held sign-extended. */
#define VR4300_VECTOR_GENERAL     0xFFFFFFFF80000180ull /* BEV = 0 */
#define VR4300_VECTOR_GENERAL_BEV 0xFFFFFFFFBFC00380ull /* BEV = 1: 0xBFC00200 + 0x180 */

/* Status register bits, Figure 6-5 (p.166) and 6-6 (p.167). */
#define VR4300_STATUS_IE        (1u << 0)
#define VR4300_STATUS_EXL       (1u << 1)
#define VR4300_STATUS_ERL       (1u << 2)
#define VR4300_STATUS_KSU_SHIFT 3 /* 2 bits: 00 Kernel, 01 Supervisor, 10 User */
#define VR4300_STATUS_KSU_MASK  (3u << 3)
#define VR4300_STATUS_UX        (1u << 5)
#define VR4300_STATUS_SX        (1u << 6)
#define VR4300_STATUS_KX        (1u << 7)
#define VR4300_STATUS_TS        (1u << 21) /* read-only */
#define VR4300_STATUS_BEV       (1u << 22)
#define VR4300_STATUS_RE        (1u << 25)
#define VR4300_STATUS_CU0       (1u << 28)
#define VR4300_STATUS_RFU       ((1u << 23) | (1u << 19)) /* "must be written as zeroes" */

typedef enum {
    VR4300_OK = 0,
    VR4300_EXCEPTION,    /* exc_code holds the Cause.ExcCode; no state was modified */
    VR4300_UNIMPLEMENTED /* opcode belongs to a group not implemented yet */
} Vr4300Result;

/*
 * Memory interface. Addresses are virtual: address translation (TLB, kernel
 * segments) is not implemented yet. `read` returns 0 on success and stores the
 * `size`-byte (1, 2, 4 or 8) value at addr, assembled big-endian; non-zero
 * means a bus error.
 */
typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint64_t addr, unsigned size, uint64_t *out);
    /* Write the low `size` bytes (1..8) of val at addr, big-endian. 0 = ok. */
    int (*write)(void *ctx, uint64_t addr, unsigned size, uint64_t val);
} Vr4300Bus;

typedef struct {
    uint64_t gpr[32]; /* gpr[0] always reads as zero */
    uint64_t hi, lo;
    uint32_t cp0_status; /* only the mode bits are consulted so far */

    uint64_t pc;      /* address of the next instruction to execute */
    uint64_t next_pc; /* address of the one after it (branch target if a branch is pending) */
    uint64_t cur_pc;  /* address of the instruction being executed */
    int in_delay_slot;      /* current instruction is in a branch delay slot */
    int next_in_delay_slot; /* next instruction will be in a branch delay slot */

    int exc_code;       /* valid when the last execute/step returned VR4300_EXCEPTION */
    int exc_ce;         /* coprocessor number for Coprocessor Unusable */
    uint64_t bad_vaddr; /* CP0 BadVAddr: faulting address for address errors */

    /* CP0 registers used by exception processing (others in cp0_other). */
    uint32_t cp0_cause;
    uint64_t cp0_epc, cp0_errorepc;
    uint64_t cp0_other[32]; /* plain storage; not modelled (TLB, timer, ...) */

    int ll_bit;
    uint64_t ll_addr; /* untranslated address of the last LL/LLD */

    const Vr4300Bus *bus; /* used by loads/stores; set by vr4300_step */
} Vr4300;

void vr4300_reset(Vr4300 *cpu);

/* True if MIPS III (64-bit) operations are allowed in the current mode (p.169). */
int vr4300_64bit_ops_enabled(const Vr4300 *cpu);

/* Execute one instruction word. Exception *processing* (EPC, Cause, BD,
 * vectoring) is not done here yet; the exception is only reported. */
Vr4300Result vr4300_execute(Vr4300 *cpu, uint32_t instr);

/* True if 64-bit addressing is enabled in the current mode (KX/SX/UX, p.169). */
int vr4300_64bit_addressing(const Vr4300 *cpu);

/* Set the PC (e.g. reset vector); no branch pending. */
void vr4300_set_pc(Vr4300 *cpu, uint64_t pc);

/*
 * Fetch and execute the instruction at cpu->pc, handling branch delay slots.
 * On VR4300_EXCEPTION, pc / next_pc / delay-slot state are left as they were
 * before the faulting instruction, with cpu->pc = its address and
 * cpu->in_delay_slot telling whether it was in a delay slot.
 */
Vr4300Result vr4300_step(Vr4300 *cpu, const Vr4300Bus *bus);

/*
 * Exception processing (Figure 6-14, p.201) for the exception last reported:
 * sets Cause.ExcCode/CE, and unless EXL was already 1, EPC and Cause.BD;
 * sets EXL; jumps to the general exception vector (BEV selects which).
 */
void vr4300_take_exception(Vr4300 *cpu);

/* vr4300_step followed by vr4300_take_exception if it raised one. Returns the
   step's result (VR4300_EXCEPTION means the handler is now the next PC). */
Vr4300Result vr4300_step_and_handle(Vr4300 *cpu, const Vr4300Bus *bus);

#endif
