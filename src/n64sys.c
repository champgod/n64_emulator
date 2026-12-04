/*
 * Minimal N64 system around the VR4300. See n64sys.h for scope and sources.
 *
 * Physical memory map (n64brew "Memory map"):
 *   0x00000000-0x007FFFFF  RDRAM (8 MiB)
 *   0x00800000-0x03EFFFFF  unmapped RDRAM space: reads 0, writes ignored
 *   0x03F00000-0x03FFFFFF  RDRAM registers (not modelled: 0)
 *   0x04000000-0x0403FFFF  SP DMEM/IMEM, mirrored every 8 KiB
 *   0x04040000-0x0407FFFF  SP registers (mirrored every 0x20)
 *   0x04080000-0x040FFFFF  SP_PC, SP_IBIST
 *   0x04100000             DP command registers
 *   0x04300000             MI     0x04400000  VI     0x04500000  AI
 *   0x04600000             PI     0x04700000  RI     0x04800000  SI
 *   0x05000000-0x07FFFFFF  64DD (nothing fitted: 0)
 *   0x08000000-0x0FFFFFFF  cart domain 2: SRAM / FlashRAM (save.c), else 0
 *   0x10000000-0x1FBFFFFF  cart domain 1 address 2 (ROM; ISViewer at 0x13FF0000)
 *   0x1FC00000-0x1FC007BF  PIF ROM (locked after boot: reads 0)
 *   0x1FC007C0-0x1FC007FF  PIF RAM
 */
#include "n64sys.h"

#include <stdlib.h>
#include <string.h>

#define SP_MEM_BASE  0x04000000u
#define SP_REG_BASE  0x04040000u
#define SP_PC_BASE   0x04080000u
#define DP_BASE      0x04100000u
#define MI_BASE      0x04300000u
#define VI_BASE      0x04400000u
#define AI_BASE      0x04500000u
#define PI_BASE      0x04600000u
#define RI_BASE      0x04700000u
#define SI_BASE      0x04800000u
#define CART_BASE    0x10000000u
#define CART_END     0x1FC00000u
#define PIF_RAM_BASE 0x1FC007C0u
#define DOM2_BASE    0x08000000u
#define DOM2_END     0x10000000u
#define ISV_LEN_ADDR 0x13FF0014u
#define ISV_BUF_ADDR 0x13FF0020u

#define MI_VERSION_VALUE 0x02020102u /* RSP 2, RDP 2, RAC 1, IO 2 (n64brew MI_VERSION) */

/* ---- interrupts ------------------------------------------------------------ */

/* MI drives the CPU's Int0 pin (IP2) with (MI_INTERRUPT & MI_MASK) != 0. */
static void mi_update(N64Sys *s) {
    vr4300_set_int_pins(&s->cpu, (s->mi_intr & s->mi_mask) ? 1u : 0u);
}

static void mi_raise(N64Sys *s, uint32_t bit) {
    s->mi_intr |= bit;
    mi_update(s);
}

static void mi_clear(N64Sys *s, uint32_t bit) {
    s->mi_intr &= ~bit;
    mi_update(s);
}

/* ---- helpers --------------------------------------------------------------- */

static uint64_t get_be(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++)
        v = (v << 8) | p[i];
    return v;
}

static void put_be(uint8_t *p, unsigned n, uint64_t v) {
    for (unsigned i = n; i-- > 0;) {
        p[i] = (uint8_t)v;
        v >>= 8;
    }
}

/*
 * The RCP side of the CPU bus is 32 bits wide (nemu64-test sp_memory,
 * pif_memory, cart_memory). A store of `size` bytes at a puts the source
 * register shifted into its byte lane on the bus, and the whole 32-bit word
 * is written: SB/SH write (rt << 8 * (4 - size - (a & 3))) truncated to 32
 * bits; SD writes only the upper 32 bits. val is the full source register
 * (see Vr4300Bus).
 */
static uint32_t rcp_bus_word(uint32_t a, unsigned size, uint64_t val) {
    if (size == 8)
        return (uint32_t)(val >> 32);
    if (size == 4)
        return (uint32_t)val;
    return (uint32_t)(val << (8u * (4u - size - (a & 3u))));
}

/* RDRAM registers (0x03F00000..): read-only values seen on hardware after
   boot, repeating every 0x40 bytes (nemu64-test rdram_regs.rs). */
static const uint32_t rdram_regs[16] = { 0xB4190010u, 0, 0x2B3B1A0Bu, 0, 0, 0, 0x101C0A04u, 0,
                                         0, 0, 0, 0, 0, 0, 0, 0 };

/* One byte of RDRAM as seen by DMA: beyond 8 MiB reads 0, writes are lost. */
/* Every RDRAM access other than the CPU's fast path (which checks the same
   guard) waits for queued RDP commands that may touch it (rdp_set_async) */
_Static_assert(RDP_PAGE_SHIFT == VR4300_GUARD_SHIFT, "the CPU's guard pages are the RDP's");
static inline void ram_guard(const N64Sys *s, uint32_t a, uint32_t len, int write) {
    const uint64_t *g = write ? s->bus.guard_rw : s->bus.guard_w;
    if (g && (g[(a & 0xFFFFFFu) >> RDP_PAGE_SHIFT] > __atomic_load_n(s->bus.guard_done, __ATOMIC_ACQUIRE) || len > 1))
        rdp_fence((Rdp *)&s->rdp, a, len, write);
}
static uint8_t rdram_get(const N64Sys *s, uint32_t a) {
    ram_guard(s, a, 1, 0);
    return a < N64_RDRAM_SIZE ? s->rdram[a] : 0;
}
static void rdram_set(N64Sys *s, uint32_t a, uint8_t v) {
    ram_guard(s, a, 1, 1);
    if (a < N64_RDRAM_SIZE)
        s->rdram[a] = v;
}

/* Cartridge byte at a PI bus address. Outside the ROM image the bus returns
   the low 16 bits of the (halfword) address (n64brew "PI open bus"). */
static uint8_t cart_get(const N64Sys *s, uint32_t a) {
    if (a >= CART_BASE && a < CART_END) {
        uint32_t off = a - CART_BASE;
        if (a >= ISV_BUF_ADDR && a < ISV_BUF_ADDR + sizeof s->isv_buf)
            return s->isv_buf[a - ISV_BUF_ADDR];
        if (off < s->rom_size)
            return s->rom[off];
        uint32_t half = (a & ~1u) & 0xFFFFu;
        return (uint8_t)((a & 1u) ? half : half >> 8);
    }
    int v = save_dom2_read(&s->save, a); /* domain 2: SRAM / FlashRAM */
    return v >= 0 ? (uint8_t)v : 0;       /* 64DD / no save: nothing fitted */
}

/* ---- SP (RSP interface) ---------------------------------------------------- */

/*
 * SP DMA (n64brew "RSP Interface"): RSP_ADDR bit 12 selects IMEM, bits 11:3
 * the address; DRAM_ADDR bits 23:3. Length register: bits 11:0 length - 1
 * (rounded up to a multiple of 8), bits 19:12 count - 1, bits 31:20 skip.
 * The SPMEM address wraps inside the selected 4 KiB bank. Completes at once.
 */
