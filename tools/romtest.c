/*
 * romtest: run a CPU test ROM on the VR4300 core with a minimal N64 bus.
 *
 * Built for Dillon's n64-tests (github.com/Dillonb/n64-tests). Following its
 * README's "young emulators" path, the IPL boot is skipped: 0x100000 bytes
 * are copied from cart 0x1000 to RDRAM 0x1000 and execution starts at the
 * header's entry point. The test is finished when r30 becomes nonzero:
 * -1 = all passed, a positive value = number of the failing test.
 *
 * Bus (physical addresses):
 *   0x00000000-0x007FFFFF  RDRAM (8 MiB)
 *   0x04600000-0x04600013  PI: DRAM_ADDR, CART_ADDR, RD_LEN, WR_LEN, STATUS.
 *                          A write to WR_LEN copies cart -> RDRAM at once,
 *                          so STATUS always reads "not busy".
 *   0x10000000-...         cartridge ROM (read-only)
 *   0x1FC007C0-0x1FC007FF  PIF RAM (64 bytes)
 *   anything else          writes ignored, reads 0 (VI etc.)
 *
 * This is test scaffolding, not an N64 system emulator.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/vr4300.h"

#define RDRAM_SIZE 0x800000u
#define CART_BASE  0x10000000u
#define PIF_RAM    0x1FC007C0u
#define PI_BASE    0x04600000u

typedef struct {
    uint8_t *rdram;
    uint8_t *cart;
    size_t cart_size;
    uint8_t pif[64];
    uint32_t pi_dram, pi_cart;
} Machine;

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

static int bus_read(void *ctx, uint64_t addr, unsigned size, uint64_t *out) {
    Machine *m = ctx;
    if (addr + size <= RDRAM_SIZE) {
        *out = get_be(m->rdram + addr, size);
    } else if (addr >= CART_BASE && addr - CART_BASE + size <= m->cart_size) {
        *out = get_be(m->cart + (addr - CART_BASE), size);
    } else if (addr >= PIF_RAM && addr + size <= PIF_RAM + 64) {
        *out = get_be(m->pif + (addr - PIF_RAM), size);
    } else if (addr == PI_BASE) {
        *out = m->pi_dram;
    } else if (addr == PI_BASE + 4) {
        *out = m->pi_cart;
    } else {
        *out = 0; /* PI_STATUS: never busy; other MMIO: 0 */
    }
    return 0;
}

static int bus_write(void *ctx, uint64_t addr, unsigned size, uint64_t val) {
    Machine *m = ctx;
    if (addr + size <= RDRAM_SIZE) {
        put_be(m->rdram + addr, size, val);
    } else if (addr >= PIF_RAM && addr + size <= PIF_RAM + 64) {
        put_be(m->pif + (addr - PIF_RAM), size, val);
    } else if (addr == PI_BASE) {
        m->pi_dram = (uint32_t)val & 0x00FFFFFFu;
    } else if (addr == PI_BASE + 4) {
        m->pi_cart = (uint32_t)val;
    } else if (addr == PI_BASE + 0xC) { /* PI_WR_LEN: cart -> RDRAM, len + 1 bytes */
        uint32_t len = ((uint32_t)val & 0x00FFFFFFu) + 1;
        for (uint32_t i = 0; i < len; i++) {
            uint64_t src = (uint64_t)m->pi_cart + i - CART_BASE, dst = (uint64_t)m->pi_dram + i;
            if (dst < RDRAM_SIZE)
                m->rdram[dst] = src < m->cart_size ? m->cart[src] : 0;
        }
    }
    return 0; /* cart is read-only; other MMIO writes ignored */
}

static int run_rom(const char *path, unsigned long max_steps) {
    Machine m;
    memset(&m, 0, sizeof m);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("%-28s cannot open\n", path);
        return 2;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0x101000) {
        fclose(f);
        printf("%-28s too small\n", path);
        return 2;
    }
    m.cart_size = (size_t)sz;
    m.cart = malloc(m.cart_size);
    m.rdram = calloc(1, RDRAM_SIZE);
    if (!m.cart || !m.rdram || fread(m.cart, 1, m.cart_size, f) != m.cart_size) {
        fclose(f);
        printf("%-28s read error\n", path);
        free(m.cart);
        free(m.rdram);
        return 2;
    }
    fclose(f);

    Vr4300Bus bus = { &m, bus_read, bus_write, NULL, 0, 0, NULL, NULL, NULL };
    static Vr4300 cpu;
    vr4300_cold_reset(&cpu, 0);
    /* State the boot code leaves behind (skipped here). */
    memcpy(m.rdram + 0x1000, m.cart + 0x1000, 0x100000);
    cpu.cp0_status = VR4300_STATUS_CU0 | VR4300_STATUS_CU1 | VR4300_STATUS_FR;
    cpu.gpr[29] = 0xFFFFFFFFA4001FF0ull;
    uint32_t entry = (uint32_t)get_be(m.cart + 8, 4);
    vr4300_set_pc(&cpu, (uint64_t)(int64_t)(int32_t)entry);

    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    int rc = 1;
    unsigned long n;
    for (n = 0; n < max_steps; n++) {
        Vr4300Result r = vr4300_step_and_handle(&cpu, &bus);
        if (r == VR4300_UNIMPLEMENTED) {
            printf("%-28s UNIMPLEMENTED instruction at pc 0x%016llx after %lu steps\n", name,
                   (unsigned long long)cpu.pc, n);
            goto out;
        }
        if (r == VR4300_EXCEPTION) {
            printf("%-28s unexpected exception, ExcCode %u, EPC 0x%016llx after %lu steps\n", name,
                   (unsigned)((cpu.cp0_cause & VR4300_CAUSE_EXC_MASK) >> VR4300_CAUSE_EXC_SHIFT),
                   (unsigned long long)cpu.cp0_epc, n);
            goto out;
        }
        if (cpu.gpr[30] != 0)
            break;
    }
    if (n == max_steps) {
        printf("%-28s TIMEOUT after %lu steps (pc 0x%016llx)\n", name, n, (unsigned long long)cpu.pc);
    } else if (cpu.gpr[30] == ~0ull) {
        printf("%-28s PASS (%lu steps)\n", name, n + 1);
        rc = 0;
    } else {
        printf("%-28s FAIL: test %llu (r3 actual 0x%016llx, r4 expected 0x%016llx)\n", name,
               (unsigned long long)cpu.gpr[30], (unsigned long long)cpu.gpr[3],
               (unsigned long long)cpu.gpr[4]);
    }
out:
    free(m.cart);
    free(m.rdram);
    return rc;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s rom.z64 ...\n", argv[0]);
        return 2;
    }
    int failed = 0;
    for (int i = 1; i < argc; i++)
        failed += run_rom(argv[i], 200000000ul) != 0;
    printf("\n%d ROM(s), %d passed, %d not passed\n", argc - 1, argc - 1 - failed, failed);
    return failed != 0;
}
