/*
 * Minimal N64 system around the VR4300: memory map, RCP interface registers,
 * DMA engines, MI interrupts and an HLE of the PIF boot step.
 *
 * Reference for everything here is the n64brew wiki (memory map, RCP
 * register descriptions) and libdragon's IPL3 sources, not the NEC VR4300
 * manual, which does not cover the RCP. Behaviour that is simplified or
 * uncertain is listed in docs/overnight.md ("System layer").
 *
 * The RSP runs alongside the CPU (rsp.c), the RDP on its command DMA
 * (rdp.c), joybus/controllers in the PIF (pif.c), saves (save.c), the AI's
 * sample DMA (audio_out). Not emulated:
 * caches, cycle-accurate DMA timing (all DMAs but the AI's complete
 * instantly).
 */
#ifndef N64SYS_H
#define N64SYS_H

#include <stddef.h>
#include <stdint.h>

#include "rsp.h"
#include "rdp.h"
#include "vi.h"
#include "pif.h"
#include "save.h"
#include "vr4300.h"

#define N64_RDRAM_SIZE 0x800000u /* 8 MiB (expansion pak fitted) */

/* MI_INTERRUPT / MI_MASK bits */
enum { N64_MI_SP = 0x01, N64_MI_SI = 0x02, N64_MI_AI = 0x04, N64_MI_VI = 0x08,
       N64_MI_PI = 0x10, N64_MI_DP = 0x20 };

/* SP_STATUS read bits */
#define N64_SP_HALTED   0x001u
#define N64_SP_BROKE    0x002u
#define N64_SP_SSTEP    0x020u
#define N64_SP_INTBREAK 0x040u

/* PClocks per VI line: (H_TOTAL + 1) VI clocks (wiki "Video Interface":
   NTSC H_TOTAL 3093, VI clock 48.681812 MHz, so 63.56 us) at the CPU's
   93.75 MHz, rounded: 5958. Used while H_TOTAL is 0 (VI not set up); a
   game's own H_TOTAL then sets the length (n64sys_tick).
   History: was 1490, a factor of 4 too short (the VI ran 4x too fast
   against the CPU); found when the front end measured fields per second. */
#define N64_PCLOCKS_PER_VI_LINE 5958u

/* PClocks a cart write latch stays visible (hardware: between ~30 and ~330
   instructions in nemu64-test's decay test). Approximate. */
#define N64_CART_LATCH_PCLOCKS 150u

typedef void (*N64TextOut)(void *ctx, const char *text, size_t len);
typedef void (*N64AudioOut)(void *ctx, int16_t left, int16_t right);

typedef struct N64Sys {
    Vr4300 cpu;
    Vr4300Bus bus;

    uint8_t *rdram;      /* N64_RDRAM_SIZE bytes */
    uint8_t *rdram_hidden; /* N64_RDRAM_SIZE / 2: RDRAM's hidden bits as the RDP keeps them */
    uint8_t spmem[0x2000]; /* DMEM 0x0000-0x0FFF, IMEM 0x1000-0x1FFF */
    const uint8_t *rom;
    size_t rom_size;
    uint8_t pif_ram[64];
    PifJoy joy;          /* parsed joybus frame and controller state (pif.c) */
    int pif_boot_done;   /* command 0x08 (terminate boot) seen */
    unsigned cic;        /* cartridge CIC model (pif_cic_detect), set by n64sys_init */
    uint32_t cic_seed;
    Save save;           /* cartridge save (SRAM / FlashRAM / EEPROM), type from save_detect;
                            a front end may save_init another type and load data */
    uint8_t isv_buf[0x200]; /* ISViewer buffer at cart 0x03FF0020 */

    /* SP interface (0x04040000) */
    uint32_t sp_mem_addr, sp_dram_addr, sp_rd_len, sp_wr_len, sp_status, sp_semaphore;
    /* RSP core (SP_PC is rsp.pc). Runs at the RCP clock, 62.5 MHz, against
       the CPU's 93.75 MHz: 2 RSP instructions per 3 CPU steps. */
    Rsp rsp;
    RspBus rsp_bus;
    uint32_t rsp_clock;
    /* DP command (0x04100000) */
    Rdp rdp;
    RdpBus rdp_bus;
    /* MI (0x04300000) */
    uint32_t mi_mode, mi_intr, mi_mask;
    /* VI (0x04400000), 14 registers; vi[4] is V_CURRENT */
    uint32_t vi[14];
    uint32_t vi_line_clock;
    uint32_t vi_line_htotal, vi_line_len; /* speed: line length cached for this H_TOTAL */
    /* speed: PClocks stepped but not yet applied to the VI line clock, AI
       and cart latch, and PClocks until the next of their events; applied
       at that event and before any register access (n64sys_sync) */
    uint32_t tick_pending, tick_left;
    /* AI (0x04500000): ai[0] DRAM_ADDR, ai[2] CONTROL, ai[4] DACRATE, ai[5]
       BITRATE as written; the DMA queue (wiki: double-buffered) */
    uint32_t ai[6];
    uint32_t ai_addr[2], ai_len[2];
    unsigned ai_count;     /* buffers queued: 0, 1 (playing), 2 (FULL) */
    uint64_t ai_clock;     /* VI-clock-scaled time towards the next sample */
    N64AudioOut audio_out; /* receives each sample played; may be NULL */
    void *audio_ctx;
    /* PI (0x04600000) */
    uint32_t pi_dram, pi_cart, pi_rd_len, pi_wr_len, pi_dom[8];
    /* PI bus write latch: a CPU write to the cart is returned by the next
       cart read, then decays (nemu64-test cart_memory/write.rs). */
    uint32_t cart_latch, cart_latch_age;
    int cart_latch_valid;
    /* RI (0x04700000) */
    uint32_t ri[8];
    /* SI (0x04800000) */
    uint32_t si_dram;

    N64TextOut text_out; /* ISViewer output; may be NULL */
    void *text_ctx;
    uint64_t unmapped_accesses; /* reads/writes to addresses nothing answers */
} N64Sys;