static void sp_dma(N64Sys *s, uint32_t lenreg, int to_rdram) {
    uint32_t len = ((lenreg & 0xFFFu) | 7u) + 1u;
    uint32_t count = ((lenreg >> 12) & 0xFFu) + 1u;
    uint32_t skip = (lenreg >> 20) & 0xFF8u;
    uint32_t bank = s->sp_mem_addr & 0x1000u;
    uint32_t mem = s->sp_mem_addr & 0xFF8u;
    uint32_t dram = s->sp_dram_addr & 0xFFFFF8u;
    for (uint32_t row = 0; row < count; row++) {
        for (uint32_t i = 0; i < len; i++) {
            uint8_t *m = &s->spmem[bank | ((mem + i) & 0xFFFu)];
            if (to_rdram)
                rdram_set(s, (dram + i) & 0xFFFFFFu, *m);
            else
                *m = rdram_get(s, (dram + i) & 0xFFFFFFu);
        }
        mem = (mem + len) & 0xFFFu;
        dram = (dram + len + skip) & 0xFFFFFFu;
    }
    s->sp_mem_addr = bank | mem;
    s->sp_dram_addr = dram;
    /* After a transfer the length field reads back 0xFF8, count 0 (n64brew). */
    uint32_t done = (lenreg & 0xFFF00000u) | 0xFF8u;
    if (to_rdram)
        s->sp_wr_len = done;
    else
        s->sp_rd_len = done;
}

/*
 * SP_STATUS write (n64brew): bit pairs clear/set for halt (0/1), clear
 * broke (2), clear/set interrupt (3/4), sstep (5/6), intbreak (7/8),
 * signals 0-7 (9/10 ... 23/24).
 *
 * Clearing halt lets the RSP run from SP_PC (n64sys_step). History: before
 * the RSP core existed, starting it acted as an immediate BREAK.
 */
static void sp_status_write(N64Sys *s, uint32_t v) {
    uint32_t st = s->sp_status;
    if ((v & 1u) && !(v & 2u)) st &= ~N64_SP_HALTED;
    if ((v & 2u) && !(v & 1u)) st |= N64_SP_HALTED;
    if (v & 4u) st &= ~N64_SP_BROKE;
    if ((v & 8u) && !(v & 16u)) mi_clear(s, N64_MI_SP);
    if ((v & 16u) && !(v & 8u)) mi_raise(s, N64_MI_SP);
    if ((v & 32u) && !(v & 64u)) st &= ~N64_SP_SSTEP;
    if ((v & 64u) && !(v & 32u)) st |= N64_SP_SSTEP;
    if ((v & 128u) && !(v & 256u)) st &= ~N64_SP_INTBREAK;
    if ((v & 256u) && !(v & 128u)) st |= N64_SP_INTBREAK;
    for (unsigned sig = 0; sig < 8; sig++) {
        uint32_t clr = 1u << (9 + 2 * sig), set = clr << 1, bit = 1u << (7 + sig);
        if ((v & clr) && !(v & set)) st &= ~bit;
        if ((v & set) && !(v & clr)) st |= bit;
    }
    s->sp_status = st;
}

/* BREAK (n64brew Interface, SP_STATUS): sets BROKE and HALTED; with
   INTBREAK set, also raises the SP interrupt. */
static void rsp_break(void *ctx) {
    N64Sys *s = ctx;
    s->sp_status |= N64_SP_HALTED | N64_SP_BROKE;
    if (s->sp_status & N64_SP_INTBREAK)
        mi_raise(s, N64_MI_SP);
}

static uint32_t sp_reg_read(N64Sys *s, uint32_t a) {
    switch ((a & 0x1Fu) >> 2) {
    case 0: return s->sp_mem_addr;
    case 1: return s->sp_dram_addr;
    case 2: return s->sp_rd_len;
    case 3: return s->sp_wr_len;
    case 4: return s->sp_status; /* DMA busy/full, IO busy: never */
    case 5: return 0;            /* SP_DMA_FULL */
    case 6: return 0;            /* SP_DMA_BUSY */
    default: {                   /* SP_SEMAPHORE: read returns it, then sets it */
        uint32_t v = s->sp_semaphore;
        s->sp_semaphore = 1;
        return v;
    }
    }
}

static void sp_reg_write(N64Sys *s, uint32_t a, uint32_t v) {
    switch ((a & 0x1Fu) >> 2) {
    case 0: s->sp_mem_addr = v & 0x1FF8u; break;
    case 1: s->sp_dram_addr = v & 0xFFFFF8u; break;
    case 2: s->sp_rd_len = v; sp_dma(s, v, 0); break;
    case 3: s->sp_wr_len = v; sp_dma(s, v, 1); break;
    case 4: sp_status_write(s, v); break;
    case 7: s->sp_semaphore = 0; break;
    default: break; /* DMA_FULL, DMA_BUSY read-only */
    }
}

/* ---- PI ---------------------------------------------------------------------- */

/*
 * PI DMA cart -> RDRAM (WR_LEN), following ares (pi/dma.cpp), which matches
 * nemu64-test's DMA tests: the transfer is split into blocks of at most 128
 * bytes that never cross a 2 KiB RDRAM page; the cart is read in halfwords;
 * a misaligned DRAM address loses `misalign` bytes at the end of a block; a
 * short first block is written bytewise. Completes at once.
 */
static void pi_dma_to_rdram(N64Sys *s, uint32_t lenreg) {
    uint8_t mem[128];
    int32_t length = (int32_t)(lenreg & 0xFFFFFFu) + 1;
    int32_t max_block = 128;
    int first = 1;
    uint32_t dram = s->pi_dram, cart = s->pi_cart;
    while (length > 0) {
        int32_t misalign = (int32_t)(dram & 7u);
        int32_t dist = 0x800 - (int32_t)(dram & 0x7FFu);
        int32_t block = max_block - misalign < dist ? max_block - misalign : dist;
        int32_t cur = length < block ? length : block;
        for (int32_t i = 0; i < cur; i += 2) {
            mem[i] = cart_get(s, cart);
            mem[i + 1] = cart_get(s, cart + 1);
            cart += 2;
            length -= 2;
        }
        if (first && cur < 127 - misalign) {
            for (int32_t i = 0; i < cur - misalign; i++)
                rdram_set(s, (dram++) & 0xFFFFFFu, mem[i]);
        } else {
            for (int32_t i = 0; i < cur - misalign; i += 2) {
                rdram_set(s, (dram++) & 0xFFFFFFu, mem[i]);
                rdram_set(s, (dram++) & 0xFFFFFFu, mem[i + 1]);
            }
        }
        dram = (dram + 7u) & ~7u;
        s->pi_wr_len = cur <= 8 ? (uint32_t)(127 - misalign) : 127u;
        first = 0;
        max_block = dist < 8 ? 128 - misalign : 128;
    }
    s->pi_dram = dram & 0xFFFFFEu;
    s->pi_cart = cart;
    mi_raise(s, N64_MI_PI);
}

/* PI DMA RDRAM -> cart (RD_LEN): (len | 1) + 1 bytes. The ISViewer buffer
   and domain 2 saves (SRAM, FlashRAM page buffer) take writes. */
