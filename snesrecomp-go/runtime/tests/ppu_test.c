#include "snes/ppu.h"
#include "snesrecomp/runner/ppu_bg_packet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

typedef struct PpuMemoryState {
    SaveLoadInfo base;
    uint8_t bytes[70000];
    size_t offset;
} PpuMemoryState;

static void transfer_state(SaveLoadInfo *base, void *data, size_t size) {
    PpuMemoryState *state = (PpuMemoryState *)base;
    if (state->offset + size > sizeof(state->bytes)) {
        base->failed = true;
        return;
    }
    if (base->saving)
        memcpy(state->bytes + state->offset, data, size);
    else
        memcpy(data, state->bytes + state->offset, size);
    state->offset += size;
}

#define CHECK(condition) do {                                                \
    if (!(condition)) {                                                      \
        fprintf(stderr, "%s:%d: check failed: %s\n",                       \
                __FILE__, __LINE__, #condition);                             \
        ++failures;                                                          \
    }                                                                        \
} while (0)

/* The line-register store is ppu_write for the Mode 7 matrix and the window
 * positions, and declines every other register. HDMA takes it per byte, so it
 * must leave what ppu_write leaves, including the shared write-twice latch. */
static void test_line_register_matches_write(void) {
    static const uint8_t values[] = {0x00, 0x01, 0x7f, 0x80, 0xe0, 0xff};
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    unsigned address, value, round;
    ppu_reset(fast);
    ppu_reset(reference);
    for (round = 0; round < 3; ++round)
        for (address = 0x1a; address <= 0x2a; ++address)
            for (value = 0; value < sizeof(values); ++value) {
                const uint8_t byte = (uint8_t)(values[value] + round * 0x35u + address);
                const bool line = (address >= 0x1b && address <= 0x20) ||
                                  (address >= 0x26 && address <= 0x29);
                const bool handled = ppu_writeLineRegister(fast, (uint8_t)address, byte);
                CHECK(handled == line);
                if (!handled) ppu_write(fast, (uint8_t)address, byte);
                ppu_write(reference, (uint8_t)address, byte);
                CHECK(memcmp(fast->m7matrix, reference->m7matrix, sizeof(fast->m7matrix)) == 0);
                CHECK(fast->m7prev == reference->m7prev);
                CHECK(fast->window1left == reference->window1left &&
                      fast->window1right == reference->window1right &&
                      fast->window2left == reference->window2left &&
                      fast->window2right == reference->window2right);
                CHECK(fast->m7sel == reference->m7sel &&
                      fast->windowsel == reference->windowsel &&
                      fast->wbgobjlog == reference->wbgobjlog);
            }
    for (address = 0; address < 0x40; ++address) {
        const bool line = (address >= 0x1b && address <= 0x20) ||
                          (address >= 0x26 && address <= 0x29);
        if (!line) CHECK(!ppu_writeLineRegister(fast, (uint8_t)address, 0x5au));
    }
    ppu_free(fast);
    ppu_free(reference);
}

static void test_register_memory_ports(Ppu *ppu) {
    ppu_reset(ppu);

    ppu_write(ppu, 0x00, 0x8fu);
    CHECK(ppu->inidisp == 0x8fu);

    /* Increment-on-high keeps the low/high writes on the same VRAM word. */
    ppu_write(ppu, 0x15, 0x80);
    ppu_write(ppu, 0x16, 0x34);
    ppu_write(ppu, 0x17, 0x12);
    ppu_write(ppu, 0x18, 0xcd);
    CHECK(ppu->vramPointer == 0x1234u);
    ppu_write(ppu, 0x19, 0xab);
    CHECK(ppu->vram[0x1234] == 0xabcdu);
    CHECK(ppu->vramPointer == 0x1235u);

    ppu_write(ppu, 0x21, 7);
    ppu_write(ppu, 0x22, 0x5a);
    ppu_write(ppu, 0x22, 0xe3);
    CHECK(ppu->cgram[7] == 0x635au);
    CHECK(ppu->cgramPointer == 8u);

    ppu_write(ppu, 0x02, 3);
    ppu_write(ppu, 0x03, 0);
    ppu_write(ppu, 0x04, 0x78);
    ppu_write(ppu, 0x04, 0x56);
    CHECK(ppu->oam[3] == 0x5678u);

    ppu_latchCounters(ppu, 0x0123u, 0x0101u);
    CHECK(ppu_read(ppu, 0x37) == 0u);
    CHECK(ppu_read(ppu, 0x3c) == 0x23u);
    CHECK(ppu_read(ppu, 0x3c) == 1u);
    CHECK(ppu_read(ppu, 0x3d) == 1u);
    CHECK(ppu_read(ppu, 0x3d) == 1u);
    CHECK((ppu_read(ppu, 0x3f) & 0x40u) != 0u);
    CHECK(!ppu->countersLatched);
}

static void test_portable_saveload(Ppu *ppu) {
    static PpuMemoryState state;
    memset(&state, 0, sizeof(state));
    state.base.func = transfer_state;
    state.base.saving = true;
    state.base.portable = true;
    ppu_reset(ppu);
    ppu->inidisp = 0x8du;
    ppu->vramPointer = 0x3456u;
    ppu->cgramSecondWrite = true;
    ppu->m7startX = -123456;
    ppu->cgram[17] = 0x4567u;
    ppu->vram[0x2345] = 0x89abu;
    ppu_saveload(ppu, &state.base);
    CHECK(!state.base.failed && state.offset < sizeof(state.bytes));
    ppu_reset(ppu);
    state.offset = 0u;
    state.base.saving = false;
    ppu_saveload(ppu, &state.base);
    CHECK(!state.base.failed);
    CHECK(ppu->inidisp == 0x8du && ppu->vramPointer == 0x3456u);
    CHECK(ppu->cgramSecondWrite && ppu->m7startX == -123456);
    CHECK(ppu->cgram[17] == 0x4567u && ppu->vram[0x2345] == 0x89abu);
}

static void test_basic_bg_scanout(Ppu *ppu) {
    uint32_t pixels[kPpuXPixels * 2];
    ppu_reset(ppu);
    memset(pixels, 0xa5, sizeof(pixels));
    ppu->inidisp = 0x0fu;
    ppu->bgmode = 1u;
    ppu->screenEnabled[0] = 1u;
    ppu->bgXsc[0] = 0x20u;
    ppu->cgram[0x11] = 0x001fu;
    for (int row = 0; row < 8; ++row)
        ppu->vram[16 + row] = 0x00ffu;
    for (int entry = 0; entry < 0x400; ++entry)
        ppu->vram[0x2000 + entry] = (uint16_t)(1u | (1u << 10));

    PpuBeginDrawing(ppu, (uint8_t *)pixels,
                    kPpuXPixels * sizeof(uint32_t), 0u);
    ppu_runLine(ppu, 0);
    ppu_runLine(ppu, 1);
    CHECK(pixels[0] == 0x00ff0000u);
    CHECK(pixels[kPpuXPixels - 1] == 0x00ff0000u);

    /* Output binding observes direct host-side CGRAM edits, while hardware
     * register writes keep an already-built derived RGB entry coherent. */
    ppu->cgram[0x11] = 0x7c00u;
    PpuBeginDrawing(ppu, (uint8_t *)pixels,
                    kPpuXPixels * sizeof(uint32_t), 0u);
    ppu_runLine(ppu, 2);
    CHECK(pixels[kPpuXPixels] == 0x000000ffu);
    ppu_write(ppu, 0x21, 0x11u);
    ppu_write(ppu, 0x22, 0x1fu);
    ppu_write(ppu, 0x22, 0x00u);
    ppu_runLine(ppu, 2);
    CHECK(pixels[kPpuXPixels] == 0x00ff0000u);

    /* Add-and-half operates on the unsaturated component sum.  Saturating
     * first would incorrectly turn (31 + 31) / 2 into 15. */
    ppu->cgadsub = 0x41u;
    ppu->fixedColor = 0x001fu;
    ppu_runLine(ppu, 2);
    CHECK(pixels[kPpuXPixels] == 0x00ff0000u);

    /* A live CGRAM write must update the cached math operand. Subtracting
     * red and green from red and blue clamps green without borrowing blue. */
    ppu_write(ppu, 0x21, 0x11u);
    ppu_write(ppu, 0x22, 0x1fu);
    ppu_write(ppu, 0x22, 0x7cu);
    ppu->cgadsub = 0x81u;
    ppu->fixedColor = 0x03ffu;
    ppu_runLine(ppu, 2);
    CHECK(pixels[kPpuXPixels] == 0x000000ffu);

    ppu->inidisp |= 0x80u;
    ppu_runLine(ppu, 2);
    CHECK(pixels[kPpuXPixels] == 0u);

    /* CGADSUB bit 5 selects the main-screen backdrop for math. A subscreen
     * pixel must therefore remain visible where every main BG is transparent;
     * this is how Mode-2 licensing screens compose text over black gaps. */
    for (unsigned reference = 0u; reference < 2u; ++reference) {
        ppu_reset(ppu);
        memset(pixels, 0xa5, sizeof(pixels));
        ppu->inidisp = 0x0fu;
        ppu->bgmode = 1u;
        ppu->screenEnabled[0] = 0u;
        ppu->screenEnabled[1] = 2u;
        ppu->bgXsc[1] = 0x24u;
        ppu->cgram[0] = 0u;
        ppu->cgram[1] = 0x001fu;
        for (int row = 0; row < 8; ++row) {
            ppu->vram[16 + row] = 0x00ffu;
            ppu->vram[24 + row] = 0u;
        }
        for (int entry = 0; entry < 0x400; ++entry)
            ppu->vram[0x2400 + entry] = 1u;
        ppu->cgwsel = 0x02u;
        ppu->cgadsub = 0x20u;
        PpuBeginDrawing(
            ppu, (uint8_t *)pixels,
            kPpuXPixels * sizeof(uint32_t),
            reference ? kPpuRenderFlags_ReferencePixelRenderer : 0u);
        ppu_runLine(ppu, 0);
        ppu_runLine(ppu, 1);
        CHECK(pixels[0] == 0x00ff0000u);
        CHECK(pixels[kPpuXPixels - 1] == 0x00ff0000u);
    }
}

static uint32_t fixture_color_rgb(uint16_t color) {
    unsigned red = color & 31u;
    unsigned green = (color >> 5) & 31u;
    unsigned blue = (color >> 10) & 31u;
    return ((red * 255u / 31u) << 16) |
           ((green * 255u / 31u) << 8) |
           (blue * 255u / 31u);
}

static void fill_solid_4bpp_tile(Ppu *ppu, int tile, unsigned pixel) {
    for (int row = 0; row < 8; ++row) {
        ppu->vram[tile * 16 + row] = (uint16_t)(
            ((pixel & 1u) ? 0x00ffu : 0u) |
            ((pixel & 2u) ? 0xff00u : 0u));
        ppu->vram[tile * 16 + row + 8] = (uint16_t)(
            ((pixel & 4u) ? 0x00ffu : 0u) |
            ((pixel & 8u) ? 0xff00u : 0u));
    }
}

static void test_tilemap_screen_wrapping(Ppu *ppu) {
    static const uint16_t colors[4] = {
        0x001fu, 0x03e0u, 0x7c00u, 0x7fffu
    };
    uint32_t pixels[kPpuXPixels];
    for (unsigned size = 0; size < 4u; ++size) {
        for (unsigned quadrant = 0; quadrant < 4u; ++quadrant) {
            ppu_reset(ppu);
            memset(pixels, 0, sizeof(pixels));
            ppu->inidisp = 0x0fu;
            ppu->bgmode = 1u;
            ppu->screenEnabled[0] = 1u;
            ppu->bgXsc[0] = (uint8_t)(0x60u | size);
            ppu->hScroll[0] = (quadrant & 1u) ? 256u : 0u;
            ppu->vScroll[0] = (quadrant & 2u) ? 255u : 0u;
            for (unsigned tile = 1; tile <= 4u; ++tile) {
                fill_solid_4bpp_tile(ppu, (int)tile, tile);
                ppu->cgram[tile] = colors[tile - 1u];
            }
            ppu->vram[0x6000] = 1u;
            ppu->vram[0x6400] = 2u;
            ppu->vram[0x6800] = 3u;
            ppu->vram[0x6c00] = 4u;
            PpuBeginDrawing(ppu, (uint8_t *)pixels,
                            kPpuXPixels * sizeof(uint32_t), 0u);
            ppu_runLine(ppu, 0);
            ppu_runLine(ppu, 1);
            unsigned offset = 0u;
            if ((quadrant & 1u) != 0u && (size & 1u) != 0u)
                offset += 1u;
            if ((quadrant & 2u) != 0u && (size & 2u) != 0u)
                offset += (size & 1u) != 0u ? 2u : 1u;
            CHECK(pixels[0] == fixture_color_rgb(colors[offset]));
        }
    }
}

typedef struct VirtualPaddingFixture {
    unsigned lookups;
    uint16_t entry;
} VirtualPaddingFixture;

static PpuVirtualTilemapLookupResult virtual_padding_lookup(
        const void *context, int32_t tile_x, int32_t tile_y,
        uint16_t *entry) {
    VirtualPaddingFixture *fixture = (VirtualPaddingFixture *)context;
    (void)tile_x;
    (void)tile_y;
    fixture->lookups++;
    *entry = fixture->entry;
    return true;
}

static void test_virtual_provider_does_not_own_padding(Ppu *ppu) {
    enum { kExtra = 8, kWidth = kPpuXPixels + kExtra * 2 };
    uint32_t pixels[kWidth];
    for (unsigned mirror = 0; mirror < 2u; ++mirror) {
        VirtualPaddingFixture fixture = {0u, 2u};
        PpuVirtualTilemapBinding binding = {
            .lookup = virtual_padding_lookup,
            .context = &fixture,
        };
        ppu_reset(ppu);
        memset(pixels, 0, sizeof(pixels));
        ppu->inidisp = 0x0fu;
        ppu->bgmode = 1u;
        ppu->screenEnabled[0] = 1u;
        ppu->bgXsc[0] = 0x20u;
        ppu->cgram[1] = 0x001fu;
        ppu->cgram[2] = 0x7c00u;
        fill_solid_4bpp_tile(ppu, 1, 1u);
        fill_solid_4bpp_tile(ppu, 2, 2u);
        for (int entry = 0; entry < 0x400; ++entry)
            ppu->vram[0x2000 + entry] = 1u;
        PpuSetExtraSpace(ppu, kExtra);
        if (mirror)
            PpuSetWidescreenLayerMirror(ppu, 1u);
        else
            PpuSetWidescreenLayerRepeat(ppu, 1u);
        CHECK(PpuSetVirtualTilemap(ppu, 0u, &binding));
        PpuBeginDrawing(ppu, (uint8_t *)pixels,
                        kWidth * sizeof(uint32_t), 0u);
        ppu_runLine(ppu, 0);
        ppu_runLine(ppu, 1);
        CHECK(pixels[0] == fixture_color_rgb(ppu->cgram[1]));
        CHECK(pixels[kExtra] == fixture_color_rgb(ppu->cgram[1]));
        CHECK(pixels[kWidth - 1] == fixture_color_rgb(ppu->cgram[1]));
        CHECK(fixture.lookups == 0u);
    }
}

static void test_virtual_provider_lookup_is_tile_shaped(Ppu *ppu) {
    uint32_t pixels[kPpuXPixels];
    VirtualPaddingFixture fixture = {0u, 1u};
    PpuVirtualTilemapBinding binding = {
        .lookup = virtual_padding_lookup,
        .context = &fixture,
        .flags = kPpuVirtualTilemapFlag_IncludeAuthentic,
    };
    ppu_reset(ppu);
    memset(pixels, 0, sizeof(pixels));
    ppu->inidisp = 0x0fu;
    ppu->bgmode = 1u;
    ppu->screenEnabled[0] = 1u;
    ppu->cgram[1] = 0x001fu;
    fill_solid_4bpp_tile(ppu, 1, 1u);
    CHECK(PpuSetVirtualTilemap(ppu, 0u, &binding));
    PpuBeginDrawing(ppu, (uint8_t *)pixels,
                    sizeof(pixels), 0u);
    ppu_runLine(ppu, 0);
    ppu_runLine(ppu, 1);
    CHECK(pixels[0] == fixture_color_rgb(ppu->cgram[1]));
    CHECK(pixels[kPpuXPixels - 1] == fixture_color_rgb(ppu->cgram[1]));
    CHECK(fixture.lookups == kPpuXPixels / 8u);
}

typedef struct VirtualFallbackFixture {
    unsigned found;
    unsigned transparent;
    unsigned fallback;
} VirtualFallbackFixture;

static PpuVirtualTilemapLookupResult virtual_partial_lookup(
        const void *context, int32_t tile_x, int32_t tile_y,
        uint16_t *entry) {
    VirtualFallbackFixture *fixture = (VirtualFallbackFixture *)context;
    (void)tile_y;
    if (tile_x < 8) {
        ++fixture->found;
        *entry = 2u;
        return kPpuVirtualTilemapLookup_Found;
    }
    if (tile_x < 16) {
        ++fixture->transparent;
        return kPpuVirtualTilemapLookup_Transparent;
    }
    ++fixture->fallback;
    return kPpuVirtualTilemapLookup_FallbackAuthentic;
}

static void test_virtual_provider_partial_authentic_fallback(void) {
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    Ppu *targets[2] = {fast, reference};
    uint32_t fast_pixels[kPpuXPixels] = {0};
    uint32_t reference_pixels[kPpuXPixels] = {0};
    uint32_t *pixels[2] = {fast_pixels, reference_pixels};
    VirtualFallbackFixture fixtures[2] = {{0}, {0}};
    CHECK(fast != NULL && reference != NULL);
    if (fast == NULL || reference == NULL) goto cleanup;
    for (unsigned index = 0u; index < 2u; ++index) {
        Ppu *target = targets[index];
        PpuVirtualTilemapBinding binding = {
            .lookup = virtual_partial_lookup,
            .context = &fixtures[index],
            .flags = kPpuVirtualTilemapFlag_IncludeAuthentic,
        };
        target->inidisp = 0x0fu;
        target->bgmode = 1u;
        target->screenEnabled[0] = 1u;
        target->bgXsc[0] = 0x20u;
        target->cgram[1] = 0x001fu;
        target->cgram[2] = 0x7c00u;
        fill_solid_4bpp_tile(target, 1, 1u);
        fill_solid_4bpp_tile(target, 2, 2u);
        for (int word = 0; word < 0x400; ++word)
            target->vram[0x2000 + word] = 1u;
        CHECK(PpuSetVirtualTilemap(target, 0u, &binding));
        PpuBeginDrawing(
            target, (uint8_t *)pixels[index], sizeof(fast_pixels),
            index == 0u ? 0u : kPpuRenderFlags_ReferencePixelRenderer);
        ppu_runLine(target, 0);
        ppu_runLine(target, 1);
    }
    CHECK(memcmp(fast_pixels, reference_pixels, sizeof(fast_pixels)) == 0);
    for (int x = 0; x < 64; ++x)
        CHECK(fast_pixels[x] == fixture_color_rgb(0x7c00u));
    for (int x = 64; x < 128; ++x)
        CHECK(fast_pixels[x] == 0u);
    for (int x = 128; x < kPpuXPixels; ++x)
        CHECK(fast_pixels[x] == fixture_color_rgb(0x001fu));
    for (unsigned index = 0u; index < 2u; ++index)
        CHECK(fixtures[index].found != 0u &&
              fixtures[index].transparent != 0u &&
              fixtures[index].fallback != 0u);
cleanup:
    ppu_free(fast);
    ppu_free(reference);
}

