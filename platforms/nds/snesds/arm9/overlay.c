#include "snesds_overlay.h"

#include <nds.h>
#include <stdio.h>
#include <stdlib.h>

bool SnesDs_OverlayLoad(SnesDsOverlay *slot, const char *path)
{
    if (!slot || !slot->base || ((uintptr_t)slot->base & 31u) ||
        !path || slot->pins != 0)
        return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;

    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (size <= 0 || (size_t)size > slot->capacity || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }

    slot->loaded_size = 0;
    const bool loaded = fread(slot->base, 1, (size_t)size, file) == (size_t)size;
    fclose(file);
    if (!loaded) return false;

    DC_FlushRange(slot->base, (u32)size);
    IC_InvalidateRange(slot->base, (u32)size);
    slot->loaded_size = (size_t)size;
    return true;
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
