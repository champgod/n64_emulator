/* Cartridge saves; see save.h for sources. */
#include "save.h"

#include <string.h>

enum { FL_READ, FL_STATUS, FL_ID, FL_PAGE };

/* FlashRAM status (wiki "Flash"): bit 3 ERASE_OK, bit 2 PROGRAM_OK; erase
   and program complete at once (busy bits never seen) */
#define FL_ERASE_OK   0x08u
#define FL_PROGRAM_OK 0x04u

const char *save_type_name(SaveType t) {
    static const char *n[] = { "none", "eeprom4k", "eeprom16k", "sram", "flash" };
    return (unsigned)t < 5 ? n[t] : "?";
}

SaveType save_detect(const uint8_t *rom, size_t size) {
    if (size < 0x40) return SAVE_NONE;
    /* homebrew header (wiki "ROM Header"): game ID "ED", save type in
       bits 7:4 of byte 0x3F: 1 4K EEPROM, 2 16K EEPROM, 3 256K SRAM, 5 Flash
       (4 banked 768K SRAM and 6 1M SRAM are not emulated) */
    if (rom[0x3C] == 'E' && rom[0x3D] == 'D') {
        switch (rom[0x3F] >> 4) {
        case 1: return SAVE_EEP4K;
        case 2: return SAVE_EEP16K;
        case 3: return SAVE_SRAM;
        case 5: return SAVE_FLASH;
        default: return SAVE_NONE;
        }
    }
    /* game IDs (header 0x3C-0x3D), NOT FROM THE WIKI */
    static const struct { char id[3]; SaveType t; } db[] = {
        { "ZL", SAVE_SRAM },   /* The Legend of Zelda: Ocarina of Time */
        { "ZS", SAVE_FLASH },  /* The Legend of Zelda: Majora's Mask */
        { "SM", SAVE_EEP4K },  /* Super Mario 64 */
        { "MK", SAVE_EEP4K },  /* Mario Kart 64 */
    };
    for (unsigned i = 0; i < sizeof db / sizeof db[0]; i++)
        if (rom[0x3C] == (uint8_t)db[i].id[0] && rom[0x3D] == (uint8_t)db[i].id[1]) return db[i].t;
    return SAVE_NONE;
}

void save_init(Save *sv, SaveType t) {
    memset(sv, 0, sizeof *sv);
    sv->type = t;
    sv->size = t == SAVE_EEP4K ? 512u : t == SAVE_EEP16K ? 2048u : t == SAVE_SRAM ? SAVE_SRAM_SIZE
             : t == SAVE_FLASH ? SAVE_FLASH_SIZE : 0u;
    memset(sv->data, t == SAVE_SRAM ? 0x00 : 0xFF, sv->size);
    sv->fl_mode = FL_READ;
    sv->fl_erase = -1;
    memset(sv->fl_page, 0xFF, sizeof sv->fl_page); /* "Initial content of Internal Page is all bits set" */
}

int save_dom2_read(const Save *sv, uint32_t a) {
    if (a < 0x08000000u || a >= 0x10000000u) return -1;
    uint32_t off = a - 0x08000000u;
    if (sv->type == SAVE_SRAM) return sv->data[off & (SAVE_SRAM_SIZE - 1)];
    if (sv->type != SAVE_FLASH) return -1;
    switch (sv->fl_mode) {
    case FL_STATUS: /* "00 <u8>" repeated; the low address bits are ignored */
        return (off & 1u) ? sv->fl_status : 0;
    case FL_ID: {   /* 0x11118001, manufacturer 0x00C2, device 0x001D (MX29L1101 A, byte-indexed) */
        static const uint8_t id[8] = { 0x11, 0x11, 0x80, 0x01, 0x00, 0xC2, 0x00, 0x1D };
        return id[off & 7u];
    }
    default:        /* read array (also while loading a page: NOT FROM THE WIKI) */
        return sv->data[off & (SAVE_FLASH_SIZE - 1)];
    }
}