static void test_virtual_provider_margin_authentic_fallback(void) {
    enum { kExtra = 8, kWidth = kPpuXPixels + kExtra * 2 };
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    Ppu *targets[2] = {fast, reference};
    uint32_t fast_pixels[kWidth] = {0};
    uint32_t reference_pixels[kWidth] = {0};
    uint32_t *pixels[2] = {fast_pixels, reference_pixels};
    VirtualFallbackFixture fixtures[2] = {{0}, {0}};
    CHECK(fast != NULL && reference != NULL);
    if (fast == NULL || reference == NULL) goto cleanup;
    for (unsigned index = 0u; index < 2u; ++index) {
        Ppu *target = targets[index];
        PpuVirtualTilemapBinding binding = {
            .lookup = virtual_partial_lookup,
            .context = &fixtures[index],
        };
        target->inidisp = 0x0fu;
        target->bgmode = 1u;
        target->screenEnabled[0] = 1u;
        target->bgXsc[0] = 0x20u;
        target->cgram[1] = 0x001fu;
        target->cgram[2] = 0x7c00u;
        fill_solid_4bpp_tile(target, 1, 1u);
        fill_solid_4bpp_tile(target, 2, 2u);
        for (int word = 0; word < 0x400; ++word)
            target->vram[0x2000 + word] = 1u;
        PpuSetExtraSpace(target, kExtra);
        CHECK(PpuSetVirtualTilemap(target, 0u, &binding));
        PpuBeginDrawing(
            target, (uint8_t *)pixels[index], sizeof(fast_pixels),
            index == 0u ? 0u : kPpuRenderFlags_ReferencePixelRenderer);
        ppu_runLine(target, 0);
        ppu_runLine(target, 1);
    }
    CHECK(memcmp(fast_pixels, reference_pixels, sizeof(fast_pixels)) == 0);
    for (int x = 0; x < kExtra; ++x)
        CHECK(fast_pixels[x] == fixture_color_rgb(0x7c00u));
    for (int x = kExtra; x < kWidth; ++x)
        CHECK(fast_pixels[x] == fixture_color_rgb(0x001fu));
    for (unsigned index = 0u; index < 2u; ++index)
        CHECK(fixtures[index].found != 0u &&
              fixtures[index].transparent == 0u &&
              fixtures[index].fallback != 0u);
cleanup:
    ppu_free(fast);
    ppu_free(reference);
}

typedef struct VirtualVerticalFixture {
    unsigned lookups;
    int32_t first_tile_y;
    int32_t last_tile_y;
} VirtualVerticalFixture;

static PpuVirtualTilemapLookupResult virtual_vertical_lookup(
        const void *context, int32_t tile_x, int32_t tile_y,
        uint16_t *entry) {
    VirtualVerticalFixture *fixture = (VirtualVerticalFixture *)context;
    (void)tile_x;
    if (fixture->lookups == 0u) fixture->first_tile_y = tile_y;
    fixture->last_tile_y = tile_y;
    fixture->lookups++;
    *entry = 1u;
    return true;
}

static void test_virtual_provider_vertical_margin_continues_world(Ppu *ppu) {
    enum { kExtra = 8, kRows = kPpuYPixels + kExtra * 2 };
    static uint32_t pixels[kPpuXPixels * kRows];
    VirtualVerticalFixture fixture = {0};
    PpuVirtualTilemapBinding binding = {
        .lookup = virtual_vertical_lookup,
        .context = &fixture,
        .flags = kPpuVirtualTilemapFlag_IncludeAuthentic,
    };
    ppu_reset(ppu);
    memset(pixels, 0, sizeof(pixels));
    ppu->inidisp = 0x0fu;
    ppu->bgmode = 1u;
    ppu->screenEnabled[0] = 1u;
    ppu->cgram[1] = 0x001fu;
    fill_solid_4bpp_tile(ppu, 1, 1u);
    PpuSetExtraVerticalSpace(ppu, kExtra, kExtra);
    CHECK(PpuSetVirtualTilemap(ppu, 0u, &binding));
    PpuBeginDrawing(ppu, (uint8_t *)pixels,
                    kPpuXPixels * sizeof(uint32_t), 0u);
    ppu_runLine(ppu, 0);

    /* The eighth row above the authentic viewport has sample Y -7, which is
     * virtual tile row -1.  Holding authentic Y zero here stretches the first
     * tile row across the whole diorama apron. */
    ppu_runMarginLine(ppu, 1 - kExtra);
    CHECK(fixture.lookups != 0u);
    CHECK(fixture.first_tile_y == -1);
    CHECK(fixture.last_tile_y == -1);
    CHECK(pixels[0] == fixture_color_rgb(ppu->cgram[1]));

    fixture.lookups = 0u;
    /* The first row below the 224-line viewport samples Y 225, in tile row
     * 28, rather than repeating authentic sample Y 223 / tile row 27. */
    ppu_runMarginLine(ppu, kPpuYPixels + 1);
    CHECK(fixture.lookups != 0u);
    CHECK(fixture.first_tile_y == 28);
    CHECK(fixture.last_tile_y == 28);
}

static void test_hud_split_does_not_widen_bg3(Ppu *ppu) {
    enum { kExtra = 8, kWidth = kPpuXPixels + kExtra * 2 };
    uint32_t pixels[kWidth * 2];
    ppu_reset(ppu);
    memset(pixels, 0, sizeof(pixels));
    ppu->inidisp = 0x0fu;
    ppu->bgmode = 1u;
    ppu->screenEnabled[0] = 1u << 2;
    ppu->bgXsc[2] = 0x20u;
    ppu->cgram[1] = 0x001fu;
    for (int row = 0; row < 8; ++row)
        ppu->vram[8 + row] = 0x00ffu;
    for (int entry = 0; entry < 0x400; ++entry)
        ppu->vram[0x2000 + entry] = 1u | 0x2000u;
    PpuSetExtraSpace(ppu, kExtra);
    PpuSetWidescreenHudSplit(ppu, 40u, 88u, 168u, 40u, 28u);
    PpuBeginDrawing(ppu, (uint8_t *)pixels,
                    kWidth * sizeof(uint32_t), 0u);
    ppu_runLine(ppu, 0);
    ppu_runLine(ppu, 1);
    CHECK(pixels[0] == 0u);
    CHECK(pixels[kExtra] == fixture_color_rgb(ppu->cgram[1]));
    CHECK(pixels[kWidth - 1] == 0u);

    /* Some action maps use BG3 for level content below their HUD.  That
     * explicit band threshold, rather than the mere presence of a HUD split,
     * is what grants BG3 margin ownership. */
    PpuSetWidescreenBg3Widen(ppu, 1u);
    ppu_runLine(ppu, 2);
    CHECK(pixels[kWidth] == fixture_color_rgb(ppu->cgram[1]));
    CHECK(pixels[kWidth * 2 - 1] == fixture_color_rgb(ppu->cgram[1]));
}

static void test_mode7_hardware_origin(Ppu *ppu) {
    uint32_t pixels[kPpuXPixels];
    for (unsigned reference = 0; reference < 2u; ++reference) {
        ppu_reset(ppu);
        memset(pixels, 0, sizeof(pixels));
        ppu->inidisp = 0x0fu;
        ppu->bgmode = 7u;
        ppu->screenEnabled[0] = 1u;
        ppu->m7matrix[0] = 0x100;
        ppu->m7matrix[3] = 0x100;
        ppu->m7matrix[4] = 100;
        ppu->m7matrix[6] = 100;
        ppu->cgram[1] = 0x001fu;
        ppu->vram[12] = 1u;
        ppu->vram[64 + 8 + 4] = 0x0100u;
        PpuBeginDrawing(ppu, (uint8_t *)pixels,
                        kPpuXPixels * sizeof(uint32_t),
                        reference ? kPpuRenderFlags_ReferencePixelRenderer
                                  : 0u);
        ppu_runLine(ppu, 0);
        ppu_runLine(ppu, 1);
        CHECK(pixels[0] == 0x00ff0000u);
    }
}

static void test_scaled_backgrounds(Ppu *ppu) {
    enum { width = kPpuXPixels * 4 };
    uint32_t pixels[kPpuXPixels * 3], scaled[width * 12];
    ppu_reset(ppu);
    ppu->inidisp = 15;
    ppu->bgmode = 7;
    ppu->screenEnabled[0] = 1;
    ppu->m7matrix[0] = 0x200;
    ppu->m7matrix[3] = 0x100;
    ppu->cgram[1] = 0x001f;
    ppu->cgram[2] = 0x03e0;
    ppu->vram[0] = 1;
    ppu->vram[64 + 8] = 0x0100;
    ppu->vram[64 + 9] = 0x0200;
    PpuBeginDrawing(ppu, (uint8_t *)pixels, kPpuXPixels * 4, 0);
    CHECK(PpuBindMode7OverlaySurface(ppu, (uint8_t *)scaled, width * 4, 4, 12));
    ppu->hdMode7 = true;
    ppu_runLine(ppu, 0);
    ppu_runLine(ppu, 1);
    CHECK(pixels[0] == 0xff0000u);
    CHECK(scaled[0] == 0xffff0000u && scaled[2] == 0xff00ff00u);
    /* A 1.5x step straddles the red/green boundary in the second half. */
    ppu->m7matrix[0] = 0x180;
    ppu_runLine(ppu, 0);
    ppu_runLine(ppu, 1);
    CHECK(scaled[2] == 0xff7f7f00u && ppu->scaledBg1Content);
    /* The title settles to an unscaled logo before the menu appears. */
    ppu->m7matrix[0] = 0x100;
    ppu_runLine(ppu, 0);
    ppu_runLine(ppu, 1);
    CHECK(!ppu->scaledBg1Content && !scaled[0] && pixels[0] == 0xff0000u);
    ppu->m7matrix[0] = 0x180;
    ppu->hdMode7 = false;
    ppu_runLine(ppu, 1);
    CHECK(!scaled[0] && !scaled[2] && pixels[0] == 0xff0000u);

    ppu_reset(ppu);
    ppu->inidisp = 15;
    ppu->bgmode = 1;
    ppu->screenEnabled[0] = 1;
    ppu->bgXsc[0] = 0x60;
    ppu->vram[0x6000] = 1;
    ppu->cgram[1] = 0x001f;
    ppu->cgram[2] = 0x03e0;
    fill_solid_4bpp_tile(ppu, 1, 1);
    /* Green north and west of the red center at (2,1). */
    ppu->vram[17] = 0x20df;
    ppu->vram[18] = 0x40bf;
    PpuBeginDrawing(ppu, (uint8_t *)pixels, kPpuXPixels * 4, 0);
    CHECK(PpuBindMode7OverlaySurface(ppu, (uint8_t *)scaled, width * 4, 4, 12));
    ppu->scale2xBg1 = true;
    for (int y = 0; y <= 3; ++y) ppu_runLine(ppu, y);
    CHECK(pixels[kPpuXPixels + 2] == 0xff0000u);
    CHECK(ppu->scaledBg1Content && scaled[4 * width + 8] == 0xff00ff00u);
    CHECK(!scaled[4 * width + 10] && !scaled[6 * width + 8]);
    CHECK(PpuBindMode7OverlaySurface(ppu, NULL, 0, 0, 0));
}

static int fixture_bpp(int mode, int layer) {
    static const uint8_t depths[8][4] = {
        {2, 2, 2, 2}, {4, 4, 2, 0}, {4, 4, 0, 0}, {8, 4, 0, 0},
        {8, 2, 0, 0}, {4, 2, 0, 0}, {4, 0, 0, 0}, {8, 0, 0, 0}
    };
    return depths[mode][layer];
}

static const uint16_t kOptFixtureColors[8] = {
    0x0000u, 0x001fu, 0x03e0u, 0x7c00u,
    0x7fffu, 0x03ffu, 0x7c1fu, 0x7fe0u
};

static unsigned opt_fixture_color(int map_x, int map_y) {
    return 1u + (unsigned)(map_x + map_y * 3) % 7u;
}

static void fill_solid_bg_tile(Ppu *ppu, int tile, int bpp,
                               unsigned pixel) {
    int address = tile * bpp * 4;
    for (int row = 0; row < 8; ++row) {
        for (int plane = 0; plane < bpp / 2; ++plane) {
            unsigned low_bit = (unsigned)plane * 2u;
            ppu->vram[(address + row + plane * 8) & 0x7fff] =
                (uint16_t)(((pixel & (1u << low_bit)) != 0u ? 0x00ffu : 0u) |
                    ((pixel & (2u << low_bit)) != 0u ? 0xff00u : 0u));
        }
    }
}

static void setup_opt_fixture(Ppu *ppu, uint8_t mode, uint8_t big_tiles,
                              int layer) {
    static const int map_bases[2] = {0x2000, 0x2400};
    int bpp = fixture_bpp(mode, layer);
    bool big = (big_tiles & (0x10u << layer)) != 0u;
    ppu_reset(ppu);
    ppu->inidisp = 0x0fu;
    ppu->bgmode = (uint8_t)(mode | big_tiles);
    ppu->screenEnabled[0] = (uint8_t)(1u << layer);
    ppu->bgXsc[0] = 0x20u;
    ppu->bgXsc[1] = 0x24u;
    ppu->bgXsc[2] = 0x28u;
    for (unsigned color = 1u; color < 8u; ++color) {
        int tile = big ? (int)color * 32 : (int)color;
        ppu->cgram[color] = kOptFixtureColors[color];
        fill_solid_bg_tile(ppu, tile, bpp, color);
        if (big) {
            fill_solid_bg_tile(ppu, tile + 1, bpp, color);
            fill_solid_bg_tile(ppu, tile + 16, bpp, color);
            fill_solid_bg_tile(ppu, tile + 17, bpp, color);
        }
    }
    for (int map_y = 0; map_y < 32; ++map_y) {
        for (int map_x = 0; map_x < 32; ++map_x) {
            unsigned color = opt_fixture_color(map_x, map_y);
            int tile = big ? (int)color * 32 : (int)color;
            ppu->vram[map_bases[layer] + map_y * 32 + map_x] =
                (uint16_t)tile;
        }
    }
}

static void render_opt_pair(Ppu *fast, Ppu *reference,
                            uint32_t *fast_pixels,
                            uint32_t *reference_pixels) {
    memset(fast_pixels, 0, kPpuXPixels * sizeof(*fast_pixels));
    memset(reference_pixels, 0,
           kPpuXPixels * sizeof(*reference_pixels));
    PpuBeginDrawing(fast, (uint8_t *)fast_pixels,
                    kPpuXPixels * sizeof(*fast_pixels), 0u);
    PpuBeginDrawing(reference, (uint8_t *)reference_pixels,
                    kPpuXPixels * sizeof(*reference_pixels),
                    kPpuRenderFlags_ReferencePixelRenderer);
    ppu_runLine(fast, 0);
    ppu_runLine(reference, 0);
    ppu_runLine(fast, 1);
    ppu_runLine(reference, 1);
    CHECK(memcmp(fast_pixels, reference_pixels,
                 kPpuXPixels * sizeof(*fast_pixels)) == 0);
}

static void set_opt_word(Ppu *fast, Ppu *reference, int map_x, int map_y,
                         uint16_t word) {
    int address = 0x2800 + map_y * 32 + map_x;
    fast->vram[address] = word;
    reference->vram[address] = word;
}

static void test_mode2_offset_per_tile(void) {
    uint32_t fast_pixels[kPpuXPixels], reference_pixels[kPpuXPixels];
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    CHECK(fast != NULL && reference != NULL);
    if (fast == NULL || reference == NULL) goto cleanup;

    /* BG1-only enable bits apply both rows, preserve HOFS fine scroll, and
     * leave the partially visible first tile column untouched. */
    setup_opt_fixture(fast, 2u, 0u, 0);
    setup_opt_fixture(reference, 2u, 0u, 0);
    fast->hScroll[0] = reference->hScroll[0] = 5u;
    set_opt_word(fast, reference, 0, 0, 0x2000u | 16u);
    set_opt_word(fast, reference, 0, 1, 0x2000u | 7u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    CHECK(fast_pixels[0] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(0, 0)]));
    CHECK(fast_pixels[3] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(3, 1)]));

    /* The same entries do not affect BG2 until its independent enable bit is
     * selected. */
    setup_opt_fixture(fast, 2u, 0u, 1);
    setup_opt_fixture(reference, 2u, 0u, 1);
    fast->hScroll[1] = reference->hScroll[1] = 5u;
    set_opt_word(fast, reference, 0, 0, 0x2000u | 16u);
    set_opt_word(fast, reference, 0, 1, 0x2000u | 7u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    CHECK(fast_pixels[3] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(1, 0)]));
    set_opt_word(fast, reference, 0, 0, 0x4000u | 16u);
    set_opt_word(fast, reference, 0, 1, 0x4000u | 7u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    CHECK(fast_pixels[3] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(3, 1)]));

cleanup:
    ppu_free(fast);
    ppu_free(reference);
}

static void test_mode2_big_tile_offset_map(void) {
    uint32_t fast_pixels[kPpuXPixels], reference_pixels[kPpuXPixels];
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    CHECK(fast != NULL && reference != NULL);
    if (fast == NULL || reference == NULL) goto cleanup;
    setup_opt_fixture(fast, 2u, 0x50u, 0);
    setup_opt_fixture(reference, 2u, 0x50u, 0);
    fast->hScroll[2] = reference->hScroll[2] = 16u;
    fast->vScroll[2] = reference->vScroll[2] = 8u;
    set_opt_word(fast, reference, 1, 0, 0x2000u | 32u);
    set_opt_word(fast, reference, 1, 1, 0x2000u | 15u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    CHECK(fast_pixels[8] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(0, 0)]));
    CHECK(fast_pixels[16] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(3, 1)]));
cleanup:
    ppu_free(fast);
    ppu_free(reference);
}

static void test_mode2_large_target_eight_pixel_opt_fetches(void) {
    uint32_t fast_pixels[kPpuXPixels], reference_pixels[kPpuXPixels];
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    CHECK(fast != NULL && reference != NULL);
    if (fast == NULL || reference == NULL) goto cleanup;

    /* A 16x16 target BG still fetches a new BG3 OPT entry for each eight
     * screen pixels after its exempt first tile. BG3 remains 8x8 here so the
     * two halves cannot accidentally alias the same table entry. */
    setup_opt_fixture(fast, 2u, 0x10u, 0);
    setup_opt_fixture(reference, 2u, 0x10u, 0);
    set_opt_word(fast, reference, 0, 0, 0x2000u | 32u);
    set_opt_word(fast, reference, 1, 0, 0x2000u | 64u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    CHECK(fast_pixels[8] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(0, 0)]));
    CHECK(fast_pixels[16] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(3, 0)]));
    CHECK(fast_pixels[24] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(5, 0)]));

cleanup:
    ppu_free(fast);
    ppu_free(reference);
}

static void test_mode4_offset_direction(void) {
    uint32_t fast_pixels[kPpuXPixels], reference_pixels[kPpuXPixels];
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    CHECK(fast != NULL && reference != NULL);
    if (fast == NULL || reference == NULL) goto cleanup;
    setup_opt_fixture(fast, 4u, 0u, 0);
    setup_opt_fixture(reference, 4u, 0u, 0);
    fast->hScroll[0] = reference->hScroll[0] = 5u;
    set_opt_word(fast, reference, 0, 0, 0xa000u | 15u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    CHECK(fast_pixels[3] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(1, 2)]));
    set_opt_word(fast, reference, 0, 0, 0x2000u | 16u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    CHECK(fast_pixels[3] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(3, 0)]));
cleanup:
    ppu_free(fast);
    ppu_free(reference);
}

static void test_mode6_offset_geometry(void) {
    uint32_t fast_pixels[kPpuXPixels], reference_pixels[kPpuXPixels];
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    CHECK(fast != NULL && reference != NULL);
    if (fast == NULL || reference == NULL) goto cleanup;
    setup_opt_fixture(fast, 6u, 0x50u, 0);
    setup_opt_fixture(reference, 6u, 0x50u, 0);
    fast->hScroll[2] = reference->hScroll[2] = 8u;
    fast->vScroll[2] = reference->vScroll[2] = 8u;
    set_opt_word(fast, reference, 1, 0, 0x2000u | 24u);
    set_opt_word(fast, reference, 1, 1, 0x2000u | 15u);
    render_opt_pair(fast, reference, fast_pixels, reference_pixels);
    /* Mode 6's 16-hires-pixel column is eight pixels in the runner's logical
     * output, even when BG1/BG3 select their 16-pixel vertical tile size. */
    CHECK(fast_pixels[7] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(0, 0)]));
    CHECK(fast_pixels[8] ==
          fixture_color_rgb(kOptFixtureColors[opt_fixture_color(2, 1)]));
