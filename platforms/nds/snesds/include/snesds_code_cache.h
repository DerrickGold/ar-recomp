#ifndef SNESDS_CODE_CACHE_H
#define SNESDS_CODE_CACHE_H

#include "snesds_overlay.h"

typedef struct {
    SnesDsOverlay overlay;
    unsigned page;
    uint64_t last_used;
} SnesDsCodeSlot;

typedef struct {
    SnesDsCodeSlot *slots;
    unsigned count;
    uint64_t clock;
    unsigned loads, evictions, hits, busy, errors;
} SnesDsCodeCache;

typedef struct {
    SnesDsOverlay *overlay;
    void *entry;
} SnesDsCodeLease;

/* Page XXXX's image for slot N is linked at slot N's base (SnesDs_OverlayLoadPage).
 * Use only on the game thread. Keep the lease until the activation returns. */
bool SnesDs_CodeAcquire(SnesDsCodeCache *cache, unsigned page,
                        size_t entry_offset, SnesDsCodeLease *lease);
void SnesDs_CodeRelease(SnesDsCodeLease *lease);

#endif
