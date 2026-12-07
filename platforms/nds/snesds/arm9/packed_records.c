#if ARDS_STOCK_PACKED_IR

#include "snesds_records.h"

#include <stdlib.h>

static void ReadRecords(SnesDsRecords *cache, void *dest, unsigned offset, unsigned size)
{
    if (fseek(cache->file, offset, SEEK_SET) != 0 || fread(dest, 1, size, cache->file) != size) {
        fprintf(stderr, "Could not read packed IR at %u\n", offset);
        abort();
    }
    if (cache->loads) ++*cache->loads;
}

static void OpenRecords(SnesDsRecords *cache)
{
    cache->file = fopen(cache->path, "rb");
    if (!cache->file || setvbuf(cache->file, NULL, _IONBF, 0) != 0 ||
        fseek(cache->file, 0, SEEK_END) != 0 || ftell(cache->file) != cache->file_bytes) {
        fprintf(stderr, "Could not open %s\n", cache->path);
        abort();
    }
    if (cache->hot_bytes)
        ReadRecords(cache, cache->data, 0, cache->hot_bytes);
}

void SnesDs_RunRecord(SnesDsRecords *cache, CpuState *cpu, uint32 descriptor,
                     void (*execute)(CpuState *, const uint8 *))
{
    const unsigned offset = descriptor & 0xfffffu;
    const unsigned bytes = descriptor >> 20;
    if (bytes == 0 || offset >= cache->file_bytes ||
        bytes > cache->file_bytes - offset ||
        bytes > SNESDS_RECORD_PAGE_BYTES - offset % SNESDS_RECORD_PAGE_BYTES) {
        fprintf(stderr, "Invalid packed instruction record for %s\n", cache->path);
        abort();
    }
    if (!cache->file) OpenRecords(cache);
    if (offset < cache->hot_bytes) {
        execute(cpu, cache->data + offset);
        return;
    }

    const unsigned page = 1 + offset / SNESDS_RECORD_PAGE_BYTES;
    const unsigned within = offset % SNESDS_RECORD_PAGE_BYTES;
    unsigned slot = cache->page_slot[page];
    if (slot) {
        --slot;
    } else {
        slot = cache->slot_count;
        for (unsigned i = 0; i < cache->slot_count; ++i)
            if (!cache->slots[i].users && (slot == cache->slot_count || cache->slots[i].last < cache->slots[slot].last))
                slot = i;
        if (slot == cache->slot_count) {
            /* Nested bus callbacks can keep every page in use. Give this
             * execution its own bytes without invalidating an outer cursor. */
            uint8_t record[bytes];
            ReadRecords(cache, record, offset, bytes);
            execute(cpu, record);
            return;
        }
        uint8_t *dest = cache->data + cache->hot_bytes + slot * SNESDS_RECORD_PAGE_BYTES;
        ReadRecords(cache, dest, offset - within, SNESDS_RECORD_PAGE_BYTES);
        cache->page_slot[cache->slots[slot].page] = 0;
        cache->slots[slot].page = page;
        cache->page_slot[page] = slot + 1;
    }

    cache->slots[slot].last = ++cache->clock;
    ++cache->slots[slot].users;
    execute(cpu, cache->data + cache->hot_bytes + slot * SNESDS_RECORD_PAGE_BYTES + within);
    --cache->slots[slot].users;
}

#endif