cleanup:
    ppu_free(fast);
    ppu_free(reference);
}

static void setup_native_fast_fixture(Ppu *ppu, uint8_t mode,
                                      uint8_t big_tiles,
                                      bool bg3_priority) {
    static const uint16_t map_bases[4] = {
        0x4000u, 0x5000u, 0x6000u, 0x7000u
    };
    uint8_t active_layers = 0u;
    ppu_reset(ppu);
    ppu->inidisp = 0x0fu;
    ppu->bgmode = (uint8_t)(mode | big_tiles | (bg3_priority ? 8u : 0u));
    ppu->bgTileAdr = 0x3210u;
    for (int layer = 0; layer < 4; ++layer)
        if (fixture_bpp(mode, layer) != 0)
            active_layers |= (uint8_t)(1u << layer);
    ppu->screenEnabled[0] = active_layers | 0x10u;
    ppu->screenEnabled[1] = active_layers | 0x10u;
    ppu->screenWindowed[0] = (active_layers & 0x05u) | 0x10u;
    ppu->screenWindowed[1] = active_layers & 0x0au;
    ppu->windowsel =
        ((uint32_t)(kWindow1Enabled | kWindow2Inversed |
                    kWindow2Enabled) << 0) |
        ((uint32_t)(kWindow1Inversed | kWindow1Enabled) << 4) |
        ((uint32_t)kWindow2Enabled << 8) |
        ((uint32_t)(kWindow1Enabled | kWindow2Enabled) << 12) |
        ((uint32_t)kWindow1Enabled << 16) |
        ((uint32_t)(kWindow1Enabled | kWindow2Enabled) << 20);
    ppu->window1left = 37u;
    ppu->window1right = 146u;
    ppu->window2left = 104u;
    ppu->window2right = 211u;
    ppu->wbgobjlog = 0x1249u;
    ppu->hScroll[0] = 5u;
    ppu->hScroll[1] = 1019u;
    ppu->hScroll[2] = 13u;
    ppu->hScroll[3] = 31u;
    ppu->vScroll[0] = 9u;
    ppu->vScroll[1] = 1017u;
    ppu->vScroll[2] = 23u;
    ppu->vScroll[3] = 1009u;
    ppu->cgwsel = 0x92u;
    ppu->cgadsub = 0x5fu;
    ppu->fixedColor = 0x294au;
    if (mode == 7u) {
        ppu->setini |= 0x40u;
        ppu->screenEnabled[0] |= 0x02u;
        ppu->screenEnabled[1] |= 0x02u;
        ppu->m7matrix[0] = 0x0140;
        ppu->m7matrix[1] = -0x0030;
        ppu->m7matrix[2] = 0x0028;
        ppu->m7matrix[3] = 0x0120;
        ppu->m7matrix[4] = 128;
        ppu->m7matrix[5] = 112;
        if (big_tiles == 0u) {
            ppu->m7matrix[6] = -300;
            ppu->m7matrix[7] = 950;
        } else {
            ppu->m7sel = big_tiles == 0x80u ? 0x80u : 0xc3u;
            ppu->m7matrix[6] = 850;
            ppu->m7matrix[7] = 850;
        }
    }
    for (int index = 0; index < kPpuCgramEntries; ++index)
        ppu->cgram[index] = (uint16_t)(((index * 13) & 31) |
            (((index * 7) & 31) << 5) | (((index * 3) & 31) << 10));
    for (int layer = 0; layer < 4; ++layer) {
        int bpp = fixture_bpp(mode, layer);
        int tile_base = layer * 0x1000;
        ppu->bgXsc[layer] = (uint8_t)((map_bases[layer] >> 8) | 3u);
        if (bpp == 0) continue;
        for (int tile = 0; tile < 256; ++tile) {
            int address = tile_base + tile *
                (bpp == 2 ? 8 : bpp == 4 ? 16 : 32);
            for (int row = 0; row < 8; ++row) {
                for (int plane = 0; plane < bpp / 2; ++plane)
                    ppu->vram[(address + row + plane * 8) & 0x7fff] =
                        (uint16_t)(
                            ((tile * (29 + plane * 7) + row * 17 +
                              layer * 71) & 0xff) |
                            (((tile * 11 + row * (43 - plane * 3) +
                               layer * 19 + plane * 61) & 0xff) << 8));
            }
        }
        for (int entry = 0; entry < 0x1000; ++entry) {
            unsigned tile = (unsigned)(entry * 17 + layer * 41) & 0x7fu;
            unsigned palette = (unsigned)(entry + layer * 3) & 7u;
            unsigned attributes = ((unsigned)entry >> 2) & 7u;
            ppu->vram[map_bases[layer] + entry] = (uint16_t)(
                tile | (palette << 10) | (attributes << 13));
        }
    }
    for (int slot = 0; slot < 128; ++slot) {
        ppu->oam[slot * 2] = 0xe000u;
        ppu->oam[slot * 2 + 1] = 0u;
    }
    for (int slot = 0; slot < 4; ++slot) {
        int x = 29 + slot * 53;
        int y = 3 + slot * 9;
        ppu->oam[slot * 2] = (uint16_t)(x | (y << 8));
        ppu->oam[slot * 2 + 1] = (uint16_t)(
            (11 + slot * 23) | ((slot & 7) << 9) |
            ((slot & 3) << 12) | ((slot & 1) ? 0x4000u : 0u) |
            ((slot & 2) ? 0x8000u : 0u));
    }
    /* Exercise cyclic OAM priority order across the 64-bit mask boundary. */
    ppu->oamaddl = 94u;
    ppu->oamaddh = 0x80u;
}

/* The main-screen winner mask is filled only while a capture surface is
 * bound. winner_mask binds one with no capture rectangle, which keeps every
 * line on its ordinary path while both renderers fill the mask. */
static bool bind_winner_mask_surfaces(Ppu *fast, Ppu *reference,
                                      uint8_t *fast_overlay,
                                      uint8_t *reference_overlay) {
    const size_t pitch = (size_t)kPpuSurfaceWidth * sizeof(uint32_t);
    return PpuBindOverlaySurface(fast, kPpuOverlaySource_Bg1, fast_overlay,
                                 pitch) &&
           PpuBindOverlaySurface(reference, kPpuOverlaySource_Bg1,
                                 reference_overlay, pitch);
}

/* The two renderers' masks agree, and they were written exactly when a
 * capture surface was bound. */
static void check_winner_masks(const Ppu *fast, const Ppu *reference,
                               bool winner_mask) {
    PpuPixelPrioBufs sentinel;
    memset(&sentinel, 0xa5, sizeof(sentinel));
    CHECK(memcmp(&fast->bgBuffers[0], &reference->bgBuffers[0],
                 sizeof(fast->bgBuffers[0])) == 0);
    CHECK((memcmp(&fast->bgBuffers[0], &sentinel, sizeof(sentinel)) != 0) ==
          winner_mask);
}

static void compare_native_fast_render_pass(uint8_t mode, uint8_t big_tiles,
                                            bool bg3_priority, bool main_only,
                                            bool unwindowed_subscreen,
                                            uint8_t mosaic_size,
                                            uint8_t mosaic_layers,
                                            bool winner_mask) {
    enum { kRows = 48 };
    const size_t overlay_bytes =
        (size_t)kPpuBufHeight * kPpuSurfaceWidth * sizeof(uint32_t);
    size_t pixel_count = (size_t)kPpuXPixels * kRows;
    uint32_t *fast_pixels = calloc(pixel_count, sizeof(*fast_pixels));
    uint32_t *reference_pixels = calloc(pixel_count, sizeof(*reference_pixels));
    uint32_t *fast_authentic = calloc(pixel_count, sizeof(*fast_authentic));
    uint32_t *reference_authentic = calloc(pixel_count,
                                            sizeof(*reference_authentic));
    uint8_t *fast_overlay = calloc(1, overlay_bytes);
    uint8_t *reference_overlay = calloc(1, overlay_bytes);
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    CHECK(fast_pixels != NULL && reference_pixels != NULL &&
          fast_authentic != NULL && reference_authentic != NULL &&
          fast_overlay != NULL && reference_overlay != NULL &&
          fast != NULL && reference != NULL);
    if (fast_pixels == NULL || reference_pixels == NULL ||
        fast_authentic == NULL || reference_authentic == NULL ||
        fast_overlay == NULL || reference_overlay == NULL ||
        fast == NULL || reference == NULL) goto cleanup;
    setup_native_fast_fixture(fast, mode, big_tiles, bg3_priority);
    setup_native_fast_fixture(reference, mode, big_tiles, bg3_priority);
    memset(&fast->bgBuffers[0], 0xa5, sizeof(fast->bgBuffers[0]));
    memset(&reference->bgBuffers[0], 0xa5, sizeof(reference->bgBuffers[0]));
    if (winner_mask)
        CHECK(bind_winner_mask_surfaces(fast, reference, fast_overlay,
                                        reference_overlay));
    if (mosaic_size > 1u) {
        fast->mosaic = reference->mosaic = (uint8_t)(
            ((mosaic_size - 1u) << 4) | (mosaic_layers & 0x0fu));
    }
    if (main_only) {
        fast->cgwsel &= (uint8_t)~2u;
        reference->cgwsel &= (uint8_t)~2u;
    } else if (unwindowed_subscreen) {
        fast->screenWindowed[0] = fast->screenWindowed[1] = 0u;
        reference->screenWindowed[0] = reference->screenWindowed[1] = 0u;
    }
    PpuBeginDrawing(fast, (uint8_t *)fast_pixels,
                    kPpuXPixels * sizeof(uint32_t), 0u);
    PpuBeginDrawing(reference, (uint8_t *)reference_pixels,
                    kPpuXPixels * sizeof(uint32_t),
                    kPpuRenderFlags_ReferencePixelRenderer);
    CHECK(PpuBindAuthenticSurface(fast, (uint8_t *)fast_authentic,
                                  kPpuXPixels * sizeof(uint32_t)));
    CHECK(PpuBindAuthenticSurface(reference, (uint8_t *)reference_authentic,
                                  kPpuXPixels * sizeof(uint32_t)));
    ppu_runLine(fast, 0);
    ppu_runLine(reference, 0);
    for (int line = 1; line <= kRows; ++line) {
        if (line == 18) {
            PpuSetObjExactPosition(fast, 0u, 29, 25);
            PpuSetObjExactPosition(reference, 0u, 29, 25);
        } else if (line == 32) {
            PpuClearObjExactPositions(fast);
            PpuClearObjExactPositions(reference);
        } else if (line == 35) {
            ppu_write(fast, 0x01, 0xe0u);
            ppu_write(reference, 0x01, 0xe0u);
        } else if (line == 40) {
            /* Move slot zero through the hardware OAM data port after the
             * fast path has already consumed earlier scanline masks. */
            ppu_write(fast, 0x02, 0u);
            ppu_write(fast, 0x03, 0u);
            ppu_write(fast, 0x04, 29u);
            ppu_write(fast, 0x04, 45u);
            ppu_write(reference, 0x02, 0u);
            ppu_write(reference, 0x03, 0u);
            ppu_write(reference, 0x04, 29u);
            ppu_write(reference, 0x04, 45u);
        }
        ppu_runLine(fast, line);
        ppu_runLine(reference, line);
    }
    CHECK(memcmp(fast_pixels, reference_pixels,
                 pixel_count * sizeof(*fast_pixels)) == 0);
    CHECK(memcmp(fast_authentic, reference_authentic,
                 pixel_count * sizeof(*fast_authentic)) == 0);
    check_winner_masks(fast, reference, winner_mask);
cleanup:
    ppu_free(fast);
    ppu_free(reference);
    free(fast_pixels);
    free(reference_pixels);
    free(fast_authentic);
    free(reference_authentic);
    free(fast_overlay);
    free(reference_overlay);
}

static void compare_native_fast_render(uint8_t mode, uint8_t big_tiles,
                                       bool bg3_priority, bool main_only,
                                       bool unwindowed_subscreen,
                                       uint8_t mosaic_size,
                                       uint8_t mosaic_layers) {
    for (int pass = 0; pass < 2; ++pass)
        compare_native_fast_render_pass(mode, big_tiles, bg3_priority,
                                        main_only, unwindowed_subscreen,
                                        mosaic_size, mosaic_layers, pass == 1);
}

static void test_native_fast_path_parity(void) {
    for (uint8_t mode = 0u; mode <= 7u; ++mode) {
        compare_native_fast_render(
            mode, 0u, false, true, false, 1u, 0u);
        compare_native_fast_render(
            mode, 0xf0u, mode == 1u, false, false, 1u, 0u);
        if (mode < 7u)
            compare_native_fast_render(
                mode, 0u, mode == 1u, false, true, 1u, 0u);
    }
    compare_native_fast_render(
        7u, 0x80u, false, false, false, 1u, 0u);
    /* Mosaic remains local to the selected tiled BGs across depth, tile-size,
     * window, main/subscreen, and group-phase combinations. */
    for (uint8_t mode = 0u; mode < 7u; ++mode) {
        compare_native_fast_render(
            mode, 0u, mode == 1u, true, false, 2u, 0x05u);
        compare_native_fast_render(
            mode, 0xf0u, mode == 1u, false, false, 5u, 0x0au);
        compare_native_fast_render(
            mode, 0u, mode == 1u, false, true, 16u, 0x0fu);
    }
    /* Mode 7 mosaic selects BG1 and EXTBG independently, across group phase,
     * windows, main/subscreen, large-field transparency and character fill. */
    for (uint8_t layers = 1u; layers <= 3u; ++layers) {
        compare_native_fast_render(
            7u, 0u, false, true, false, 2u, layers);
        compare_native_fast_render(
            7u, 0u, false, false, false, 5u, layers);
        compare_native_fast_render(
            7u, 0xf0u, false, false, true, 16u, layers);
        compare_native_fast_render(
            7u, 0x80u, false, false, false, 3u, layers);
    }
}

/* sub_owned_layer selects a BG that is captured while enabled only on the
 * subscreen (Marahna's BG1 shape); -1 keeps every source on both screens.
 * color_math clears CGWSEL's add-subscreen bit so the composed subscreen is
 * unreadable, which is the combination that lets a source need its subscreen
 * rendering purely for capture ownership. */
static void compare_native_capture_path(bool deferred, uint8_t mode,
                                        uint8_t mosaic_size,
                                        int sub_owned_layer,
                                        bool color_math,
                                        bool full_add_only,
                                        int math_layers, bool handoff) {
    enum { kRows = 48, kPlanes = 4 };
    const size_t pixel_count = (size_t)kPpuXPixels * kRows;
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    uint32_t *fast_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *reference_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *fast_authentic = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *reference_authentic = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *fast_range = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *reference_range = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *fast_overlay[kPpuOverlaySource_Count][kPlanes] = {{0}};
    uint32_t *reference_overlay[kPpuOverlaySource_Count][kPlanes] = {{0}};
    CHECK(fast != NULL && reference != NULL && fast_pixels != NULL &&
          reference_pixels != NULL && fast_authentic != NULL &&
          reference_authentic != NULL && fast_range != NULL &&
          reference_range != NULL);
    if (fast == NULL || reference == NULL || fast_pixels == NULL ||
        reference_pixels == NULL || fast_authentic == NULL ||
        reference_authentic == NULL || fast_range == NULL ||
        reference_range == NULL) goto cleanup;
    setup_native_fast_fixture(fast, mode, 0u, mode == 1u);
    setup_native_fast_fixture(reference, mode, 0u, mode == 1u);
    if (mosaic_size > 1u) {
        fast->mosaic = reference->mosaic =
            (uint8_t)(((mosaic_size - 1u) << 4) | 0x03u);
    }
    if (sub_owned_layer >= 0) {
        const uint8_t bit = (uint8_t)(1u << sub_owned_layer);
        fast->screenEnabled[0] &= (uint8_t)~bit;
        reference->screenEnabled[0] &= (uint8_t)~bit;
        fast->screenEnabled[1] |= bit;
        reference->screenEnabled[1] |= bit;
    }
    if (!color_math) {
        fast->cgwsel &= (uint8_t)~0x02u;
        reference->cgwsel &= (uint8_t)~0x02u;
    }
    /* math_layers >= 0 restricts CGADSUB's per-layer math mask. The full-add
     * export only fires where the main-screen winner is a math-bearing layer,
     * so a fixture with math on every layer cannot tell that gate apart from
     * no gate at all. */
    if (math_layers >= 0) {
        fast->cgadsub = reference->cgadsub =
            (uint8_t)((fast->cgadsub & 0xc0u) | (unsigned)math_layers);
    }
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        for (int plane = 0; plane < kPlanes; ++plane) {
            fast_overlay[source][plane] =
                calloc(pixel_count, sizeof(uint32_t));
            reference_overlay[source][plane] =
                calloc(pixel_count, sizeof(uint32_t));
            CHECK(fast_overlay[source][plane] != NULL &&
                  reference_overlay[source][plane] != NULL);
            if (fast_overlay[source][plane] == NULL ||
                reference_overlay[source][plane] == NULL) goto cleanup;
        }
        CHECK(PpuBindOverlaySurface(
            fast, (PpuOverlaySource)source,
            (uint8_t *)fast_overlay[source][0],
            kPpuXPixels * sizeof(uint32_t)));
        CHECK(PpuBindOverlaySurface(
            reference, (PpuOverlaySource)source,
            (uint8_t *)reference_overlay[source][0],
            kPpuXPixels * sizeof(uint32_t)));
        for (int band = 1;
             band < (source == kPpuOverlaySource_Obj ? kPlanes : 3);
             ++band) {
            CHECK(PpuBindOverlayPrioSurface(
                fast, (PpuOverlaySource)source, (uint8_t)band,
                (uint8_t *)fast_overlay[source][band]));
            CHECK(PpuBindOverlayPrioSurface(
                reference, (PpuOverlaySource)source, (uint8_t)band,
                (uint8_t *)reference_overlay[source][band]));
        }
    }
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        int x = source == kPpuOverlaySource_Bg3 ? 19 : 0;
        int width = source == kPpuOverlaySource_Bg3
            ? 181 : kPpuXPixels;
        /* Narrow one full-add source so the export's per-pixel rect test is
         * load-bearing; a full-width rect cannot distinguish it from none. */
        if (full_add_only && source == kPpuOverlaySource_Bg2) {
            x = 31;
            width = 150;
        }
        uint8_t flags = kPpuOverlayFlag_RemoveFromGame;
        /* The shape the game actually produces: MarkFullAddSubscreen with no
         * winner-mask policy anywhere on the line, so the packed capture path
         * owns the export instead of handing the line to the reference
         * sampler. */
        if (full_add_only) {
            if (source == kPpuOverlaySource_Bg2 ||
                source == kPpuOverlaySource_Obj)
                flags |= kPpuOverlayFlag_MarkFullAddSubscreen;
        } else if (deferred) {
            if (source == kPpuOverlaySource_Bg2 ||
                source == kPpuOverlaySource_Obj)
                flags |= kPpuOverlayFlag_MarkFullAddSubscreen;
            else if (source == kPpuOverlaySource_Bg3)
                flags |= kPpuOverlayFlag_MarkOwningScreenWinner;
            else if (source == kPpuOverlaySource_Bg1)
                flags |= kPpuOverlayFlag_MarkMainScreenWinner;
        } else if (source == kPpuOverlaySource_Bg1) {
            flags |= kPpuOverlayFlag_MarkBgHalfAdd;
        } else if (source == kPpuOverlaySource_Bg2) {
            flags |= kPpuOverlayFlag_ApplyBgFixedColorSubtract;
        } else if (source == kPpuOverlaySource_Obj) {
            flags |= kPpuOverlayFlag_MarkObjColorMath;
        }
        CHECK(PpuSetOverlayCapture(
            fast, (PpuOverlaySource)source,
            x, 0, width, kRows, flags));
        CHECK(PpuSetOverlayCapture(
            reference, (PpuOverlaySource)source,
            x, 0, width, kRows, flags));
    }
    CHECK(PpuSetOverlayOamRange(fast, 0u, 128u));
    CHECK(PpuSetOverlayOamRange(reference, 0u, 128u));
    if (deferred || full_add_only) {
        CHECK(PpuSetOverlayRelocatedOamRange(fast, 0u, 2u));
        CHECK(PpuSetOverlayRelocatedOamRange(reference, 0u, 2u));
    }
    CHECK(PpuSetObjRangeCapture(
        fast, 0u, 2u, 0, 0, kPpuXPixels, kRows,
        (uint8_t *)fast_range, kPpuXPixels * sizeof(uint32_t)));
    CHECK(PpuSetObjRangeCapture(
        reference, 0u, 2u, 0, 0, kPpuXPixels, kRows,
        (uint8_t *)reference_range, kPpuXPixels * sizeof(uint32_t)));
    fast->objRangeCapture.handoff = reference->objRangeCapture.handoff = handoff;
    PpuBeginDrawing(fast, (uint8_t *)fast_pixels,
                    kPpuXPixels * sizeof(uint32_t), 0u);
    PpuBeginDrawing(reference, (uint8_t *)reference_pixels,
                    kPpuXPixels * sizeof(uint32_t),
                    kPpuRenderFlags_ReferencePixelRenderer);
    CHECK(PpuBindAuthenticSurface(
        fast, (uint8_t *)fast_authentic,
        kPpuXPixels * sizeof(uint32_t)));
    CHECK(PpuBindAuthenticSurface(
        reference, (uint8_t *)reference_authentic,
        kPpuXPixels * sizeof(uint32_t)));
    ppu_runLine(fast, 0);
    ppu_runLine(reference, 0);
    for (int line = 1; line <= kRows; ++line) {
        /* Capture colors are a line-local plan, never a frame palette cache.
         * Exercise live brightness, CGRAM and fixed-color writes between
         * scanlines while the independent pixel renderer is the oracle. */
        Ppu *versions[] = {fast, reference};
        for (size_t version = 0; version < 2; ++version) {
            Ppu *ppu = versions[version];
            ppu_write(ppu, 0x00, (uint8_t)(line & 15));
            ppu_write(ppu, 0x21, (uint8_t)(line * 5));
            ppu_write(ppu, 0x22, (uint8_t)(line * 13));
            ppu_write(ppu, 0x22, (uint8_t)(line & 0x7f));
            ppu_write(ppu, 0x32, (uint8_t)(0xe0 | (line & 31)));
            /* Rebind one priority band between lines: alias the primary,
             * omit it, then restore it. Both capture paths must preserve
             * primary fallback and its observable content bits. */
            if (line == 8 || line == 16 || line == 24) {
                for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
                    int plane = line == 8 ? 0 : 2;
                    uint32_t *pixels = version == 0
                        ? fast_overlay[source][plane]
                        : reference_overlay[source][plane];
                    CHECK(PpuBindOverlayPrioSurface(ppu,
                        (PpuOverlaySource)source, 2,
                        line == 16 ? NULL : (uint8_t *)pixels));
                }
            }
        }
        ppu_runLine(fast, line);
        ppu_runLine(reference, line);
        CHECK(memcmp(fast->overlayRenderContentMask,
                     reference->overlayRenderContentMask,
                     sizeof(fast->overlayRenderContentMask)) == 0);
    }
    CHECK(memcmp(fast_pixels, reference_pixels,
                 pixel_count * sizeof(uint32_t)) == 0);
    CHECK(memcmp(fast_authentic, reference_authentic,
                 pixel_count * sizeof(uint32_t)) == 0);
    CHECK(memcmp(fast_range, reference_range,
                 pixel_count * sizeof(uint32_t)) == 0);
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        if (fast->overlayRenderContentMask[source] !=
            reference->overlayRenderContentMask[source]) {
            fprintf(stderr,
                "capture mask mismatch deferred=%d source=%d fast=%02x "
                "ref=%02x\n", deferred, source,
                fast->overlayRenderContentMask[source],
                reference->overlayRenderContentMask[source]);
            CHECK(false);
        }
        for (int plane = 0; plane < kPlanes; ++plane) {
            if (memcmp(fast_overlay[source][plane],
                       reference_overlay[source][plane],
                       pixel_count * sizeof(uint32_t)) != 0) {
                for (size_t index = 0; index < pixel_count; ++index) {
                    if (fast_overlay[source][plane][index] !=
                        reference_overlay[source][plane][index]) {
                        fprintf(stderr,
                            "capture mismatch deferred=%d source=%d "
                            "plane=%d x=%zu y=%zu fast=%08x ref=%08x\n",
                            deferred, source, plane,
                            index % kPpuXPixels, index / kPpuXPixels,
                            fast_overlay[source][plane][index],
                            reference_overlay[source][plane][index]);
                        break;
                    }
                }
                CHECK(false);
            }
        }
    }
