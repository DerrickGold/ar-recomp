#include "rom_shadow.h"

#if ARDS_ROM_SHADOW || ARDS_ROM_PAGING
#include "ards_shared.h"
#include "snesrecomp/platform_hooks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    kPageSize = 8 * 1024,
#if ARDS_STOCK_RAM
    // Two fixed runs of pages (ards_shared.h): the original reservation, then the
    // main RAM freed by moving the ARM7's sample cache into VRAM.
    kFirstRunSlots = ARDS_STOCK_ROM_CACHE_SIZE / kPageSize,
    kCacheSlots = kFirstRunSlots + ARDS_STOCK_ROM_CACHE2_SIZE / kPageSize,
#else
    kCacheSlots = 48,
#endif
    kUncached = UINT8_MAX,
};

typedef struct RomPatch {
    uint32_t offset;
    uint8_t value;
} RomPatch;

typedef struct RomSlot {
    uint32_t page;
    uint64_t last_access;
} RomSlot;

_Static_assert(kCacheSlots < kUncached, "ROM cache slots must fit the page table");

static struct {
    FILE *file;
    const uint8_t *reference;
    size_t payload_offset;
    size_t page_count;
    size_t slot_count;
    uint8_t *page_slots;
    RomPatch *patches;
    size_t patch_count;
    uint8_t *bytes;
    RomSlot slots[kCacheSlots];
    uint64_t access;
    uint8_t last_slot;
    uint32_t last_frame_loads;
} s;

SnesDsRomShadowStats g_ards_rom_shadow_stats;

static uint8_t *SlotBytes(unsigned slot)
{
#if ARDS_STOCK_RAM
    if (slot >= kFirstRunSlots)
        return (uint8_t *)ARDS_STOCK_ROM_CACHE2_ADDR + (slot - kFirstRunSlots) * kPageSize;
#endif
    return s.bytes + slot * kPageSize;
}

static bool InitCache(FILE *file, size_t payload_offset, size_t size,
                      const uint8_t *reference)
{
    const size_t page_count = size / kPageSize;
    const size_t slots = page_count < kCacheSlots ? page_count : kCacheSlots;
    uint8_t *page_slots = malloc(page_count);
#if ARDS_STOCK_RAM
    uint8_t *cache = (uint8_t *)ARDS_STOCK_ROM_CACHE_ADDR;
#else
    uint8_t *cache = malloc(slots * kPageSize);
#endif
    if (!page_slots || !cache) {
        free(page_slots);
#if !ARDS_STOCK_RAM
        free(cache);
#endif
        return false;
    }
    memset(page_slots, kUncached, page_count);
    s.reference = reference;
    s.payload_offset = payload_offset;
    s.page_count = page_count;
    s.slot_count = slots;
    s.page_slots = page_slots;
    s.bytes = cache;
    s.file = file;
    s.last_slot = kUncached;
    g_ards_rom_shadow_stats.capacity_bytes = slots * kPageSize;
    return true;
}

#if ARDS_ROM_SHADOW
bool SnesDs_RomShadowInit(const char *path, const uint8_t *raw, size_t raw_size,
                         size_t payload_offset, const uint8_t *reference,
                         size_t reference_size)
{
    if (s.file || !raw || !reference || payload_offset > raw_size ||
        raw_size - payload_offset != reference_size ||
        reference_size == 0 || reference_size % kPageSize != 0) {
        fprintf(stderr, "ROM shadow requires an unexpanded, page-aligned payload\n");
        return false;
    }

    const uint8_t *payload = raw + payload_offset;
    size_t patch_count = 0;
    for (size_t offset = 0; offset < reference_size; ++offset)
        patch_count += payload[offset] != reference[offset];

    FILE *file = fopen(path, "rb");
    RomPatch *patches = patch_count ? malloc(patch_count * sizeof(*patches)) : NULL;
    if (!file || (patch_count && !patches) || setvbuf(file, NULL, _IONBF, 0) != 0 ||
        !InitCache(file, payload_offset, reference_size, reference)) {
        fprintf(stderr, "ROM shadow could not open the file or allocate its cache\n");
        if (file) fclose(file);
        free(patches);
        return false;
    }

    size_t patch_index = 0;
    for (size_t offset = 0; offset < reference_size; ++offset) {
        if (payload[offset] != reference[offset])
            patches[patch_index++] = (RomPatch){(uint32_t)offset, reference[offset]};
    }
    s.patches = patches;
    s.patch_count = patch_count;
    g_ards_rom_shadow_stats.patch_bytes = patch_count;
    return true;
}
#endif

#if ARDS_ROM_PAGING
static bool ReadFile(void *user, size_t offset, void *dest, size_t size)
{
    FILE *file = user;
    return fseek(file, (long)offset, SEEK_SET) == 0 &&
        fread(dest, 1, size, file) == size;
}

bool SnesDs_RomPagedInit(FILE *file, SrRomInfo *info)
{
    if (!file) return false;
    if (s.file || !info) {
        fclose(file);
        return false;
    }
    const long file_size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (file_size <= 0 ||
        sr_rom_analyze_reader(ReadFile, file, (size_t)file_size, info) != SR_ROM_OK) {
        fclose(file);
        return false;
    }
    const size_t size = info->payload_size;
    if (size < kPageSize || size % kPageSize || (size & (size - 1u)) ||
        !InitCache(file, info->payload_offset, size, NULL)) {
        fprintf(stderr, "Paged ROM requires an unexpanded, page-aligned payload\n");
        fclose(file);
        return false;
    }
    return true;
}
#endif

