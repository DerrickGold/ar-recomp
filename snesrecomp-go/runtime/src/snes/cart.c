#include "cart.h"
#include "cart_map_internal.h"
#include "dsp1.h"
#include "runner_internal.h"
#include "saveload.h"
#if SNESRECOMP_ROM_SHADOW || SNESRECOMP_ROM_PAGING
#include "snesrecomp/platform_hooks.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SNESRECOMP_TRACE
#define SNESRECOMP_TRACE 0
#endif

#if SNESRECOMP_TRACE
#include "snesrecomp/game/trace.h"

static void report_unmapped(uint8_t bank, uint16_t address) {
    cpu_trace_offrails("cart_read", ((uint32_t)bank << 16) | address);
}
#else
static void report_unmapped(uint8_t bank, uint16_t address) {
    (void)bank;
    (void)address;
}
#endif

Cart *cart_init(Snes *snes) {
    Cart *cart = (Cart *)calloc(1u, sizeof(*cart));
    if (cart != NULL) {
        cart->snes = snes;
    }
    return cart;
}

static void report_missing_dsp1(void) {
    static bool reported;
    if (reported) return;
    reported = true;
    fprintf(stderr, "The cartridge needs DSP-1 firmware: none is attached, "
                    "so the chip reads as zero\n");
}

static void detach_dsp1(Cart *cart) {
    if (cart->dsp1 != NULL) cart->dsp1_ops->free(cart->dsp1);
    cart->dsp1 = NULL;
    cart->dsp1_ops = NULL;
}

void cart_set_chip(Cart *cart, SrCartChip chip) {
    if (cart == NULL) return;
    if (chip != SR_CART_CHIP_DSP1) detach_dsp1(cart);
    cart->chip = (uint8_t)chip;
}

void cart_free(Cart *cart) {
    if (cart == NULL) {
        return;
    }
    detach_dsp1(cart);
    free(cart->rom);
    free(cart->ram);
    free(cart);
}

void cart_reset(Cart *cart) {
    /* Battery-backed SRAM and immutable ROM both survive console reset. The
     * coprocessor shares the console's reset line. */
    if (cart != NULL && cart->dsp1 != NULL) cart->dsp1_ops->reset(cart->dsp1);
}

void cart_load(Cart *cart, int type, uint8_t *rom, int rom_size, int ram_size) {
    if (cart == NULL || rom == NULL || rom_size <= 0 || ram_size < 0 ||
        (type != SR_CART_MAPPING_LOROM && type != SR_CART_MAPPING_HIROM)) {
        return;
    }

    uint8_t *new_rom = (uint8_t *)malloc((size_t)rom_size);
    uint8_t *new_ram = NULL;
    if (new_rom == NULL) {
        return;
    }
    if (ram_size > 0) {
        new_ram = (uint8_t *)calloc((size_t)ram_size, 1u);
        if (new_ram == NULL) {
            free(new_rom);
            return;
        }
    }
    memcpy(new_rom, rom, (size_t)rom_size);

    free(cart->rom);
    free(cart->ram);
    cart_set_chip(cart, SR_CART_CHIP_NONE);
    cart->type = (uint8_t)type;
    cart->rom = new_rom;
    cart->romSize = (uint32_t)rom_size;
    cart->ram = new_ram;
    cart->ramSize = (uint32_t)ram_size;
}

#if SNESRECOMP_ROM_PAGING
bool cart_load_paged(Cart *cart, int type, int rom_size, int ram_size) {
    if (cart == NULL || rom_size <= 0 || ram_size < 0 ||
        (type != SR_CART_MAPPING_LOROM && type != SR_CART_MAPPING_HIROM))
        return false;
    uint8_t *ram = ram_size ? calloc((size_t)ram_size, 1u) : NULL;
    if (ram_size && !ram) return false;
    free(cart->rom);
    free(cart->ram);
    cart_set_chip(cart, SR_CART_CHIP_NONE);
    cart->type = (uint8_t)type;
    cart->rom = NULL;
    cart->romSize = (uint32_t)rom_size;
    cart->ram = ram;
    cart->ramSize = (uint32_t)ram_size;
    return true;
}
#endif

uint8_t cart_read(Cart *cart, uint8_t bank, uint16_t address) {
    if (cart == NULL) {
        return 0u;
    }
    /* Bit 12 of the address selects the chip's status register. */
    if (cart_chip_window(cart, bank, address)) {
        if (cart->dsp1 == NULL) {
            report_missing_dsp1();
            return 0u;
        }
        return cart->dsp1_ops->read(cart->dsp1, (address & 0x1000u) != 0u);
    }
    const SrCartAddress mapped = sr_cart_map_read_inline(
        (SrCartMapping)cart->type, bank, address, cart->romSize, cart->ramSize);
#if SNESRECOMP_ROM_PAGING
    if (mapped.region == SR_CART_REGION_ROM && cart->romSize && !cart->rom)
        return sr_platform_rom_read8(mapped.offset);
#endif
    if (mapped.region == SR_CART_REGION_ROM && cart->rom != NULL) {
#if SNESRECOMP_ROM_SHADOW
        return sr_platform_rom_shadow_read8(mapped.offset, cart->rom[mapped.offset]);
#else
        return cart->rom[mapped.offset];
#endif
    }
    if (mapped.region == SR_CART_REGION_SRAM && cart->ram != NULL) {
        return cart->ram[mapped.offset];
    }
    report_unmapped(bank, address);
    return 0u;
}

void cart_write(Cart *cart, uint8_t bank, uint16_t address, uint8_t value) {
    if (cart == NULL) {
        return;
    }
    if (cart_chip_window(cart, bank, address)) {
        if (cart->dsp1 == NULL) report_missing_dsp1();
        else cart->dsp1_ops->write(cart->dsp1, (address & 0x1000u) != 0u, value);
        return;
    }
    if (cart->ram == NULL) {
        return;
    }
    const SrCartAddress mapped = sr_cart_map_write_inline(
        (SrCartMapping)cart->type, bank, address, cart->ramSize);
    if (mapped.region == SR_CART_REGION_SRAM) {
        if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
            const uint8_t old_value = cart->ram[mapped.offset];
            cart->ram[mapped.offset] = value;
            sr_runner_emit_memory_write(
                cart->snes, SR_MEMORY_SRAM, mapped.offset,
                old_value, value, 1u);
        } else {
            cart->ram[mapped.offset] = value;
        }
    }
}

void cart_saveload(Cart *cart, SaveLoadInfo *info) {
    if (cart != NULL && info != NULL && info->func != NULL) {
        info->func(info, cart->ram, cart->ramSize);
        /* Only a board with its chip attached adds to the stream. */
        if (cart->dsp1 != NULL) cart->dsp1_ops->saveload(cart->dsp1, info);
    }
}