cleanup:
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        for (int plane = 0; plane < kPlanes; ++plane) {
            free(fast_overlay[source][plane]);
            free(reference_overlay[source][plane]);
        }
    }
    ppu_free(fast);
    ppu_free(reference);
    free(fast_pixels);
    free(reference_pixels);
    free(fast_authentic);
    free(reference_authentic);
    free(fast_range);
    free(reference_range);
}

static void test_native_capture_path_parity(void) {
  compare_native_capture_path(false, 1u, 1u, -1, true, false, -1, false);
  compare_native_capture_path(true, 1u, 1u, -1, true, false, -1, false);
  compare_native_capture_path(false, 7u, 1u, -1, true, false, -1, false);
  compare_native_capture_path(false, 1u, 5u, -1, true, false, -1, false);
  compare_native_capture_path(false, 3u, 16u, -1, true, false, -1, false);
  /* Per-source subscreen need: a captured, subscreen-owned BG must still
   * resolve its subscreen when no colour operation can read the composed
   * one, while its main-only siblings skip that work. */
  compare_native_capture_path(false, 1u, 1u, 0, false, false, -1, false);
  compare_native_capture_path(true, 1u, 1u, 0, false, false, -1, false);
  compare_native_capture_path(false, 1u, 1u, 1, false, false, -1, false);
  compare_native_capture_path(false, 3u, 1u, 0, false, false, -1, false);
  compare_native_capture_path(false, 1u, 1u, 0, true, false, -1, false);
  compare_native_capture_path(false, 1u, 1u, -1, false, false, -1, false);
  /* Full-add-subscreen resolved by the packed capture path itself. These
   * are the cases that keep such a line off the reference sampler, so they
   * are the oracle for that export. */
  compare_native_capture_path(false, 1u, 1u, -1, true, true, -1, false);
  compare_native_capture_path(false, 3u, 1u, -1, true, true, -1, false);
  compare_native_capture_path(false, 7u, 1u, -1, true, true, -1, false);
  compare_native_capture_path(false, 1u, 1u, 1, true, true, -1, false);
  compare_native_capture_path(false, 1u, 5u, -1, true, true, -1, false);
  /* Partial and empty CGADSUB masks pin the math-bearing-winner gate. */
  compare_native_capture_path(false, 1u, 1u, -1, true, true, 0x02, false);
  compare_native_capture_path(false, 1u, 1u, -1, true, true, 0x01, false);
  compare_native_capture_path(false, 1u, 1u, -1, true, true, 0x00, false);
  compare_native_capture_path(false, 1u, 1u, -1, true, true, 0x10, false);
  compare_native_capture_path(false, 1u, 1u, -1, true, false, -1, true);
  compare_native_capture_path(true, 1u, 1u, -1, true, false, -1, true);
  compare_native_capture_path(false, 1u, 1u, -1, true, true, -1, true);
  compare_native_capture_path(false, 1u, 5u, 0, false, false, -1, true);
}

/* Uniform and varying RGB spans must preserve colour maths and per-actor
 * transforms, with and without authentic output. Dirty guard columns are
 * checked independently: both paths share the output clearing code. */
static void test_rgb_spans_and_guards(void) {
    enum { kExtra = 16, kWidth = 320, kRows = 10 };
    static uint32_t pixels[2][kRows][kWidth], original[2][kRows][kWidth];
    static uint32_t overlay[2][kRows][kWidth];
    Ppu *p[2] = {ppu_init(), ppu_init()};
    CHECK(p[0] && p[1]);
    if (!p[0] || !p[1]) goto cleanup;
    for (int variant = 0; variant < 4; ++variant)
    for (int authentic = 0; authentic < 2; ++authentic)
    for (int math = 0; math < 8; ++math) {
        memset(pixels, 0xcd, sizeof(pixels));
        memset(original, 0xab, sizeof(original));
        memset(overlay, 0, sizeof(overlay));
        for (int implementation = 0; implementation < 2; ++implementation) {
            Ppu *q = p[implementation];
            setup_native_fast_fixture(q, 1u, 0u, false);
            q->screenEnabled[0] = variant < 2 ? 0 : variant == 2 ? 1 : 16;
            q->screenEnabled[1] = variant == 1 ? 2 : 0;
            q->screenWindowed[0] = q->screenWindowed[1] = 0;
            q->cgadsub = (math & 1 ? 0x3f : 0) |
                (math & 2 ? 0x80 : 0) | (math & 4 ? 0x40 : 0);
            if (variant == 3) {
                /* A uniform packed OBJ span may still need different colour
                 * transforms for adjacent sprites using the same palette. */
                SrPpuObjColorTransform transforms[128] = {0};
                q->obsel = 0;
                memset(q->highOam, 0, sizeof(q->highOam));
                for (int slot = 0; slot < 128; ++slot) {
                    q->oam[slot * 2] = slot < 32 ? slot * 8 : 0xe000;
                    q->oam[slot * 2 + 1] = (4 << 9) | (3 << 12);
                    for (int c = 0; c < 3; ++c)
                        transforms[slot].multiply[c] = slot & 1 ? 128 : c==0 ? 1024 : c==1 ? 768 : 256;
                }
                for (int y = 0; y < 8; ++y) {
                    q->vram[y] = 0x00ff;
                    q->vram[y + 8] = 0;
                }
                CHECK(PpuSetObjColorTransforms(q, transforms, 128));
                transforms[0].multiply[0]=SR_PPU_OBJ_COLOR_MULTIPLY_MAX+1;
                CHECK(!PpuSetObjColorTransforms(q, transforms, 128));
            }
            PpuSetExtraSpace(q, kExtra);
            PpuBeginDrawing(q, (uint8_t *)pixels[implementation], kWidth * 4,
                implementation ? kPpuRenderFlags_ReferencePixelRenderer : 0);
            CHECK(PpuBindOverlaySurface(q, kPpuOverlaySource_Bg1,
                (uint8_t *)overlay[implementation], kWidth * 4));
            /* Capture without removing the main layer keeps both uniform
             * backdrop and nonuniform native winners reachable. */
            CHECK(PpuSetOverlayCapture(q, kPpuOverlaySource_Bg1,
                -kExtra, 0, 256 + 2 * kExtra, kRows, 0));
            if (authentic) CHECK(PpuBindAuthenticSurface(q,
                (uint8_t *)original[implementation], kWidth * 4));
            ppu_runLine(q, 0);
            for (int line = 1; line < kRows; ++line) {
                q->extraLeftCur = line & 1 ? kExtra : 0;
                q->extraRightCur = line & 2 ? 5 : kExtra;
                ppu_write(q, 0x00, line == 7 ? 0x8f : (uint8_t)(line + 6));
                /* Fixed colour, subscreen, clipping and prevention change
                 * within this frame, including a forced-blank/resume. */
                q->cgwsel = (uint8_t)(((line & 3) << 6) |
                    (((line + 1) & 3) << 4) | (line & 1 ? 2 : 0));
                ppu_runLine(q, line);
                const int origin = kWidth / 2 - 128;
                for (int x = 0; x < kWidth; ++x) {
                    if (line == 7 || x < origin - q->extraLeftCur ||
                        x >= origin + 256 + q->extraRightCur)
                        CHECK(pixels[implementation][line - 1][x] == 0);
                    if (authentic && (line == 7 || x < origin || x >= origin + 256))
                        CHECK(original[implementation][line - 1][x] == 0);
                }
            }
            for (int x = 0; x < kWidth; ++x) {
                CHECK(pixels[implementation][kRows - 1][x] == 0xcdcdcdcdu);
                CHECK(original[implementation][kRows - 1][x] == 0xababababu);
            }
        }
        if (memcmp(pixels[0], pixels[1], sizeof(pixels[0]))) {
            for (int y = 0; y < kRows; ++y) for (int x = 0; x < kWidth; ++x)
                if (pixels[0][y][x] != pixels[1][y][x]) {
                    fprintf(stderr, "RGB mismatch variant=%d authentic=%d math=%d x=%d y=%d fast=%x ref=%x\n",
                        variant, authentic, math, x, y, pixels[0][y][x], pixels[1][y][x]);
                    goto reported;
                }
        }
reported:
        CHECK(!memcmp(pixels[0], pixels[1], sizeof(pixels[0])));
        CHECK(!memcmp(original[0], original[1], sizeof(original[0])));
    }
cleanup:
    ppu_free(p[0]); ppu_free(p[1]);
}

static void compare_main_winner_masks(uint8_t mode, int extra, int variant, bool authentic, bool owning) {
    enum { kRows = 32, kPlanes = 4 };
    const int width = kPpuXPixels + extra * 2;
    const size_t bytes = (size_t)width * kRows * sizeof(uint32_t);
    Ppu *ppu[2] = {ppu_init(), ppu_init()};
    uint32_t *pixels[2] = {calloc(1, bytes), calloc(1, bytes)};
    uint32_t *original[2] = {calloc(1, bytes), calloc(1, bytes)};
    uint32_t *planes[2][kPpuOverlaySource_Count][kPlanes] = {{{0}}};
    CHECK(ppu[0] && ppu[1] && pixels[0] && pixels[1] && original[0] && original[1]);
    if (!ppu[0] || !ppu[1] || !pixels[0] || !pixels[1] || !original[0] || !original[1])
        goto cleanup;
    for (int implementation = 0; implementation < 2; ++implementation) {
        Ppu *p = ppu[implementation];
        setup_native_fast_fixture(p, mode, variant == 1 ? 0xf0u : 0u, mode == 1);
        PpuSetExtraSpace(p, extra);
        if (variant == 1) p->inidisp = 7; /* Mask white is independent of fade. */
        if (variant == 2) {
            p->screenEnabled[0] &= (uint8_t)~2u;
            p->screenEnabled[1] |= 2u;
            p->mosaic = 0x31u;
        }
        for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
            for (int band = 0; band < kPlanes; ++band) {
                planes[implementation][source][band] = calloc(1, bytes);
                CHECK(planes[implementation][source][band]);
                if (!planes[implementation][source][band]) goto cleanup;
            }
            CHECK(PpuBindOverlaySurface(p, (PpuOverlaySource)source,
                (uint8_t *)planes[implementation][source][0], width * sizeof(uint32_t)));
            for (int band = 1; band < (source == kPpuOverlaySource_Obj ? 4 : 3); ++band)
                CHECK(PpuBindOverlayPrioSurface(p, (PpuOverlaySource)source,
                    (uint8_t)band, (uint8_t *)planes[implementation][source][band]));
            /* Partial rectangles, native priority planes, and windowed main/
             * subscreen competition must agree with reference capture. */
            int left = source == kPpuOverlaySource_Bg3 ? 19 : -extra;
            int extent = source == kPpuOverlaySource_Bg3 ? 181 : width;
            unsigned flags = owning ? kPpuOverlayFlag_MarkOwningScreenWinner
                                    : kPpuOverlayFlag_MarkMainScreenWinner;
            if (variant == 3 && source == kPpuOverlaySource_Bg2)
                flags = kPpuOverlayFlag_RemoveFromGame; /* masks retain pre-removal winners */
            if (variant == 4 && (source == kPpuOverlaySource_Bg3 ||
                    source == kPpuOverlaySource_Obj))
                flags = kPpuOverlayFlag_RemoveFromGame; /* native text and HUD extraction */
            if (variant == 5 && source == kPpuOverlaySource_Bg2)
                flags = kPpuOverlayFlag_MarkFullAddSubscreen;
            CHECK(PpuSetOverlayCapture(p, (PpuOverlaySource)source,
                left, 1, extent,
                variant == 4 && source == kPpuOverlaySource_Obj ? 8 : kRows - 2,
                (uint8_t)flags));
        }
        const bool filtered_obj = variant == 2 || variant == 4;
        CHECK(PpuSetOverlayOamRange(p, filtered_obj ? 1 : 0, filtered_obj ? 2 : 128));
        PpuBeginDrawing(p, (uint8_t *)pixels[implementation], width * sizeof(uint32_t),
            implementation ? kPpuRenderFlags_ReferencePixelRenderer : 0);
        if (authentic)
            CHECK(PpuBindAuthenticSurface(p, (uint8_t *)original[implementation],
                width * sizeof(uint32_t)));
        ppu_runLine(p, 0);
        for (int line = 1; line <= kRows; ++line) {
            if (owning) {
                /* Ownership and subscreen consumption may change mid-frame.
                 * Native text/OBJ removal must not affect these masks. */
                p->screenEnabled[0] = line < 12 ? 0x1fu : line < 24 ? 0x14u : 0x02u;
                p->screenEnabled[1] = line < 20 ? 0x1fu : 0x19u;
                p->cgwsel = (uint8_t)((p->cgwsel & ~2u) | (line & 1 ? 2u : 0u));
            }
            ppu_runLine(p, line);
        }
    }
    CHECK(!memcmp(pixels[0], pixels[1], bytes));
    CHECK(!memcmp(original[0], original[1], bytes));
    CHECK(!memcmp(&ppu[0]->bgBuffers[0], &ppu[1]->bgBuffers[0], sizeof(ppu[0]->bgBuffers[0])));
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        CHECK(ppu[0]->overlayRenderContentMask[source] == ppu[1]->overlayRenderContentMask[source]);
        for (int band = 0; band < kPlanes; ++band) {
            if (memcmp(planes[0][source][band], planes[1][source][band], bytes)) {
                fprintf(stderr, "winner mask mismatch mode=%u extra=%d variant=%d source=%d band=%d\n",
                    mode, extra, variant, source, band);
                CHECK(false);
            }
        }
    }
cleanup:
    for (int implementation = 0; implementation < 2; ++implementation) {
        for (int source = 0; source < kPpuOverlaySource_Count; ++source)
            for (int band = 0; band < kPlanes; ++band) free(planes[implementation][source][band]);
        free(pixels[implementation]);
        free(original[implementation]);
        ppu_free(ppu[implementation]);
    }
}

static void test_main_winner_masks(void) {
    for (uint8_t mode = 0; mode <= 7; ++mode)
        for (int wide = 0; wide < 2; ++wide)
            for (int variant = 0; variant < 6; ++variant)
                for (int authentic = 0; authentic < 2; ++authentic)
                    for (int owning = 0; owning < 2; ++owning)
                        compare_main_winner_masks(mode, wide ? kPpuExtraLeftRight : 0,
                            variant, authentic != 0, owning != 0);
}