static void pi_dma_to_cart(N64Sys *s, uint32_t lenreg) {
    uint32_t len = ((lenreg & 0xFFFFFFu) | 1u) + 1u;
    uint32_t dram = s->pi_dram, cart = s->pi_cart;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t c = cart + i;
        if (c >= ISV_BUF_ADDR && c < ISV_BUF_ADDR + sizeof s->isv_buf)
            s->isv_buf[c - ISV_BUF_ADDR] = rdram_get(s, (dram + i) & 0xFFFFFFu);
        else if (c >= DOM2_BASE && c < DOM2_END)
            save_dom2_write(&s->save, c, rdram_get(s, (dram + i) & 0xFFFFFFu));
    }
    s->pi_dram = (dram + len) & 0xFFFFFEu;
    s->pi_cart = cart + len;
    mi_raise(s, N64_MI_PI);
}

static uint32_t pi_reg_read(N64Sys *s, uint32_t a) {
    uint32_t r = (a & 0x3Fu) >> 2;
    switch (r) {
    case 0: return s->pi_dram;
    case 1: return s->pi_cart;
    case 2: return s->pi_rd_len;
    case 3: return s->pi_wr_len;
    case 4: /* DMA never busy; IO busy while a cart write is latched */
        return ((s->mi_intr & N64_MI_PI) ? 8u : 0u) | (s->cart_latch_valid ? 2u : 0u);
    default: return r - 5 < 8 ? s->pi_dom[r - 5] : 0;
    }
}

static void pi_reg_write(N64Sys *s, uint32_t a, uint32_t v) {
    uint32_t r = (a & 0x3Fu) >> 2;
    switch (r) {
    case 0: s->pi_dram = v & 0xFFFFFEu; break;
    case 1: s->pi_cart = v & ~1u; break;
    case 2: s->pi_rd_len = v; pi_dma_to_cart(s, v); break;
    case 3: s->pi_wr_len = v; pi_dma_to_rdram(s, v); break;
    case 4: if (v & 2u) mi_clear(s, N64_MI_PI); break; /* bit 0 = reset: nothing in flight */
    default: if (r - 5 < 8) s->pi_dom[r - 5] = v & 0xFFu; break;
    }
}

/* ---- SI / PIF ----------------------------------------------------------------- */

/* Joybus channel 4: the cartridge's EEPROM, if it has one */
static int cart_joybus(void *ctx, const uint8_t *cmd, unsigned tx, uint8_t *out) {
    N64Sys *s = ctx;
    if (s->save.type != SAVE_EEP4K && s->save.type != SAVE_EEP16K) return -2;
    return save_eeprom_cmd(&s->save, cmd, tx, out);
}

/* After a write to PIF RAM (SI DMA or CPU), the PIF looks at the command
   byte (wiki "PIF-NUS"): 0x01 parses the joybus frame and is cleared; the
   first 0x08 (terminate boot) clears the byte (ares: WaitTerminateBoot).
   The boot steps before it (0x10/0x20/0x40) belong to IPL2, which is HLE. */
static void pif_command(N64Sys *s) {
    uint8_t *cmd = &s->pif_ram[0x3F];
    if (*cmd & 0x01u) {
        *cmd &= (uint8_t)~0x01u;
        pif_joy_parse(&s->joy, s->pif_ram);
    }
    if (!s->pif_boot_done && (*cmd & 0x08u)) {
        *cmd = 0;
        s->pif_boot_done = 1;
    }
}

/* SI DMA, 64 bytes, then the SI interrupt. A read of PIF RAM first runs the
   joybus frame, or the CIC challenge when command bit 0x02 is set (wiki
   "PIF-NUS"; ares PIF::intA). */
static void si_dma(N64Sys *s, int to_rdram) {
    uint32_t dram = s->si_dram & 0xFFFFF8u;
    if (to_rdram) {
        if (s->pif_ram[0x3F] & 0x02u) {
            if (s->cic == 6105) pif_cic_challenge(s->pif_ram);
        } else {
            pif_joy_run(&s->joy, s->pif_ram);
        }
    }
    for (uint32_t i = 0; i < 64; i++) {
        if (to_rdram)
            rdram_set(s, dram + i, s->pif_ram[i]);
        else
            s->pif_ram[i] = rdram_get(s, dram + i);
    }
    if (!to_rdram) pif_command(s);
    mi_raise(s, N64_MI_SI);
}

/* ---- AI ------------------------------------------------------------------------ */

/*
 * wiki "Audio Interface": writing AI_LENGTH queues a DMA of LENGTH bytes
 * (bits 17:3) from AI_DRAM_ADDR; two can be queued (one playing, one
 * pending: FULL). "The AI IRQ is triggered when a DMA transfer starts, not
 * when it ends." AI_LENGTH reads the bytes left of the playing buffer, and
 * the write-only registers read as AI_LENGTH. AI_STATUS: bit 31 and bit 0
 * FULL, bit 30 BUSY, bit 25 ENABLED (AI_CONTROL bit 0); writing it
 * acknowledges the interrupt. Samples play at the video clock / (DACRATE +
 * 1) while DMA is enabled.
 * NOT FROM THE WIKI: samples are 32-bit words, left in the upper halfword
 * (ares); a zero length queues nothing; a third buffer while FULL is
 * dropped. Not modelled: the 8 KiB delayed-carry bug, COUNT/WC/BC.
 */
#define AI_VI_CLOCK 48681812u
#define AI_CPU_CLOCK 93750000u

uint32_t n64sys_ai_rate(const N64Sys *s) { return AI_VI_CLOCK / ((s->ai[4] & 0x3FFFu) + 1u); }

static uint32_t ai_reg_read(N64Sys *s, uint32_t a) {
    uint32_t r = (a & 0x1Fu) >> 2, len = s->ai_count ? s->ai_len[0] : 0u;
    if (r != 3) return len;
    uint32_t full = s->ai_count == 2 ? 0x80000001u : 0u;
    return full | (s->ai_count ? 1u << 30 : 0u) | ((s->ai[2] & 1u) << 25);
}

static void ai_reg_write(N64Sys *s, uint32_t a, uint32_t v) {
    uint32_t r = (a & 0x1Fu) >> 2;
    switch (r) {
    case 0: s->ai[0] = v & 0xFFFFF8u; break;
    case 1: {
        uint32_t len = v & 0x3FFF8u;
        if (!len || s->ai_count == 2) break;
        s->ai_addr[s->ai_count] = s->ai[0];
        s->ai_len[s->ai_count] = len;
        if (s->ai_count++ == 0) { s->ai_clock = 0; mi_raise(s, N64_MI_AI); } /* starts now */
        break;
    }
    case 2: s->ai[2] = v & 1u; break;
    case 3: mi_clear(s, N64_MI_AI); break;
    case 4: s->ai[4] = v & 0x3FFFu; break;
    case 5: s->ai[5] = v & 0xFu; break;
    default: break;
    }
}

static void ai_tick(N64Sys *s, uint32_t pclocks) {
    s->ai_clock += (uint64_t)pclocks * AI_VI_CLOCK;
    uint64_t period = (uint64_t)((s->ai[4] & 0x3FFFu) + 1u) * AI_CPU_CLOCK; /* one sample */
    while (s->ai_count && s->ai_clock >= period) {
        s->ai_clock -= period;
        uint32_t w = (uint32_t)rdram_get(s, s->ai_addr[0]) << 24 | (uint32_t)rdram_get(s, s->ai_addr[0] + 1) << 16 |
                     (uint32_t)rdram_get(s, s->ai_addr[0] + 2) << 8 | rdram_get(s, s->ai_addr[0] + 3);
        if (s->audio_out) s->audio_out(s->audio_ctx, (int16_t)(w >> 16), (int16_t)w);
        s->ai_addr[0] = (s->ai_addr[0] + 4u) & 0xFFFFFFu;
        s->ai_len[0] -= 4;
        if (s->ai_len[0] == 0 && --s->ai_count) {
            s->ai_addr[0] = s->ai_addr[1];
            s->ai_len[0] = s->ai_len[1];
            mi_raise(s, N64_MI_AI); /* the next buffer starts */
        }
    }
}

