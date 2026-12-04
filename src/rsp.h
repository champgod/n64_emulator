/*
 * RSP (Reality Signal Processor) CPU core: the scalar unit (SU) and, from
 * step 2, the vector unit (VU).
 *
 * Sources, in order:
 *  - n64brew wiki "Reality Signal Processor/CPU Core" (the RSP's differences
 *    from a MIPS R4000 32-bit core) and "Reality Signal Processor/Interface";
 *    for everything the wiki defers to "standard MIPS documentation", the
 *    NEC VR4300 manual's 32-bit instruction descriptions.
 *  - nemu64-test's RSP tests (hardware-verified) where the wiki is silent;
 *    for the general algorithm behind them, ares (n64/rsp/interpreter-vpu.cpp),
 *    checked against nemu64-test's expected-value formulas.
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
    /* Vector unit: 32 registers of 16 bytes, byte 0 the most significant
       (lane i = bytes 2i, 2i+1; wiki "Vector registers and glossary"). */
    uint8_t vr[32][16];
    uint16_t vco, vcc; /* control registers (CFC2/CTC2) */
    uint8_t vce;
    /* Accumulator: 8 lanes of 48 bits (wiki "Accumulator"), held in bits
       47:0, upper bits zero; always treated as signed. */
    uint64_t acc[8];
    /* VRCP/VRSQ state (hardware, NOT FROM THE WIKI): VRCPH/VRSQH latch the
       high input half (div_in, valid flag div_dp) for VRCPL/VRSQL, and read
       the high half of the last result (div_out). */
    uint16_t div_in, div_out;
    uint8_t div_dp;
    /* speed: decoded-instruction cache, one entry per IMEM word (rsp.c):
       the word decoded and its handler; checked against IMEM every step */
    uint32_t dec_word[RSP_MEM_SIZE / 4];
    void (*dec_fn[RSP_MEM_SIZE / 4])(struct Rsp *rsp, uint32_t instr, uint32_t cur);
} Rsp;

void rsp_init(Rsp *rsp, uint8_t *dmem, uint8_t *imem, const RspBus *bus);

/* SP_PC write: PC[11:2]; discards a pending branch (n64brew: "Writes will
   also reset the RSP CPU core pipeline"). */
void rsp_set_pc(Rsp *rsp, uint32_t pc);

/* Fetch from IMEM at pc and execute one instruction. */
void rsp_step(Rsp *rsp);

#endif
