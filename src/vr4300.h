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
    VR4300_EXC_RI = 10, /* Reserved Instruction */
    VR4300_EXC_OV = 12  /* Arithmetic (integer) Overflow */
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

typedef struct {
    uint64_t gpr[32]; /* gpr[0] always reads as zero */
    uint64_t hi, lo;
    uint32_t cp0_status; /* only the mode bits are consulted so far */
    int exc_code;        /* valid when the last execute returned VR4300_EXCEPTION */
} Vr4300;

void vr4300_reset(Vr4300 *cpu);

/* True if MIPS III (64-bit) operations are allowed in the current mode (p.169). */
int vr4300_64bit_ops_enabled(const Vr4300 *cpu);

/* Execute one instruction word. Exception *processing* (EPC, Cause, BD,
 * vectoring) is not done here yet; the exception is only reported. */
Vr4300Result vr4300_execute(Vr4300 *cpu, uint32_t instr);

#endif
