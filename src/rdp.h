/*
 * RDP (Reality Display Processor): command interface (DPC registers, the
 * command DMA from RDRAM or DMEM/XBUS) and command processing.
 *
 * Step 3a: the interface, command parsing for every command (lengths per the
 * wiki), SYNC_FULL, and FILL-mode rectangles (SET_COLOR_IMAGE, SET_SCISSOR,
 * SET_OTHER_MODES cycle type, SET_FILL_COLOR, FILL_RECTANGLE). Every other
 * drawing command and every other cycle type is parsed and counted in
 * not_drawn, not drawn yet (later steps).
 *
 * Sources, in order: n64brew wiki "Reality Display Processor/Interface" and
 * "Reality Display Processor/Commands"; nemu64-test's RDP tests (hardware)
 * where the wiki is silent. Choices the sources do not settle are marked
 * NOT FROM THE WIKI and listed in docs/overnight.md ("RDP").
 */
#ifndef RDP_H
#define RDP_H

#include <stdint.h>

/* DPC_STATUS read bits (wiki) */
enum {
    RDP_ST_XBUS = 1u << 0, RDP_ST_FREEZE = 1u << 1, RDP_ST_FLUSH = 1u << 2, RDP_ST_GCLK = 1u << 3,
    RDP_ST_TMEM_BUSY = 1u << 4, RDP_ST_PIPE_BUSY = 1u << 5, RDP_ST_CMD_BUSY = 1u << 6,
    RDP_ST_CBUF_READY = 1u << 7, RDP_ST_DMA_BUSY = 1u << 8, RDP_ST_END_PENDING = 1u << 9,
    RDP_ST_START_PENDING = 1u << 10
};

typedef struct RdpBus {
    void *ctx;
    uint8_t *rdram;       /* big-endian bytes */
    uint32_t rdram_size;
    uint8_t *dmem;        /* 0x1000 bytes */
    void (*interrupt)(void *ctx); /* SYNC_FULL: raise the MI DP interrupt */
} RdpBus;

typedef struct Rdp {
    const RdpBus *bus;
    /* Interface */
    uint32_t start;        /* DPC_START as read: the latched (pending) start */
    uint32_t end;          /* DPC_END as read: the last value written */
    uint32_t current;      /* DPC_CURRENT: fetch pointer of the running transfer */
    uint32_t run_end;      /* end of the running transfer */
    uint32_t flags;        /* XBUS, FREEZE, FLUSH, PIPE_BUSY, GCLK, START/END_PENDING */
    /* Command FIFO: words fetched but not yet forming a whole command */
    uint64_t cmd[22];
    unsigned ncmd;
    /* State set by commands */
    uint32_t ci_addr, ci_width; /* color image: address, width in pixels */
    unsigned ci_format, ci_size;
    uint32_t sc_ulx, sc_uly, sc_lrx, sc_lry; /* scissor, u10.2 */
    unsigned sc_field, sc_odd;
    uint64_t other_modes;
    uint32_t fill_color;
    uint64_t not_drawn;   /* drawing commands not emulated yet */
    uint64_t commands;    /* commands executed */
} Rdp;

void rdp_init(Rdp *rdp, const RdpBus *bus);
uint32_t rdp_read(Rdp *rdp, unsigned reg);              /* reg 0..7 */
void rdp_write(Rdp *rdp, unsigned reg, uint32_t value); /* reg 0..7 */

#endif