static void test_unbound_capture_fails_open(void) {
    enum { kRows = 32 };
    const size_t pixel_count = (size_t)kPpuXPixels * kRows;
    Ppu *baseline = ppu_init();
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    uint32_t *baseline_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *fast_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *reference_pixels = calloc(pixel_count, sizeof(uint32_t));
    CHECK(baseline != NULL && fast != NULL && reference != NULL &&
          baseline_pixels != NULL && fast_pixels != NULL &&
          reference_pixels != NULL);
    if (baseline == NULL || fast == NULL || reference == NULL ||
        baseline_pixels == NULL || fast_pixels == NULL ||
        reference_pixels == NULL) goto cleanup;
    setup_native_fast_fixture(baseline, 1u, 0u, true);
    setup_native_fast_fixture(fast, 1u, 0u, true);
    setup_native_fast_fixture(reference, 1u, 0u, true);
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        CHECK(PpuSetOverlayCapture(
            fast, (PpuOverlaySource)source, 0, 0,
            kPpuXPixels, kRows, kPpuOverlayFlag_RemoveFromGame));
        CHECK(PpuSetOverlayCapture(
            reference, (PpuOverlaySource)source, 0, 0,
            kPpuXPixels, kRows, kPpuOverlayFlag_RemoveFromGame));
    }
    CHECK(PpuSetOverlayOamRange(fast, 0u, 128u));
    CHECK(PpuSetOverlayOamRange(reference, 0u, 128u));
    PpuBeginDrawing(baseline, (uint8_t *)baseline_pixels,
                    kPpuXPixels * sizeof(uint32_t), 0u);
    PpuBeginDrawing(fast, (uint8_t *)fast_pixels,
                    kPpuXPixels * sizeof(uint32_t), 0u);
    PpuBeginDrawing(reference, (uint8_t *)reference_pixels,
                    kPpuXPixels * sizeof(uint32_t),
                    kPpuRenderFlags_ReferencePixelRenderer);
    ppu_runLine(baseline, 0);
    ppu_runLine(fast, 0);
    ppu_runLine(reference, 0);
    for (int line = 1; line <= kRows; ++line) {
        ppu_runLine(baseline, line);
        ppu_runLine(fast, line);
        ppu_runLine(reference, line);
    }
    CHECK(memcmp(baseline_pixels, fast_pixels,
                 pixel_count * sizeof(uint32_t)) == 0);
    CHECK(memcmp(baseline_pixels, reference_pixels,
                 pixel_count * sizeof(uint32_t)) == 0);
cleanup:
    ppu_free(baseline);
    ppu_free(fast);
    ppu_free(reference);
    free(baseline_pixels);
    free(fast_pixels);
    free(reference_pixels);
}

typedef struct VirtualParityFixture {
    uint32_t salt;
    bool authentic_fallback;
    unsigned span_lookups;
    unsigned reverse_span_lookups;
    unsigned gap_span_lookups;
    uint16_t span_entries[kPpuSurfaceWidth / 8 + 2];
} VirtualParityFixture;

static PpuVirtualTilemapLookupResult virtual_parity_lookup(
        const void *context, int32_t tile_x, int32_t tile_y,
        uint16_t *entry) {
    const VirtualParityFixture *fixture = context;
    uint32_t value = (uint32_t)tile_x * 17u +
        (uint32_t)tile_y * 29u + fixture->salt;
    if (fixture->authentic_fallback && value % 23u == 0u)
        return kPpuVirtualTilemapLookup_FallbackAuthentic;
    if ((value % 19u) == 0u) return false;
    *entry = (uint16_t)((value & 0x7fu) |
        (((value >> 3) & 7u) << 10) |
        (((value >> 7) & 7u) << 13));
    return true;
}

static size_t virtual_parity_span_lookup(
        const void *context, int32_t tile_x, int32_t tile_y,
        int32_t tile_step, size_t capacity, const uint16_t **entries,
        ptrdiff_t *entry_step) {
    VirtualParityFixture *fixture = (VirtualParityFixture *)context;
    if (capacity > sizeof(fixture->span_entries) /
            sizeof(fixture->span_entries[0])) return 0u;
    fixture->span_lookups++;
    if (tile_step < 0) fixture->reverse_span_lookups++;
    size_t count = 0u;
    bool first_present = false;
    while (count < capacity) {
        const uint32_t x = (uint32_t)((int64_t)tile_x +
            (int64_t)tile_step * (int64_t)count);
        const uint32_t value = x * 17u +
            (uint32_t)tile_y * 29u + fixture->salt;
        /* End a batch before a tile that requires the scalar fallback
         * contract; zero on its first tile asks the renderer to use lookup. */
        if (fixture->authentic_fallback && value % 23u == 0u) break;
        const bool present = (value % 19u) != 0u;
        if (count == 0u) first_present = present;
        else if (present != first_present) break;
        if (present) {
            fixture->span_entries[count] = (uint16_t)((value & 0x7fu) |
                (((value >> 3) & 7u) << 10) |
                (((value >> 7) & 7u) << 13));
        }
        ++count;
    }
    if (!first_present) fixture->gap_span_lookups++;
    *entries = first_present ? fixture->span_entries : NULL;
    *entry_step = first_present ? 1 : 0;
    return count;
}

static bool virtual_parity_band_lookup(const void *context, int32_t tile_x,
                                       int32_t tile_y, uint16_t entry,
                                       uint8_t *band) {
    (void)context;
    *band = (uint8_t)(((uint32_t)tile_x +
        (uint32_t)tile_y * 3u + entry) % 3u);
    return true;
}

typedef struct VirtualFastFixture {
    uint32_t salt;
    unsigned lookups;
    unsigned span_lookups;
    unsigned span_tiles;
    unsigned band_lookups;
    uint16_t span_entries[kPpuSurfaceWidth / 8 + 2];
} VirtualFastFixture;

static PpuVirtualTilemapLookupResult virtual_fast_lookup(
        const void *context, int32_t tile_x, int32_t tile_y,
        uint16_t *entry) {
    VirtualFastFixture *fixture = (VirtualFastFixture *)context;
    uint32_t value = (uint32_t)tile_x * 17u +
        (uint32_t)tile_y * 29u + fixture->salt;
    fixture->lookups++;
    *entry = (uint16_t)((value & 0x7fu) |
        (((value >> 3) & 7u) << 10) |
        (((value >> 7) & 7u) << 13));
    return true;
}

static size_t virtual_fast_span_lookup(
        const void *context, int32_t tile_x, int32_t tile_y,
        int32_t tile_step, size_t capacity, const uint16_t **entries,
        ptrdiff_t *entry_step) {
    VirtualFastFixture *fixture = (VirtualFastFixture *)context;
    if (capacity > sizeof(fixture->span_entries) /
            sizeof(fixture->span_entries[0])) return 0u;
    fixture->span_lookups++;
    fixture->span_tiles += (unsigned)capacity;
    for (size_t i = 0; i < capacity; ++i) {
        uint32_t value =
            (uint32_t)(tile_x + (int32_t)i * tile_step) * 17u +
            (uint32_t)tile_y * 29u + fixture->salt;
        fixture->span_entries[i] = (uint16_t)((value & 0x7fu) |
            (((value >> 3) & 7u) << 10) |
            (((value >> 7) & 7u) << 13));
    }
    *entries = fixture->span_entries;
    *entry_step = 1;
    return capacity;
}

static bool virtual_fast_band_lookup(const void *context, int32_t tile_x,
                                     int32_t tile_y, uint16_t entry,
                                     uint8_t *band) {
    VirtualFastFixture *fixture = (VirtualFastFixture *)context;
    fixture->band_lookups++;
    *band = (uint8_t)(((uint32_t)tile_x +
        (uint32_t)tile_y * 3u + entry) % 3u);
    return true;
}

/* The main-screen winner mask exists for capture consumers. With no capture
 * surface bound both renderers must leave it untouched, and the visible picture
 * must not depend on whether it was filled. */
static void compare_winner_mask_capture(unsigned kind, uint32_t render_flags) {
    enum { kRows = 24 };
    const size_t bytes = (size_t)kPpuXPixels * kRows * sizeof(uint32_t);
    uint32_t *plain = calloc(1, bytes);
    uint32_t *captured = calloc(1, bytes);
    uint32_t *overlay = calloc(1, bytes);
    Ppu *without = ppu_init();
    Ppu *with = ppu_init();
    PpuPixelPrioBufs sentinel;
    memset(&sentinel, 0xa5, sizeof(sentinel));
    CHECK(plain != NULL && captured != NULL && overlay != NULL &&
          without != NULL && with != NULL);
    if (plain == NULL || captured == NULL || overlay == NULL ||
        without == NULL || with == NULL) goto cleanup;
    for (unsigned index = 0u; index < 2u; ++index) {
        Ppu *ppu = index == 0u ? without : with;
        setup_native_fast_fixture(ppu, 1u, 0u, false);
        memset(&ppu->bgBuffers[0], 0xa5, sizeof(ppu->bgBuffers[0]));
        if (index == 1u && kind == 0u) {
            CHECK(PpuBindOverlaySurface(ppu, kPpuOverlaySource_Bg1,
                (uint8_t *)overlay, kPpuXPixels * sizeof(uint32_t)));
            CHECK(PpuSetOverlayCapture(ppu, kPpuOverlaySource_Bg1, 0, 1,
                kPpuXPixels, kRows - 2,
                (uint8_t)kPpuOverlayFlag_MarkMainScreenWinner));
        } else if (index == 1u && kind == 1u) {
            CHECK(PpuSetObjRangeCapture(ppu, 0, 128, 0, 1,
                kPpuXPixels, kRows - 2, (uint8_t *)overlay,
                kPpuXPixels * sizeof(uint32_t)));
        } else if (index == 1u) {
            /* A winner-only consumer must not rely on range capture also
             * being bound, as it happens to be in the OBJ identity test. */
            CHECK(PpuSetObjWinnerCapture(ppu, 0, 128, 0, 1,
                kPpuXPixels, kRows - 2, (uint8_t *)overlay,
                kPpuXPixels * sizeof(uint32_t)));
        }
        PpuBeginDrawing(ppu,
            (uint8_t *)(index == 0u ? plain : captured),
            kPpuXPixels * sizeof(uint32_t), render_flags);
        ppu_runLine(ppu, 0);
        for (int line = 1; line <= kRows; ++line) ppu_runLine(ppu, line);
    }
    CHECK(memcmp(plain, captured, bytes) == 0);
    CHECK(memcmp(&without->bgBuffers[0], &sentinel, sizeof(sentinel)) == 0);
    CHECK(memcmp(&with->bgBuffers[0], &sentinel, sizeof(sentinel)) != 0);
cleanup:
    ppu_free(without);
    ppu_free(with);
    free(plain);
    free(captured);
    free(overlay);
}

static void test_winner_mask_only_when_captured(void) {
    for (unsigned kind = 0u; kind < 3u; ++kind) {
        compare_winner_mask_capture(kind, 0u);
        compare_winner_mask_capture(kind, kPpuRenderFlags_ReferencePixelRenderer);
    }
}

static void test_native_virtual_fast_path_parity(void) {
    enum { kRows = 48 };
    const size_t pixel_count = (size_t)kPpuXPixels * kRows;
    for (int camera_x = -24; camera_x <= -21; camera_x += 3) {
        Ppu *fast = ppu_init();
        Ppu *reference = ppu_init();
        uint32_t *fast_pixels = calloc(pixel_count, sizeof(uint32_t));
        uint32_t *reference_pixels = calloc(pixel_count, sizeof(uint32_t));
        VirtualFastFixture fast_fixture = {.salt = 0x51a7u};
        VirtualFastFixture reference_fixture = {.salt = 0x51a7u};
        PpuVirtualTilemapBinding fast_binding = {
            .lookup = virtual_fast_lookup,
            .lookup_span = virtual_fast_span_lookup,
            .band_lookup = virtual_fast_band_lookup,
            .context = &fast_fixture,
            .camera_x = camera_x,
            .camera_y = 11,
            .hscroll_anchor = 5u,
            .vscroll_anchor = 9u,
            .flags = kPpuVirtualTilemapFlag_IncludeAuthentic,
        };
        PpuVirtualTilemapBinding reference_binding = fast_binding;
        reference_binding.context = &reference_fixture;
        reference_binding.lookup_span = NULL;
        CHECK(fast != NULL && reference != NULL && fast_pixels != NULL &&
              reference_pixels != NULL);
        if (fast == NULL || reference == NULL || fast_pixels == NULL ||
            reference_pixels == NULL) goto cleanup;
        setup_native_fast_fixture(fast, 1u, 0u, true);
        setup_native_fast_fixture(reference, 1u, 0u, true);
        fast->screenWindowed[0] = fast->screenWindowed[1] = 0u;
        reference->screenWindowed[0] = reference->screenWindowed[1] = 0u;
        CHECK(PpuSetVirtualTilemap(fast, 0u, &fast_binding));
        CHECK(PpuSetVirtualTilemap(reference, 0u, &reference_binding));
        PpuBeginDrawing(fast, (uint8_t *)fast_pixels,
                        kPpuXPixels * sizeof(uint32_t), 0u);
        PpuBeginDrawing(reference, (uint8_t *)reference_pixels,
                        kPpuXPixels * sizeof(uint32_t),
                        kPpuRenderFlags_ReferencePixelRenderer);
        ppu_runLine(fast, 0);
        ppu_runLine(reference, 0);
        for (int line = 1; line <= kRows; ++line) {
            ppu_runLine(fast, line);
            ppu_runLine(reference, line);
        }
        CHECK(memcmp(fast_pixels, reference_pixels,
                     pixel_count * sizeof(uint32_t)) == 0);
        CHECK(fast_fixture.lookups == 0u);
        CHECK(fast_fixture.span_lookups != 0u);
        CHECK(fast_fixture.span_tiles > fast_fixture.span_lookups);
        CHECK(fast_fixture.band_lookups == 0u);
        CHECK(reference_fixture.lookups != 0u);
        CHECK(reference_fixture.band_lookups != 0u);
cleanup:
        ppu_free(fast);
        ppu_free(reference);
        free(fast_pixels);
        free(reference_pixels);
    }
}

static void compare_native_virtual_capture(
        PpuWidescreenBandFill fill, PpuWidescreenMotion motion,
        uint8_t mosaic_size, bool classified, unsigned scenario,
        bool include_authentic) {
    enum {
        kExtraX = 16,
        kExtraY = kPpuVerticalMarginTotal / 2,
        kWidth = kPpuXPixels + kExtraX * 2,
        kHeight = kPpuYPixels + kExtraY * 2,
        kPlanes = 3
    };
    const size_t pixel_count = (size_t)kWidth * kHeight;
    VirtualParityFixture fixture = {
        .salt = 0x51a7u, .authentic_fallback = scenario == 8u
    };
    PpuVirtualTilemapBinding binding = {
        .lookup = virtual_parity_lookup,
        .lookup_span = virtual_parity_span_lookup,
        .band_lookup = classified ? virtual_parity_band_lookup : NULL,
        .context = &fixture,
        .camera_x = scenario == 0u ? -23 : -25 + (int)scenario,
        .camera_y = 11,
        .hscroll_anchor = 5u,
        .vscroll_anchor = 9u,
        .flags = include_authentic ? kPpuVirtualTilemapFlag_IncludeAuthentic : 0u,
    };
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    uint32_t *fast_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *reference_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *fast_overlay[kPlanes] = {0};
    uint32_t *reference_overlay[kPlanes] = {0};
    CHECK(fast != NULL && reference != NULL && fast_pixels != NULL &&
          reference_pixels != NULL);
    if (fast == NULL || reference == NULL || fast_pixels == NULL ||
        reference_pixels == NULL) goto cleanup;
    setup_native_fast_fixture(fast, 1u, 0u, true);
    setup_native_fast_fixture(reference, 1u, 0u, true);
    uint8_t capture_flags = kPpuOverlayFlag_RemoveFromGame;
    if (scenario == 3u)
        capture_flags |= kPpuOverlayFlag_MarkFullAddSubscreen;
    if (scenario == 4u)
        capture_flags |= kPpuOverlayFlag_MarkBgHalfAdd;
    if (scenario == 6u)
        capture_flags = kPpuOverlayFlag_MarkMainScreenWinner;
    if (scenario == 10u || scenario == 11u)
        capture_flags = kPpuOverlayFlag_MarkOwningScreenWinner;
    Ppu *sources[2] = {fast, reference};
    for (int i = 0; i < 2; ++i) {
        Ppu *ppu = sources[i];
        if (scenario != 0u && scenario != 6u)
            ppu->screenWindowed[0] = ppu->screenWindowed[1] = 0u;
        if (scenario != 0u) {
            ppu->cgwsel = 0x02u;
            ppu->cgadsub = 0x1fu;
        }
        if (scenario == 1u) { /* Main-only, no color math. */
            ppu->screenEnabled[1] &= (uint8_t)~1u;
            ppu->cgwsel = ppu->cgadsub = 0u;
        } else if (scenario == 2u || scenario == 11u) { /* Subscreen-owned even without math. */
            ppu->screenEnabled[0] &= (uint8_t)~1u;
            ppu->cgwsel = ppu->cgadsub = 0u;
        } else if (scenario == 3u) { /* Subscreen full-add export. */
            ppu->screenEnabled[0] &= (uint8_t)~1u;
        } else if (scenario == 4u) {
            ppu->cgadsub |= 0x40u; /* Half-add. */
        } else if (scenario == 5u) {
            ppu->cgwsel = 0u;
            ppu->cgadsub |= 0x80u; /* Fixed-color subtraction. */
        } else if (scenario == 7u) {
            /* A dormant large-tile virtual BG2 must not send BG1's capture
             * (or the rest of the scanline) to the reference renderer. */
            ppu->bgmode |= 0x20u;
            ppu->screenEnabled[0] &= (uint8_t)~2u;
            ppu->screenEnabled[1] &= (uint8_t)~2u;
        }
    }
    if (mosaic_size > 1u) {
        fast->mosaic = reference->mosaic =
            (uint8_t)(((mosaic_size - 1u) << 4) | 0x01u);
    }
    PpuSetExtraSpace(fast, kExtraX);
    PpuSetExtraSpace(reference, kExtraX);
    PpuSetExtraVerticalSpace(fast, kExtraY, kExtraY);
    PpuSetExtraVerticalSpace(reference, kExtraY, kExtraY);
    if (scenario == 9u) {
        PpuSetWidescreenLayerExtent(fast, 0u, 7u, 11u, 17u, 29u);
        PpuSetWidescreenLayerExtent(reference, 0u, 7u, 11u, 17u, 29u);
    }
    CHECK(PpuSetVirtualTilemap(fast, 0u, &binding));
    if (scenario == 7u) CHECK(PpuSetVirtualTilemap(fast, 1u, &binding));
    binding.lookup_span = NULL; /* Independent per-pixel provider oracle. */
    CHECK(PpuSetVirtualTilemap(reference, 0u, &binding));
    if (scenario == 7u) CHECK(PpuSetVirtualTilemap(reference, 1u, &binding));
    if (fill == kPpuWidescreenBandFill_Mirror) {
        PpuSetWidescreenLayerMirror(fast, 1u);
        PpuSetWidescreenLayerMirror(reference, 1u);
    } else if (fill == kPpuWidescreenBandFill_Repeat) {
        PpuSetWidescreenLayerRepeat(fast, 1u);
        PpuSetWidescreenLayerRepeat(reference, 1u);
    } else if (fill == kPpuWidescreenBandFill_Clamp) {
        PpuSetWidescreenLayerClamp(fast, 1u);
        PpuSetWidescreenLayerClamp(reference, 1u);
    }
    if (motion == kPpuWidescreenMotion_NormalScroll) {
        PpuSetWidescreenLayerNormalScroll(fast, 1u);
        PpuSetWidescreenLayerNormalScroll(reference, 1u);
    }
    for (int plane = 0; plane < kPlanes; ++plane) {
        fast_overlay[plane] = calloc(pixel_count, sizeof(uint32_t));
        reference_overlay[plane] = calloc(pixel_count, sizeof(uint32_t));
        CHECK(fast_overlay[plane] != NULL &&
              reference_overlay[plane] != NULL);
        if (fast_overlay[plane] == NULL ||
            reference_overlay[plane] == NULL) goto cleanup;
    }
    CHECK(PpuBindOverlaySurface(
        fast, kPpuOverlaySource_Bg1, (uint8_t *)fast_overlay[0],
        kWidth * sizeof(uint32_t)));
    CHECK(PpuBindOverlaySurface(
        reference, kPpuOverlaySource_Bg1,
        (uint8_t *)reference_overlay[0], kWidth * sizeof(uint32_t)));
    for (int plane = 1; plane < kPlanes; ++plane) {
        CHECK(PpuBindOverlayPrioSurface(
            fast, kPpuOverlaySource_Bg1, plane,
            (uint8_t *)fast_overlay[plane]));
        CHECK(PpuBindOverlayPrioSurface(
            reference, kPpuOverlaySource_Bg1, plane,
            (uint8_t *)reference_overlay[plane]));
    }
    CHECK(PpuSetOverlayCapture(
        fast, kPpuOverlaySource_Bg1, -kExtraX, -kExtraY,
        kWidth, kHeight, capture_flags));
    CHECK(PpuSetOverlayCapture(
        reference, kPpuOverlaySource_Bg1, -kExtraX, -kExtraY,
        kWidth, kHeight, capture_flags));
    PpuBeginDrawing(fast, (uint8_t *)fast_pixels,
                    kWidth * sizeof(uint32_t), 0u);
    PpuBeginDrawing(reference, (uint8_t *)reference_pixels,
                    kWidth * sizeof(uint32_t),
                    kPpuRenderFlags_ReferencePixelRenderer);
    ppu_runLine(fast, 0);
    ppu_runLine(reference, 0);
    for (int y = -kExtraY; y < kPpuYPixels + kExtraY; ++y) {
        if (scenario != 0u && y % 7 == 0) {
            for (int i = 0; i < 2; ++i) {
                Ppu *ppu = sources[i];
                ppu_write(ppu, 0x00, (uint8_t)(7 + ((y + kExtraY) & 7)));
                ppu_write(ppu, 0x21, (uint8_t)(y * 5));
                ppu_write(ppu, 0x22, (uint8_t)(y * 13));
                ppu_write(ppu, 0x22, (uint8_t)(y & 0x7f));
                ppu->hScroll[0] = (uint16_t)((5 + y) & 1023);
            }
        }
        unsigned spans_before = fixture.span_lookups;
        ppu_runMarginLine(fast, y + 1);
        /* Every synthetic row must batch its world tiles even when the
         * authentic rectangle keeps a native VRAM patch/streamer update. */
        if (mosaic_size == 1u && (y < 0 || y >= kPpuYPixels) &&
            (scenario != 9u || (y >= -17 && y < kPpuYPixels + 29)))
            CHECK(fixture.span_lookups > spans_before);
        ppu_runMarginLine(reference, y + 1);
        CHECK(fast->overlayRenderContentMask[kPpuOverlaySource_Bg1] ==
              reference->overlayRenderContentMask[kPpuOverlaySource_Bg1]);
    }
    CHECK(memcmp(fast_pixels, reference_pixels,
                 pixel_count * sizeof(uint32_t)) == 0);
    CHECK(fast->overlayRenderContentMask[kPpuOverlaySource_Bg1] ==
          reference->overlayRenderContentMask[kPpuOverlaySource_Bg1]);
    for (int plane = 0; plane < kPlanes; ++plane) {
        if (memcmp(fast_overlay[plane], reference_overlay[plane],
                   pixel_count * sizeof(uint32_t)) != 0) {
            for (size_t index = 0; index < pixel_count; ++index) {
                if (fast_overlay[plane][index] !=
                    reference_overlay[plane][index]) {
                    fprintf(stderr,
                        "virtual capture mismatch fill=%d motion=%d "
                        "classified=%d scenario=%u include-authentic=%d "
                        "plane=%d x=%zu y=%zu fast=%08x ref=%08x\n",
                        (int)fill, (int)motion, classified, scenario, include_authentic,
                        plane, index % kWidth,
                        index / kWidth, fast_overlay[plane][index],
                        reference_overlay[plane][index]);
                    break;
                }
            }
            CHECK(false);
        }
    }
    CHECK(memcmp(&fast->bgBuffers[0], &reference->bgBuffers[0],
                 sizeof(fast->bgBuffers[0])) == 0);
    if (mosaic_size == 1u) {
        CHECK(fixture.span_lookups != 0u);
        CHECK(fixture.gap_span_lookups != 0u);
        if (fill == kPpuWidescreenBandFill_Mirror)
            CHECK(fixture.reverse_span_lookups != 0u);
    } else {
        CHECK(fixture.span_lookups == 0u);
    }
cleanup:
    for (int plane = 0; plane < kPlanes; ++plane) {
        free(fast_overlay[plane]);
        free(reference_overlay[plane]);
    }
    ppu_free(fast);
    ppu_free(reference);
    free(fast_pixels);
    free(reference_pixels);
}

