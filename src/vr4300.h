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
    VR4300_EXC_ADEL = 4, /* Address Error (load or instruction fetch) */
    VR4300_EXC_IBE  = 6, /* Bus Error (instruction fetch) */
    VR4300_EXC_RI   = 10, /* Reserved Instruction */
    VR4300_EXC_OV   = 12  /* Arithmetic (integer) Overflow */
};

/* Status register bits, Figure 6-5 (p.166). */
enum {
    VR4300_STATUS_IE  = 1u << 0,
    VR4300_STATUS_EXL = 1u << 1,
    VR4300_STATUS_ERL = 1u << 2,
    VR4300_STATUS_KSU_SHIFT = 3, /* 2 bits: 00 Kernel, 01 Supervisor, 10 User */
    VR4300_STATUS_KSU_MASK  = 3u << 3,
    VR4300_STATUS_UX  = 1u << 5,
    VR4300_STATUS_SX  = 1u << 6,
    VR4300_STATUS_KX  = 1u << 7
};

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
    uint64_t bad_vaddr; /* faulting address for address errors */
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

#endif