void save_dom2_write(Save *sv, uint32_t a, uint8_t v) {
    if (a < 0x08000000u || a >= 0x10000000u) return;
    uint32_t off = a - 0x08000000u;
    if (sv->type == SAVE_SRAM) { sv->data[off & (SAVE_SRAM_SIZE - 1)] = v; return; }
    if (sv->type != SAVE_FLASH) return;
    if (sv->fl_mode == FL_PAGE) sv->fl_page[off & 0x7Fu] = v;
    else if (sv->fl_mode == FL_STATUS) sv->fl_status = 0; /* a write in status mode clears it */
}

void save_dom2_write32(Save *sv, uint32_t a, uint32_t v) {
    if (sv->type == SAVE_FLASH && a == SAVE_FLASH_CIR) {
        uint32_t page = v & 0x3FFu; /* bits 23:10 ignored */
        switch (v >> 24) {
        case 0xD2: sv->fl_mode = FL_STATUS; break;
        case 0xE1: sv->fl_mode = FL_ID; break;
        case 0xF0: sv->fl_mode = FL_READ; break;
        /* Load Byte Page: maps the page buffer; its content "is persisted
           until either a Page is programmed, or chip power off" (wiki), so
           B4 does not clear it (libultra sends B4, DMAs the page, then B4
           again before A5). History: B4 used to fill it with 0xFF, which
           programmed every page blank (Majora's Mask never saved). */
        case 0xB4: sv->fl_mode = FL_PAGE; break;
        case 0x3C: sv->fl_erase = 8; break;
        case 0x4B: sv->fl_erase = (int)(page >> 7); break;
        case 0x78: /* erase: without a setup it is ignored */
            if (sv->fl_erase >= 0) {
                if (sv->fl_erase == 8) memset(sv->data, 0xFF, SAVE_FLASH_SIZE);
                else memset(sv->data + (uint32_t)sv->fl_erase * 0x4000u, 0xFF, 0x4000u);
                sv->fl_erase = -1;
                sv->fl_status |= FL_ERASE_OK;
                sv->fl_mode = FL_STATUS; /* erase and program switch to status mode */
            }
            break;
        case 0xA5: /* program: the page buffer replaces the page (NOT FROM THE WIKI: a real
                      flash only clears bits; games erase first) */
            memcpy(sv->data + page * 128u, sv->fl_page, 128);
            memset(sv->fl_page, 0xFF, sizeof sv->fl_page); /* "After a Program operation, the content on
                                                              Internal Page is reset to all bits set" */
            sv->fl_status |= FL_PROGRAM_OK;
            sv->fl_mode = FL_STATUS;
            break;
        default: break;
        }
        return;
    }
    for (unsigned i = 0; i < 4; i++) save_dom2_write(sv, a + i, (uint8_t)(v >> (24 - 8 * i)));
}

int save_eeprom_cmd(Save *sv, const uint8_t *cmd, unsigned tx, uint8_t *out) {
    if ((sv->type != SAVE_EEP4K && sv->type != SAVE_EEP16K) || tx < 1) return -1;
    unsigned blocks = sv->size / 8u;
    switch (cmd[0]) {
    case 0x00: case 0xFF: /* info: identifier, then status (no write in progress) */
        out[0] = 0x00; out[1] = sv->type == SAVE_EEP4K ? 0x80 : 0xC0; out[2] = 0x00;
        return 3;
    case 0x04:            /* read block */
        if (tx < 2) return -1;
        memcpy(out, sv->data + (cmd[1] % blocks) * 8u, 8);
        return 8;
    case 0x05:            /* write block: 0x00 = started (completes at once) */
        if (tx < 10) return -1;
        memcpy(sv->data + (cmd[1] % blocks) * 8u, cmd + 2, 8);
        out[0] = 0x00;
        return 1;
    default:
        return -1;
    }
}
