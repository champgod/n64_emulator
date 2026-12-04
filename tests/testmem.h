/* Big-endian test memory with read and write, for group 3 tests. */
#ifndef TESTMEM_H
#define TESTMEM_H

#include <string.h>

#include "test.h"

#define KSEG0 0xFFFFFFFF80000000ull /* 32-bit kernel address, sign-extended */
#define TMEM_SIZE 0x40000u

typedef struct {
    uint64_t base;
    uint8_t bytes[TMEM_SIZE];
} TMem;

static TMem tmem;

static int tmem_in_range(uint64_t addr, unsigned size) {
    return addr >= tmem.base && addr - tmem.base <= TMEM_SIZE - size;
}

static int tmem_read(void *ctx, uint64_t addr, unsigned size, uint64_t *out) {
    (void)ctx;
    if (size < 1 || size > 8 || !tmem_in_range(addr, size))
        return 1;
    if ((addr & ~7ull) != ((addr + size - 1) & ~7ull))
        return 1; /* access types never cross a doubleword (Figure 3-2) */
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v = (v << 8) | tmem.bytes[addr - tmem.base + i];
    *out = v;
    return 0;
}

static int tmem_write(void *ctx, uint64_t addr, unsigned size, uint64_t val) {
    (void)ctx;
    if (size < 1 || size > 8 || !tmem_in_range(addr, size))
        return 1;
    if ((addr & ~7ull) != ((addr + size - 1) & ~7ull))
        return 1;
    for (unsigned i = 0; i < size; i++)
        tmem.bytes[addr - tmem.base + i] = (uint8_t)(val >> (8 * (size - 1 - i)));
    return 0;
}

static const Vr4300Bus tbus = { NULL, tmem_read, tmem_write, NULL, 0, 0, NULL, NULL, NULL };

static void tmem_reset(uint64_t base) {
    memset(&tmem, 0, sizeof tmem);
    tmem.base = base;
}

static uint8_t tmem_byte(uint64_t addr) { return tmem.bytes[addr - tmem.base]; }

static void tmem_put_bytes(uint64_t addr, const uint8_t *b, unsigned n) {
    memcpy(&tmem.bytes[addr - tmem.base], b, n);
}

static void tmem_put32(uint64_t addr, uint32_t w) {
    uint8_t b[4] = { (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w };
    tmem_put_bytes(addr, b, 4);
}

/* Read 8 bytes as a big-endian value without going through the CPU. */
static uint64_t tmem_peek64(uint64_t addr) {
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; i++)
        v = (v << 8) | tmem_byte(addr + i);
    return v;
}

#endif