static void test_native_virtual_capture_path_parity(void) {
    static const PpuWidescreenBandFill fills[] = {
        kPpuWidescreenBandFill_RawWrap, kPpuWidescreenBandFill_Mirror,
        kPpuWidescreenBandFill_Repeat, kPpuWidescreenBandFill_Clamp
    };
    for (int variant = 0; variant < 4; ++variant) {
        bool classified = (variant & 1) != 0;
        bool include_authentic = (variant & 2) == 0;
        /* Full and partial tiles, both flips, transparent provider gaps and
         * texels, hardware/custom bands, live raster changes, main/sub owners
         * and the capture policies used by action dioramas. */
        for (unsigned scenario = 0; scenario <= 11u; ++scenario) {
            for (size_t i = 0; i < sizeof(fills) / sizeof(fills[0]); ++i)
                compare_native_virtual_capture(fills[i],
                    kPpuWidescreenMotion_FillRelative, 1u,
                    classified, scenario, include_authentic);
            compare_native_virtual_capture(kPpuWidescreenBandFill_Mirror,
                kPpuWidescreenMotion_NormalScroll, 1u,
                classified, scenario, include_authentic);
        }
        /* Non-divisors of 256 exercise groups crossing the ownership edge;
         * negative top/left coordinates retain the display mosaic phase. */
        for (uint8_t size = 2u; size <= 16u; ++size) {
            for (size_t i = 0; i < sizeof(fills) / sizeof(fills[0]); ++i)
                compare_native_virtual_capture(fills[i],
                    kPpuWidescreenMotion_NormalScroll, size,
                    classified, 0u, include_authentic);
        }
    }
}

static void compare_native_vram_margin_pass(
        uint8_t mode, uint8_t big_tiles, PpuWidescreenBandFill fill,
        PpuWidescreenMotion motion, bool finite_extents,
        uint8_t mosaic_size, bool winner_mask) {
    enum {
        kExtraX = 16,
        kExtraY = 8,
        kWidth = kPpuXPixels + kExtraX * 2,
        kHeight = kPpuYPixels + kExtraY * 2
    };
    const size_t overlay_bytes =
        (size_t)kPpuBufHeight * kPpuSurfaceWidth * sizeof(uint32_t);
    const size_t pixel_count = (size_t)kWidth * kHeight;
    Ppu *fast = ppu_init();
    Ppu *reference = ppu_init();
    uint32_t *fast_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint32_t *reference_pixels = calloc(pixel_count, sizeof(uint32_t));
    uint8_t *fast_overlay = calloc(1, overlay_bytes);
    uint8_t *reference_overlay = calloc(1, overlay_bytes);
    CHECK(fast != NULL && reference != NULL && fast_pixels != NULL &&
          reference_pixels != NULL && fast_overlay != NULL &&
          reference_overlay != NULL);
    if (fast == NULL || reference == NULL || fast_pixels == NULL ||
        reference_pixels == NULL || fast_overlay == NULL ||
        reference_overlay == NULL) goto cleanup;
    setup_native_fast_fixture(fast, mode, big_tiles, mode == 1u);
    setup_native_fast_fixture(reference, mode, big_tiles, mode == 1u);
    memset(&fast->bgBuffers[0], 0xa5, sizeof(fast->bgBuffers[0]));
    memset(&reference->bgBuffers[0], 0xa5, sizeof(reference->bgBuffers[0]));
    if (winner_mask)
        CHECK(bind_winner_mask_surfaces(fast, reference, fast_overlay,
                                        reference_overlay));
    if (mosaic_size > 1u) {
        fast->mosaic = reference->mosaic =
            (uint8_t)(((mosaic_size - 1u) << 4) | 0x0fu);
    }
    PpuSetExtraSpace(fast, kExtraX);
    PpuSetExtraSpace(reference, kExtraX);
    PpuSetExtraVerticalSpace(fast, kExtraY, kExtraY);
    PpuSetExtraVerticalSpace(reference, kExtraY, kExtraY);
    PpuSetWidescreenBg3Widen(fast, 1u);
    PpuSetWidescreenBg3Widen(reference, 1u);
    if (fill == kPpuWidescreenBandFill_Mirror) {
        PpuSetWidescreenLayerMirror(fast, 0x0fu);
        PpuSetWidescreenLayerMirror(reference, 0x0fu);
    } else if (fill == kPpuWidescreenBandFill_Repeat) {
        PpuSetWidescreenLayerRepeat(fast, 0x0fu);
        PpuSetWidescreenLayerRepeat(reference, 0x0fu);
    } else if (fill == kPpuWidescreenBandFill_Clamp) {
        PpuSetWidescreenLayerClamp(fast, 0x0fu);
        PpuSetWidescreenLayerClamp(reference, 0x0fu);
    }
    if (motion == kPpuWidescreenMotion_NormalScroll) {
        PpuSetWidescreenLayerNormalScroll(fast, 0x0fu);
        PpuSetWidescreenLayerNormalScroll(reference, 0x0fu);
    }
    if (finite_extents) {
        for (uint8_t layer = 0u; layer < 4u; ++layer) {
            PpuSetWidescreenLayerExtent(
                fast, layer, 7u + layer, 11u + layer, 4u, 6u);
            PpuSetWidescreenLayerExtent(
                reference, layer, 7u + layer, 11u + layer, 4u, 6u);
        }
    }
    PpuBeginDrawing(fast, (uint8_t *)fast_pixels,
                    kWidth * sizeof(uint32_t), 0u);
    PpuBeginDrawing(reference, (uint8_t *)reference_pixels,
                    kWidth * sizeof(uint32_t),
                    kPpuRenderFlags_ReferencePixelRenderer);
    ppu_runLine(fast, 0);
    ppu_runLine(reference, 0);
    for (int y = -kExtraY; y < kPpuYPixels + kExtraY; ++y) {
        ppu_runMarginLine(fast, y + 1);
        ppu_runMarginLine(reference, y + 1);
    }
    if (memcmp(fast_pixels, reference_pixels,
               pixel_count * sizeof(uint32_t)) != 0) {
        for (size_t index = 0; index < pixel_count; ++index) {
            if (fast_pixels[index] != reference_pixels[index]) {
                fprintf(stderr,
                    "VRAM margin mismatch mode=%u big=%02x fill=%d "
                    "motion=%d x=%zu y=%zu fast=%08x ref=%08x\n",
                    mode, big_tiles, (int)fill, (int)motion,
                    index % kWidth, index / kWidth,
                    fast_pixels[index], reference_pixels[index]);
                break;
            }
        }
        CHECK(false);
    }
    check_winner_masks(fast, reference, winner_mask);
cleanup:
    ppu_free(fast);
    ppu_free(reference);
    free(fast_pixels);
    free(reference_pixels);
    free(fast_overlay);
    free(reference_overlay);
}

static void compare_native_vram_margin(
        uint8_t mode, uint8_t big_tiles, PpuWidescreenBandFill fill,
        PpuWidescreenMotion motion, bool finite_extents,
        uint8_t mosaic_size) {
    for (int pass = 0; pass < 2; ++pass)
        compare_native_vram_margin_pass(mode, big_tiles, fill, motion,
                                        finite_extents, mosaic_size,
                                        pass == 1);
}

static void test_native_vram_margin_path_parity(void) {
    compare_native_vram_margin(
        0u, 0u, kPpuWidescreenBandFill_RawWrap,
        kPpuWidescreenMotion_FillRelative, true, 1u);
    compare_native_vram_margin(
        1u, 0u, kPpuWidescreenBandFill_Mirror,
        kPpuWidescreenMotion_FillRelative, false, 1u);
    compare_native_vram_margin(
        1u, 0xf0u, kPpuWidescreenBandFill_Mirror,
        kPpuWidescreenMotion_NormalScroll, false, 1u);
    compare_native_vram_margin(
        2u, 0u, kPpuWidescreenBandFill_RawWrap,
        kPpuWidescreenMotion_FillRelative, false, 1u);
    compare_native_vram_margin(
        3u, 0u, kPpuWidescreenBandFill_Repeat,
        kPpuWidescreenMotion_FillRelative, false, 1u);
    compare_native_vram_margin(
        4u, 0xf0u, kPpuWidescreenBandFill_Clamp,
        kPpuWidescreenMotion_FillRelative, false, 1u);
    compare_native_vram_margin(
        6u, 0x50u, kPpuWidescreenBandFill_Mirror,
        kPpuWidescreenMotion_NormalScroll, false, 1u);
    compare_native_vram_margin(
        7u, 0u, kPpuWidescreenBandFill_RawWrap,
        kPpuWidescreenMotion_FillRelative, true, 1u);
    compare_native_vram_margin(
        7u, 0x80u, kPpuWidescreenBandFill_Mirror,
        kPpuWidescreenMotion_NormalScroll, false, 1u);
    compare_native_vram_margin(
        1u, 0xf0u, kPpuWidescreenBandFill_Mirror,
        kPpuWidescreenMotion_NormalScroll, false, 5u);
    compare_native_vram_margin(
        3u, 0u, kPpuWidescreenBandFill_Repeat,
        kPpuWidescreenMotion_FillRelative, true, 16u);
}

static PpuVirtualTilemapLookupResult background_view_lookup(
        const void *context, int32_t x, int32_t y, uint16_t *entry) {
    (void)context;
    if (x < 0 || x >= 128 || y < 0 || y >= 64)
        return kPpuVirtualTilemapLookup_Transparent;
    *entry = (uint16_t)((1 + (x & 3)) | ((y & 7) << 10) |
        ((x & 4) ? 0x4000 : 0) | ((x & 8) ? 0x8000 : 0) |
        ((x & 16) ? 0x2000 : 0));
    return kPpuVirtualTilemapLookup_Found;
}

typedef struct CaptureTileFixture {
    unsigned calls;
    bool merged;
    bool masks;
    bool interior_only;
    bool complete;
    bool character;
    bool sparse_masks;
} CaptureTileFixture;

static uint32_t capture_tile_lookup(void *context, int32_t x, int32_t y,
                                    SrPpuCaptureTile *tile) {
    CaptureTileFixture *fixture = context;
    ++fixture->calls;
    if (fixture->interior_only && (x < 16 || x >= 40)) return 0;
    if ((x & 3) == 0 && !fixture->masks && !fixture->complete) return 0;
    *tile = (SrPpuCaptureTile){
        .entry = (uint16_t)(2u | ((x & 4) ? 0x4000u : 0u) |
                           ((y & 1) ? 0x8000u : 0u)),
        .band = (uint8_t)((unsigned)x % 3u),
        .flags = SR_PPU_CAPTURE_TILE_REPLACE,
    };
    if ((x & 3) == 2) tile->flags |= SR_PPU_CAPTURE_TILE_BLANK;
    if (fixture->sparse_masks) {
        tile->flags = 0;
        tile->band = 1;
    }
    if (fixture->masks) {
        for (int row = 0; row < 8; ++row) {
            /* Include entirely inert mask tiles and empty rows next to real
             * edits. Neither may hide the ordinary source or its backing. */
            if (fixture->sparse_masks && ((row & 1) || (x & 7) == 0)) continue;
            tile->black_rows[row] = 0x81;
            tile->transparent_rows[row] = (uint8_t)(0x40u >> (row & 3));
        }
        if ((x & 3) == 0) { tile->flags = 0; tile->band = 1; }
    }
    if (fixture->character && (tile->flags & SR_PPU_CAPTURE_TILE_REPLACE)) {
        tile->flags |= SR_PPU_CAPTURE_TILE_CHARACTER;
        for (unsigned row = 0; row < 8; ++row) {
            const unsigned low = 0x6699u ^ row * 0x311u;
            const unsigned high = 0x1188u ^ row * 0x101u;
            tile->character[row * 2] = (uint8_t)low;
            tile->character[row * 2 + 1] = (uint8_t)(low >> 8);
            tile->character[row * 2 + 16] = (uint8_t)high;
            tile->character[row * 2 + 17] = (uint8_t)(high >> 8);
        }
    }
    return 1;
}

static PpuVirtualTilemapLookupResult capture_world_lookup(
        const void *context, int32_t x, int32_t y, uint16_t *entry) {
    CaptureTileFixture *fixture = (CaptureTileFixture *)context;
    SrPpuCaptureTile tile;
    *entry = 1u;
    if (fixture->merged && capture_tile_lookup(fixture, x, y, &tile) &&
        (tile.flags & SR_PPU_CAPTURE_TILE_REPLACE))
        *entry = (tile.flags & SR_PPU_CAPTURE_TILE_BLANK) ? 0u :
            fixture->character ? (tile.entry & ~1023u) | 3u : tile.entry;
    return kPpuVirtualTilemapLookup_Found;
}

static bool capture_world_band(const void *context, int32_t x, int32_t y,
                               uint16_t entry, uint8_t *band) {
    CaptureTileFixture *fixture = (CaptureTileFixture *)context;
    SrPpuCaptureTile tile;
    (void)entry;
    *band = fixture->merged && capture_tile_lookup(fixture, x, y, &tile)
        ? tile.band : 1u;
    return true;
}

