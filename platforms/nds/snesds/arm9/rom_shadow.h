#ifndef SNESDS_ROM_SHADOW_H
#define SNESDS_ROM_SHADOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#if ARDS_ROM_SHADOW || ARDS_ROM_PAGING
typedef struct SnesDsRomShadowStats {
    uint32_t capacity_bytes;
    uint32_t patch_bytes;
    uint32_t loads;
    uint32_t evictions;
    uint32_t populated_slots;
    uint32_t worst_frame_loads;
    uint32_t boot_loads;
} SnesDsRomShadowStats;

extern SnesDsRomShadowStats g_ards_rom_shadow_stats;

#if ARDS_ROM_PAGING
#include "snes/rom.h"
/* Takes ownership of file, including on failure. */
bool SnesDs_RomPagedInit(FILE *file, SrRomInfo *info);
#endif
#if ARDS_ROM_SHADOW
/* raw is the file as loaded at boot. reference is the cart's normalized ROM
 * after the game has applied its boot patches and outlives the pager. */
bool SnesDs_RomShadowInit(const char *path, const uint8_t *raw, size_t raw_size,
                         size_t payload_offset, const uint8_t *reference,
                         size_t reference_size);
#endif
void SnesDs_RomShadowFrameEnd(void);
void SnesDs_RomShadowBootEnd(void);
#endif

#endif