/* ---- MI ------------------------------------------------------------------------ */

static uint32_t mi_reg_read(N64Sys *s, uint32_t a) {
    switch ((a & 0xFu) >> 2) {
    case 0: return s->mi_mode;
    case 1: return MI_VERSION_VALUE;
    case 2: return s->mi_intr;
    default: return s->mi_mask;
    }
}

/* MI_MODE write (n64brew): 6:0 init length, 7/8 clear/set init mode,
   9/10 clear/set ebus mode, 11 clear DP interrupt, 12/13 clear/set upper
   mode. Read: 6:0 length, 7 init, 8 ebus, 9 upper. MI_MASK write: bit pairs
   clear/set for SP, SI, AI, VI, PI, DP; both set = no change. */
static void mi_reg_write(N64Sys *s, uint32_t a, uint32_t v) {
    switch ((a & 0xFu) >> 2) {
    case 0: {
        uint32_t m = (s->mi_mode & ~0x7Fu) | (v & 0x7Fu);
        if ((v & 0x080u) && !(v & 0x100u)) m &= ~0x080u;
        if ((v & 0x100u) && !(v & 0x080u)) m |= 0x080u;
        if ((v & 0x200u) && !(v & 0x400u)) m &= ~0x100u;
        if ((v & 0x400u) && !(v & 0x200u)) m |= 0x100u;
        if ((v & 0x1000u) && !(v & 0x2000u)) m &= ~0x200u;
        if ((v & 0x2000u) && !(v & 0x1000u)) m |= 0x200u;
        s->mi_mode = m;
        s->bus.fast_ram_writes = !(m & 0x80u); /* repeat mode: writes go through bus_write */
        if (v & 0x800u)
            mi_clear(s, N64_MI_DP);
        break;
    }
    case 3:
        for (unsigned i = 0; i < 6; i++) {
            uint32_t clr = 1u << (2 * i), set = clr << 1;
            if ((v & clr) && !(v & set)) s->mi_mask &= ~(1u << i);
            if ((v & set) && !(v & clr)) s->mi_mask |= 1u << i;
        }
        mi_update(s);
        break;
    default:
        break; /* MI_VERSION, MI_INTERRUPT are read-only */
    }
}

/* ---- MMIO dispatch (32-bit registers) ---------------------------------------------- */

static uint32_t mmio_read32(N64Sys *s, uint32_t a) {
    if (a >= SP_REG_BASE && a < SP_PC_BASE)
        return sp_reg_read(s, a);
    if (a >= SP_PC_BASE && a < DP_BASE)
        return (a & 4u) ? 0 : s->rsp.pc;
    if (a >= DP_BASE && a < DP_BASE + 0x100000u) {
        return rdp_read(&s->rdp, (a & 0x1Fu) >> 2); /* mirrors every 0x20 (wiki) */
    }
    if (a >= 0x04200000u && a < MI_BASE)
        return 0; /* DP span */
    if (a >= MI_BASE && a < VI_BASE)
        return mi_reg_read(s, a);
    if (a >= VI_BASE && a < AI_BASE) {
        uint32_t r = (a & 0x3Fu) >> 2;
        return r < 14 ? s->vi[r] : 0;
    }
    if (a >= AI_BASE && a < PI_BASE)
        return ai_reg_read(s, a);
    if (a >= PI_BASE && a < RI_BASE)
        return pi_reg_read(s, a);
    if (a >= RI_BASE && a < SI_BASE)
        return s->ri[(a & 0x1Fu) >> 2];
    if (a >= SI_BASE && a < SI_BASE + 0x100000u) {
        switch ((a & 0x1Fu) >> 2) {
        case 0: return s->si_dram;
        case 6: return (s->mi_intr & N64_MI_SI) ? 0x1000u : 0u; /* SI_STATUS */
        default: return 0;
        }
    }
    s->unmapped_accesses++;
    return 0;
}

static void mmio_write32(N64Sys *s, uint32_t a, uint32_t v) {
    if (a >= SP_REG_BASE && a < SP_PC_BASE) {
        sp_reg_write(s, a, v);
    } else if (a >= SP_PC_BASE && a < DP_BASE) {
        if (!(a & 4u))
            rsp_set_pc(&s->rsp, v);
    } else if (a >= DP_BASE && a < DP_BASE + 0x100000u) {
        /* History: before step 3a the RDP was not emulated; every DPC_END
           write raised the DP interrupt. It now comes from SYNC_FULL. */
        rdp_write(&s->rdp, (a & 0x1Fu) >> 2, v);
    } else if (a >= MI_BASE && a < VI_BASE) {
        mi_reg_write(s, a, v);
    } else if (a >= VI_BASE && a < AI_BASE) {
        uint32_t r = (a & 0x3Fu) >> 2;
        if (r == 4)
            mi_clear(s, N64_MI_VI); /* writing V_CURRENT clears the VI interrupt */
        else if (r < 14)
            s->vi[r] = v;
    } else if (a >= AI_BASE && a < PI_BASE) {
        ai_reg_write(s, a, v);
    } else if (a >= PI_BASE && a < RI_BASE) {
        pi_reg_write(s, a, v);
    } else if (a >= RI_BASE && a < SI_BASE) {
        s->ri[(a & 0x1Fu) >> 2] = v;
    } else if (a >= SI_BASE && a < SI_BASE + 0x100000u) {
        switch ((a & 0x1Fu) >> 2) {
        case 0: s->si_dram = v & 0xFFFFF8u; break;
        case 1: si_dma(s, 1); break;   /* PIF_AD_RD64B: PIF -> RDRAM */
        case 4: si_dma(s, 0); break;   /* PIF_AD_WR64B: RDRAM -> PIF */
        case 6: mi_clear(s, N64_MI_SI); break; /* SI_STATUS write */
        default: break;
        }
    } else {
        s->unmapped_accesses++;
    }
}

static int is_mmio(uint32_t a) {
    return (a >= SP_REG_BASE && a < 0x04900000u);
}

static uint32_t reg_read32(N64Sys *s, uint32_t a) {
    if (a >= 0x03F00000u && a < 0x04000000u)
        return rdram_regs[(a & 0x3Fu) >> 2];
    return mmio_read32(s, a);
}

/*
 * CPU read from the cart (nemu64-test cart_memory). A latched write is
 * returned once (its upper bits for narrow reads) and then dropped. 8- and
 * 16-bit reads see the halfword at ((a & ~1) + 2) & ~3: "every other word
 * can not be reached".
 */
