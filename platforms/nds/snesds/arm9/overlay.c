#include "snesds_overlay.h"

#include <nds.h>
#include <stdio.h>
#include <stdlib.h>

static bool SlotUsable(const SnesDsOverlay *slot)
{
    return slot && slot->base && !((uintptr_t)slot->base & 31u) && slot->pins == 0;
}

// Read `size` bytes from the file's current position into the slot and make them
// executable. A failed read leaves the slot unavailable until reloaded.
static bool ReadImage(SnesDsOverlay *slot, FILE *file, size_t size)
{
    slot->loaded_size = 0;
    if (fread(slot->base, 1, size, file) != size) return false;
    DC_FlushRange(slot->base, (u32)size);
    IC_InvalidateRange(slot->base, (u32)size);
    slot->loaded_size = size;
    return true;
}

bool SnesDs_OverlayLoad(SnesDsOverlay *slot, const char *path)
{
    if (!SlotUsable(slot) || !path) return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;

    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    const bool loaded = size > 0 && (size_t)size <= slot->capacity &&
                        fseek(file, 0, SEEK_SET) == 0 && ReadImage(slot, file, (size_t)size);
    fclose(file);
    return loaded;
}

// nitro:/pages.bin (tools/pack_pages.py) holds every page image behind an index, so a
// cold load seeks inside one file that stays open. Opening a loose file by name walks
// the NitroFS directory, which cost most of each load with hundreds of images.
// Layout, little-endian u32: 'PGAR', slots, pages, 0, then {offset, size} for entry
// page * slots + slot (size 0 = no image), then the images.
enum { kArchiveMagic = 0x52414750u, kArchiveHeaderBytes = 16 };
static FILE *s_archive;
static bool s_archive_probed;
static uint32_t s_archive_slots, s_archive_pages;

static FILE *Archive(void)
{
    if (s_archive_probed) return s_archive;
    s_archive_probed = true;
    FILE *file = fopen("nitro:/pages.bin", "rb");
    uint32_t header[4];
    if (file && fread(header, sizeof header, 1, file) == 1 && header[0] == kArchiveMagic &&
        header[1] != 0 && header[2] != 0) {
        s_archive = file;
        s_archive_slots = header[1];
        s_archive_pages = header[2];
    } else if (file) {
        fclose(file);
    }
    return s_archive;
}

bool SnesDs_OverlayLoadPage(SnesDsOverlay *slot, unsigned page, unsigned slot_index)
{
    FILE *archive = Archive();
    if (archive) {
        if (!SlotUsable(slot) || page >= s_archive_pages || slot_index >= s_archive_slots)
            return false;
        const uint32_t index = page * s_archive_slots + slot_index;
        uint32_t entry[2];  // offset, size
        if (fseek(archive, (long)(kArchiveHeaderBytes + index * sizeof entry), SEEK_SET) != 0 ||
            fread(entry, sizeof entry, 1, archive) != 1 ||
            entry[1] == 0 || entry[1] > slot->capacity ||
            fseek(archive, (long)entry[0], SEEK_SET) != 0)
            return false;
        return ReadImage(slot, archive, entry[1]);
    }
    char path[32];
    const int length = snprintf(path, sizeof path, "nitro:/p%04x-s%u.bin", page, slot_index);
    return length > 0 && (size_t)length < sizeof path && SnesDs_OverlayLoad(slot, path);
}

void *SnesDs_OverlayPin(SnesDsOverlay *slot, size_t entry_offset)
{
    if (!slot) return NULL;
    const size_t code_offset = entry_offset & ~(size_t)1u;
    const size_t instruction_size = (entry_offset & 1u) ? 2u : 4u;
    if (code_offset > slot->loaded_size ||
        instruction_size > slot->loaded_size - code_offset ||
        code_offset % instruction_size != 0)
        return NULL;
    ++slot->pins;
    return slot->base + entry_offset;
}

void SnesDs_OverlayUnpin(SnesDsOverlay *slot)
{
    if (!slot || !slot->pins) abort();
    --slot->pins;
}