static const uint8_t *Page(uint32_t page)
{
    if (page >= s.page_count) {
        fprintf(stderr, "ROM shadow page out of range: %lu\n", (unsigned long)page);
        abort();
    }

    uint8_t slot = s.page_slots[page];
    if (slot == kUncached) {
        if (g_ards_rom_shadow_stats.populated_slots < s.slot_count) {
            slot = g_ards_rom_shadow_stats.populated_slots++;
        } else {
            slot = 0;
            for (unsigned i = 1; i < s.slot_count; ++i) {
                if (s.slots[i].last_access < s.slots[slot].last_access)
                    slot = i;
            }
            s.page_slots[s.slots[slot].page] = kUncached;
            if (s.last_slot == slot) s.last_slot = kUncached;
            ++g_ards_rom_shadow_stats.evictions;
        }

        uint8_t *bytes = SlotBytes(slot);
        const size_t base = (size_t)page * kPageSize;
        if (fseek(s.file, (long)(s.payload_offset + base), SEEK_SET) ||
            fread(bytes, 1, kPageSize, s.file) != kPageSize) {
            fprintf(stderr, "ROM shadow file read failed at %#lx\n", (unsigned long)base);
            abort();
        }
        for (size_t i = 0; i < s.patch_count; ++i) {
            const uint32_t position = s.patches[i].offset - base;
            if (position < kPageSize) bytes[position] = s.patches[i].value;
        }
        if (s.reference && memcmp(bytes, s.reference + base, kPageSize) != 0) {
            fprintf(stderr, "ROM shadow differs from the resident ROM at page %#lx\n",
                    (unsigned long)base);
            abort();
        }
        s.page_slots[page] = slot;
        s.slots[slot].page = page;
        ++g_ards_rom_shadow_stats.loads;
    }
    if (s.last_slot != slot) {
        s.slots[slot].last_access = ++s.access;
        s.last_slot = slot;
    }
    return SlotBytes(slot);
}

#if ARDS_ROM_SHADOW
/* The cart is available before the host starts the shadow. Keep boot reads
 * working, and return values rather than lending a pointer that can be evicted. */
uint8_t sr_platform_rom_shadow_read8(uint32_t offset, uint8_t resident)
{
    if (!s.file) return resident;
    const uint8_t value = Page(offset / kPageSize)[offset % kPageSize];
    if (value != resident) {
        fprintf(stderr, "ROM shadow byte mismatch at %#lx\n", (unsigned long)offset);
        abort();
    }
    return value;
}

void sr_platform_rom_shadow_check_span(uint32_t offset, uint32_t length)
{
    if (!s.file || length == 0) return;
    const uint32_t last = (offset + length - 1) / kPageSize;
    for (uint32_t page = offset / kPageSize; page <= last; ++page)
        (void)Page(page);
}

#endif

#if ARDS_ROM_PAGING
static inline const uint8_t *ReadPage(uint32_t page)
{
    /* Page() leaves the most recent slot marked as used. Repeated reads from
     * that slot have no cache bookkeeping to do. */
    const uint8_t slot = s.last_slot;
    if (slot != kUncached && s.slots[slot].page == page)
        return SlotBytes(slot);
    return Page(page);
}

uint8_t sr_platform_rom_read8(uint32_t offset)
{
    return ReadPage(offset / kPageSize)[offset % kPageSize];
}

void sr_platform_rom_copy(uint32_t offset, void *dest, size_t size)
{
    uint8_t *out = dest;
    const uint32_t position = offset % kPageSize;
    /* HDMA usually copies two or four bytes. These spans need one page
     * lookup and can be copied with byte loads at any alignment. */
    if ((size == 2u || size == 4u) && position <= kPageSize - size) {
        const uint8_t *source = ReadPage(offset / kPageSize) + position;
        out[0] = source[0];
        out[1] = source[1];
        if (size == 4u) {
            out[2] = source[2];
            out[3] = source[3];
        }
        return;
    }
    while (size) {
        const size_t within = offset % kPageSize;
        const size_t available = kPageSize - within;
        const size_t chunk = size < available ? size : available;
        memcpy(out, ReadPage(offset / kPageSize) + within, chunk);
        out += chunk;
        offset += chunk;
        size -= chunk;
    }
}

bool sr_platform_rom_patch(uint32_t offset, const void *bytes, size_t size)
{
    const size_t rom_size = s.page_count * kPageSize;
    if (!s.file || offset > rom_size || size > rom_size - offset ||
        (size && !bytes) || size > SIZE_MAX / sizeof(RomPatch) - s.patch_count)
        return false;
    if (size == 0) return true;

    RomPatch *patches = realloc(s.patches, (s.patch_count + size) * sizeof(*patches));
    if (!patches) return false;
    s.patches = patches;
    const uint8_t *source = bytes;
    for (size_t i = 0; i < size; ++i) {
        const uint32_t position = offset + i;
        const uint8_t slot = s.page_slots[position / kPageSize];
        if (slot != kUncached)
            SlotBytes(slot)[position % kPageSize] = source[i];
        s.patches[s.patch_count++] = (RomPatch){position, source[i]};
    }
    g_ards_rom_shadow_stats.patch_bytes = s.patch_count;
    return true;
}
#endif

void SnesDs_RomShadowFrameEnd(void)
{
    const uint32_t loads = g_ards_rom_shadow_stats.loads;
    const uint32_t frame_loads = loads - s.last_frame_loads;
    if (frame_loads > g_ards_rom_shadow_stats.worst_frame_loads)
        g_ards_rom_shadow_stats.worst_frame_loads = frame_loads;
    s.last_frame_loads = loads;
}

void SnesDs_RomShadowBootEnd(void)
{
    g_ards_rom_shadow_stats.boot_loads = g_ards_rom_shadow_stats.loads;
    s.last_frame_loads = g_ards_rom_shadow_stats.loads;
}
#endif
