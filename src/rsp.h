/*
 * RSP (Reality Signal Processor) CPU core: the scalar unit (SU). The vector
 * unit (COP2, LWC2/SWC2) is step 2 of the RSP work and is not executed yet.
 *
 * Sources, in order:
 *  - n64brew wiki "Reality Signal Processor/CPU Core" (the RSP's differences
 *    from a MIPS R4000 32-bit core) and "Reality Signal Processor/Interface";
 *    for everything the wiki defers to "standard MIPS documentation", the
 *    NEC VR4300 manual's 32-bit instruction descriptions.
 *  - nemu64-test's RSP tests (hardware-verified) where the wiki is silent.
 * Choices the sources do not settle are marked NOT FROM THE WIKI and listed
 * in docs/overnight.md ("RSP").
 */
#ifndef RSP_H
#define RSP_H

#include <stdint.h>

#define RSP_MEM_SIZE 0x1000u /* DMEM and IMEM, 4 KiB each */

/* The RSP's COP0 registers are the SP interface (c0-c7) and the DP command
   registers (c8-c15), shared with the VR4300; the system provides them. */
typedef struct RspBus {
    void *ctx;
    uint32_t (*cop0_read)(void *ctx, unsigned reg);
    void (*cop0_write)(void *ctx, unsigned reg, uint32_t value);
    /* BREAK: the system sets SP_STATUS HALTED and BROKE (and raises the SP
       interrupt if INTBREAK is set). */
    void (*brk)(void *ctx);
} RspBus;

typedef struct Rsp {
    uint32_t r[32];          /* r0 always reads 0 */
    uint32_t pc;             /* next instruction to execute, 12 bits (SP_PC) */
    uint32_t branch_target;  /* taken branch/jump waiting for its delay slot */
    int branch_pending;
    uint8_t *dmem, *imem;    /* RSP_MEM_SIZE bytes each, big-endian */
    const RspBus *bus;
    uint64_t vu_unimplemented; /* COP2/LWC2/SWC2 seen before the VU exists */
} Rsp;

void rsp_init(Rsp *rsp, uint8_t *dmem, uint8_t *imem, const RspBus *bus);

/* SP_PC write: PC[11:2]; discards a pending branch (n64brew: "Writes will
   also reset the RSP CPU core pipeline"). */
void rsp_set_pc(Rsp *rsp, uint32_t pc);

/* Fetch from IMEM at pc and execute one instruction. */
void rsp_step(Rsp *rsp);

#endif
