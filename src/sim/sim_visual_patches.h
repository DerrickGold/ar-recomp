#ifndef AR_SIM_VISUAL_PATCHES_H
#define AR_SIM_VISUAL_PATCHES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Apply deterministic, presentation-only adjustments to the live cart image
 * before any subsystem snapshots it as a restore baseline. Every patch first
 * validates its complete source-data signature and leaves the image untouched
 * on mismatch. */
bool SimVisualPatches_Apply(uint8_t *rom_data, size_t rom_size);
#if SNESRECOMP_ROM_PAGING
bool SimVisualPatches_ApplyPaged(void);
#endif

#endif /* AR_SIM_VISUAL_PATCHES_H */