static uint64_t cart_bus_read(N64Sys *s, uint32_t a, unsigned size) {
    if (s->cart_latch_valid && !(a >= ISV_BUF_ADDR && a < ISV_BUF_ADDR + sizeof s->isv_buf)) {
        uint32_t l = s->cart_latch;
        s->cart_latch_valid = 0;
        switch (size) {
        case 1: return l >> 24;
        case 2: return l >> 16;
        case 4: return l;
        default: { /* not covered by the tests: latch then the next ROM word */
            uint64_t lo = 0;
            for (unsigned i = 4; i < 8; i++)
                lo = (lo << 8) | cart_get(s, a + i);
            return ((uint64_t)l << 32) | lo;
        }
        }
    }
    if (size <= 2) {
        uint32_t h = ((a & ~1u) + 2u) & ~3u;
        uint32_t half = ((uint32_t)cart_get(s, h) << 8) | cart_get(s, h + 1);
        if (size == 2)
            return half;
        return (a & 1u) ? (half & 0xFFu) : (half >> 8);
    }
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v = (v << 8) | cart_get(s, a + i);
    return v;
}

/*
 * MI repeat mode (MI_MODE bit 7): the next CPU write to RDRAM is repeated
 * over repeat-length + 1 bytes, then the mode clears. Port of ares
 * (mi/bus.hpp writeRdramRepeat), which matches nemu64-test mi/repeat.rs.
 */
static void rdram_write_repeat(N64Sys *s, uint32_t address, unsigned size, uint64_t value) {
    uint32_t length = (s->mi_mode & 0x7Fu) + 1u;
    ram_guard(s, address & ~0x7FFu, 0x808u, 1); /* NEXT wraps inside 2 KiB; the tail may pass it */
    if (size == 1) {
        value &= 0xFFFFFFFFu >> (24u - (address & 3u) * 8u);
        value = (uint32_t)((value << 24) | (value >> 8));
    } else if (size == 2) {
        value &= 0xFFFFFFFFu >> (16u - (address & 2u) * 8u);
        value = (uint32_t)((value << 16) | (value >> 16));
    } else if (size == 4) {
        value = (uint32_t)value;
    }
    if (size != 8)
        value = (value << 32) | (uint32_t)value;
    uint32_t end = (address & ~7u) + length;
    if (end > N64_RDRAM_SIZE)
        end = N64_RDRAM_SIZE;
    if (end <= address)
        return;
    length = end - address;
#define NEXT(n) (address = (address & ~0x7FFu) | ((address + (n)) & 0x7FFu))
    if (address & 1u) {
        put_be(s->rdram + address, 1, value >> 56);
        value = (value << 8) | (value >> 56);
        NEXT(1u);
        length -= 1;
    }
    if ((address & 2u) && length >= 2) {
        put_be(s->rdram + address, 2, value >> 48);
        value = (value << 16) | (value >> 48);
        NEXT(2u);
        length -= 2;
    }
    if ((address & 4u) && length >= 4) {
        put_be(s->rdram + address, 4, value >> 32);
        value = (value << 32) | (value >> 32);
        NEXT(4u);
        length -= 4;
    }
    while (length >= 8) {
        put_be(s->rdram + address, 8, value);
        NEXT(8u);
        length -= 8;
    }
#undef NEXT
    if (length >= 4) {
        put_be(s->rdram + address, 4, value >> 32);
        value <<= 32;
        address += 4;
        length -= 4;
    }
    if (length >= 2) {
        put_be(s->rdram + address, 2, value >> 48);
        value <<= 16;
        address += 2;
        length -= 2;
    }
    if (length == 1)
        put_be(s->rdram + address, 1, value >> 56);
}

/* ---- CPU bus ------------------------------------------------------------------------- */

static void tick_resched(N64Sys *s);
static int bus_read_(N64Sys *s, uint32_t a, unsigned size, uint64_t *out);
static int bus_read(void *ctx, uint64_t addr64, unsigned size, uint64_t *out) {
    N64Sys *s = ctx;
    uint32_t a = (uint32_t)addr64;
    if (a >= N64_RDRAM_SIZE) n64sys_sync(s); /* registers may show the clocks' effects */
    return bus_read_(s, a, size, out);
}
static int bus_read_(N64Sys *s, uint32_t a, unsigned size, uint64_t *out) {
    if (a < N64_RDRAM_SIZE) {
        ram_guard(s, a, size, 0);
        *out = get_be(s->rdram + a, size);
    } else if (a < 0x03F00000u) {
        *out = 0; /* unmapped RDRAM space */
    } else if (a < 0x04000000u || is_mmio(a)) {
        /* 32-bit registers; narrower reads take their bytes of the word,
           64-bit reads two consecutive registers. */
        uint32_t w = a & ~3u;
        if (size == 8) {
            *out = ((uint64_t)reg_read32(s, w) << 32) | reg_read32(s, w + 4);
        } else {
            uint32_t v = reg_read32(s, w);
            unsigned shift = 8u * (4u - size - (a & 3u));
            *out = (v >> shift) & (size == 4 ? 0xFFFFFFFFu : (1u << (8 * size)) - 1u);
        }
    } else if (a < SP_REG_BASE) {
        *out = get_be(s->spmem + (a & 0x1FFFu), size);
    } else if (a >= CART_BASE && a < CART_END) {
        *out = cart_bus_read(s, a, size);
    } else if (a >= PIF_RAM_BASE && a < PIF_RAM_BASE + 64u) {
        *out = get_be(s->pif_ram + (a - PIF_RAM_BASE), size);
    } else if (a >= 0x1FC00000u && a < PIF_RAM_BASE) {
        *out = 0; /* PIF ROM is locked after boot */
    } else if (a >= DOM2_BASE && a < DOM2_END && s->save.type != SAVE_NONE) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++) v = (v << 8) | cart_get(s, a + i);
        *out = v;
    } else {
        if (a < 0x05000000u || a >= 0x1FC00800u)
            s->unmapped_accesses++;
        *out = 0;
    }
    return 0;
}

static int bus_write_(N64Sys *s, uint32_t a, unsigned size, uint64_t val);
static int bus_write(void *ctx, uint64_t addr64, unsigned size, uint64_t val) {
    N64Sys *s = ctx;
    uint32_t a = (uint32_t)addr64;
    if (a < N64_RDRAM_SIZE) return bus_write_(s, a, size, val);
    n64sys_sync(s);
    int r = bus_write_(s, a, size, val);
    tick_resched(s); /* the write may change a period or start an event */
    return r;
}
static int bus_write_(N64Sys *s, uint32_t a, unsigned size, uint64_t val) {
    if (a < 0x03F00000u && (s->mi_mode & 0x80u)) {
        s->mi_mode &= ~0x80u; /* repeat mode applies to one write */
        s->bus.fast_ram_writes = 1;
        rdram_write_repeat(s, a, size, val);
    } else if (a < N64_RDRAM_SIZE) {
        ram_guard(s, a, size, 1);
        put_be(s->rdram + a, size, val);
    } else if (a < 0x04000000u) {
        /* unmapped RDRAM space, RDRAM registers: ignored */
    } else if (a < SP_REG_BASE) {
        put_be(s->spmem + (a & 0x1FFCu), 4, rcp_bus_word(a, size, val));
    } else if (is_mmio(a)) {
        mmio_write32(s, a & ~3u, rcp_bus_word(a, size, val));
    } else if (a >= ISV_BUF_ADDR && a + size <= ISV_BUF_ADDR + sizeof s->isv_buf) {
        put_be(s->isv_buf + (a - ISV_BUF_ADDR), size, val);
    } else if (a == ISV_LEN_ADDR && size == 4) {
        uint32_t n = (uint32_t)val;
        if (n > sizeof s->isv_buf)
            n = sizeof s->isv_buf;
        if (s->text_out)
            s->text_out(s->text_ctx, (const char *)s->isv_buf, n);
    } else if (a >= CART_BASE && a < CART_END) {
        /* ROM is not written; the first write is latched (see cart_bus_read) */
        if (!s->cart_latch_valid) {
            s->cart_latch = rcp_bus_word(a, size, val);
            s->cart_latch_valid = 1;
            s->cart_latch_age = 0;
        }
    } else if (a >= PIF_RAM_BASE && a < PIF_RAM_BASE + 64u) {
        put_be(s->pif_ram + ((a - PIF_RAM_BASE) & ~3u), 4, rcp_bus_word(a, size, val));
        pif_command(s);
        mi_raise(s, N64_MI_SI); /* the SI write to the PIF completes with an interrupt */
    } else if (a >= DOM2_BASE && a < DOM2_END && s->save.type != SAVE_NONE) {
        if (size == 4) save_dom2_write32(&s->save, a, (uint32_t)val);
        else for (unsigned i = 0; i < size; i++) save_dom2_write(&s->save, a + i, (uint8_t)(val >> (8 * (size - 1 - i))));
    } else {
        if (a < 0x05000000u || a >= 0x1FC00800u)
            s->unmapped_accesses++;
    }
    return 0;
}