static void test_native_capture_tiles(void) {
    enum { kExtra = 120, kApron = 64, kWidth = 624, kRows = 16, kOrigin = 184 };
    static uint32_t main_pixels[5][kWidth * kRows];
    static uint32_t authentic[4][kWidth * kPpuYPixels];
    static uint32_t planes[5][3][kWidth * kRows];
    static SrPpuBgPacket packet;
    Ppu *sources[5] = {ppu_init(), ppu_init(), ppu_init(), ppu_init(), ppu_init()};
    CHECK(sources[0] && sources[1] && sources[2] && sources[3] && sources[4]);
    if (!sources[0] || !sources[1] || !sources[2] || !sources[3] || !sources[4]) goto cleanup;
    /* The oracle is the ordinary BG renderer with a merged tile provider,
     * independently exercising native scalar and tile-span paths. */
    for (int variant = 0; variant < 50; ++variant) {
        const bool sparse_masks = variant >= 48;
        const int bg = sparse_masks ? variant - 48 : variant / 24;
        const int mode = sparse_masks ? 7 : variant % 12;
        const bool character = !sparse_masks && (variant % 24) >= 12;
        CaptureTileFixture fixtures[5] = {{0}, {.masks = mode == 7},
            {.merged = true, .masks = mode == 7}, {.masks = mode == 7}, {.masks = mode == 7}};
        for (int i = 0; i < 5; ++i) {
            /* Existing interior edits still appear in mirrored fallback.
             * Complete painted extensions instead use their own coordinates;
             * compare them with ordinary live-world rendering, not another
             * invocation of the capture-edit path. */
            fixtures[i].interior_only = mode == 4;
            fixtures[i].complete = mode >= 8;
            fixtures[i].character = character;
            fixtures[i].sparse_masks = sparse_masks;
            Ppu *ppu = sources[i];
            ppu_reset(ppu);
            ppu->inidisp = 15;
            ppu->bgmode = 1;
            ppu->screenEnabled[mode == 3 ? 1 : 0] = 1u << bg;
            ppu->cgram[0] = 0x0421;
            ppu->cgram[1] = 31;
            ppu->cgram[2] = 31 << 5;
            ppu->cgram[3] = 31 << 10;
            for (int row = 0; row < 8; ++row) {
                ppu->vram[16 + row] = 0x00ff;
                ppu->vram[32 + row] = (uint16_t)(0xf00fu ^ (row * 0x101u));
                /* The independent merged-map oracle uses real VRAM tile 3;
                 * the edited capture supplies those bytes without changing
                 * tile 2 or the authentic frame. Includes all four bitplanes. */
                ppu->vram[48 + row] = (uint16_t)(0x6699u ^ row * 0x311u);
                ppu->vram[56 + row] = (uint16_t)(0x1188u ^ row * 0x101u);
            }
            PpuSetExtraSpace(ppu, kExtra);
            PpuVirtualTilemapBinding world = {
                .lookup = capture_world_lookup, .band_lookup = capture_world_band,
                .context = &fixtures[i], .camera_x = 101, .camera_y = 5,
                .flags = kPpuVirtualTilemapFlag_IncludeAuthentic,
            };
            CHECK(PpuSetVirtualTilemap(ppu, bg, &world));
            CHECK(PpuBindOverlaySurface(ppu, bg, (uint8_t *)planes[i][0], kWidth * 4));
            CHECK(PpuBindOverlayPrioSurface(ppu, bg, 1, (uint8_t *)planes[i][1]));
            CHECK(PpuBindOverlayPrioSurface(ppu, bg, 2, (uint8_t *)planes[i][2]));
            CHECK(PpuSetOverlayCapture(ppu, bg, -kExtra, 0, 496, kRows,
                kPpuOverlayFlag_RemoveFromGame | (mode == 5
                    ? kPpuOverlayFlag_MarkBgHalfAdd
                    : kPpuOverlayFlag_ApplyBgFixedColorSubtract)));
            CHECK(PpuSetOverlayTransparentFill(ppu, bg,
                kPpuOverlayTransparentFill_Cgram, 0));
            if (i == 1 || i >= 3) ppu->captureTiles[bg] = (SrPpuCaptureTileBinding){
                .lookup = capture_tile_lookup, .user_data = &fixtures[i], .apron = kApron,
            };
            if (i >= 3) ppu->captureTileStableMask = 1u << bg;
            if (mode == 1) ppu->mosaic = 0x40 | (1u << bg);
            if (mode == 2) {
                ppu->screenWindowed[0] = 1u << bg;
                ppu->windowsel = 2u << (bg * 4);
                ppu->window1left = 30; ppu->window1right = 90;
            }
            if (mode == 4 || (mode == 8 && i != 2)) ppu->wsLayerMirror = 1u << bg;
            if (mode == 9 && i != 2) ppu->wsLayerRepeat = 1u << bg;
            if (mode == 10 && i != 2) ppu->wsLayerClamp = 1u << bg;
            if (mode == 11 && i != 2)
                memset(ppu->wsBandFill[bg], kPpuWidescreenBandFill_Transparent,
                    sizeof(ppu->wsBandFill[bg]));
            ppu->renderFlags = mode == 6 ? kPpuRenderFlags_ReferencePixelRenderer : 0;
            if (i == 4) {
                packet.request_flags = SR_PPU_BG_PACKET_TILES | SR_PPU_BG_PACKET_VALIDATE_TILES;
                SrPpuBgPacket_Begin(&packet, kWidth, kRows);
                ppu->backgroundPacket = &packet;
            }
            PpuBeginDrawing(ppu, (uint8_t *)main_pixels[i], kWidth * 4, ppu->renderFlags);
            if (i < 4) CHECK(PpuBindAuthenticSurfaceSized(ppu, (uint8_t *)authentic[i], kWidth * 4, kPpuYPixels));
            for (int row = 0; row < kRows; ++row) {
                /* Raster changes must affect edits on exactly the same row. */
                ppu_write(ppu, 0x15, 0x80);
                ppu_write(ppu, 0x16, 32 + (row & 7));
                ppu_write(ppu, 0x17, 0);
                ppu_write(ppu, 0x18, (uint8_t)(0x0f ^ row));
                ppu->hScroll[bg] = (uint16_t)(row & 7);
                ppu->vScroll[bg] = (uint16_t)(row / 4);
                ppu_write(ppu, 0x00, (uint8_t)(15 - row / 4));
                ppu->fixedColor = (uint16_t)(row & 3);
                ppu_write(ppu, 0x21, 2);
                ppu_write(ppu, 0x22, (uint8_t)(row * 3));
                ppu_write(ppu, 0x22, 0x20);
                ppu_runLine(ppu, row + 1);
                if (mode == 7 && i == 2) {
                    for (int x = -kExtra; x < kPpuXPixels + kExtra; ++x) {
                        int wx = 101 + x + (row & 7), wy = 5 + row + 1 + row / 4;
                        int tx = wx >= 0 ? wx / 8 : (wx - 7) / 8;
                        SrPpuCaptureTile tile;
                        CHECK(capture_tile_lookup(&fixtures[i], tx, wy / 8, &tile));
                        if (tile.transparent_rows[wy & 7] & (0x80u >> (wx & 7))) {
                            for (int band = 0; band < 3; ++band)
                                planes[i][band][row * kWidth + kOrigin + x] = 0u;
                        }
                        if (tile.black_rows[wy & 7] & (0x80u >> (wx & 7))) {
                            int band = tile.band == 1 ? 0 : tile.band == 2 ? 1 : 2;
                            planes[i][band][row * kWidth + kOrigin + x] = 0xff000000u;
                        }
                    }
                }
            }
        }
        CHECK(memcmp(main_pixels[0], main_pixels[1], sizeof(main_pixels[0])) == 0);
        CHECK(memcmp(authentic[0], authentic[1], sizeof(authentic[0])) == 0);
        CHECK(fixtures[1].calls <= (kWidth / 8 + 4) * kRows * (mode == 4 ? 2u : 1u));
        for (int band = 0; band < 3; ++band)
            for (int row = 0; row < kRows; ++row)
                CHECK(memcmp(&planes[1][band][row * kWidth + kApron],
                    &planes[2][band][row * kWidth + kApron], 496 * 4) == 0);
        CHECK(memcmp(main_pixels[1], main_pixels[3], sizeof(main_pixels[1])) == 0);
        CHECK(memcmp(authentic[1], authentic[3], sizeof(authentic[1])) == 0);
        CHECK(memcmp(planes[1], planes[3], sizeof(planes[1])) == 0);
        CHECK(memcmp(planes[1], planes[4], sizeof(planes[1])) == 0);
        unsigned packet_pixels = 0;
        for (unsigned row = 0; row < kRows; ++row) {
            if (!packet.words[SR_PPU_BG_PACKET_HEADER_WORDS +
                    SrPpuBgPacket_Row(bg, row) * SR_PPU_BG_PACKET_ROW_WORDS]) continue;
            for (unsigned band = 0; band < 3; ++band)
                for (unsigned x = 0; x < kWidth; ++x) {
                    CHECK(SrPpuBgPacket_Color(&packet, bg, band, x, row) ==
                        planes[1][band][row * kWidth + x]);
                    ++packet_pixels;
                }
        }
        if (mode == 0 || mode == 7) CHECK(packet_pixels > 0);
        CHECK(fixtures[3].calls < fixtures[1].calls / 2);
        /* Hits and misses expire at frame start, even with the same binding.
         * Changing authored metadata must not leave prior-frame tiles behind. */
        for (int frame = 0; frame < 2; ++frame) {
            for (int i = 1; i <= 3; i += 2) {
                fixtures[i].masks = frame == 0;
                fixtures[i].calls = 0;
                ppu_runLine(sources[i], 0);
                for (int row = 1; row <= kRows; ++row) ppu_runLine(sources[i], row);
            }
            CHECK(memcmp(planes[1], planes[3], sizeof(planes[1])) == 0);
            CHECK(fixtures[3].calls > 0 && fixtures[3].calls < fixtures[1].calls / 2);
        }
        CHECK(sources[1]->overlayRenderContentMask[bg] == (sparse_masks ? 1u : 7u));
        /* Guard terrain is streamed even where the native game stops. */
        if (mode == 0) {
            CHECK(planes[1][0][0] != 0u);
            CHECK(planes[0][0][0] == 0u);
        }
        PpuClearOverlayCaptures(sources[1]);
        CHECK(sources[1]->captureTiles[bg].lookup == NULL);
        CHECK(sources[1]->captureTileCoverage[bg][kOrigin] == 0u);
    }
cleanup:
    for (int i = 0; i < 5; ++i) ppu_free(sources[i]);
}

static void test_native_background_view(void) {
    static uint32_t main_pixels[256 * 224], overlay[256 * 224];
    static uint32_t saved[256 * 224], page[256 * 256 + 2];
    Ppu *ppu = ppu_init();
    CHECK(ppu != NULL);
    if (!ppu) return;
    ppu_reset(ppu);
    ppu->inidisp = 15;
    ppu->bgmode = 1;
    ppu->screenEnabled[0] = 2;
    for (unsigned c = 0; c < 128; ++c) ppu->cgram[c] = (c * 257) & 0x7fff;
    for (unsigned tile = 1; tile <= 4; ++tile)
        for (unsigned y = 0; y < 16; ++y)
            ppu->vram[tile * 16 + y] = (uint16_t)(0x1357 * (tile + y));
    CHECK(PpuBindOverlaySurface(ppu, kPpuOverlaySource_Bg2,
        (uint8_t *)overlay, 256 * 4));
    CHECK(PpuSetOverlayCapture(ppu, kPpuOverlaySource_Bg2,
        0, 0, 256, 224, kPpuOverlayFlag_RemoveFromGame));
    SrPpuBackgroundViewRequest view = {
        .struct_size = sizeof(view), .layer = 1,
        .world_width = 256, .world_height = 256, .width = 256, .height = 256,
        .pixels = page + 1, .pitch_bytes = 256 * 4,
        .pixel_byte_size = 256 * 256 * 4, .flags = SR_PPU_BACKGROUND_VIEW_NATIVE_PAGE,
    };
    for (unsigned phase = 0; phase < 4; ++phase) {
        ppu->bgXsc[1] = (uint8_t)(0x40 + 4 * phase);
        for (unsigned y = 0; y < 32; ++y)
            for (unsigned x = 0; x < 32; ++x)
                ppu->vram[0x4000 + phase * 1024 + y * 32 + x] =
                    1 + (x + y + phase) % 4 + ((x % 8) << 10) +
                    ((x & 1) ? 0x4000 : 0) + ((y & 1) ? 0x8000 : 0);
        ppu->hScroll[1] = 37 + phase * 71;
        ppu->vScroll[1] = 83 + phase * 59;
        ppu_write(ppu, 0, (uint8_t)(15 - phase * 2));
        PpuBeginDrawing(ppu, (uint8_t *)main_pixels, 256 * 4, 0);
        ppu_runLine(ppu, 0);
        for (int y = 1; y <= 224; ++y) ppu_runLine(ppu, y);
        memcpy(saved, overlay, sizeof(saved));
        memset(page, 0xa5, sizeof(page));
        CHECK(PpuRenderNativeBackgroundView(ppu, &view));
        CHECK(memcmp(saved, overlay, sizeof(saved)) == 0);
        for (unsigned y = 0; y < 224; ++y)
            for (unsigned x = 0; x < 256; ++x)
                CHECK(overlay[y * 256 + x] == page[1 +
                    ((y + ppu->vScroll[1] + 1) & 255) * 256 +
                    ((x + ppu->hScroll[1]) & 255)]);
        CHECK(page[0] == 0xa5a5a5a5 && page[256 * 256 + 1] == 0xa5a5a5a5);
    }
    ppu->bgXsc[1] |= 1;
    CHECK(!PpuRenderNativeBackgroundView(ppu, &view));
    ppu->bgXsc[1] &= ~1;
    ppu->inidisp = 0x80;
    CHECK(PpuRenderNativeBackgroundView(ppu, &view));
    for (unsigned i = 0; i < 256 * 256; ++i) CHECK(page[i + 1] == 0);
    ppu_free(ppu);
}

static void test_clamped_background_view(void) {
    /* Capture and presentation share this origin even at asymmetric margins,
     * finite edges and extreme camera values. Expected values are independent. */
    SrPpuBackgroundViewRequest mapping = {
        .world_width = 1024, .width = 496, .screen_x0 = -80,
    };
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 0) == 0);
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 79) == 0);
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 300) == 220);
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 608) == 528);
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, INT64_MAX) == 528);
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, INT64_MIN) == 0);
    mapping.screen_x0 = 24;
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 0) == 24);
    mapping.width = mapping.world_width;
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 500) == 0);
    mapping.width++;
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 500) == 0);
    mapping.width = 0;
    CHECK(SrPpuBackgroundView_WorldLeft(&mapping, 500) == 0);
    CHECK(SrPpuBackgroundView_WorldLeft(NULL, 500) == 0);
    enum { kExtra = 120, kWidth = 496, kRows = 16 };
    static const int cameras[] = {0, 60, 120, 200, 650, 768};
    static uint32_t main_pixels[2][kWidth * kRows];
    static uint32_t overlays[2][2][kWidth * kRows];
    static uint32_t untouched[3][kWidth * kRows];
    static uint32_t view_pixels[kWidth * kRows + 2];
    Ppu *sources[2] = {ppu_init(), ppu_init()};
    CHECK(sources[0] && sources[1]);
    if (!sources[0] || !sources[1]) goto cleanup;
    for (unsigned test = 0; test < sizeof(cameras) / sizeof(cameras[0]); ++test) {
        int left = cameras[test] - kExtra;
        if (left < 0) left = 0;
        if (left > 1024 - kWidth) left = 1024 - kWidth;
        memset(view_pixels, 0xa5, sizeof(view_pixels));
        for (int i = 0; i < 2; ++i) {
            Ppu *ppu = sources[i];
            ppu_reset(ppu);
            ppu->inidisp = 0x0f;
            ppu->bgmode = 1;
            ppu->screenEnabled[0] = 2;
            /* TMW alone does not mean a window is selected. */
            ppu->screenWindowed[0] = 2;
            for (int c = 0; c < 128; ++c)
                ppu->cgram[c] = (uint16_t)((c * 257) & 0x7fff);
            for (int tile = 1; tile <= 4; ++tile)
                for (int y = 0; y < 16; ++y)
                    ppu->vram[tile * 16 + y] = (uint16_t)(0x1357 * (tile + y));
            PpuVirtualTilemapBinding binding = {
                .lookup = background_view_lookup,
                .camera_x = i ? left + kExtra : cameras[test],
                .camera_y = 7,
                .flags = kPpuVirtualTilemapFlag_IncludeAuthentic,
            };
            PpuSetExtraSpace(ppu, kExtra);
            CHECK(PpuSetVirtualTilemap(ppu, 1, &binding));
            CHECK(PpuBindOverlaySurface(ppu, kPpuOverlaySource_Bg2,
                (uint8_t *)overlays[i][0], kWidth * 4));
            CHECK(PpuBindOverlayPrioSurface(ppu, kPpuOverlaySource_Bg2, 1,
                (uint8_t *)overlays[i][1]));
            CHECK(PpuSetOverlayCapture(ppu, kPpuOverlaySource_Bg2,
                -kExtra, 0, kWidth, kRows,
                kPpuOverlayFlag_RemoveFromGame | kPpuOverlayFlag_MarkBgHalfAdd));
            if (test & 1u) {
                ppu->overlayCaptures[1].transparentFillMode =
                    kPpuOverlayTransparentFill_Cgram;
                ppu->overlayCaptures[1].transparentFillCgram = 3;
            }
            PpuBeginDrawing(ppu, (uint8_t *)main_pixels[i], kWidth * 4, 0);
            ppu_runLine(ppu, 0);
        }
        SrPpuBackgroundViewRequest view = {
            .struct_size = sizeof(view), .layer = 1,
            .world_width = 1024, .world_height = 512,
            .screen_x0 = -kExtra, .width = kWidth, .height = kRows,
            .pixels = view_pixels + 1, .pitch_bytes = kWidth * 4,
            .pixel_byte_size = kWidth * kRows * 4,
        };
        for (int y = 0; y < kRows; ++y) {
            int raster_left = cameras[test] + y - kExtra;
            if (raster_left < 0) raster_left = 0;
            if (raster_left > 1024 - kWidth) raster_left = 1024 - kWidth;
            PpuVirtualTilemapBinding reference_binding = sources[1]->virtualTilemap[1];
            reference_binding.camera_x = raster_left + kExtra - y;
            CHECK(PpuSetVirtualTilemap(sources[1], 1, &reference_binding));
            /* Live per-line scroll, palette and brightness must match scanout. */
            for (int i = 0; i < 2; ++i) {
                sources[i]->hScroll[1] = (uint16_t)y;
                ppu_write(sources[i], 0, (uint8_t)(15 - y / 4));
                ppu_write(sources[i], 0x21, 3);
                ppu_write(sources[i], 0x22, (uint8_t)y);
                ppu_write(sources[i], 0x22, 0x7c);
                ppu_runLine(sources[i], y + 1);
            }
            memcpy(untouched[0], main_pixels[0], sizeof(main_pixels[0]));
            memcpy(untouched[1], overlays[0][0], sizeof(overlays[0][0]));
            memcpy(untouched[2], overlays[0][1], sizeof(overlays[0][1]));
            CHECK(PpuRenderBackgroundViewLine(sources[0], &view, y));
            CHECK(memcmp(untouched[0], main_pixels[0], sizeof(main_pixels[0])) == 0);
            CHECK(memcmp(untouched[1], overlays[0][0], sizeof(overlays[0][0])) == 0);
            CHECK(memcmp(untouched[2], overlays[0][1], sizeof(overlays[0][1])) == 0);
        }
        CHECK(memcmp(view_pixels + 1, overlays[1][0], sizeof(overlays[1][0])) == 0);
        CHECK(view_pixels[0] == 0xa5a5a5a5 &&
              view_pixels[kWidth * kRows + 1] == 0xa5a5a5a5);
        sources[0]->windowsel = kWindow1Enabled << 4;
        CHECK(!PpuRenderBackgroundViewLine(sources[0], &view, 0));
        sources[0]->windowsel = 0;
        sources[0]->mosaic = 0x12;
        CHECK(!PpuRenderBackgroundViewLine(sources[0], &view, 0));
    }
cleanup:
    ppu_free(sources[0]);
    ppu_free(sources[1]);
}

static void test_sparse_obj_export(void) {
    enum { kWidth = 496, kRows = 32, kPixels = kWidth * kRows };
    static uint32_t output[2][kPixels], planes[2][4][kPixels];
    for (unsigned scenario = 0; scenario < 32; ++scenario) {
        memset(output, 0, sizeof(output));
        memset(planes, 0, sizeof(planes));
        for (unsigned reference = 0; reference < 2; ++reference) {
            Ppu *ppu = ppu_init();
            CHECK(ppu != NULL);
            if (!ppu) return;
            ppu_reset(ppu);
            ppu->inidisp = 15;
            ppu->bgmode = 1;
            ppu->screenEnabled[(scenario >> 1) & 1] = 0x10;
            ppu->cgram[0] = 0x0421;
            ppu->cgram[0x81] = 0x001f;
            ppu->cgwsel = 2; ppu->cgadsub = 0x30;
            for (unsigned slot = 0; slot < 128; ++slot)
                ppu->oam[slot * 2] = 0xe000;
            for (unsigned row = 0; row < 8; ++row) ppu->vram[row] = 0x003c;
            for (unsigned slot = 0; slot < 4; ++slot) {
                ppu->oam[slot * 2 + 1] = (uint16_t)(slot << 12);
                PpuSetObjExactPosition(ppu, (uint8_t)slot, -116 + (int)slot * 158, 2);
            }
            PpuSetExtraSpace(ppu, 120);
            CHECK(PpuBindOverlaySurface(ppu, kPpuOverlaySource_Obj,
                (uint8_t *)planes[reference][0], kWidth * 4));
            for (unsigned band = 1; band < 4; ++band)
                CHECK(PpuBindOverlayPrioSurface(ppu, kPpuOverlaySource_Obj,
                    (uint8_t)band, (uint8_t *)planes[reference][band]));
            CHECK(PpuSetOverlayCapture(ppu, kPpuOverlaySource_Obj,
                scenario & 4 ? -100 : -120, 0, scenario & 4 ? 450 : kWidth, kRows,
                (uint8_t)(kPpuOverlayFlag_MarkObjColorMath |
                    (scenario & 1 ? kPpuOverlayFlag_RemoveFromGame : 0))));
            CHECK(PpuSetOverlayOamRange(ppu, scenario & 16 ? 1 : 0,
                scenario & 16 ? 2 : 128));
            if (scenario & 8) {
                ppu->screenWindowed[0] = ppu->screenWindowed[1] = 0x10;
                ppu->windowsel = 2u << 16;
                ppu->window1left = 30; ppu->window1right = 100;
            }
            PpuBeginDrawing(ppu, (uint8_t *)output[reference], kWidth * 4,
                reference ? kPpuRenderFlags_ReferencePixelRenderer : 0);
            ppu_runLine(ppu, 0);
            for (unsigned row = 1; row <= kRows; ++row) {
                /* Empty rows, OAM movement and palette writes invalidate the
                 * occupied span and colours independently of capture policy. */
                if (row == 16) PpuSetObjExactPosition(ppu, 0, 20, 17);
                ppu_write(ppu, 0x21, 0x81);
                ppu_write(ppu, 0x22, (uint8_t)row);
                ppu_write(ppu, 0x22, 0);
                ppu_runLine(ppu, (int)row);
            }
            ppu_free(ppu);
        }
        CHECK(!memcmp(output[0], output[1], sizeof(output[0])));
        CHECK(!memcmp(planes[0], planes[1], sizeof(planes[0])));
    }
}

