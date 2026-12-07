#include "snesds_code_cache.h"
#include <stdio.h>

bool SnesDs_CodeAcquire(SnesDsCodeCache *cache, unsigned page,
                        size_t entry_offset, SnesDsCodeLease *lease)
{
    *lease = (SnesDsCodeLease){0};
    SnesDsCodeSlot *candidate = NULL;
    unsigned candidate_index = 0;
    for (unsigned i = 0; i < cache->count; ++i) {
        SnesDsCodeSlot *slot = &cache->slots[i];
        if (slot->overlay.loaded_size && slot->page == page) {
            candidate = slot;
            ++cache->hits;
            break;
        }
        if (slot->overlay.pins || (candidate &&
            (slot->overlay.loaded_size &&
             (!candidate->overlay.loaded_size || slot->last_used >= candidate->last_used))))
            continue;
        candidate = slot;
        candidate_index = i;
    }

    if (!candidate) {
        ++cache->busy;
        return false;
    }
    if (!candidate->overlay.loaded_size || candidate->page != page) {
        char path[32];
        const bool evicts = candidate->overlay.loaded_size != 0;
        int length = snprintf(path, sizeof(path), "nitro:/p%04x-s%u.bin",
                              page, candidate_index);
        if (length < 0 || (size_t)length >= sizeof(path) ||
            !SnesDs_OverlayLoad(&candidate->overlay, path)) {
            ++cache->errors;
            return false;
        }
        ++cache->loads;
        if (evicts)
            ++cache->evictions;
        candidate->page = page;
    }

    void *entry = SnesDs_OverlayPin(&candidate->overlay, entry_offset);
    if (!entry) {
        ++cache->errors;
        return false;
    }
    candidate->last_used = ++cache->clock;
    lease->entry = entry;
    lease->overlay = &candidate->overlay;
    return true;
}

void SnesDs_CodeRelease(SnesDsCodeLease *lease)
{
    SnesDs_OverlayUnpin(lease->overlay);
    *lease = (SnesDsCodeLease){0};
}