/* ---- VI timing --------------------------------------------------------------------- */

static void vi_line_update(N64Sys *s) {
    uint32_t htotal = s->vi[7] & 0xFFFu;
    if (htotal != s->vi_line_htotal || !s->vi_line_len) {
        s->vi_line_htotal = htotal;
        s->vi_line_len = htotal ? (uint32_t)(((uint64_t)(htotal + 1u) * 93750000u + 24340906u) / 48681812u)
                                : N64_PCLOCKS_PER_VI_LINE;
    }
}
static void tick_raw(N64Sys *s, uint32_t pclocks) {
    if (s->cart_latch_valid) {
        s->cart_latch_age += pclocks;
        if (s->cart_latch_age >= N64_CART_LATCH_PCLOCKS)
            s->cart_latch_valid = 0;
    }
    if (s->ai_count && (s->ai[2] & 1u))
        ai_tick(s, pclocks);
    s->vi_line_clock += pclocks;
    vi_line_update(s);
    uint32_t line = s->vi_line_len;
    while (s->vi_line_clock >= line) {
        s->vi_line_clock -= line;
        uint32_t half_lines = s->vi[6] & 0x3FFu; /* V_SYNC: half-lines per field */
        if (half_lines < 2)
            half_lines = 525;
        uint32_t cur = (s->vi[4] & 0x3FEu) + 2u;
        if (cur >= half_lines)
            cur = 0;
        s->vi[4] = cur;
        if (cur == (s->vi[3] & 0x3FEu)) /* V_INTR */
            mi_raise(s, N64_MI_VI);
    }
}

/*
 * Speed: n64sys_step counts PClocks (tick_pending) and applies them with
 * tick_raw only when the next event is due (tick_left: the VI line end,
 * the next AI sample, the cart latch's expiry) or before anything that
 * reads or changes this state (CPU and RSP register accesses, the idle
 * skip, n64sys_tick); tick_raw(n) is n times tick_raw(1) when no event
 * falls before the last of them. Writes reschedule (a period may change).
 */
static void tick_resched(N64Sys *s) {
    vi_line_update(s);
    uint64_t left = s->vi_line_clock < s->vi_line_len ? s->vi_line_len - s->vi_line_clock : 1u;
    if (s->ai_count && (s->ai[2] & 1u)) {
        uint64_t period = (uint64_t)((s->ai[4] & 0x3FFFu) + 1u) * AI_CPU_CLOCK;
        uint64_t k = s->ai_clock >= period ? 1u : (period - s->ai_clock + AI_VI_CLOCK - 1u) / AI_VI_CLOCK;
        if (k < left) left = k;
    }
    if (s->cart_latch_valid) {
        uint64_t k = s->cart_latch_age < N64_CART_LATCH_PCLOCKS ? N64_CART_LATCH_PCLOCKS - s->cart_latch_age : 1u;
        if (k < left) left = k;
    }
    s->tick_left = left > 0x40000000u ? 0x40000000u : (uint32_t)left;
}
void n64sys_sync(N64Sys *s) {
    /* nothing pending: nothing changed since the last reschedule */
    if (s->tick_pending) {
        uint32_t n = s->tick_pending;
        s->tick_pending = 0;
        tick_raw(s, n);
        tick_resched(s);
    }
}
void n64sys_tick(N64Sys *s, uint32_t pclocks) {
    n64sys_sync(s);
    tick_raw(s, pclocks);
    tick_resched(s);
}

/* ---- RSP ------------------------------------------------------------------------- */

/* The RSP's COP0 registers are the VR4300-visible SP registers (c0-c7,
   0x04040000) and DP command registers (c8-c15, 0x04100000) (n64brew
   Interface: "The exact same physical registers are also exposed as COP0
   registers to RSP itself"). */
static void rdp_interrupt(void *ctx) { mi_raise((N64Sys *)ctx, N64_MI_DP); }

static uint32_t rsp_cop0_read(void *ctx, unsigned reg) {
    N64Sys *s = ctx;
    n64sys_sync(s);
    return mmio_read32(s, (reg < 8 ? SP_REG_BASE : DP_BASE) + 4u * (reg & 7u));
}

static void rsp_cop0_write(void *ctx, unsigned reg, uint32_t v) {
    N64Sys *s = ctx;
    n64sys_sync(s);
    mmio_write32(s, (reg < 8 ? SP_REG_BASE : DP_BASE) + 4u * (reg & 7u), v);
    tick_resched(s);
}

/*
 * The RSP runs 2 RCP cycles per 3 CPU steps (n64sys_step, rsp_clock), one
 * instruction per cycle while not halted. SSTEP: "whenever SSTEP is set
 * while the RSP is running, RSP will pause itself before next instruction by
 * setting the HALT flag" (Interface). The cycle ratio is an approximation:
 * the RSP's own stalls are not modelled.
 */

/* ---- setup ------------------------------------------------------------------------- */

int n64sys_init(N64Sys *s, const uint8_t *rom, size_t rom_size) {
    memset(s, 0, sizeof *s);
    s->rdram = calloc(1, N64_RDRAM_SIZE);
    s->rdram_hidden = malloc(N64_RDRAM_SIZE / 2);
    if (!s->rdram || !s->rdram_hidden)
        return -1;
    s->rom = rom;
    s->rom_size = rom_size;
    s->bus.ctx = s;
    s->bus.read = bus_read;
    s->bus.write = bus_write;
    s->bus.fast_ram = s->rdram; /* speed: direct RDRAM for the CPU */
    s->bus.fast_ram_size = N64_RDRAM_SIZE;
    s->bus.fast_ram_writes = 1;
    s->sp_status = N64_SP_HALTED; /* RSP halted at power-on */
    pif_joy_init(&s->joy);
    save_init(&s->save, rom_size >= 0x40 ? save_detect(rom, rom_size) : SAVE_NONE);
    s->joy.cart = cart_joybus;
    s->joy.cart_ctx = s;
    s->cic = rom_size >= 0x1000 ? pif_cic_detect(rom + 0x40, &s->cic_seed) : (s->cic_seed = 0x3F, 6102u);
    s->rsp_bus.ctx = s;
    s->rsp_bus.cop0_read = rsp_cop0_read;
    s->rsp_bus.cop0_write = rsp_cop0_write;
    s->rsp_bus.brk = rsp_break;
    rsp_init(&s->rsp, s->spmem, s->spmem + 0x1000, &s->rsp_bus);
    s->rdp_bus.ctx = s;
    s->rdp_bus.rdram = s->rdram;
    s->rdp_bus.rdram_size = N64_RDRAM_SIZE;
    s->rdp_bus.dmem = s->spmem;
    s->rdp_bus.interrupt = rdp_interrupt;
    /* Hidden bits only change on RDP writes; until then they read as bit 0
       repeated (angrylion; CPU writes do not touch them: NOT FROM THE WIKI) */
    if (s->rdram_hidden) memset(s->rdram_hidden, RDP_HIDDEN_CLEAN, N64_RDRAM_SIZE / 2);
    s->rdp_bus.hidden = s->rdram_hidden;
    rdp_init(&s->rdp, &s->rdp_bus);
    s->sp_rd_len = s->sp_wr_len = 0xFF8u;
    vr4300_cold_reset(&s->cpu, 0);
    return 0;
}