static void test_obj_winner_capture(void) {
    enum { kPixels = kPpuXPixels * kPpuYPixels };
    static uint32_t output[kPixels], range[2][kPixels], winners[2][kPixels];
    for (int scenario = 0; scenario < 3; ++scenario) {
        memset(range, 0, sizeof(range));
        memset(winners, 0, sizeof(winners));
        for (int reference = 0; reference < 2; ++reference) {
            Ppu *ppu = ppu_init();
            CHECK(ppu != NULL);
            if (!ppu) return;
            ppu_reset(ppu);
            ppu->inidisp = 15;
            ppu->bgmode = 1;
            ppu->screenEnabled[0] = 0x10;
            ppu->cgram[0x81] = 0x001f;
            for (int slot = 0; slot < 128; ++slot)
                ppu->oam[slot * 2] = 0xe000;
            for (int row = 0; row < 8; ++row) ppu->vram[row] = 0x00ff;
            ppu->oam[0] = 10 | (20 << 8);
            ppu->oam[1] = 2 << 12;
            ppu->oam[2] = 14 | (20 << 8);
            ppu->oam[3] = (scenario == 1 ? 3 : 2) << 12;
            if (scenario == 2) { ppu->oamaddh = 0x80; ppu->oamaddl = 2; }
            PpuBeginDrawing(ppu, (uint8_t *)output, kPpuXPixels * 4,
                reference ? kPpuRenderFlags_ReferencePixelRenderer : 0);
            CHECK(PpuSetObjRangeCapture(ppu, 1, 1, 0, 0, 256, 224,
                (uint8_t *)range[reference], kPpuXPixels * 4));
            CHECK(PpuSetObjWinnerCapture(ppu, 1, 1, 0, 0, 256, 224,
                (uint8_t *)winners[reference], kPpuXPixels * 4));
            ppu_runLine(ppu, 0);
            ppu_runLine(ppu, 21);
            /* Both sprites use the SAME colour. Identity comes from the winning
             * slot, including priority rotation, rather than RGB equality. */
            for (int x = 0; x < 256; ++x) {
                CHECK((range[reference][20*256+x] != 0) == (x >= 14 && x < 22));
                CHECK((winners[reference][20*256+x] != 0) ==
                    (x >= (scenario ? 14 : 18) && x < 22));
            }
            ppu->cgram[0x81] = 0x7c00; /* Endpoint edits cannot rewrite row 20. */
            ppu_runLine(ppu, 22);
            CHECK(winners[reference][20*256+20] == 0xffff0000);
            PpuClearOverlayCaptures(ppu);
            CHECK(ppu->objRangeCapture.count == 0 && ppu->objWinnerCapture.count == 0);
            ppu_free(ppu);
        }
        CHECK(!memcmp(range[0], range[1], sizeof(range[0])));
        CHECK(!memcmp(winners[0], winners[1], sizeof(winners[0])));
    }
}

/* A transferred icon is emitted once, with the real live underlay left in
 * scene captures and an untouched authentic comparison. Menu copies using
 * identical art are deliberately outside the semantic range. */
static void test_obj_handoff(void) {
  enum { kPixels = 256 * 224 };
  static uint32_t output[kPixels], authentic[kPixels], range[kPixels], scene[kPixels];
  const uint8_t policies[] = {0,
                              kPpuOverlayFlag_RemoveFromGame,
                              kPpuOverlayFlag_MarkFullAddSubscreen,
                              kPpuOverlayFlag_MarkMainScreenWinner,
                              kPpuOverlayFlag_MarkOwningScreenWinner,
                              kPpuOverlayFlag_MarkVisibleMainWinner};
  for (int reference = 0; reference < 2; ++reference)
    for (int count = 1; count <= 4; count += 3)
      for (unsigned policy = 0; policy <= sizeof(policies); ++policy) {
        const bool bound = policy < sizeof(policies);
        const uint8_t flags = bound ? policies[policy] : 0;
        memset(output, 0, sizeof(output));
        memset(authentic, 0, sizeof(authentic));
        memset(range, 0, sizeof(range));
        memset(scene, 0, sizeof(scene));
        Ppu *ppu = ppu_init();
        CHECK(ppu != NULL);
        if (!ppu) return;
        ppu_reset(ppu);
        ppu->inidisp = 15;
        ppu->bgmode = 1;
        ppu->screenEnabled[0] = ppu->screenEnabled[1] = 0x10;
        ppu->cgwsel = 2;
        ppu->cgadsub = 0x10;
        ppu->cgram[0xc1] = 0x001f;
        ppu->cgram[0xd1] = 0x03e0;
        for (int slot = 0; slot < 128; ++slot)
          ppu->oam[slot * 2] = 0xe000;
        for (int tile = 0; tile < 18; ++tile)
          for (int row = 0; row < 8; ++row)
            ppu->vram[tile * 16 + row] = 0xff;
        for (int slot = 0; slot < count; ++slot) {
          ppu->oam[slot * 2] = (20 + (slot % 2) * 8) | ((20 + (slot / 2) * 8) << 8);
          ppu->oam[slot * 2 + 1] = (3 << 12) | (4 << 9);
        }
        if (count == 1) ppu->highOam[0] = 2;
        ppu->oam[8] = 20 | (20 << 8);
        ppu->oam[9] = (2 << 12) | (5 << 9);
        ppu->oam[10] = 80 | (20 << 8);
        ppu->oam[11] = (3 << 12) | (4 << 9);
        ppu->highOam[1] = 2 | (2 << 2);
        PpuBeginDrawing(ppu, (uint8_t *)output, 256 * 4,
                        reference ? kPpuRenderFlags_ReferencePixelRenderer : 0);
        CHECK(PpuBindAuthenticSurface(ppu, (uint8_t *)authentic, 256 * 4));
        if (bound) {
          CHECK(PpuBindOverlaySurface(ppu, kPpuOverlaySource_Obj, (uint8_t *)scene, 256 * 4));
          CHECK(PpuSetOverlayCapture(ppu, kPpuOverlaySource_Obj, 0, 0, 256, 224, flags));
          CHECK(PpuSetOverlayOamRange(ppu, 0, 128));
        }
        CHECK(PpuSetObjRangeCapture(ppu, 0, count, 20, 20, 16, 16, (uint8_t *)range, 256 * 4));
        ppu->objRangeCapture.handoff = true;
        /* A later broad scene claim must not steal the transfer. */
        if (bound) CHECK(PpuSetOverlayOamRange(ppu, 0, 128));
        ppu_runLine(ppu, 0);
        ppu_runLine(ppu, 21);
        CHECK(range[20 * 256 + 20] == 0xffff0000);
        CHECK((authentic[20 * 256 + 20] & 0xffffff) == 0xff0000);
        if (bound) {
          CHECK((scene[20 * 256 + 20] & 0xffffff) == (policy >= 3 ? 0xffffff : 0x00ff00));
          CHECK((scene[20 * 256 + 80] & 0xffffff) == (policy >= 3 ? 0xffffff : 0xff0000));
        }
        CHECK((output[20 * 256 + 20] & 0xffffff) ==
              (flags == kPpuOverlayFlag_RemoveFromGame ? 0 : 0x00ff00));
        /* Capture observes live palette changes, independent of the scene. */
        ppu_write(ppu, 0x21, 0xc1);
        ppu_write(ppu, 0x22, 0);
        ppu_write(ppu, 0x22, 0x7c);
        ppu_runLine(ppu, 22);
        CHECK(range[21 * 256 + 20] == 0xff0000ff);
        CHECK(range[20 * 256 + 20] == 0xffff0000);
        PpuClearOverlayCaptures(ppu);
        CHECK(!ppu->objRangeCapture.handoff);
        ppu_runLine(ppu, 23);
        CHECK((output[22 * 256 + 20] & 0xffffff) == 0x0000ff);
        ppu_free(ppu);
      }
}

/* Attributes are opaque host data. Both scanout implementations must export
 * the exact winning OAM owner's value, independently of palette/priority. */
static void test_obj_attributes(void) {
    enum { W = 288, H = 352 };
    static uint32_t output[W * H], art[2][4][W * H], attributes[2][4][W * H];
    for (int implementation = 0; implementation < 2; ++implementation) {
        Ppu *p = ppu_init();
        CHECK(p != NULL);
        if (!p) return;
        ppu_reset(p);
        p->inidisp = 15;
        p->screenEnabled[0] = 16;
        p->cgram[129] = 0x7fff;
        for (int slot = 0; slot < 128; ++slot) p->oam[slot * 2] = 0xe000;
        p->oam[0] = 8; p->oam[1] = 1 << 12;
        p->oam[2] = 12; p->oam[3] = 3 << 12;
        for (int y = 0; y < 8; ++y) p->vram[y] = 0xff;
        PpuSetExtraSpace(p, 16);
        PpuBeginDrawing(p, (uint8_t *)output, W * 4,
            implementation ? kPpuRenderFlags_ReferencePixelRenderer : 0);
        CHECK(PpuBindOverlaySurface(p, kPpuOverlaySource_Obj, (uint8_t *)art[implementation][0], W * 4));
        for (unsigned band = 1; band < 4; ++band)
            CHECK(PpuBindOverlayPrioSurface(p, kPpuOverlaySource_Obj, band, (uint8_t *)art[implementation][band]));
        CHECK(PpuSetOverlayCapture(p, kPpuOverlaySource_Obj, -16, 0, W, 224, kPpuOverlayFlag_RemoveFromGame));
        CHECK(PpuSetOverlayOamRange(p, 0, 128));
        for (unsigned band = 0; band < 4; ++band) {
            memset(attributes[implementation][band], 0xcd, sizeof(attributes[implementation][band]));
            p->objAttributes.pixels[band] = (uint8_t *)attributes[implementation][band];
            p->objAttributes.pixel_byte_size[band] = sizeof(attributes[implementation][band]);
        }
        p->objAttributes.values[0] = 0xff10ff00;
        p->objAttributes.values[1] = 0xff2000ff;
        ppu_runLine(p, 0);
        for (int line = 1; line <= 10; ++line) {
            ppu_write(p, 0, line == 4 ? 0x8f : 15);
            ppu_runLine(p, line);
            const int y = line - 1;
            for (int band = 0; band < 4; ++band) for (int x = 0; x < W; ++x) {
                const int world_x = x - 16;
                uint32_t expected = 0;
                if (line != 4 && y < 8) {
                    if (band == 1 && world_x >= 8 && world_x < 12) expected = 0xff10ff00;
                    if (band == 3 && world_x >= 12 && world_x < 20) expected = 0xff2000ff;
                }
                CHECK(attributes[implementation][band][y * W + x] == expected);
                CHECK(art[implementation][band][y * W + x] == (expected ? 0xffffffff : 0));
            }
        }
        PpuClearOverlayCaptures(p);
        CHECK(!p->objAttributes.pixels[0] && !p->objAttributes.values[0]);
        ppu_free(p);
    }
    CHECK(!memcmp(art[0], art[1], sizeof(art[0])));
    CHECK(!memcmp(attributes[0], attributes[1], sizeof(attributes[0])));
}

/* Compare complete output storage against legacy per-line clearing. Poisoned
 * transparent rows model host synthesis after the preceding scanout. */
static void test_bulk_obj_clear(void) {
    enum { W = kPpuSurfaceWidth, H = kPpuBufHeight, N = W * H };
    static uint32_t output[2][N], art[2][4][N], attributes[2][4][N];
    for (unsigned reference = 0; reference < 2; ++reference)
    for (unsigned geometry = 0; geometry < 3; ++geometry)
    for (unsigned origin = 0; origin < 3; ++origin) {
        Ppu *ppus[2] = {ppu_init(), ppu_init()};
        CHECK(ppus[0] && ppus[1]);
        if (!ppus[0] || !ppus[1]) { ppu_free(ppus[0]); ppu_free(ppus[1]); return; }
        for (unsigned frame = 0; frame < 11; ++frame) {
            const unsigned current_geometry = frame == 4 ? (geometry + 1) % 3 : geometry;
            const int extra = current_geometry == 2 ? 128 : (int)current_geometry * 16;
            const int top = (int)current_geometry * 32, bottom = top;
            const int width = 256 + extra * 2 + (current_geometry == 2 ? 128 : 0);
            const size_t pitch = (size_t)width * 4;
            const int y0 = origin == 0 ? -top : origin == 1 ? 0 : 24;
            for (unsigned mode = 0; mode < 2; ++mode) {
                Ppu *p = ppus[mode];
                if (!frame || frame == 8) ppu_reset(p);
                memset(output[mode], 0xcd, sizeof(output[mode]));
                /* Some frames leave last-frame pixels intact, others emulate
                 * extra host sprites scattered throughout all priority bands. */
                if (!(frame & 1)) {
                    memset(art[mode], 0xab, sizeof(art[mode]));
                    memset(attributes[mode], 0xcd, sizeof(attributes[mode]));
                }
                p->inidisp = 15; p->bgmode = 1;
                p->screenEnabled[0] = 16; p->screenEnabled[1] = 0;
                p->cgram[129] = 0x7fff;
                for (int slot = 0; slot < 128; ++slot) p->oam[slot * 2] = 0xe000;
                for (int slot = 0; slot < 4; ++slot) {
                    p->oam[slot * 2] = (uint16_t)((8 + slot * 47 + frame * 3) | ((10 + slot * 57) << 8));
                    p->oam[slot * 2 + 1] = (uint16_t)(((slot + frame) & 3) << 12);
                }
                if (frame == 3) p->inidisp = 0x8f;
                for (int y = 0; y < 8; ++y) p->vram[y] = 0xff;
                PpuSetExtraSpace(p, extra);
                PpuSetExtraVerticalSpace(p, top, bottom);
                PpuBeginDrawing(p, (uint8_t *)output[mode], pitch,
                    reference ? kPpuRenderFlags_ReferencePixelRenderer : 0);
                CHECK(PpuBindOverlaySurfaceSized(p, kPpuOverlaySource_Obj,
                    (uint8_t *)art[mode][0], pitch, frame == 9 ? 0 : H));
                for (unsigned band = 1; band < 4; ++band)
                    CHECK(PpuBindOverlayPrioSurface(p, kPpuOverlaySource_Obj, band,
                        frame == 6 && band == 2 ? NULL : (uint8_t *)art[mode][band]));
                PpuClearOverlayCaptures(p);
                if (frame != 5) {
                    CHECK(PpuSetOverlayCapture(p, kPpuOverlaySource_Obj, -extra, y0,
                        256 + extra * 2, 224 + bottom - y0,
                        frame == 7 ? kPpuOverlayFlag_MarkMainScreenWinner : kPpuOverlayFlag_RemoveFromGame));
                    CHECK(PpuSetOverlayOamRange(p, 0, 128));
                }
                SrPpuObjAttributeCapture attr = {0};
                for (unsigned band = 0; band < 4; ++band) {
                    attr.pixels[band] = frame == 4 && band == 2 ? NULL : (uint8_t *)attributes[mode][band];
                    attr.pixel_byte_size[band] = band == 1 ? pitch * 91 + 17 : sizeof(attributes[mode][band]);
                    attr.values[band] = 0xff102030u + band * 0x102;
                }
                PpuSetObjAttributeCapture(p, &attr);
                ppu_runLine(p, 0);
                if (mode) PpuPreclearObjOverlay(p);
                if (frame == 10) {
                    PpuMemoryState saved = {.base = {.func = transfer_state, .saving = true, .portable = true}};
                    ppu_saveload(p, &saved.base);
                    memset(art[mode], 0x12, sizeof(art[mode]));
                    memset(attributes[mode], 0xef, sizeof(attributes[mode]));
                    saved.base.saving = false; saved.offset = 0;
                    ppu_saveload(p, &saved.base);
                    CHECK(!saved.base.failed);
                }
                for (int y = -top; y < 224 + bottom; ++y) {
                    if (frame == 2 && y == 40) {
                        /* Rebinding and attribute replacement must discard
                         * prior clearing credit, even for the same address. */
                        memset(attributes[mode][3], 0xef, sizeof(attributes[mode][3]));
                        PpuSetObjAttributeCapture(p, &attr);
                        memset(art[mode][3], 0x12, sizeof(art[mode][3]));
                        CHECK(PpuBindOverlayPrioSurface(p, kPpuOverlaySource_Obj, 3, (uint8_t *)art[mode][3]));
                    }
                    if (y < 0 || y >= 224) ppu_runMarginLine(p, y + 1);
                    else ppu_runLine(p, y + 1);
                }
                /* Re-render an already consumed row after every object goes
                 * away. Initial clearing credit must not leave old pixels. */
                for (int slot = 0; slot < 128; ++slot) p->oam[slot * 2] = 0xe000;
                p->objScanlineMasksValid = false;
                ppu_runLine(p, 11);
            }
            CHECK(!memcmp(output[0], output[1], sizeof(output[0])));
            CHECK(!memcmp(art[0], art[1], sizeof(art[0])));
            CHECK(!memcmp(attributes[0], attributes[1], sizeof(attributes[0])));
            CHECK(!memcmp(ppus[0]->overlayRenderContentMask, ppus[1]->overlayRenderContentMask,
                          sizeof(ppus[0]->overlayRenderContentMask)));
        }
        ppu_free(ppus[0]); ppu_free(ppus[1]);
    }
}

#include "ppu_background_guards.inc"

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--background-guards")) {
        test_background_guards();
        if (failures) return 1;
        puts("native background guard parity: pass");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--bulk-obj-clear")) {
        test_bulk_obj_clear();
        return failures ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--obj-attributes")) {
        test_obj_attributes();
        return failures ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--rgb-spans")) {
        test_rgb_spans_and_guards();
        return failures ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--capture-tiles")) {
        test_native_capture_tiles();
        if (failures) return 1;
        puts("native capture tile parity: pass");
        return 0;
    }
    Ppu *ppu = ppu_init();
    CHECK(ppu != NULL);
    if (ppu != NULL) {
        test_register_memory_ports(ppu);
        test_portable_saveload(ppu);
        test_basic_bg_scanout(ppu);
        test_tilemap_screen_wrapping(ppu);
        test_virtual_provider_does_not_own_padding(ppu);
        test_virtual_provider_lookup_is_tile_shaped(ppu);
        test_virtual_provider_partial_authentic_fallback();
        test_virtual_provider_margin_authentic_fallback();
        test_virtual_provider_vertical_margin_continues_world(ppu);
        test_hud_split_does_not_widen_bg3(ppu);
        test_mode7_hardware_origin(ppu);
        test_scaled_backgrounds(ppu);
        test_mode2_offset_per_tile();
        test_mode2_big_tile_offset_map();
        test_mode2_large_target_eight_pixel_opt_fetches();
        test_mode4_offset_direction();
        test_mode6_offset_geometry();
        test_native_fast_path_parity();
        test_native_capture_path_parity();
        test_obj_winner_capture();
        test_obj_handoff();
        test_obj_attributes();
        test_bulk_obj_clear();
        test_sparse_obj_export();
        test_rgb_spans_and_guards();
        test_main_winner_masks();
        test_winner_mask_only_when_captured();
        test_unbound_capture_fails_open();
        test_native_virtual_fast_path_parity();
        test_native_virtual_capture_path_parity();
        test_native_vram_margin_path_parity();
        test_clamped_background_view();
        test_native_background_view();
        test_background_guards();
        test_line_register_matches_write();
        ppu_free(ppu);
    }
    if (failures != 0) {
        fprintf(stderr, "runtime PPU tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("runtime PPU tests: pass");
    return 0;
}
