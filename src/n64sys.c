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
 *   0x05000000-0x0FFFFFFF  cart domain 2 / 64DD (nothing fitted: 0)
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

/* One byte of RDRAM as seen by DMA: beyond 8 MiB reads 0, writes are lost. */
static uint8_t rdram_get(const N64Sys *s, uint32_t a) {
    return a < N64_RDRAM_SIZE ? s->rdram[a] : 0;
}
static void rdram_set(N64Sys *s, uint32_t a, uint8_t v) {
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
    return 0; /* domain 2 / 64DD: nothing fitted */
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
 * The RSP is not emulated. Starting it (clearing halt) is treated as if it
 * executed BREAK at once: halted and broke are set, and the SP interrupt is
 * raised when "interrupt on break" is set. RSP tests then fail rather than
 * hang waiting for the RSP.
 */
static void sp_status_write(N64Sys *s, uint32_t v) {
    uint32_t st = s->sp_status;
    int start = 0;
    if ((v & 1u) && !(v & 2u)) { st &= ~N64_SP_HALTED; start = 1; }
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
    if (start) { /* immediate BREAK (see above) */
        st |= N64_SP_HALTED | N64_SP_BROKE;
        if (st & N64_SP_INTBREAK)
            mi_raise(s, N64_MI_SP);
    }
    s->sp_status = st;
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

/* PI DMA cart -> RDRAM (WR_LEN) / RDRAM -> cart (RD_LEN): len + 1 bytes,
   rounded up to even; completes at once and raises the PI interrupt. */
static void pi_dma(N64Sys *s, uint32_t lenreg, int to_rdram) {
    uint32_t len = ((lenreg & 0xFFFFFFu) | 1u) + 1u;
    uint32_t dram = s->pi_dram, cart = s->pi_cart;
    if (to_rdram) {
        for (uint32_t i = 0; i < len; i++)
            rdram_set(s, (dram + i) & 0xFFFFFFu, cart_get(s, cart + i));
    } else {
        for (uint32_t i = 0; i < len; i++) { /* only the ISViewer buffer is writable */
            uint32_t c = cart + i;
            if (c >= ISV_BUF_ADDR && c < ISV_BUF_ADDR + sizeof s->isv_buf)
                s->isv_buf[c - ISV_BUF_ADDR] = rdram_get(s, (dram + i) & 0xFFFFFFu);
        }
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
    case 4: return (s->mi_intr & N64_MI_PI) ? 8u : 0u; /* never busy */
    default: return r - 5 < 8 ? s->pi_dom[r - 5] : 0;
    }
}

static void pi_reg_write(N64Sys *s, uint32_t a, uint32_t v) {
    uint32_t r = (a & 0x3Fu) >> 2;
    switch (r) {
    case 0: s->pi_dram = v & 0xFFFFFEu; break;
    case 1: s->pi_cart = v & ~1u; break;
    case 2: s->pi_rd_len = v; pi_dma(s, v, 0); break;
    case 3: s->pi_wr_len = v; pi_dma(s, v, 1); break;
    case 4: if (v & 2u) mi_clear(s, N64_MI_PI); break; /* bit 0 = reset: nothing in flight */
    default: if (r - 5 < 8) s->pi_dom[r - 5] = v & 0xFFu; break;
    }
}

/* ---- SI / PIF ----------------------------------------------------------------- */

/* SI DMA, 64 bytes, then the SI interrupt. Joybus commands in PIF RAM are not
   processed (no controllers). */
static void si_dma(N64Sys *s, int to_rdram) {
    uint32_t dram = s->si_dram & 0xFFFFF8u;
    for (uint32_t i = 0; i < 64; i++) {
        if (to_rdram)
            rdram_set(s, dram + i, s->pif_ram[i]);
        else
            s->pif_ram[i] = rdram_get(s, dram + i);
    }
    mi_raise(s, N64_MI_SI);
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
        return (a & 4u) ? 0 : s->sp_pc;
    if (a >= DP_BASE && a < DP_BASE + 0x100000u) {
        switch ((a & 0x1Fu) >> 2) {
        case 0: return s->dpc_start;
        case 1: return s->dpc_end;
        case 2: return s->dpc_current;
        case 3: return s->dpc_status;
        default: return 0; /* clock, busy counters, TMEM: 0 */
        }
    }
    if (a >= 0x04200000u && a < MI_BASE)
        return 0; /* DP span */
    if (a >= MI_BASE && a < VI_BASE)
        return mi_reg_read(s, a);
    if (a >= VI_BASE && a < AI_BASE) {
        uint32_t r = (a & 0x3Fu) >> 2;
        return r < 14 ? s->vi[r] : 0;
    }
    if (a >= AI_BASE && a < PI_BASE) {
        uint32_t r = (a & 0x1Fu) >> 2;
        return r == 1 ? 0 : r == 3 ? 0 : (r < 6 ? s->ai[r] : 0); /* LEN 0, STATUS idle */
    }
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
            s->sp_pc = v & 0xFFCu;
    } else if (a >= DP_BASE && a < DP_BASE + 0x100000u) {
        /* RDP not emulated: a command list is "processed" at once and the DP
           interrupt raised, so code waiting on it does not hang. */
        switch ((a & 0x1Fu) >> 2) {
        case 0: s->dpc_start = s->dpc_current = v & 0xFFFFF8u; break;
        case 1: s->dpc_end = s->dpc_current = v & 0xFFFFF8u; mi_raise(s, N64_MI_DP); break;
        default: break;
        }
    } else if (a >= MI_BASE && a < VI_BASE) {
        mi_reg_write(s, a, v);
    } else if (a >= VI_BASE && a < AI_BASE) {
        uint32_t r = (a & 0x3Fu) >> 2;
        if (r == 4)
            mi_clear(s, N64_MI_VI); /* writing V_CURRENT clears the VI interrupt */
        else if (r < 14)
            s->vi[r] = v;
    } else if (a >= AI_BASE && a < PI_BASE) {
        uint32_t r = (a & 0x1Fu) >> 2;
        if (r == 3)
            mi_clear(s, N64_MI_AI); /* writing AI_STATUS clears the AI interrupt */
        else if (r < 6)
            s->ai[r] = v;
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

/* ---- CPU bus ------------------------------------------------------------------------- */

static int bus_read(void *ctx, uint64_t addr64, unsigned size, uint64_t *out) {
    N64Sys *s = ctx;
    uint32_t a = (uint32_t)addr64;
    if (a < N64_RDRAM_SIZE) {
        *out = get_be(s->rdram + a, size);
    } else if (a < 0x04000000u) {
        *out = 0; /* unmapped RDRAM space and RDRAM registers */
    } else if (a < SP_REG_BASE) {
        *out = get_be(s->spmem + (a & 0x1FFFu), size);
    } else if (is_mmio(a)) {
        /* 32-bit registers; narrower reads take their bytes of the word,
           64-bit reads two consecutive registers. */
        uint32_t w = a & ~3u;
        if (size == 8) {
            *out = ((uint64_t)mmio_read32(s, w) << 32) | mmio_read32(s, w + 4);
        } else {
            uint32_t v = mmio_read32(s, w);
            unsigned shift = 8u * (4u - size - (a & 3u));
            *out = (v >> shift) & (size == 4 ? 0xFFFFFFFFu : (1u << (8 * size)) - 1u);
        }
    } else if (a >= CART_BASE && a < CART_END) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++)
            v = (v << 8) | cart_get(s, a + i);
        *out = v;
    } else if (a >= PIF_RAM_BASE && a < PIF_RAM_BASE + 64u) {
        *out = get_be(s->pif_ram + (a - PIF_RAM_BASE), size);
    } else if (a >= 0x1FC00000u && a < PIF_RAM_BASE) {
        *out = 0; /* PIF ROM is locked after boot */
    } else {
        if (a < 0x05000000u || a >= 0x1FC00800u)
            s->unmapped_accesses++;
        *out = 0;
    }
    return 0;
}

static int bus_write(void *ctx, uint64_t addr64, unsigned size, uint64_t val) {
    N64Sys *s = ctx;
    uint32_t a = (uint32_t)addr64;
    if (a < N64_RDRAM_SIZE) {
        put_be(s->rdram + a, size, val);
    } else if (a < 0x04000000u) {
        /* ignored */
    } else if (a < SP_REG_BASE) {
        put_be(s->spmem + (a & 0x1FFFu), size, val);
    } else if (is_mmio(a)) {
        uint32_t w = a & ~3u;
        if (size == 8) {
            mmio_write32(s, w, (uint32_t)(val >> 32));
            mmio_write32(s, w + 4, (uint32_t)val);
        } else {
            /* Narrower writes: the value is placed in its byte lane of the
               32-bit register write (simplification of the bus behaviour). */
            mmio_write32(s, w, (uint32_t)(val << (8u * (4u - size - (a & 3u)))));
        }
    } else if (a >= ISV_BUF_ADDR && a + size <= ISV_BUF_ADDR + sizeof s->isv_buf) {
        put_be(s->isv_buf + (a - ISV_BUF_ADDR), size, val);
    } else if (a == ISV_LEN_ADDR && size == 4) {
        uint32_t n = (uint32_t)val;
        if (n > sizeof s->isv_buf)
            n = sizeof s->isv_buf;
        if (s->text_out)
            s->text_out(s->text_ctx, (const char *)s->isv_buf, n);
    } else if (a >= CART_BASE && a < CART_END) {
        /* ROM: writes ignored */
    } else if (a >= PIF_RAM_BASE && a < PIF_RAM_BASE + 64u) {
        put_be(s->pif_ram + (a - PIF_RAM_BASE), size, val);
        mi_raise(s, N64_MI_SI); /* the SI write to the PIF completes with an interrupt */
    } else {
        if (a < 0x05000000u || a >= 0x1FC00800u)
            s->unmapped_accesses++;
    }
    return 0;
}

/* ---- VI timing --------------------------------------------------------------------- */

void n64sys_tick(N64Sys *s, uint32_t pclocks) {
    s->vi_line_clock += pclocks;
    while (s->vi_line_clock >= N64_PCLOCKS_PER_VI_LINE) {
        s->vi_line_clock -= N64_PCLOCKS_PER_VI_LINE;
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

/* ---- setup ------------------------------------------------------------------------- */

int n64sys_init(N64Sys *s, const uint8_t *rom, size_t rom_size) {
    memset(s, 0, sizeof *s);
    s->rdram = calloc(1, N64_RDRAM_SIZE);
    if (!s->rdram)
        return -1;
    s->rom = rom;
    s->rom_size = rom_size;
    s->bus.ctx = s;
    s->bus.read = bus_read;
    s->bus.write = bus_write;
    s->sp_status = N64_SP_HALTED; /* RSP halted at power-on */
    s->sp_rd_len = s->sp_wr_len = 0xFF8u;
    vr4300_cold_reset(&s->cpu, 0);
    return 0;
}

void n64sys_free(N64Sys *s) {
    free(s->rdram);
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
       cold), s6 = CIC seed (0x3F, 6102/7101), s7 = version). */
    c->gpr[9] = 0;
    c->gpr[10] = 0x40;
    c->gpr[11] = 0xFFFFFFFFA4000040ull;
    c->gpr[19] = 0;
    c->gpr[20] = 1;
    c->gpr[21] = 0;
    c->gpr[22] = 0x3F;
    c->gpr[23] = 0;
    c->gpr[29] = 0xFFFFFFFFA4001FF0ull;
    c->gpr[31] = 0xFFFFFFFFA4001550ull;
    /* CP0 as IPL2 leaves it: Status = CU1 | CU0 | FR (0x34000000), Config =
       0x7006E463 (EC = 7, K0 = 3); both checked by nemu64-test StartupTest. */
    c->cp0_status = VR4300_STATUS_CU1 | VR4300_STATUS_CU0 | VR4300_STATUS_FR;
    c->cp0_config = (7u << 28) | VR4300_CONFIG_BE | VR4300_CONFIG_FIXED | 3u;
    s->ri[3] = 0x14; /* RI_SELECT nonzero: IPL3 skips RDRAM init */
    vr4300_set_pc(c, 0xFFFFFFFFA4000040ull);
}

Vr4300Result n64sys_step(N64Sys *s) {
    Vr4300Result r = vr4300_step_and_handle(&s->cpu, &s->bus);
    n64sys_tick(s, 1);
    return r;
}