/* Set up the system with a cartridge image (big-endian .z64, kept by
   reference). Returns 0 on success, -1 if RDRAM cannot be allocated. */
int n64sys_init(N64Sys *sys, const uint8_t *rom, size_t rom_size);
void n64sys_free(N64Sys *sys);
/* Speed only, same results: execute RDP commands on a thread of their own
   (rdp_set_async); every RDRAM access then waits for queued commands that
   may touch it. Read RDP state (sys->rdp) only after rdp_drain. */
void n64sys_set_rdp_async(N64Sys *sys, int on);
/* vi_scanout of the current picture (after the RDP has drawn what it reads) */
void n64sys_scanout(N64Sys *sys, ViFrame *out);

/*
 * HLE of the PIF boot ROM (IPL1/IPL2) for a cold boot of an NTSC cartridge
 * with the CIC found by n64sys_init (seed in s6 and PIF RAM 0x24):
 * copy cart 0x40..0xFFF to DMEM 0x40, CPU register and CP0 state as IPL2
 * leaves it, PC = 0xA4000040. RI_SELECT is set nonzero so that IPL3 skips
 * RDRAM initialisation (as the libdragon/nemu64-test READMEs suggest).
 */
void n64sys_hle_boot(N64Sys *sys);

/* Execute one CPU instruction (taking any exception) and advance the VI. */
Vr4300Result n64sys_step(N64Sys *sys);

/* Speed: if the CPU is in an idle loop (`b .` or `j .` with a NOP), apply
   up to max_steps steps of it at once, stopping before any event; returns
   the steps applied (0: none, step normally). Same state as stepping. */
uint64_t n64sys_idle_skip(N64Sys *sys, uint64_t max_steps);
/* Cheap precondition for n64sys_idle_skip: the last instruction was the
   delay slot of a branch to itself (pc is back at the branch) */
static inline int n64sys_maybe_idle(const N64Sys *sys) {
    return sys->cpu.in_delay_slot && sys->cpu.cur_pc == sys->cpu.pc + 4;
}

/* Apply the PClocks n64sys_step has counted but not yet applied (the VI
   line clock, AI and cart latch advance lazily between events): after it
   vi_line_clock, ai_clock and cart_latch_age are exact. Register accesses
   do it themselves; call it before reading those fields directly. */
void n64sys_sync(N64Sys *sys);

/* Advance the VI line counter by n PClocks (VI interrupt on V_INTR). */
void n64sys_tick(N64Sys *sys, uint32_t pclocks);

/* The AI's sample rate in Hz: the video clock (NTSC 48.681812 MHz) /
   (DACRATE + 1) (wiki "Audio Interface") */
uint32_t n64sys_ai_rate(const N64Sys *sys);

#endif
