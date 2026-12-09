#ifndef SNESDS_OVERLAY_H
#define SNESDS_OVERLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A main-thread executable slot. Use a zero-initialized descriptor with a
 * cache-line-aligned base and capacity. The image is linked at that base. */
typedef struct SnesDsOverlay {
    uint8_t *base;
    size_t capacity;
    size_t loaded_size;
    unsigned pins;
} SnesDsOverlay;

/* Replace the slot from NitroFS. Call only while the outgoing overlay has
 * no active or suspended continuation and no outstanding hardware readers.
 * A failed partial read leaves the slot unavailable until reloaded. */
bool SnesDs_OverlayLoad(SnesDsOverlay *slot, const char *path);

/* Load page `page` linked at code slot `slot_index`'s base: from the indexed
 * nitro:/pages.bin archive when the cartridge has one (tools/pack_pages.py),
 * else from the loose file /pXXXX-sN.bin. Same calling rules as above. */
bool SnesDs_OverlayLoadPage(SnesDsOverlay *slot, unsigned page, unsigned slot_index);

/* Pin an entry until its entire activation has returned, including any
 * coroutine yields. The low bit of entry_offset selects Thumb state. */
void *SnesDs_OverlayPin(SnesDsOverlay *slot, size_t entry_offset);
void SnesDs_OverlayUnpin(SnesDsOverlay *slot);

#endif
