#ifndef SNESRECOMP_CART_H
#define SNESRECOMP_CART_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Snes Snes;
typedef struct Cart Cart;
typedef struct SaveLoadInfo SaveLoadInfo;

/* Public layout retained for generated/runtime ABI compatibility. */
struct Cart {
    Snes *snes;
    uint8_t type;
    uint8_t *rom;
    uint32_t romSize;
    uint8_t *ram;
    uint32_t ramSize;
    /* Appended: the board's coprocessor (SrCartChip) and its device. */
    uint8_t chip;
    struct Dsp1 *dsp1;
    /* Set with dsp1, NULL without: see Dsp1Ops in dsp1.h. */
    const struct Dsp1Ops *dsp1_ops;
};

typedef enum SrCartChip {
    SR_CART_CHIP_NONE = 0,
    /* DSP-1 on a HiROM board: the chip's data register answers
     * $00-$1F/$80-$9F:$6000-$6FFF and its status register $7000-$7FFF. Save
     * RAM keeps $20-$3F/$A0-$BF:$6000-$7FFF. */
    SR_CART_CHIP_DSP1 = 1
} SrCartChip;

Cart *cart_init(Snes *snes);
void cart_free(Cart *cart);
void cart_reset(Cart *cart);
void cart_load(Cart *cart, int type, uint8_t *rom, int rom_size, int ram_size);
#if SNESRECOMP_ROM_PAGING
bool cart_load_paged(Cart *cart, int type, int rom_size, int ram_size);
#endif
uint8_t cart_read(Cart *cart, uint8_t bank, uint16_t address);
void cart_write(Cart *cart, uint8_t bank, uint16_t address, uint8_t value);
void cart_saveload(Cart *cart, SaveLoadInfo *info);
/* True when the board's coprocessor answers this address instead of ROM or
 * save RAM. The CPU's direct memory paths test it before their own decoding,
 * then go through cart_read and cart_write. */
static inline bool cart_chip_window(const Cart *cart, uint8_t bank,
                                    uint16_t address) {
    return cart->chip == SR_CART_CHIP_DSP1 &&
           cart->type == 2u /* SR_CART_MAPPING_HIROM */ &&
           (bank & 0x7Fu) < 0x20u && address >= 0x6000u && address < 0x8000u;
}
/* Declares the board's coprocessor after a load. A DSP-1 board with no
 * firmware attached reads zero from the chip's window and reports it once. */
void cart_set_chip(Cart *cart, SrCartChip chip);
/* Gives a DSP-1 board its program: the player's 8192-byte firmware image in
 * either byte order. Marks the board as DSP-1. Returns false for a board the
 * runtime does not map (LoROM DSP-1 boards) or an image that does not run. */
bool cart_attach_dsp1(Cart *cart, const uint8_t *firmware,
                      size_t firmware_byte_size);
/* The same with a device the caller created. The cart owns it afterwards,
 * and frees it when the board is refused. */
/* Gives a DSP-1 board a program translated ahead of time, so it needs no
 * firmware at run time. With the image it was translated from as well, the
 * interpreter runs beside it and checks it on every access. */
struct SrDsp1Program;
bool cart_attach_dsp1_program(Cart *cart, const struct SrDsp1Program *program,
                              const uint8_t *check_firmware,
                              size_t firmware_byte_size);
bool cart_attach_dsp1_device(Cart *cart, struct Dsp1 *dsp);

#ifdef __cplusplus
}
#endif

#endif
