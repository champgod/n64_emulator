/* PIF joybus, controllers, CIC; see pif.h for sources. */
#include "pif.h"

#include <string.h>

void pif_joy_init(PifJoy *j) {
    for (unsigned c = 0; c < 5; c++) { j->addr[c] = -1; j->reset[c] = 0; }
}

/* wiki "PIF-NUS": channels in order from byte 0; 0x00 skips a channel, 0xFD
   resets it, 0xFE ends the frame, 0xFF is padding; otherwise TX RX and
   their bytes (top two bits of TX/RX ignored); an incomplete handshake ends
   the parse (ares joyParse: it must end inside the 64 bytes). */
void pif_joy_parse(PifJoy *j, const uint8_t ram[64]) {
    pif_joy_init(j);
    unsigned off = 0, ch = 0;
    while (ch < 5 && off < 64) {
        uint8_t tx = ram[off++];
        if (tx == 0xFE) break;
        if (tx == 0xFF) continue;
        if (tx == 0x00) { ch++; continue; }
        if (tx == 0xFD) { j->reset[ch++] = 1; continue; }
        unsigned start = off - 1;
        if (off >= 64) break;
        uint8_t rx = ram[off++];
        off += (tx & 0x3Fu) + (rx & 0x3Fu);
        if (off >= 64) break; /* incomplete (ares: offset < 64) */
        j->addr[ch++] = (int32_t)start;
    }
}

/* Controller reply to a command; returns the reply length, or -1 for none
   (wiki "Joybus Protocol"). No pak is inserted. */
static int controller(uint32_t state, const uint8_t *cmd, unsigned tx, uint8_t *out) {
    if (tx < 1) return -1;
    switch (cmd[0]) {
    case 0x00: case 0xFF:            /* info / reset: identifier 0x0500, status: no pak (0x02) */
        out[0] = 0x05; out[1] = 0x00; out[2] = 0x02;
        return 3;
    case 0x01:                       /* controller state */
        for (unsigned i = 0; i < 4; i++) out[i] = (uint8_t)(state >> (24 - 8 * i));
        return 4;
    case 0x02:                       /* read pak: absent pak gives zeros, CRC complemented */
        if (tx < 3) return -1;
        memset(out, 0, 32);
        out[32] = (uint8_t)~pif_crc8(out, 32);
        return 33;
    case 0x03:                       /* write pak: absent pak gives the CRC complemented */
        if (tx < 35) return -1;
        out[0] = (uint8_t)~pif_crc8(cmd + 3, 32);
        return 1;
    default:
        return -1;
    }
}

/* wiki "PIF-NUS": the RX byte's error bits are cleared, then 0x80 if no
   device answers, 0x40 (timeout) if a device's reply is shorter than RX
   asks or it does not answer the command (NOT FROM THE WIKI exactly: the
   wiki lists unknown commands and over-long RX as common timeout causes).
   TX bit 0x80 skips the channel, 0x40 resets it. Replies longer than RX are
   cut to RX bytes. */
void pif_joy_run(PifJoy *j, uint8_t ram[64]) {
    for (unsigned ch = 0; ch < 5; ch++) {
        if (j->reset[ch] || j->addr[ch] < 0) continue;
        unsigned off = (unsigned)j->addr[ch];
        uint8_t txb = ram[off];
        if (txb & 0xC0u) continue; /* skip / reset: no reply */
        unsigned tx = txb & 0x3Fu, rx = ram[off + 1] & 0x3Fu;
        unsigned in = off + 2, outp = in + tx;
        uint8_t reply[64];
        int n = -1;
        int present = ch < 4 && ((j->present >> ch) & 1u);
        if (present) n = controller(j->pad[ch], ram + in, tx, reply);
        if (ch == 4 && j->cart) {
            n = j->cart(j->cart_ctx, ram + in, tx, reply);
            present = n != -2;
            if (n < 0) n = -1;
        }
        uint8_t err = 0;
        if (!present) err = 0x80;
        else if (n < 0 || (unsigned)n < rx) err = 0x40;
        if (n > 0)
            for (unsigned i = 0; i < rx && i < (unsigned)n && outp + i < 64; i++) ram[outp + i] = reply[i];
        ram[off + 1] = (uint8_t)(rx | err);
    }
}

uint8_t pif_crc8(const uint8_t *p, unsigned n) {
    uint32_t crc = 0;
    for (unsigned i = 0; i < n; i++) {
        crc ^= p[i];
        for (unsigned b = 0; b < 8; b++) crc = (crc & 0x80u) ? ((crc << 1) ^ 0x85u) & 0xFFu : (crc << 1) & 0xFFu;
    }
    return (uint8_t)crc;
}

/* ares cic/commands.cpp CIC::challenge (RealChallenge), NOT FROM THE WIKI:
   the 30 nibbles at 0x30..0x3E, high nibble first. */
