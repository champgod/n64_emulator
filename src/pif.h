/*
 * PIF: joybus command processing in PIF RAM, standard controllers, the
 * CIC-NUS-6105 challenge, and identifying the cartridge's CIC.
 *
 * Sources: n64brew wiki "PIF-NUS" (PIF RAM frame format, command byte at
 * 0x3F, error bits in the RX byte, execution on SI DMA reads) and "Joybus
 * Protocol" (commands, lengths, the controller's identifier/status, pak
 * CRC8 polynomial 0x85, absent pak answers). Where the wiki is silent:
 * ares (pif/hle.cpp joyParse/joyRun; gamepad.cpp button bits; cic/
 * commands.cpp 6105 challenge; mia nintendo-64.cpp IPL2 checksum and CIC
 * table), marked NOT FROM THE WIKI. Details and uncertainties in
 * docs/overnight.md ("PIF").
 */
#ifndef PIF_H
#define PIF_H

#include <stdint.h>

/* Controller button bits in the 0x01 reply word (ares gamepad.cpp; NOT
   FROM THE WIKI: the wiki's layout is an image). Stick: X bits 15:8,
   Y bits 7:0, signed, up positive. */
#define PAD_A      (1u << 31)
#define PAD_B      (1u << 30)
#define PAD_Z      (1u << 29)
#define PAD_START  (1u << 28)
#define PAD_UP     (1u << 27)
#define PAD_DOWN   (1u << 26)
#define PAD_LEFT   (1u << 25)
#define PAD_RIGHT  (1u << 24)
#define PAD_RST    (1u << 23)
#define PAD_L      (1u << 21)
#define PAD_R      (1u << 20)
#define PAD_CUP    (1u << 19)
#define PAD_CDOWN  (1u << 18)
#define PAD_CLEFT  (1u << 17)
#define PAD_CRIGHT (1u << 16)
#define PAD_STICK(x, y) ((uint32_t)(uint8_t)(int8_t)(x) << 8 | (uint32_t)(uint8_t)(int8_t)(y))

typedef struct PifJoy {
    int32_t addr[5];    /* PIF RAM offset of each channel's TX byte; -1 none */
    uint8_t reset[5];   /* 0xFD seen for the channel */
    uint32_t pad[4];    /* controller state words (buttons, stick) */
    unsigned present;   /* bit n: a controller in port n */
    /* channel 4 (cartridge): reply length, -1 no reply, -2 no device; NULL: no device */
    int (*cart)(void *ctx, const uint8_t *cmd, unsigned tx, uint8_t *out);
    void *cart_ctx;
} PifJoy;

void pif_joy_init(PifJoy *j);
/* Parse the frame in PIF RAM into channels (command byte bit 0x01). */
void pif_joy_parse(PifJoy *j, const uint8_t ram[64]);
/* Execute the parsed frame: write each channel's reply and error bits. */
void pif_joy_run(PifJoy *j, uint8_t ram[64]);

/* The CIC-NUS-6105 challenge: 15 bytes at 0x30 replaced by the response */
void pif_cic_challenge(uint8_t ram[64]);

uint8_t pif_crc8(const uint8_t *p, unsigned n);

/* IPL2's checksum of the 0xFC0-byte IPL3 (cart 0x40) with a CIC seed */
uint64_t pif_ipl3_checksum(uint32_t seed, const uint8_t *ipl3);
/* The CIC model (6101, 6102, 6103, 6105, 6106, 7102) and its seed; 6102
   (seed 0x3F) when nothing matches. */
unsigned pif_cic_detect(const uint8_t *ipl3, uint32_t *seed);

#endif