void n64sys_set_rdp_async(N64Sys *s, int on) {
    rdp_set_async(&s->rdp, on);
    s->bus.guard_w = rdp_guard_w(&s->rdp);
    s->bus.guard_rw = rdp_guard_rw(&s->rdp);
    s->bus.guard_done = rdp_guard_done(&s->rdp);
}

void n64sys_scanout(N64Sys *s, ViFrame *out) {
    uint32_t a, len;
    vi_read_range(s->vi, &a, &len);
    rdp_fence(&s->rdp, a, len, 0);
    vi_scanout(s->vi, s->rdram, N64_RDRAM_SIZE, out);
}

void n64sys_free(N64Sys *s) {
    n64sys_set_rdp_async(s, 0);
    free(s->rdram);
    free(s->rdram_hidden);
    s->rdram = NULL;
}

void n64sys_hle_boot(N64Sys *s) {
    Vr4300 *c = &s->cpu;
    /* IPL2 copies the 0xFC0-byte IPL3 from cart 0x40 to DMEM 0x40. */
    for (uint32_t i = 0x40; i < 0x1000; i++)
        s->spmem[i] = cart_get(s, CART_BASE + i);
    /* CPU state at the end of IPL2 (libdragon boot_trampoline.S and ipl3.c:
       t1 = 0, t2 = 0x40, t3 = 0xA4000040, ra = 0xA4001550, sp = 0xA4001FF0;
       s3 = ROM type (0 cart), s4 = TV type (1 NTSC), s5 = reset type (0
       cold), s6 = CIC seed (pif_cic_detect), s7 = version). */
    c->gpr[9] = 0;
    c->gpr[10] = 0x40;
    c->gpr[11] = 0xFFFFFFFFA4000040ull;
    c->gpr[19] = 0;
    c->gpr[20] = 1;
    c->gpr[21] = 0;
    c->gpr[22] = s->cic_seed;
    c->gpr[23] = 0;
    c->gpr[29] = 0xFFFFFFFFA4001FF0ull;
    c->gpr[31] = 0xFFFFFFFFA4001550ull;
    /* CP0 as IPL2 leaves it: Status = CU1 | CU0 | FR (0x34000000), Config =
       0x7006E463 (EC = 7, K0 = 3); both checked by nemu64-test StartupTest. */
    c->cp0_status = VR4300_STATUS_CU1 | VR4300_STATUS_CU0 | VR4300_STATUS_FR;
    c->cp0_config = (7u << 28) | VR4300_CONFIG_BE | VR4300_CONFIG_FIXED | 3u;
    s->ri[3] = 0x14; /* RI_SELECT nonzero: IPL3 skips RDRAM init */
    /* PIF RAM 0x24: the boot word IPL2 reads (seed in bits 15:8; ROM type,
       version and reset type 0), as mupen64plus bootrom_hle.c parses it,
       NOT FROM THE WIKI (the wiki places "region, seeds" there). */
    put_be(s->pif_ram + 0x24, 4, s->cic_seed << 8);
    /* CIC x105 IPL3 calls back into IPL2's code left in IMEM: its last
       eight words (wait for PIF RAM 0x3F bit 7 clear, read the boot word
       at 0x24), from mupen64plus bootrom_hle.c, NOT FROM THE WIKI. */
    if (s->cic == 6105) {
        static const uint32_t ipl2_tail[8] = { 0x3C0DBFC0u, 0x8DA807FCu, 0x25AD07C0u, 0x31080080u,
                                               0x5500FFFCu, 0x3C0DBFC0u, 0x8DA80024u, 0x3C0BB000u };
        for (unsigned i = 0; i < 8; i++) put_be(s->spmem + 0x1000 + 4 * i, 4, ipl2_tail[i]);
    }
    vr4300_set_pc(c, 0xFFFFFFFFA4000040ull);
}

Vr4300Result n64sys_step(N64Sys *s) {
    Vr4300Result r = vr4300_step_and_handle(&s->cpu, &s->bus);
    if (++s->tick_pending >= s->tick_left) /* n64sys_tick(s, 1), applied lazily */
        n64sys_sync(s);
    /* rsp_run(s, 1): rsp_clock < 3 before, so at most one RSP step */
    s->rsp_clock += 2u;
    if (s->rsp_clock >= 3u) {
        s->rsp_clock -= 3u;
        if (!(s->sp_status & N64_SP_HALTED)) {
            rsp_step(&s->rsp);
            if (s->sp_status & N64_SP_SSTEP)
                s->sp_status |= N64_SP_HALTED;
        }
    }
    return r;
}

/* ---- idle-loop skip (speed only) ------------------------------------------------ */

/*
 * libultra's idle thread spins in `b .` (BEQ r0, r0, -1) or `j .` with a NOP
 * in the delay slot until an interrupt arrives. A pass of the two
 * instructions changes only time: PClocks (Count/Compare, Random), the VI
 * line clock, the AI and the RSP clock. When the CPU has just finished a
 * pass (pc back at the branch, the NOP run in its delay slot), every further
 * pass leaves the CPU's PC and delay-slot state the same, so up to the next
 * event they are applied in bulk with exactly the effects of stepping:
 * stopped before Count reaches Compare, before the next VI line, before the
 * next AI sample. Only with the RSP halted, no cart write latched, no
 * interrupt pending, Kernel mode fetches from RDRAM (fast_kseg).
 */
static uint32_t random_step(uint32_t r, uint32_t wired) { return r == wired ? 31u : (r - 1u) & 63u; }

/*
 * With the RSP running (or a cart write latched) the passes are stepped one
 * instruction at a time, like n64sys_step, with the CPU's part replaced by
 * its known effect: the branch at head (state after it: cur_pc head, pc
 * head + 4, next_pc head, next instruction in its delay slot), then the NOP
 * (back to the state at entry). Random, Count/Compare, the system clocks
 * and the RSP advance exactly as in n64sys_step. Stops before a step at
 * which an interrupt would be taken (the caller then steps it: that step
 * raises the interrupt as usual, also between the branch and its delay
 * slot) and when the code at head changes (RSP DMA). Returns the steps
 * done, possibly odd.
 */
/* Random after n decrements (one per instruction); the orbit enters a cycle
   of at most 64 values, so the count is reduced by the cycle length */