void pif_cic_challenge(uint8_t ram[64]) {
    static const uint8_t lut[32] = {
        0x4, 0x7, 0xa, 0x7, 0xe, 0x5, 0xe, 0x1, 0xc, 0xf, 0x8, 0xf, 0x6, 0x3, 0x6, 0x9,
        0x4, 0x1, 0xa, 0x7, 0xe, 0x5, 0xe, 0x1, 0xc, 0x9, 0x8, 0x5, 0x6, 0x3, 0xc, 0x9,
    };
    uint8_t mem[30];
    for (unsigned i = 0; i < 15; i++) { mem[2 * i] = ram[0x30 + i] >> 4; mem[2 * i + 1] = ram[0x30 + i] & 0xFu; }
    unsigned key = 0xB, sel = 0;
    for (unsigned a = 0; a < 30; a++) {
        unsigned data = (key + 5u * mem[a]) & 0xFu;
        mem[a] = (uint8_t)data;
        key = lut[sel << 4 | data];
        unsigned mod = data >> 3, mag = data & 7u;
        if (mod) mag = ~mag & 7u;
        if (mag % 3 != 1) mod = !mod;
        if (sel) {
            if (data == 0x1 || data == 0x9) mod = 1;
            if (data == 0xB || data == 0xE) mod = 0;
        }
        sel = mod;
    }
    for (unsigned i = 0; i < 15; i++) ram[0x30 + i] = (uint8_t)(mem[2 * i] << 4 | mem[2 * i + 1]);
}

/* ares mia/medium/nintendo-64.cpp ipl2checksum, NOT FROM THE WIKI (the wiki
   gives the resulting checksums per CIC: 6105 0x8618A45BC2D3). */
static uint32_t rotl(uint32_t v, uint32_t s) { s &= 31u; return s ? v << s | v >> (32u - s) : v; }
static uint32_t rotr(uint32_t v, uint32_t s) { s &= 31u; return s ? v >> s | v << (32u - s) : v; }
static uint32_t csum(uint32_t a0, uint32_t a1, uint32_t a2) {
    if (a1 == 0) a1 = a2;
    uint64_t prod = (uint64_t)a0 * a1;
    uint32_t diff = (uint32_t)(prod >> 32) - (uint32_t)prod;
    return diff ? diff : a0;
}
uint64_t pif_ipl3_checksum(uint32_t seed, const uint8_t *ipl3) {
    unsigned pos = 0;
#define NEXTW() (pos += 4, (uint32_t)ipl3[pos - 4] << 24 | (uint32_t)ipl3[pos - 3] << 16 | (uint32_t)ipl3[pos - 2] << 8 | ipl3[pos - 1])
    uint32_t init = 0x6C078965u * (seed & 0xFFu) + 1u;
    uint32_t data = NEXTW();
    init ^= data;
    uint32_t st[16];
    for (unsigned i = 0; i < 16; i++) st[i] = init;
    uint32_t dnext = data, dlast, loop = 0;
    for (;;) {
        loop++;
        dlast = data;
        data = dnext;
        st[0] += csum(1007u - loop, data, loop);
        st[1] = csum(st[1], data, loop);
        st[2] ^= data;
        st[3] += csum(data + 5u, 0x6C078965u, loop);
        st[9] = dlast < data ? csum(st[9], data, loop) : st[9] + data;
        st[4] += rotr(data, dlast & 0x1Fu);
        st[7] = csum(st[7], rotl(data, dlast & 0x1Fu), loop);
        st[6] = data < st[6] ? (st[3] + st[6]) ^ (data + loop) : (st[4] + data) ^ st[6];
        st[5] += rotl(data, dlast >> 27);
        st[8] = csum(st[8], rotr(data, dlast >> 27), loop);
        if (loop == 1008) break;
        dnext = NEXTW();
        st[15] = csum(csum(st[15], rotl(data, dlast >> 27), loop), rotl(dnext, data >> 27), loop);
        st[14] = csum(csum(st[14], rotr(data, dlast & 0x1Fu), loop), rotr(dnext, data & 0x1Fu), loop);
        st[13] += rotr(data, data & 0x1Fu) + rotr(dnext, dnext & 0x1Fu);
        st[10] = csum(st[10] + data, dnext, loop);
        st[11] = csum(st[11] ^ data, dnext, loop);
        st[12] += st[8] ^ data;
    }
#undef NEXTW
    uint32_t buf[4] = { st[0], st[0], st[0], st[0] };
    for (loop = 0; loop < 16; loop++) {
        data = st[loop];
        uint32_t tmp = buf[0] + rotr(data, data & 0x1Fu);
        buf[0] = tmp;
        buf[1] = data < tmp ? buf[1] + data : csum(buf[1], data, loop);
        uint32_t t1 = (data & 2u) >> 1, t2 = data & 1u;
        buf[2] = t1 == t2 ? buf[2] + data : csum(buf[2], data, loop);
        buf[3] = t2 == 1 ? buf[3] ^ data : csum(buf[3], data, loop);
    }
    uint64_t c = (uint64_t)csum(buf[0], buf[1], 16) << 32 | (buf[3] ^ buf[2]);
    return c & 0xFFFFFFFFFFFFull;
}

unsigned pif_cic_detect(const uint8_t *ipl3, uint32_t *seed) {
    static const struct { uint32_t seed; uint64_t sum; unsigned model; } t[] = {
        { 0x3F, 0x45CC73EE317Aull, 6101 }, { 0x3F, 0x44160EC5D9AFull, 7102 }, { 0x3F, 0xA536C0F1D859ull, 6102 },
        { 0x78, 0x586FD4709867ull, 6103 }, { 0x91, 0x8618A45BC2D3ull, 6105 }, { 0x85, 0x2BBAD4E6EB74ull, 6106 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (pif_ipl3_checksum(t[i].seed, ipl3) == t[i].sum) { *seed = t[i].seed; return t[i].model; }
    *seed = 0x3F;
    return 6102;
}
