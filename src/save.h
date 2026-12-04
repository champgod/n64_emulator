/*
 * Cartridge saves: SRAM and FlashRAM on PI domain 2 (0x08000000), EEPROM on
 * joybus channel 4.
 *
 * Sources: n64brew wiki "Memory map" (domain 2 at 0x08000000), "Flash"
 * (FlashRAM commands at 0x08010000, modes, status bits, silicon ID, 128-byte
 * pages, 16 KiB sectors, 128 KiB), "Joybus Protocol" (EEPROM 0x00/0x04/0x05,
 * identifiers 0x0080/0x00C0, 8-byte blocks, 4 Kbit blocks 64-255 repeat),
 * "ROM Header" (the homebrew header's save type nibble). The wiki has no
 * SRAM page: 32 KiB (the 256 Kbit type) as the wiki's "Flash" page gives
 * the SRAM boundary (PGS 0xD, 32768 bytes). Commercial ROMs do not name
 * their save type: save_detect uses a small table of game IDs (from
 * emulator game databases, NOT FROM THE WIKI); front ends may override.
 */
#ifndef SAVE_H
#define SAVE_H

#include <stddef.h>
#include <stdint.h>

typedef enum { SAVE_NONE, SAVE_EEP4K, SAVE_EEP16K, SAVE_SRAM, SAVE_FLASH } SaveType;

#define SAVE_SRAM_SIZE  0x8000u
#define SAVE_FLASH_SIZE 0x20000u
#define SAVE_FLASH_CIR  0x08010000u /* command register (PI address) */

typedef struct Save {
    SaveType type;
    uint8_t data[SAVE_FLASH_SIZE]; /* the save's bytes; size per type */
    uint32_t size;
    /* FlashRAM */
    unsigned fl_mode;              /* read array, status, silicon ID, page load */
    uint8_t fl_status;
    uint8_t fl_page[128];
    int fl_erase;                  /* erase set up: -1 none, 8 chip, 0..7 sector */
} Save;

const char *save_type_name(SaveType t);
SaveType save_detect(const uint8_t *rom, size_t size);
/* Erased contents: SRAM 0, FlashRAM and EEPROM 0xFF (NOT FROM THE WIKI for SRAM/EEPROM) */
void save_init(Save *sv, SaveType t);

/* Domain 2 (PI addresses 0x08000000..0x0FFFFFFF): a byte as a read sees
   it (DMA or CPU); 0xFF-free open bus is the caller's (returns -1 when no
   save answers) */
int save_dom2_read(const Save *sv, uint32_t a);
/* A byte written by PI DMA */
void save_dom2_write(Save *sv, uint32_t a, uint8_t v);
/* A 32-bit CPU write (FlashRAM commands go to SAVE_FLASH_CIR) */
void save_dom2_write32(Save *sv, uint32_t a, uint32_t v);

/* EEPROM joybus command (channel 4): reply length, -1 for no device or no
   reply */
int save_eeprom_cmd(Save *sv, const uint8_t *cmd, unsigned tx, uint8_t *out);

#endif