static uint32_t random_advance(uint32_t r, uint32_t wired, uint64_t n) {
    for (unsigned i = 0; i < 64 && n; i++, n--) r = random_step(r, wired);
    if (n) {
        uint32_t r0 = r, len = 0;
        do { r = random_step(r, wired); len++; } while (r != r0);
        n %= len;
        while (n--) r = random_step(r, wired);
    }
    return r;
}

static uint64_t idle_run_rsp(N64Sys *s, uint64_t max_steps, uint64_t head, uint32_t pa) {
    Vr4300 *c = &s->cpu;
    uint32_t w0, w1, w;
    ram_guard(s, pa, 8, 0);
    memcpy(&w0, s->rdram + pa, 4);
    memcpy(&w1, s->rdram + pa + 4, 4);
    uint64_t steps = 0;
    /*
     * Speed: windows of steps. Within one, the CPU's interrupt state can
     * change only through an RSP step (its COP0 accesses, BREAK, the RDP
     * it starts), a clock event (n64sys_sync) or Count reaching Compare;
     * the window ends after the first two and exactly at the third, and the
     * interrupt and code checks are made there, which is where the
     * step-by-step loop would first see a change. The CPU's own part of the
     * window's steps (the branch/NOP state, Random, Count) is applied at
     * its end in closed form; nothing in the window reads it.
     */
    for (;;) {
        if (steps >= max_steps || vr4300_interrupt_pending(c))
            return steps;
        ram_guard(s, pa, (pa & 0xFFFu) > 0xFF8u ? 8u : 1u, 0);
        memcpy(&w, s->rdram + pa + 4u * (unsigned)(steps & 1u), 4);
        if (w != ((steps & 1u) ? w1 : w0))
            return steps;
        uint64_t lim = max_steps - steps;
        uint32_t to_compare = c->cp0_compare - c->cp0_count; /* increments to IP7; 0: 2^32 */
        if (to_compare) { /* the increment reaching Compare is at step 2 * to_compare - count_phase */
            uint64_t k = 2ull * to_compare - c->count_phase;
            if (k < lim) lim = k;
        }
        uint64_t n = 0;
        while (n < lim) {
            n++;
            int stop = 0;
            if (++s->tick_pending >= s->tick_left) { /* as n64sys_step */
                n64sys_sync(s);
                stop = 1;
            }
            s->rsp_clock += 2u;
            if (s->rsp_clock >= 3u) {
                s->rsp_clock -= 3u;
                if (!(s->sp_status & N64_SP_HALTED)) {
                    rsp_step(&s->rsp);
                    if (s->sp_status & N64_SP_SSTEP)
                        s->sp_status |= N64_SP_HALTED;
                    stop = 1;
                }
            }
            if (stop) ram_guard(s, pa, (pa & 0xFFFu) > 0xFF8u ? 8u : 1u, 0);
            if (stop && (vr4300_interrupt_pending(c) || memcmp(s->rdram + pa, &w0, 4) || memcmp(s->rdram + pa + 4, &w1, 4)))
                break;
        }
        /* the CPU's part of the n steps: alternate branch / NOP from the
           state at steps (even: at head after the NOP) */
        uint64_t end = steps + n;
        c->exc_ce = 0;
        c->random_hold = 0;
        if (end & 1u) { /* after the branch at head */
            c->in_delay_slot = 0;
            c->cur_pc = head;
            c->pc = head + 4;
            c->next_pc = head;
            c->next_in_delay_slot = 1;
        } else {        /* after the NOP in its delay slot */
            c->in_delay_slot = 1;
            c->cur_pc = head + 4;
            c->pc = head;
            c->next_pc = head + 4;
            c->next_in_delay_slot = 0;
        }
        c->cp0_random = random_advance(c->cp0_random, c->cp0_wired, n);
        uint32_t inc = (uint32_t)(c->count_phase ? (n + 1) / 2 : n / 2); /* as vr4300_step */
        c->count_phase ^= (unsigned)(n & 1u);
        c->cp0_count += inc;
        if (to_compare && inc == to_compare)
            c->cp0_cause |= VR4300_CAUSE_IP7;
        steps = end;
    }
}

uint64_t n64sys_idle_skip(N64Sys *s, uint64_t max_steps) {
    Vr4300 *c = &s->cpu;
    uint64_t head = c->pc;
    if (c->cur_pc != head + 4 || !c->in_delay_slot || c->next_in_delay_slot || c->next_pc != head + 4)
        return 0;
    uint32_t st = c->cp0_status;
    if (!c->mmu || (st & (VR4300_STATUS_KSU_MASK | VR4300_STATUS_KX)) ||
        head - 0xFFFFFFFF80000000ull >= 0x40000000ull)
        return 0;
    uint32_t pa = (uint32_t)head & 0x1FFFFFFFu;
    if (pa + 8 > N64_RDRAM_SIZE)
        return 0;
    ram_guard(s, pa, 8, 0);
    uint32_t w0 = (uint32_t)get_be(s->rdram + pa, 4), w1 = (uint32_t)get_be(s->rdram + pa + 4, 4);
    int self_jump = w0 == (0x08000000u | (((uint32_t)head >> 2) & 0x03FFFFFFu));
    if ((w0 != 0x1000FFFFu && !self_jump) || w1 != 0)
        return 0;
    if (!(s->sp_status & N64_SP_HALTED) || s->cart_latch_valid)
        return idle_run_rsp(s, max_steps, head, pa);
    n64sys_sync(s); /* the clocks below must be exact */
    if ((st & VR4300_STATUS_IE) && !(st & (VR4300_STATUS_EXL | VR4300_STATUS_ERL)) &&
        (c->cp0_cause & st & VR4300_STATUS_IM_MASK))
        return 0; /* an interrupt is taken at the next step */
    if (s->cart_latch_valid)
        return 0;

    /* passes (2 steps, 2 PClocks, one Count increment each) before an event */
    uint64_t m = max_steps / 2;
    uint32_t to_compare = c->cp0_compare - c->cp0_count; /* Count + j == Compare at j = this (0: 2^32) */
    uint64_t jc = to_compare ? to_compare : 1ull << 32;
    if (m > jc - 1) m = jc - 1;
    if (s->vi_line_len) {
        uint32_t left = s->vi_line_len - s->vi_line_clock; /* steps before the line event */
        uint64_t mv = left > 0 ? (left - 1u) / 2u : 0;
        if (m > mv) m = mv;
    } else {
        m = 0; /* line length not cached yet: let a real step set it */
    }
    if (s->ai_count && (s->ai[2] & 1u)) {
        uint64_t period = (uint64_t)((s->ai[4] & 0x3FFFu) + 1u) * 93750000u;
        if (s->ai_clock >= period) m = 0;
        else {
            uint64_t steps = (period - s->ai_clock - 1u) / 48681812u; /* ai_clock + steps*VI < period */
            if (m > steps / 2) m = steps / 2;
        }
    }
    if (m == 0)
        return 0;

    uint64_t steps = 2 * m;
    c->cp0_count += (uint32_t)m; /* count_phase returns to its value after each pass */
    c->cp0_random = random_advance(c->cp0_random, c->cp0_wired, steps);
    n64sys_tick(s, (uint32_t)steps); /* no line or AI event by construction */
    s->rsp_clock = (uint32_t)((s->rsp_clock + 2u * steps) % 3u); /* halted: steps are only counted */
    return steps;
}
