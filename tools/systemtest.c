/*
 * systemtest: boot a cartridge image on the N64 system layer and print what it
 * writes to the ISViewer port. Made for nemu64-test (n64-systemtest), which
 * prints its results there and ends with a "Finished in ..." summary line
 * ("Base: Failed N of M tests").
 *
 *   build/systemtest rom.z64 [max_steps]
 *
 * Exits 0 when the ROM reported "Failed 0 of", 1 otherwise.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/n64sys.h"

typedef struct {
    char *log;
    size_t len, cap;
} Output;

static void on_text(void *ctx, const char *text, size_t n) {
    Output *o = ctx;
    fwrite(text, 1, n, stdout);
    fflush(stdout);
    if (o->len + n + 1 > o->cap) {
        size_t cap = (o->cap ? o->cap * 2 : 65536) + n;
        char *p = realloc(o->log, cap);
        if (!p)
            return;
        o->log = p;
        o->cap = cap;
    }
    memcpy(o->log + o->len, text, n);
    o->len += n;
    o->log[o->len] = '\0';
}

static uint8_t *load(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = n > 0 ? malloc((size_t)n) : NULL;
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    *size = buf ? (size_t)n : 0;
    return buf;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s rom.z64 [max_steps]\n", argv[0]);
        return 2;
    }
    unsigned long long max_steps = argc > 2 ? strtoull(argv[2], NULL, 0) : 4000000000ull;
    size_t rom_size;
    uint8_t *rom = load(argv[1], &rom_size);
    if (!rom || rom_size < 0x1000) {
        fprintf(stderr, "cannot load %s\n", argv[1]);
        free(rom);
        return 2;
    }
    static N64Sys sys;
    Output out = { NULL, 0, 0 };
    if (n64sys_init(&sys, rom, rom_size) != 0) {
        free(rom);
        return 2;
    }
    sys.text_out = on_text;
    sys.text_ctx = &out;
    n64sys_hle_boot(&sys);

    unsigned long long n;
    const char *stop = "step limit reached";
    unsigned long long exceptions = 0;
    for (n = 0; n < max_steps; n++) {
        Vr4300Result r = n64sys_step(&sys);
        if (r == VR4300_UNIMPLEMENTED) {
            uint64_t pa = 0, word = 0;
            stop = "unimplemented instruction";
            if (vr4300_translate(&sys.cpu, sys.cpu.pc, VR4300_ACCESS_FETCH, &pa) == VR4300_OK)
                sys.bus.read(&sys, pa, 4, &word);
            printf("\n---- unimplemented: word 0x%08llx at pc 0x%016llx\n", (unsigned long long)word,
                   (unsigned long long)sys.cpu.pc);
            break;
        }
        if (r == VR4300_EXCEPTION)
            exceptions++;
        if ((n & 0xFFFFu) == 0 && out.log && strstr(out.log, "Finished in"))
            break;
    }
    int done = out.log && strstr(out.log, "Finished in");
    int clean = done && strstr(out.log, "Failed 0 of") != NULL;
    printf("\n---- systemtest: %s after %llu steps (pc 0x%016llx), %llu exceptions taken, "
           "%llu unmapped accesses\n",
           done ? "finished" : stop, n, (unsigned long long)sys.cpu.pc, exceptions,
           (unsigned long long)sys.unmapped_accesses);
    n64sys_free(&sys);
    free(rom);
    free(out.log);
    return clean ? 0 : 1;
}
