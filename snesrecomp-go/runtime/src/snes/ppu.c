#include "ppu.h"
#include "snesrecomp/platform_hooks.h"
#if defined(SNESRECOMP_PLATFORM_HOOKS)
/* Headless PPU and change tracking (snesrecomp/platform_hooks.h). */
uint32_t g_sr_ppu_vram_dirty[128];
#define SR_PPU_VRAM_DIRTY(i) (g_sr_ppu_vram_dirty[(i) >> 8] |= 1u << (((i) >> 3) & 31u))
bool g_sr_ppu_headless;
void (*g_sr_ppu_scanout_line)(const Ppu *ppu, int line);
uint32_t g_sr_ppu_reg_gen, g_sr_ppu_cgram_gen, g_sr_ppu_oam_gen, g_sr_ppu_window_gen;
#else
#define SR_PPU_VRAM_DIRTY(i) ((void)0)
#endif

#include "runner_internal.h"
#include "snesrecomp/runner/mode7_packet.h"
#include "simd.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if SR_SIMD_NEON
#include <arm_neon.h>
#define SR_PPU_TILE_SIMD 1
#elif SR_SIMD_SSE2
#include <emmintrin.h>
#define SR_PPU_TILE_SIMD 1
#else
#define SR_PPU_TILE_SIMD 0
#endif

#if defined(_MSC_VER)
#define SR_RESTRICT __restrict
#else
#define SR_RESTRICT restrict
#endif

const uint8_t kPpuSpriteSizes[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32},
    {16, 64}, {32, 64}, {16, 32}, {16, 32}
};

typedef struct SrPpuPixel {
    uint16_t color;
    uint8_t rank;
    uint8_t layer;
    uint8_t priority;
    uint8_t palette;
    uint8_t band;
    bool valid;
} SrPpuPixel;

static int clamp_int(int value, int low, int high) {
    if (value < low) return low;
    return value > high ? high : value;
}

static int sign13(uint16_t value) {
    value &= 0x1fffu;
    return (value & 0x1000u) != 0u ? (int)value - 0x2000 : value;
}

static int floor_div8(int value) {
    return value >= 0 ? value / 8 : -((7 - value) / 8);
}

static int floor_div_size(int value, int size) {
    return value >= 0 ? value / size : -((size - 1 - value) / size);
}

static int wrapped_delta10(uint16_t current, uint16_t anchor) {
    int delta = ((int)current - (int)anchor) & 0x3ff;
    return delta >= 0x200 ? delta - 0x400 : delta;
}

static int output_row(const Ppu *ppu, int screen_y) {
    return screen_y + PpuVerticalOrigin(ppu);
}

/* Captures beginning in the synthetic top margin use a compact, margin-local
 * destination. Captures beginning on the authentic screen retain absolute
 * SNES row coordinates even when the main render surface has a top apron. */
static int overlay_row(const PpuOverlayCapture *capture, int screen_y) {
    return capture->y0 < 0 ? screen_y - capture->y0 : screen_y;
}

static int surface_origin_x(const Ppu *ppu, size_t pitch) {
    return PpuSurfaceApron(ppu, pitch) + ppu->extraLeftRight;
}

static void note_surface_binding(Ppu *ppu) {
    if (++ppu->surfaceBindingGeneration == 0u)
        ++ppu->surfaceBindingGeneration;
}

static uint16_t remap_vram(const Ppu *ppu) {
    uint16_t address = ppu->vramPointer;
    switch (ppu->vramRemapMode) {
        case 1:
            return (uint16)((address & 0xff00u) | ((address & 0x00e0u) >> 5) |
                            ((address & 0x001fu) << 3));
        case 2:
            return (uint16)((address & 0xfe00u) | ((address & 0x01c0u) >> 6) |
                            ((address & 0x003fu) << 3));
        case 3:
            return (uint16)((address & 0xfc00u) | ((address & 0x0380u) >> 7) |
                            ((address & 0x007fu) << 3));
        default:
            return address;
    }
}

static void update_brightness(Ppu *ppu) {
    uint8_t brightness = PPU_brightness(ppu);
    if (ppu->lastBrightnessMult == brightness) return;
    ppu->lastBrightnessMult = brightness;
    for (int value = 0; value < 32; ++value) {
        uint8_t expanded = (uint8_t)((((value << 3) | (value >> 2)) *
                                      brightness) / 15);
        ppu->brightnessMult[value] = expanded;
        ppu->brightnessMultHalf[value * 2] = expanded;
        ppu->brightnessMultHalf[value * 2 + 1] = expanded;
    }
    memset(ppu->brightnessMult + 32, ppu->brightnessMult[31], 31u);
    ppu->cgramRgbValid = false;
}

static uint32_t transform_obj_color(Ppu *, int, int, uint32_t);
static void write_obj_attribute(Ppu *, int, int, unsigned, int, int);

static uint32_t color_argb(const Ppu *ppu, uint16_t color) {
    return 0xff000000u |
           ((uint32_t)ppu->brightnessMult[color & 0x1fu] << 16) |
           ((uint32_t)ppu->brightnessMult[(color >> 5) & 0x1fu] << 8) |
           ppu->brightnessMult[(color >> 10) & 0x1fu];
}

static uint32_t color_rgb(const Ppu *ppu, uint16_t color) {
    return color_argb(ppu, color) & 0x00ffffffu;
}

/* Unpack RGB555 into three six-bit lanes, leaving room for each sum. */
static uint32_t pack_color_math(uint16_t color) {
    return (color & 0x001fu) | ((color & 0x03e0u) << 1) |
           ((color & 0x7c00u) << 2);
}

static void update_cgram_color(Ppu *ppu, unsigned index) {
    const uint16_t color = ppu->cgram[index];
    ppu->cgramRgb[index] = color_rgb(ppu, color);
    ppu->cgramColorMath[index] = pack_color_math(color);
}

static void rebuild_cgram_rgb(Ppu *ppu) {
    for (int index = 0; index < kPpuCgramEntries; ++index)
        update_cgram_color(ppu, index);
    ppu->cgramRgbValid = true;
}

static uint16_t color_math(uint16_t first, uint16_t second,
                           bool subtract, bool half) {
    int r = first & 31;
    int g = (first >> 5) & 31;
    int b = (first >> 10) & 31;
    int r2 = second & 31;
    int g2 = (second >> 5) & 31;
    int b2 = (second >> 10) & 31;
    if (subtract) {
        r -= r2; g -= g2; b -= b2;
        if (r < 0) r = 0; if (g < 0) g = 0; if (b < 0) b = 0;
    } else {
        r += r2; g += g2; b += b2;
    }
    if (half) { r >>= 1; g >>= 1; b >>= 1; }
    if (r > 31) r = 31; if (g > 31) g = 31; if (b > 31) b = 31;
    return (uint16_t)(r | (g << 5) | (b << 10));
}

static void reset_layer_policy(Ppu *ppu) {
    ppu->hdMode7 = ppu->scale2xBg1 = ppu->scaledBg1Content = false;
    ppu->wsLayerClamp = 0;
    ppu->wsLayerMirror = 0;
    ppu->wsLayerRepeat = 0;
    ppu->wsLayerNormalScroll = 0;
    ppu->wsPadCapturedToBudget = 0;
#if defined(SNESRECOMP_PLATFORM_HOOKS)
    /* Headless PPU: nothing reads the widescreen or capture tables, and clearing them
     * cost ~3% of every DS frame. */
    if (g_sr_ppu_headless) return;
#endif
    memset(ppu->wsBandFill, 0, sizeof(ppu->wsBandFill));
    memset(ppu->wsBandMotion, 0, sizeof(ppu->wsBandMotion));
    memset(ppu->wsLayerExtentLeftDefault, 0xff,
           sizeof(ppu->wsLayerExtentLeftDefault));
    memset(ppu->wsLayerExtentRightDefault, 0xff,
           sizeof(ppu->wsLayerExtentRightDefault));
    memset(ppu->wsLayerExtentTop, 0xff, sizeof(ppu->wsLayerExtentTop));
    memset(ppu->wsLayerExtentBottom, 0xff, sizeof(ppu->wsLayerExtentBottom));
    memset(ppu->wsLayerExtentLeft, 0xff, sizeof(ppu->wsLayerExtentLeft));
    memset(ppu->wsLayerExtentRight, 0xff, sizeof(ppu->wsLayerExtentRight));
    memset(ppu->virtualTilemap, 0, sizeof(ppu->virtualTilemap));
    memset(ppu->abiVirtualTilemap, 0, sizeof(ppu->abiVirtualTilemap));
    ppu->captureTileStableMask = 0;
    memset(ppu->captureTiles, 0, sizeof(ppu->captureTiles));
    memset(ppu->captureTileCoverage, 0, sizeof(ppu->captureTileCoverage));
}

Ppu *ppu_init(void) {
    Ppu *ppu = (Ppu *)calloc(1u, sizeof(Ppu));
    if (ppu != NULL) {
        ppu->lastBrightnessMult = 0xffu;
        ppu->vramIncrement = 1u;
        ppu->surfaceBindingGeneration = 1u;
        reset_layer_policy(ppu);
    }
    return ppu;
}

void ppu_free(Ppu *ppu) { free(ppu); }

void ppu_reset(Ppu *ppu) {
    uint8_t *render;
    uint32_t render_pitch, render_height, flags;
    uint8_t *authentic;
    uint32_t authentic_pitch, authentic_height;
    uint8_t *overlays[kPpuOverlaySource_Count];
    uint32_t overlay_pitch[kPpuOverlaySource_Count];
    uint32_t overlay_height[kPpuOverlaySource_Count];
    uint8_t *bands[kPpuOverlaySource_Count][3];
    uint8_t *m7;
    SrPpuMode7Packet *m7_packet;
    uint32_t m7_pitch, m7_height;
    uint8_t m7_scale;
    uint64_t surface_binding_generation;
    if (ppu == NULL) return;
    render = ppu->renderBuffer;
    render_pitch = ppu->renderPitch;
    render_height = ppu->renderHeight;
    flags = ppu->renderFlags;
    authentic = ppu->authenticRenderBuffer;
    authentic_pitch = ppu->authenticRenderPitch;
    authentic_height = ppu->authenticRenderHeight;
    memcpy(overlays, ppu->overlayRenderBuffer, sizeof(overlays));
    memcpy(overlay_pitch, ppu->overlayRenderPitch, sizeof(overlay_pitch));
    memcpy(overlay_height, ppu->overlayRenderHeight, sizeof(overlay_height));
    memcpy(bands, ppu->overlayRenderBands, sizeof(bands));
    m7 = ppu->m7OverlayBuffer;
    m7_packet = ppu->m7Packet;
    m7_pitch = ppu->m7OverlayPitch;
    m7_height = ppu->m7OverlayHeight;
    m7_scale = ppu->m7OverlayScale;
    surface_binding_generation = ppu->surfaceBindingGeneration;
    memset(ppu, 0, sizeof(*ppu));
    ppu->renderBuffer = render;
    ppu->renderPitch = render_pitch;
    ppu->renderHeight = render_height;
    ppu->renderFlags = flags;
    ppu->authenticRenderBuffer = authentic;
    ppu->authenticRenderPitch = authentic_pitch;
    ppu->authenticRenderHeight = authentic_height;
    memcpy(ppu->overlayRenderBuffer, overlays, sizeof(overlays));
    memcpy(ppu->overlayRenderPitch, overlay_pitch, sizeof(overlay_pitch));
    memcpy(ppu->overlayRenderHeight, overlay_height, sizeof(overlay_height));
    memcpy(ppu->overlayRenderBands, bands, sizeof(bands));
    ppu->m7OverlayBuffer = m7;
    ppu->m7Packet = m7_packet;
    ppu->m7OverlayPitch = m7_pitch;
    ppu->m7OverlayHeight = m7_height;
    ppu->m7OverlayScale = m7_scale;
    ppu->surfaceBindingGeneration = surface_binding_generation;
    note_surface_binding(ppu);
    for (int source = 0; source < kPpuOverlaySource_Count; ++source)
        ppu->overlayRenderMaybeDirty[source] = overlays[source] != NULL;
    ppu->m7OverlayMaybeDirty = m7 != NULL;
    if (m7) memset(ppu->m7OverlayDirtyRows, 1, sizeof(ppu->m7OverlayDirtyRows));
    ppu->lastBrightnessMult = 0xffu;
    ppu->vramIncrement = 1u;
    reset_layer_policy(ppu);
}

void ppu_saveload(Ppu *ppu, SaveLoadInfo *info) {
    uint32_t version[2] = {0x30555050u,
                           PPU_SAVESTATE_REGS_SIZE + PPU_SAVESTATE_MEM_SIZE};
    if (ppu == NULL || info == NULL || info->func == NULL) return;
    if (!info->portable) {
        info->func(info, version, sizeof(version));
        info->func(info, &ppu->inidisp, PPU_SAVESTATE_REGS_SIZE);
        info->func(info, &ppu->cgram, PPU_SAVESTATE_MEM_SIZE);
    } else {
        uint32_t magic = 0x31555050u;
        uint32_t revision = 1u;
        saveload_u32(info, &magic);
        saveload_u32(info, &revision);
        if (!info->saving && (magic != 0x31555050u || revision != 1u)) {
            info->failed = true;
            return;
        }
        saveload_u8(info, &ppu->inidisp);
        saveload_u8(info, &ppu->obsel);
        saveload_u8(info, &ppu->oamaddl);
        saveload_u8(info, &ppu->oamaddh);
        saveload_u8(info, &ppu->bgmode);
        saveload_u8(info, &ppu->mosaic);
        saveload_bytes(info, ppu->bgXsc, sizeof(ppu->bgXsc));
        saveload_u16(info, &ppu->bgTileAdr);
        saveload_u8(info, &ppu->m7sel);
        saveload_u8(info, &ppu->setini);
        saveload_u16_array(info, ppu->hScroll, 4u);
        saveload_u16_array(info, ppu->vScroll, 4u);
        saveload_i16_array(info, ppu->m7matrix, 8u);
        saveload_u16(info, &ppu->fixedColor);
        saveload_u32(info, &ppu->windowsel);
        saveload_u8(info, &ppu->window1left);
        saveload_u8(info, &ppu->window1right);
        saveload_u8(info, &ppu->window2left);
        saveload_u8(info, &ppu->window2right);
        saveload_u16(info, &ppu->wbgobjlog);
        saveload_bytes(info, ppu->screenEnabled,
                       sizeof(ppu->screenEnabled));
        saveload_bytes(info, ppu->screenWindowed,
                       sizeof(ppu->screenWindowed));
        saveload_u8(info, &ppu->cgadsub);
        saveload_u8(info, &ppu->cgwsel);

        /* These read/write latches were accidentally omitted by the raw v9
         * PPU span. The versioned portable contract includes them. */
        saveload_u16(info, &ppu->vramPointer);
        saveload_bool(info, &ppu->vramIncrementOnHigh);
        saveload_u8(info, &ppu->vramRemapMode);
        saveload_u8(info, &ppu->vramIncrement);
        saveload_u16(info, &ppu->vramReadBuffer);
        saveload_u8(info, &ppu->cgramPointer);
        saveload_bool(info, &ppu->cgramSecondWrite);
        saveload_u8(info, &ppu->cgramBuffer);
        saveload_u8(info, &ppu->oamAdr);
        saveload_bool(info, &ppu->oamInHigh);
        saveload_bool(info, &ppu->oamSecondWrite);
        saveload_u8(info, &ppu->oamBuffer);
        saveload_bool(info, &ppu->timeOver);
        saveload_bool(info, &ppu->rangeOver);
        saveload_u8(info, &ppu->scrollPrev);
        saveload_u8(info, &ppu->scrollPrev2);
        saveload_u8(info, &ppu->mosaicStartLine);
        saveload_u8(info, &ppu->m7prev);
        saveload_i32(info, &ppu->m7startX);
        saveload_i32(info, &ppu->m7startY);
        saveload_bool(info, &ppu->evenFrame);
        saveload_bool(info, &ppu->frameOverscan);
        saveload_bool(info, &ppu->frameInterlace);
        saveload_u16(info, &ppu->hCount);
        saveload_u16(info, &ppu->vCount);
        saveload_bool(info, &ppu->hCountSecond);
        saveload_bool(info, &ppu->vCountSecond);
        saveload_bool(info, &ppu->countersLatched);

        saveload_u16_array(info, ppu->cgram, kPpuCgramEntries);
        saveload_u16_array(info, ppu->oam, kPpuOamWords);
        saveload_bytes(info, ppu->highOam, sizeof(ppu->highOam));
        saveload_u16_array(info, ppu->vram,
                           sizeof(ppu->vram) / sizeof(ppu->vram[0]));
    }
    /* Derived geometry is deliberately outside the serialized contract. A
     * save is observational and must not invalidate live caches. */
    if (!info->saving) {
        ppu->objScanlineMasksValid = false;
        ppu->cgramRgbValid = false;
        ppu->objOverlayClearBindingGeneration = 0;
    }
}

static bool output_surface_fits_geometry(
        const uint8_t *pixels, uint32_t pitch, uint32_t height,
        uint32_t horizontal_budget, uint32_t top, uint32_t bottom) {
    uint64_t required_width;
    uint64_t required_height;
    if (pixels == NULL) return pitch == 0u && height == 0u;
    required_width = (uint64_t)kPpuXPixels + horizontal_budget * 2u;
    required_height = (uint64_t)kPpuYPixels + top + bottom;
    return pitch != 0u && pitch % sizeof(uint32_t) == 0u &&
        pitch / sizeof(uint32_t) >= required_width &&
        height >= required_height && height <= kPpuBufHeight;
}

bool PpuOutputSurfacesFitGeometry(
        const Ppu *ppu, uint32_t horizontal_budget,
        uint32_t top, uint32_t bottom) {
    if (ppu == NULL || horizontal_budget > kPpuExtraLeftRight ||
        top > kPpuExtraTopBottom || bottom > kPpuExtraTopBottom ||
        top + bottom > kPpuVerticalMarginTotal)
        return false;
    return output_surface_fits_geometry(
               ppu->renderBuffer, ppu->renderPitch, ppu->renderHeight,
               horizontal_budget, top, bottom) &&
        output_surface_fits_geometry(
               ppu->authenticRenderBuffer, ppu->authenticRenderPitch,
               ppu->authenticRenderHeight, horizontal_budget, top, bottom);
}

bool PpuBeginDrawingSized(Ppu *ppu, uint8_t *pixels, size_t pitch,
                          uint32_t height, uint32_t render_flags) {
    if (ppu == NULL || pitch > UINT32_MAX ||
        !output_surface_fits_geometry(
            pixels, (uint32_t)pitch, height, ppu->extraLeftRight,
            ppu->extraTopCur, ppu->extraBottomCur))
        return false;
    ppu->renderBuffer = pixels;
    ppu->renderPitch = pixels != NULL ? (uint32_t)pitch : 0u;
    ppu->renderHeight = pixels != NULL ? height : 0u;
    ppu->renderFlags = render_flags;
    note_surface_binding(ppu);
    /* The struct remains intentionally inspectable to host enhancements.
     * Refresh the derived palette at output binding so direct CGRAM edits are
     * visible without a write barrier in the scanline hot path. */
    ppu->cgramRgbValid = false;
    return true;
}

void PpuBeginDrawing(Ppu *ppu, uint8_t *pixels, size_t pitch,
                     uint32_t render_flags) {
    (void)PpuBeginDrawingSized(
        ppu, pixels, pitch, pixels != NULL ? kPpuBufHeight : 0u,
        render_flags);
}

bool PpuBindAuthenticSurfaceSized(
        Ppu *ppu, uint8_t *pixels, size_t pitch, uint32_t height) {
    size_t minimum;
    if (ppu == NULL) return false;
    minimum = kPpuXPixels + (size_t)ppu->extraLeftRight * 2u;
    if (pixels != NULL && (pitch == 0u || pitch % 4u != 0u ||
        pitch / 4u < minimum || pitch / 4u > kPpuSurfaceWidth ||
        height < (uint32_t)PpuRenderedHeight(ppu) ||
        height > kPpuBufHeight)) return false;
    if (pixels == NULL && (pitch != 0u || height != 0u)) return false;
    ppu->authenticRenderBuffer = pixels;
    ppu->authenticRenderPitch = pixels != NULL ? (uint32_t)pitch : 0u;
    ppu->authenticRenderHeight = pixels != NULL ? height : 0u;
    note_surface_binding(ppu);
    return true;
}

bool PpuBindAuthenticSurface(Ppu *ppu, uint8_t *pixels, size_t pitch) {
    return PpuBindAuthenticSurfaceSized(
        ppu, pixels, pitch, pixels != NULL ? kPpuBufHeight : 0u);
}

bool PpuAuthenticSurfaceBound(const Ppu *ppu) {
    return ppu != NULL && ppu->authenticRenderBuffer != NULL &&
           ppu->authenticRenderPitch != 0u &&
           ppu->authenticRenderHeight != 0u;
}

bool PpuAuthenticSurfaceReady(const Ppu *ppu) {
    size_t width, required;
    if (!PpuAuthenticSurfaceBound(ppu)) return false;
    width = ppu->authenticRenderPitch / 4u;
    required = kPpuXPixels + (size_t)ppu->extraLeftRight * 2u;
    return width >= required && width <= kPpuSurfaceWidth &&
        ppu->authenticRenderHeight >= (uint32_t)PpuRenderedHeight(ppu);
}

bool PpuSetAuthenticCameraFrame(Ppu *ppu, uint8_t mask,
        const uint16_t bg1[kPpuYPixels], const uint16_t bg2[kPpuYPixels],
        int obj_offset_x) {
    if (ppu == NULL || (mask & ~kPpuAuthenticCameraLayer_All) != 0u ||
        ((mask & kPpuAuthenticCameraLayer_Bg1) != 0u && bg1 == NULL) ||
        ((mask & kPpuAuthenticCameraLayer_Bg2) != 0u && bg2 == NULL) ||
        obj_offset_x < INT16_MIN || obj_offset_x > INT16_MAX) return false;
    if ((mask & kPpuAuthenticCameraLayer_Bg1) != 0u)
        memcpy(ppu->authenticHScroll[0], bg1, sizeof(ppu->authenticHScroll[0]));
    if ((mask & kPpuAuthenticCameraLayer_Bg2) != 0u)
        memcpy(ppu->authenticHScroll[1], bg2, sizeof(ppu->authenticHScroll[1]));
    ppu->authenticHScrollMask = mask;
    ppu->authenticObjOffsetX = (int16_t)obj_offset_x;
    return true;
}

bool PpuAuthenticCameraFrameReady(const Ppu *ppu, uint8_t mask) {
    return ppu != NULL && (mask & ~kPpuAuthenticCameraLayer_All) == 0u &&
           (ppu->authenticHScrollMask & mask) == mask;
}

void PpuClearAuthenticCameraFrame(Ppu *ppu) {
    if (ppu != NULL) { ppu->authenticHScrollMask = 0u; ppu->authenticObjOffsetX = 0; }
}

void PpuClearOverlayBindings(Ppu *ppu) {
    if (ppu == NULL) return;
    memset(ppu->overlayRenderBuffer, 0, sizeof(ppu->overlayRenderBuffer));
    memset(ppu->overlayRenderPitch, 0, sizeof(ppu->overlayRenderPitch));
    memset(ppu->overlayRenderHeight, 0, sizeof(ppu->overlayRenderHeight));
    memset(ppu->overlayRenderBands, 0, sizeof(ppu->overlayRenderBands));
    memset(ppu->overlayRenderContentMask, 0,
           sizeof(ppu->overlayRenderContentMask));
    PpuClearOverlayCaptures(ppu);
    note_surface_binding(ppu);
}

bool PpuBindOverlaySurface(Ppu *ppu, PpuOverlaySource source,
                           uint8_t *pixels, size_t pitch) {
    return PpuBindOverlaySurfaceSized(ppu, source, pixels, pitch, 0u);
}

bool PpuBindOverlaySurfaceSized(Ppu *ppu, PpuOverlaySource source,
                                uint8_t *pixels, size_t pitch,
                                size_t height) {
    if (ppu == NULL || (unsigned)source >= kPpuOverlaySource_Count ||
        (pixels != NULL && (pitch == 0u || pitch % 4u != 0u ||
         pitch / 4u < kPpuXPixels || pitch / 4u > kPpuSurfaceWidth ||
         height > kPpuBufHeight)) ||
        (pixels == NULL && height != 0u)) return false;
    ppu->overlayRenderBuffer[source] = pixels;
    ppu->overlayRenderPitch[source] = pixels != NULL ? (uint32_t)pitch : 0u;
    ppu->overlayRenderHeight[source] = pixels != NULL ? (uint32_t)height : 0u;
    memset(ppu->overlayRenderBands[source], 0,
           sizeof(ppu->overlayRenderBands[source]));
    ppu->overlayRenderContentMask[source] = 0u;
    ppu->overlayRenderMaybeDirty[source] = pixels != NULL;
    if (pixels == NULL) memset(&ppu->overlayCaptures[source], 0,
                               sizeof(ppu->overlayCaptures[source]));
    note_surface_binding(ppu);
    return true;
}

bool PpuBindOverlayPrioSurface(Ppu *ppu, PpuOverlaySource source, int band,
                               uint8_t *pixels) {
    if (ppu == NULL || (unsigned)source >= kPpuOverlaySource_Count ||
        band < 1 || band > 3 || (source != kPpuOverlaySource_Obj && band > 2) ||
        (pixels != NULL && ppu->overlayRenderBuffer[source] == NULL)) return false;
    ppu->overlayRenderBands[source][band - 1] = pixels;
    ppu->overlayRenderContentMask[source] &= (uint8_t)~(1u << band);
    if (pixels != NULL) ppu->overlayRenderMaybeDirty[source] = 1u;
    note_surface_binding(ppu);
    return true;
}

bool PpuOverlaySurfaceHasContent(const Ppu *ppu, PpuOverlaySource source,
                                 int band) {
    if (ppu == NULL || (unsigned)source >= kPpuOverlaySource_Count ||
        band < 0 || band > 3) return false;
    if (band == 0) return ppu->overlayRenderBuffer[source] != NULL &&
                          (ppu->overlayRenderContentMask[source] & 1u) != 0u;
    return ppu->overlayRenderBands[source][band - 1] != NULL &&
           (ppu->overlayRenderContentMask[source] & (1u << band)) != 0u;
}

void PpuSetObjAttributeCapture(Ppu *ppu, const SrPpuObjAttributeCapture *attributes) {
    if (!ppu) return;
    ppu->objOverlayClearBindingGeneration = 0;
    if (attributes) ppu->objAttributes = *attributes;
    else memset(&ppu->objAttributes, 0, sizeof(ppu->objAttributes));
}

/* Called after line zero only by a scanout owner that grants whole-frame
 * access. Ordinary component scanout retains its observable per-line writes.
 * Clear exactly the rows the old path visits, including transparent aprons;
 * host-written pixels from the previous frame must be erased too. */
void PpuPreclearObjOverlay(Ppu *ppu) {
    if (!ppu) return;
    ppu->objOverlayClearBindingGeneration = 0;
    const unsigned source = kPpuOverlaySource_Obj;
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    const bool active = capture->x1 > capture->x0 && capture->y1 > capture->y0;
    const size_t pitch = ppu->overlayRenderPitch[source];
    if (!ppu->overlayRenderBuffer[source] || !pitch ||
        !ppu->overlayRenderHeight[source] ||
        (!active && !ppu->overlayRenderMaybeDirty[source])) return;
    const int first = clamp_int(overlay_row(capture, -ppu->extraTopCur), 0, kPpuBufHeight);
    const int end = clamp_int(overlay_row(capture, kPpuYPixels + ppu->extraBottomCur), 0, kPpuBufHeight);
    if (first >= end || end > (int)ppu->overlayRenderHeight[source]) return;
    for (unsigned band = 0; band < 4; ++band) {
        uint8_t *pixels = band ? ppu->overlayRenderBands[source][band - 1]
                              : ppu->overlayRenderBuffer[source];
        if (pixels) memset(pixels + (size_t)first * pitch, 0, (size_t)(end - first) * pitch);
        /* Attribute storage may end before the color surface. The row path
         * touches only complete rows, so preserve a trailing partial row. */
        const uint64_t attribute_rows = ppu->objAttributes.pixel_byte_size[band] / pitch;
        const int attribute_end = attribute_rows < (uint64_t)end ? (int)attribute_rows : end;
        if (ppu->objAttributes.pixels[band] && attribute_end > first)
            memset(ppu->objAttributes.pixels[band] + (size_t)first * pitch, 0,
                   (size_t)(attribute_end - first) * pitch);
    }
    memset(ppu->objOverlayPrecleared, 0, sizeof(ppu->objOverlayPrecleared));
    memset(ppu->objOverlayPrecleared + first, 1, (size_t)(end - first));
    ppu->objOverlayClearBindingGeneration = ppu->surfaceBindingGeneration;
}

void PpuClearOverlayCaptures(Ppu *ppu) {
    if (ppu == NULL) return;
#if defined(SNESRECOMP_PLATFORM_HOOKS)
    if (g_sr_ppu_headless) return;  /* see reset_layer_policy */
#endif
    ppu->captureApronBindingGeneration = 0;
    memset(ppu->captureApronLines, 0, sizeof(ppu->captureApronLines));
    ppu->captureTileStableMask = 0;
    memset(ppu->captureTiles, 0, sizeof(ppu->captureTiles));
    memset(ppu->captureTileCoverage, 0, sizeof(ppu->captureTileCoverage));
    memset(ppu->overlayCaptures, 0, sizeof(ppu->overlayCaptures));
    ppu->overlayObjRelocatedFirst = ppu->overlayObjRelocatedCount = 0u;
    memset(&ppu->objRangeCapture, 0, sizeof(ppu->objRangeCapture));
    memset(&ppu->objWinnerCapture, 0, sizeof(ppu->objWinnerCapture));
    ppu->objColorTransformsActive=false;
    PpuSetObjAttributeCapture(ppu, NULL);
    memset(&ppu->m7Override, 0, sizeof(ppu->m7Override));
}

bool PpuSetOverlayCapture(Ppu *ppu, PpuOverlaySource source, int x, int y,
                          int width, int height, uint8_t flags) {
    int x0, x1, y0, y1;
    uint8_t valid_flags = kPpuOverlayFlag_RemoveFromGame |
        kPpuOverlayFlag_MarkObjColorMath | kPpuOverlayFlag_MarkBgHalfAdd |
        kPpuOverlayFlag_ApplyBgFixedColorSubtract |
        kPpuOverlayFlag_MarkFullAddSubscreen |
        kPpuOverlayFlag_MarkMainScreenWinner |
        kPpuOverlayFlag_MarkOwningScreenWinner |
        kPpuOverlayFlag_MarkVisibleMainWinner;
    if (ppu == NULL || (unsigned)source >= kPpuOverlaySource_Count ||
        width <= 0 || height <= 0) return false;
    x0 = clamp_int(x, -kPpuExtraLeftRight, kPpuXPixels + kPpuExtraLeftRight);
    x1 = clamp_int(x + width, -kPpuExtraLeftRight,
                   kPpuXPixels + kPpuExtraLeftRight);
    y0 = clamp_int(y, -kPpuExtraTopBottom, kPpuYPixels + kPpuExtraTopBottom);
    y1 = clamp_int(y + height, -kPpuExtraTopBottom,
                   kPpuYPixels + kPpuExtraTopBottom);
    if (x1 <= x0 || y1 <= y0) return false;
    ppu->overlayCaptures[source].x0 = (int16_t)x0;
    ppu->overlayCaptures[source].x1 = (int16_t)x1;
    ppu->overlayCaptures[source].y0 = (int16_t)y0;
    ppu->overlayCaptures[source].y1 = (int16_t)y1;
    ppu->overlayCaptures[source].flags = flags & valid_flags;
    ppu->overlayCaptures[source].oamFirst = 0u;
    ppu->overlayCaptures[source].oamCount = 0u;
    return true;
}

bool PpuSetOverlayTransparentFill(Ppu *ppu, PpuOverlaySource source,
                                  PpuOverlayTransparentFill mode,
                                  uint8_t cgram_index) {
    if (ppu == NULL || (unsigned)source >= kPpuOverlaySource_Count ||
        mode < kPpuOverlayTransparentFill_None ||
        mode > kPpuOverlayTransparentFill_Cgram) return false;
    ppu->overlayCaptures[source].transparentFillMode = (uint8_t)mode;
    ppu->overlayCaptures[source].transparentFillCgram = cgram_index;
    ppu->overlayCaptures[source].transparentFillConfigured = 1u;
    return true;
}

uint32_t PpuOverlayTransparentFillColor(const Ppu *ppu,
                                        PpuOverlaySource source) {
    const PpuOverlayCapture *capture;
    if (ppu == NULL || (unsigned)source >= kPpuOverlaySource_Count) return 0u;
    capture = &ppu->overlayCaptures[source];
    if (capture->transparentFillMode == kPpuOverlayTransparentFill_Black)
        return 0xff000000u;
    if (capture->transparentFillMode == kPpuOverlayTransparentFill_Cgram)
        return color_argb(ppu, ppu->cgram[capture->transparentFillCgram]);
    return 0u;
}

bool PpuSetOverlayOamRange(Ppu *ppu, uint8_t first, uint8_t count) {
    PpuOverlayCapture *capture;
    if (ppu == NULL) return false;
    capture = &ppu->overlayCaptures[kPpuOverlaySource_Obj];
    if (first >= 128u || count == 0u || count > 128u - first ||
        capture->x1 <= capture->x0 || capture->y1 <= capture->y0) return false;
    capture->oamFirst = first;
    capture->oamCount = count;
    return true;
}

bool PpuSetOverlayRelocatedOamRange(Ppu *ppu, uint8_t first, uint8_t count) {
    const PpuOverlayCapture *capture;
    if (ppu == NULL) return false;
    capture = &ppu->overlayCaptures[kPpuOverlaySource_Obj];
    if (count == 0u || first >= 128u || count > 128u - first ||
        (capture->flags & kPpuOverlayFlag_MarkFullAddSubscreen) == 0u ||
        capture->oamCount == 0u || first < capture->oamFirst ||
        first + count > capture->oamFirst + capture->oamCount) return false;
    ppu->overlayObjRelocatedFirst = first;
    ppu->overlayObjRelocatedCount = count;
    return true;
}

static bool set_obj_range_capture(PpuObjRangeCapture *capture, uint8_t first, uint8_t count,
        int x, int y, int width, int height, uint8_t *pixels, size_t pitch) {
    if (capture == NULL || pixels == NULL || first >= 128u || count == 0u ||
        count > 128u - first || width <= 0 || height <= 0 || y < 0 ||
        y + height > kPpuYPixels || pitch % 4u != 0u ||
        pitch / 4u < kPpuXPixels || pitch / 4u > kPpuSurfaceWidth ||
        x < INT16_MIN || x + width > INT16_MAX) return false;
    capture->x0 = (int16_t)x;
    capture->x1 = (int16_t)(x + width);
    capture->y0 = (int16_t)y;
    capture->y1 = (int16_t)(y + height);
    capture->first = first;
    capture->count = count;
    capture->handoff = false;
    capture->pixels = pixels;
    capture->pitch = (uint32_t)pitch;
    return true;
}

bool PpuSetObjColorTransforms(Ppu *ppu,const SrPpuObjColorTransform *transforms,unsigned count) {
    if(!ppu || (count!=0 && count!=128) || (!!transforms != !!count))return false;
    bool active=false;
    for(unsigned i=0;i<count;++i)for(unsigned c=0;c<3;++c) {
        if(transforms[i].multiply[c]>SR_PPU_OBJ_COLOR_MULTIPLY_MAX || transforms[i].add[c]>255)return false;
        active|=transforms[i].multiply[c]!=256 || transforms[i].add[c]!=0;
    }
    if(count)memcpy(ppu->objColorTransforms,transforms,sizeof(ppu->objColorTransforms));
    ppu->objColorTransformsActive=active;return true;
}

bool PpuSetObjRangeCapture(Ppu *ppu, uint8_t first, uint8_t count,
        int x, int y, int width, int height, uint8_t *pixels, size_t pitch) {
    return ppu && set_obj_range_capture(&ppu->objRangeCapture, first, count,
        x, y, width, height, pixels, pitch);
}

bool PpuSetObjWinnerCapture(Ppu *ppu, uint8_t first, uint8_t count,
        int x, int y, int width, int height, uint8_t *pixels, size_t pitch) {
    return ppu && set_obj_range_capture(&ppu->objWinnerCapture, first, count,
        x, y, width, height, pixels, pitch);
}

bool PpuBindMode7OverlaySurface(Ppu *ppu, uint8_t *pixels, size_t pitch,
                                uint8_t scale, uint32_t height) {
    if (ppu == NULL || (pixels != NULL && (scale < 1u || scale > 4u ||
        height == 0u || height > (uint32_t)kPpuBufHeight * scale ||
        pitch % 4u != 0u || pitch / 4u < (size_t)kPpuXPixels * scale ||
        pitch / 4u > (size_t)kPpuSurfaceWidth * scale))) return false;
    ppu->m7OverlayBuffer = pixels;
    ppu->m7OverlayPitch = pixels != NULL ? (uint32_t)pitch : 0u;
    ppu->m7OverlayHeight = pixels != NULL ? height : 0u;
    ppu->m7OverlayScale = pixels != NULL ? scale : 0u;
    ppu->m7OverlayMaybeDirty = pixels != NULL;
    if (pixels) memset(ppu->m7OverlayDirtyRows, 1, sizeof(ppu->m7OverlayDirtyRows));
    ppu->scaledBg1Content = false;
    if (pixels == NULL) memset(&ppu->m7Override, 0, sizeof(ppu->m7Override));
    note_surface_binding(ppu);
    return true;
}

bool PpuSetMode7Override(Ppu *ppu, const uint32_t *rgba, int width, int height,
        int x0, int y0, int x1, int y1, uint8_t wrap) {
    if (ppu == NULL || ppu->m7OverlayBuffer == NULL || rgba == NULL ||
        width <= 0 || height <= 0 || x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 ||
        x1 > kPpuMode7CanvasExtent || y1 > kPpuMode7CanvasExtent || wrap > 1u)
        return false;
    ppu->m7Override.rgba = rgba;
    ppu->m7Override.width = width; ppu->m7Override.height = height;
    ppu->m7Override.canvasX0 = x0; ppu->m7Override.canvasY0 = y0;
    ppu->m7Override.canvasX1 = x1; ppu->m7Override.canvasY1 = y1;
    ppu->m7Override.wrap = wrap;
    return true;
}

void PpuClearVirtualTilemaps(Ppu *ppu) {
    if (ppu == NULL) return;
    ppu->captureTileStableMask = 0;
    memset(ppu->virtualTilemap, 0, sizeof(ppu->virtualTilemap));
    memset(ppu->captureTiles, 0, sizeof(ppu->captureTiles));
    memset(ppu->captureTileCoverage, 0, sizeof(ppu->captureTileCoverage));
}

bool PpuSetVirtualTilemap(Ppu *ppu, uint8_t layer,
                          const PpuVirtualTilemapBinding *binding) {
    if (ppu == NULL || layer >= 2u) return false;
    if (binding == NULL) { memset(&ppu->virtualTilemap[layer], 0,
                                  sizeof(ppu->virtualTilemap[layer])); return true; }
    if (binding->lookup == NULL || binding->hscroll_anchor > 0x3ffu ||
        binding->vscroll_anchor > 0x3ffu ||
        (binding->flags & ~kPpuVirtualTilemapFlag_IncludeAuthentic) != 0u)
        return false;
    ppu->virtualTilemap[layer] = *binding;
    return true;
}

void PpuSetExtraSpace(Ppu *ppu, uint8_t extra) {
    if (ppu == NULL) return;
    if (extra > kPpuExtraLeftRight) extra = kPpuExtraLeftRight;
    ppu->extraLeftRight = ppu->extraLeftCur = ppu->extraRightCur = extra;
    reset_layer_policy(ppu);
}

void PpuSetExtraSpaceCentered(Ppu *ppu, uint8_t budget) {
    if (ppu == NULL) return;
    if (budget > kPpuExtraLeftRight) budget = kPpuExtraLeftRight;
    ppu->extraLeftRight = budget;
    ppu->extraLeftCur = ppu->extraRightCur = 0u;
    reset_layer_policy(ppu);
}

void PpuSetExtraSideSpace(Ppu *ppu, int left, int right, int bottom) {
    (void)bottom;
    if (ppu == NULL) return;
    ppu->extraLeftCur = (uint8_t)clamp_int(left, 0, ppu->extraLeftRight);
    ppu->extraRightCur = (uint8_t)clamp_int(right, 0, ppu->extraLeftRight);
}

void PpuSetExtraVerticalSpace(Ppu *ppu, int top, int bottom) {
    if (ppu == NULL) return;
    ppu->extraTopCur = (uint8_t)clamp_int(top, 0, kPpuExtraTopBottom);
    ppu->extraBottomCur = (uint8_t)clamp_int(
        bottom, 0, kPpuVerticalMarginTotal - ppu->extraTopCur);
    ppu->verticalMarginLayerClip = 0u;
    memset(ppu->verticalMarginTopRows, 0, sizeof(ppu->verticalMarginTopRows));
    memset(ppu->verticalMarginBottomRows, 0,
           sizeof(ppu->verticalMarginBottomRows));
}

void PpuSetVerticalMarginLayerClip(Ppu *ppu, uint8_t layer,
                                   int top_rows, int bottom_rows) {
    if (ppu == NULL || layer >= 4u) return;
    ppu->verticalMarginTopRows[layer] =
        (uint8_t)clamp_int(top_rows, 0, kPpuExtraTopBottom);
    ppu->verticalMarginBottomRows[layer] =
        (uint8_t)clamp_int(bottom_rows, 0, kPpuExtraTopBottom);
    ppu->verticalMarginLayerClip |= (uint8_t)(1u << layer);
}

void PpuClearObjExactPositions(Ppu *ppu) {
    if (ppu != NULL) {
        memset(ppu->objPosValid, 0, sizeof(ppu->objPosValid));
        ppu->objScanlineMasksValid = false;
    }
}

void PpuSetObjExactPosition(Ppu *ppu, uint8_t slot, int x, int y) {
    if (ppu == NULL || slot >= 128u) return;
    ppu->objPosX[slot] = (int16_t)clamp_int(x, INT16_MIN, INT16_MAX);
    ppu->objPosY[slot] = (int16_t)clamp_int(y, INT16_MIN, INT16_MAX);
    ppu->objPosValid[slot] = 1u;
    ppu->objScanlineMasksValid = false;
}

void PpuClearObjCameraRelative(Ppu *ppu) {
    if (ppu != NULL) memset(ppu->objCameraRelative, 0,
                            sizeof(ppu->objCameraRelative));
}

void PpuSetObjCameraRelative(Ppu *ppu, uint8_t slot, bool relative) {
    if (ppu != NULL && slot < 128u) ppu->objCameraRelative[slot] = relative;
}

void PpuSetWidescreenHudSplit(Ppu *ppu, uint8_t height, uint8_t left_end,
        uint8_t right_start, uint8_t player_y, uint8_t left_only_y) {
    if (ppu == NULL) return;
    if (left_end == 0u || left_end > right_start) height = 0u;
    if (height == 0u) player_y = left_only_y = 0u;
    else {
        if (player_y > height) player_y = height;
        if (left_only_y > height) left_only_y = height;
        if (player_y > left_only_y) player_y = left_only_y;
    }
    ppu->wsHudSplitHeight = height; ppu->wsHudLeftEnd = left_end;
    ppu->wsHudRightStart = right_start; ppu->wsHudPlayerRowY = player_y;
    ppu->wsHudLeftOnlyY = left_only_y;
}

void PpuSetWidescreenBg3Widen(Ppu *ppu, uint8_t from_y) {
    if (ppu != NULL) ppu->wsBg3WidenY = from_y;
}
void PpuSetWidescreenLayerClamp(Ppu *ppu, uint8_t mask) {
    if (ppu != NULL) ppu->wsLayerClamp = mask;
}
void PpuSetWidescreenLayerMirror(Ppu *ppu, uint8_t mask) {
    if (ppu != NULL) ppu->wsLayerMirror = mask;
}
void PpuSetWidescreenLayerRepeat(Ppu *ppu, uint8_t mask) {
    if (ppu != NULL) ppu->wsLayerRepeat = mask;
}
void PpuSetWidescreenLayerNormalScroll(Ppu *ppu, uint8_t mask) {
    if (ppu != NULL) ppu->wsLayerNormalScroll = mask;
}
void PpuClearWidescreenLayerBands(Ppu *ppu) {
    if (ppu == NULL) return;
    memset(ppu->wsBandFill, 0, sizeof(ppu->wsBandFill));
    memset(ppu->wsBandMotion, 0, sizeof(ppu->wsBandMotion));
}
void PpuSetWidescreenPadCapturedToBudget(Ppu *ppu, uint8_t enabled) {
    if (ppu != NULL) ppu->wsPadCapturedToBudget = enabled != 0u;
}

void PpuSetWidescreenLayerBand(Ppu *ppu, uint8_t layer, uint8_t y0,
        uint8_t y1, PpuWidescreenBandFill fill, PpuWidescreenMotion motion) {
    if (ppu == NULL || layer >= 4u || y0 >= y1 || y1 > kPpuYPixels ||
        fill < kPpuWidescreenBandFill_Transparent ||
        fill > kPpuWidescreenBandFill_RawWrap ||
        motion > kPpuWidescreenMotion_NormalScroll) return;
    for (unsigned y = y0; y < y1; ++y) {
        ppu->wsBandFill[layer][y] = (uint8_t)fill;
        ppu->wsBandMotion[layer][y] = (uint8_t)motion;
    }
}

void PpuSetWidescreenLayerRepeatBand(Ppu *ppu, uint8_t layer, uint8_t y0,
                                     uint8_t y1) {
    PpuSetWidescreenLayerBand(ppu, layer, y0, y1,
        kPpuWidescreenBandFill_Repeat, kPpuWidescreenMotion_FillRelative);
}

void PpuSetWidescreenLayerExtent(Ppu *ppu, uint8_t layer, uint16_t left,
        uint16_t right, uint16_t top, uint16_t bottom) {
    if (ppu == NULL || layer >= 4u) return;
    ppu->wsLayerExtentLeftDefault[layer] = left;
    ppu->wsLayerExtentRightDefault[layer] = right;
    ppu->wsLayerExtentTop[layer] = top;
    ppu->wsLayerExtentBottom[layer] = bottom;
    for (int y = 0; y < kPpuYPixels; ++y) {
        ppu->wsLayerExtentLeft[layer][y] = left;
        ppu->wsLayerExtentRight[layer][y] = right;
    }
}

void PpuSetWidescreenLayerExtentBand(Ppu *ppu, uint8_t layer, uint8_t y0,
        uint8_t y1, uint16_t left, uint16_t right) {
    if (ppu == NULL || layer >= 4u || y0 >= y1 || y1 > kPpuYPixels) return;
    for (unsigned y = y0; y < y1; ++y) {
        ppu->wsLayerExtentLeft[layer][y] = left;
        ppu->wsLayerExtentRight[layer][y] = right;
    }
}

static int obj_x(const Ppu *ppu, unsigned slot) {
    unsigned word = slot * 2u;
    int x;
    if (ppu->objPosValid[slot]) return ppu->objPosX[slot];
    x = ppu->oam[word] & 0xff;
    x |= ((ppu->highOam[word >> 3] >> (word & 7u)) & 1u) << 8;
    if (x >= kPpuXPixels + ppu->extraRightCur) x -= kPpuObjXWrap;
    return x;
}

static int obj_y(const Ppu *ppu, unsigned slot) {
    int y;
    if (ppu->objPosValid[slot]) return ppu->objPosY[slot];
    y = ppu->oam[slot * 2u] >> 8;
    return y >= kPpuObjYNegativeFrom ? y - kPpuObjYWrap : y;
}

static int obj_size(const Ppu *ppu, unsigned slot) {
    unsigned word = slot * 2u;
    unsigned large = (ppu->highOam[word >> 3] >> ((word & 7u) + 1u)) & 1u;
    return kPpuSpriteSizes[(ppu->obsel >> 5) & 7u][large];
}

static void rebuild_obj_scanline_masks(Ppu *ppu) {
    memset(ppu->objScanlineMasks, 0, sizeof(ppu->objScanlineMasks));
    for (unsigned slot = 0; slot < 128u; ++slot) {
        int first = obj_y(ppu, slot);
        int end = first + obj_size(ppu, slot);
        PpuBitWord bit = (PpuBitWord)1u << (slot % kPpuBitWordBits);
        unsigned word = slot / kPpuBitWordBits;
        first = clamp_int(first, -kPpuExtraTopBottom,
                          kPpuYPixels + kPpuExtraTopBottom);
        end = clamp_int(end, -kPpuExtraTopBottom,
                        kPpuYPixels + kPpuExtraTopBottom);
        for (int y = first; y < end; ++y)
            ppu->objScanlineMasks[y + kPpuExtraTopBottom][word] |= bit;
    }
    ppu->objScanlineMasksValid = true;
}

static const PpuBitWord *obj_scanline_masks(Ppu *ppu, int screen_y) {
    int row = screen_y + kPpuExtraTopBottom;
    if (row < 0 || row >= kPpuObjScanlineMaskRows) return NULL;
    if (!ppu->objScanlineMasksValid) rebuild_obj_scanline_masks(ppu);
    return ppu->objScanlineMasks[row];
}

bool PpuResolveObjSlot(Ppu *ppu, uint8_t slot, PpuObjPart *part) {
    if (ppu == NULL || part == NULL || slot >= 128u) return false;
    part->x = (int16_t)obj_x(ppu, slot);
    part->y = (int16_t)obj_y(ppu, slot);
    part->tile_attr = ppu->oam[slot * 2u + 1u];
    part->size = (uint8_t)obj_size(ppu, slot);
    part->reserved = 0u;
    return true;
}

bool PpuResolveObjSlots(Ppu *ppu, uint8_t first, uint8_t count,
        uint8_t priority, PpuObjPart *parts, int capacity, int *out_count) {
    unsigned start;
    int count_out = 0;
    if (ppu == NULL || parts == NULL || out_count == NULL || first >= 128u ||
        count == 0u || count > 128u - first || priority > 3u) return false;
    start = (ppu->oamaddh & 0x80u) != 0u ? (ppu->oamaddl >> 1) : 0u;
    for (unsigned step = 0; step < 128u; ++step) {
        unsigned slot = (start + step) & 127u;
        uint16_t attr;
        if (slot < first || slot >= first + count) continue;
        attr = ppu->oam[slot * 2u + 1u];
        if (((attr >> 12) & 3u) != priority) continue;
        if (count_out >= capacity) return false;
        if (!PpuResolveObjSlot(ppu, (uint8_t)slot, &parts[count_out])) return false;
        ++count_out;
    }
    *out_count = count_out;
    return true;
}

bool PpuGetPartBounds(const PpuObjPart *parts, int count,
                      PpuObjRangeBounds *bounds) {
    int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
    if (parts == NULL || bounds == NULL || count <= 0) return false;
    for (int index = 0; index < count; ++index) {
        if (parts[index].x < x0) x0 = parts[index].x;
        if (parts[index].y < y0) y0 = parts[index].y;
        if (parts[index].x + parts[index].size > x1)
            x1 = parts[index].x + parts[index].size;
        if (parts[index].y + parts[index].size > y1)
            y1 = parts[index].y + parts[index].size;
    }
    if (x1 <= x0 || y1 <= y0) return false;
    bounds->x0 = (int16_t)x0; bounds->y0 = (int16_t)y0;
    bounds->x1 = (int16_t)x1; bounds->y1 = (int16_t)y1;
    return true;
}

static uint32_t decoded_4bpp_row(Ppu *ppu, int word_address) {
    unsigned address = (unsigned)word_address & 0x7fffu;
    uint16_t plane01 = ppu->vram[address];
    uint16_t plane23 = ppu->vram[(address + 8u) & 0x7fffu];
    uint32_t source = (uint32_t)plane01 | ((uint32_t)plane23 << 16);
    PpuDecoded4bppRow *cache =
        &ppu->decoded4bppRows[address & (kPpuDecodedRowCacheEntries - 1u)];
    if (cache->source != source) {
        uint32_t pixels = 0u;
        for (int x = 0; x < 8; ++x) {
            int bit = 7 - x;
            unsigned pixel = (plane01 >> bit) & 1u;
            pixel |= ((plane01 >> (bit + 8)) & 1u) << 1;
            pixel |= ((plane23 >> bit) & 1u) << 2;
            pixel |= ((plane23 >> (bit + 8)) & 1u) << 3;
            pixels |= pixel << (x * 4);
        }
        cache->source = source;
        cache->pixels = pixels;
    }
    return cache->pixels;
}

static uint16_t decoded_2bpp_row(Ppu *ppu, int word_address) {
    unsigned address = (unsigned)word_address & 0x7fffu;
    uint16_t source = ppu->vram[address];
    const unsigned slot = address & (kPpuDecodedRowCacheEntries - 1u);
    uint32_t cached = ppu->decoded2bppRows[slot];
    if ((uint16_t)cached != source) {
        uint16_t pixels = 0u;
        for (int x = 0; x < 8; ++x) {
            int bit = 7 - x;
            unsigned pixel = (source >> bit) & 1u;
            pixel |= ((source >> (bit + 8)) & 1u) << 1;
            pixels |= (uint16_t)(pixel << (x * 2));
        }
        cached = (uint32_t)source | ((uint32_t)pixels << 16);
        ppu->decoded2bppRows[slot] = cached;
    }
    return (uint16_t)(cached >> 16);
}

static int tile_pixel(Ppu *ppu, int tile_address, int tile,
                      int row, int x, int bpp) {
    int base = tile_address + tile * (bpp == 2 ? 8 : bpp == 4 ? 16 : 32);
    int shift = 7 - (x & 7);
    int pixel = 0;
    if (bpp == 4)
        return (int)((decoded_4bpp_row(ppu, base + row) >>
                      ((x & 7) * 4)) & 15u);
    if (bpp == 2)
        return (decoded_2bpp_row(ppu, base + row) >>
                ((x & 7) * 2)) & 3u;
    uint16_t word = ppu->vram[(base + row) & 0x7fff];
    pixel |= (word >> shift) & 1;
    pixel |= ((word >> (shift + 8)) & 1) << 1;
    if (bpp >= 4) {
        word = ppu->vram[(base + row + 8) & 0x7fff];
        pixel |= ((word >> shift) & 1) << 2;
        pixel |= ((word >> (shift + 8)) & 1) << 3;
    }
    if (bpp >= 8) {
        word = ppu->vram[(base + row + 16) & 0x7fff];
        pixel |= ((word >> shift) & 1) << 4;
        pixel |= ((word >> (shift + 8)) & 1) << 5;
        word = ppu->vram[(base + row + 24) & 0x7fff];
        pixel |= ((word >> shift) & 1) << 6;
        pixel |= ((word >> (shift + 8)) & 1) << 7;
    }
    return pixel;
}

static int obj_pixel(Ppu *ppu, const PpuObjPart *part,
                     int screen_x, int screen_y) {
    int x = screen_x - part->x;
    int y = screen_y - part->y;
    int tile, tile_x, tile_y, address;
    if (x < 0 || y < 0 || x >= part->size || y >= part->size) return 0;
    if ((part->tile_attr & 0x4000u) != 0u) x = part->size - 1 - x;
    if ((part->tile_attr & 0x8000u) != 0u) y = part->size - 1 - y;
    tile_x = x >> 3; tile_y = y >> 3;
    tile = part->tile_attr & 0xff;
    tile = (((tile >> 4) + tile_y) << 4) | (((tile & 15) + tile_x) & 15);
    address = (part->tile_attr & 0x100u) != 0u ?
        ((ppu->obsel & 7u) << 13) + (((ppu->obsel & 0x18u) + 8u) << 9) :
        ((ppu->obsel & 7u) << 13);
    return tile_pixel(ppu, address, tile, y & 7, x & 7, 4);
}

bool PpuRasterizeParts(Ppu *ppu, const PpuObjPart *parts, int count,
        const PpuObjRangeBounds *bounds, uint32_t *pixels,
        int width, int height, size_t pitch) {
    if (ppu == NULL || parts == NULL || bounds == NULL || pixels == NULL ||
        count <= 0 || width <= 0 || height <= 0 || pitch < (size_t)width * 4u)
        return false;
    update_brightness(ppu);
    for (int y = 0; y < height; ++y)
        memset((uint8_t *)pixels + (size_t)y * pitch, 0, (size_t)width * 4u);
    for (int index = 0; index < count; ++index) {
        const PpuObjPart *part = &parts[index];
        int palette = 0x80 + ((part->tile_attr >> 9) & 7u) * 16;
        int y0 = part->y > bounds->y0 ? part->y : bounds->y0;
        int raster_y1 = bounds->y0 + height;
        int y1 = part->y + part->size < raster_y1
            ? part->y + part->size : raster_y1;
        int tile_columns = part->size >> 3;
        int tile_address = (part->tile_attr & 0x100u) != 0u ?
            ((ppu->obsel & 7u) << 13) + (((ppu->obsel & 0x18u) + 8u) << 9) :
            ((ppu->obsel & 7u) << 13);
        int base_tile = part->tile_attr & 0xff;
        bool hflip = (part->tile_attr & 0x4000u) != 0u;
        for (int screen_y = y0; screen_y < y1; ++screen_y) {
            int local_y = screen_y - part->y;
            int output_y = screen_y - bounds->y0;
            uint32_t *row = (uint32_t *)((uint8_t *)pixels +
                (size_t)output_y * pitch);
            if ((part->tile_attr & 0x8000u) != 0u)
                local_y = part->size - 1 - local_y;
            for (int output_tile = 0; output_tile < tile_columns;
                 ++output_tile) {
                int source_tile = hflip ? tile_columns - 1 - output_tile
                                        : output_tile;
                int tile = (((base_tile >> 4) + (local_y >> 3)) << 4) |
                           (((base_tile & 15) + source_tile) & 15);
                uint32_t decoded = decoded_4bpp_row(
                    ppu, tile_address + tile * 16 + (local_y & 7));
                int output_x = part->x + output_tile * 8;
                for (int tile_x = 0; tile_x < 8; ++tile_x) {
                    int screen_x = output_x + tile_x;
                    int destination_x = screen_x - bounds->x0;
                    int source_x = hflip ? 7 - tile_x : tile_x;
                    int pixel;
                    if (destination_x < 0 || destination_x >= width ||
                        row[destination_x] != 0u) continue;
                    pixel = (decoded >> (source_x * 4)) & 15u;
                    if (pixel != 0)
                        row[destination_x] = color_argb(
                            ppu, ppu->cgram[palette + pixel]);
                }
            }
        }
    }
    return true;
}

bool PpuGetObjRangeBounds(Ppu *ppu, uint8_t first, uint8_t count,
                          uint8_t priority, PpuObjRangeBounds *bounds) {
    PpuObjPart parts[128]; int n = 0;
    return PpuResolveObjSlots(ppu, first, count, priority, parts, 128, &n) &&
           PpuGetPartBounds(parts, n, bounds);
}

bool PpuRasterizeObjRange(Ppu *ppu, uint8_t first, uint8_t count,
        uint8_t priority, const PpuObjRangeBounds *bounds, uint32_t *pixels,
        int width, int height, size_t pitch) {
    PpuObjPart parts[128]; PpuObjRangeBounds actual; int n = 0;
    if (bounds == NULL || !PpuResolveObjSlots(ppu, first, count, priority,
        parts, 128, &n) || !PpuGetPartBounds(parts, n, &actual) ||
        memcmp(&actual, bounds, sizeof(actual)) != 0 ||
        width != actual.x1 - actual.x0 || height != actual.y1 - actual.y0)
        return false;
    return PpuRasterizeParts(ppu, parts, n, &actual, pixels, width, height, pitch);
}

static int bpp_for_mode(int mode, int layer) {
    static const uint8_t depths[8][4] = {
        {2, 2, 2, 2}, {4, 4, 2, 0}, {4, 4, 0, 0}, {8, 4, 0, 0},
        {8, 2, 0, 0}, {4, 2, 0, 0}, {4, 0, 0, 0}, {8, 0, 0, 0}
    };
    return layer >= 0 && layer < 4 ? depths[mode & 7][layer] : 0;
}

static bool bg_uses_offset_per_tile(const Ppu *ppu, int layer) {
    int mode = PPU_mode(ppu);
    return (layer < 2 && (mode == 2 || mode == 4)) ||
           (layer == 0 && mode == 6);
}

static int bg_tilemap_address(const Ppu *ppu, int layer,
                              int map_x, int map_y) {
    int address = PPU_bgTilemapAdr(ppu, layer) + (map_x & 31) +
                  ((map_y & 31) << 5);
    if ((map_x & 32) != 0 && PPU_bgTilemapWider(ppu, layer))
        address += 0x400;
    if ((map_y & 32) != 0 && PPU_bgTilemapHigher(ppu, layer))
        address += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
    return address & 0x7fff;
}

typedef struct BgOffsetPerTileState {
    int mode;
    int base_h_scroll;
    int base_v_scroll;
    int fine;
    int target_width;
    int offset_width;
    int h_map_y;
    int v_map_y;
    int table_h_scroll;
    unsigned enable;
} BgOffsetPerTileState;

static bool bg_offset_per_tile_state(const Ppu *ppu, int layer,
        BgOffsetPerTileState *state) {
    int offset_height;
    if (!bg_uses_offset_per_tile(ppu, layer)) return false;
    state->mode = PPU_mode(ppu);
    state->base_h_scroll = ppu->hScroll[layer];
    state->base_v_scroll = ppu->vScroll[layer];
    state->fine = state->base_h_scroll & 7;
    state->target_width = state->mode == 6 ? 8 :
        (PPU_bigTiles(ppu, layer) ? 16 : 8);
    state->offset_width = state->mode == 6 ? 8 :
        (PPU_bigTiles(ppu, 2) ? 16 : 8);
    offset_height = PPU_bigTiles(ppu, 2) ? 16 : 8;
    state->h_map_y = ppu->vScroll[2] / offset_height;
    state->v_map_y =
        (ppu->vScroll[2] + (state->mode == 4 ? 0 : 8)) /
        offset_height;
    state->table_h_scroll = ppu->hScroll[2] & ~7u;
    state->enable = 0x2000u << layer;
    return true;
}

/* Modes 2, 4, and 6 repurpose BG3's tilemap as scroll data.  Resolve the
 * effective scroll at a target BG's eight-pixel fetch boundary so both the
 * scalar sampler and the decoded-row renderer share the same hardware rules.
 *
 * Mode 6's fetch coordinates are expressed in this renderer's 256-wide
 * logical space.  Its 16-hires-pixel tile is therefore one eight-pixel fetch,
 * while the BG3 vertical tile size remains selected by BGMODE. */
static inline void bg_offset_per_tile_scroll_resolved(const Ppu *ppu,
        const BgOffsetPerTileState *state, int screen_x,
        int *h_scroll, int *v_scroll) {
    int shifted_x, offset_x, lookup_x, map_x;
    uint16_t h_word, v_word;
    *h_scroll = state->base_h_scroll;
    *v_scroll = state->base_v_scroll;
    shifted_x = screen_x + state->fine;
    offset_x = shifted_x >= 0
        ? (shifted_x & ~7)
        : floor_div_size(shifted_x, 8) * 8;
    if (offset_x < state->target_width) return;
    lookup_x = offset_x - state->target_width + state->table_h_scroll;
    map_x = lookup_x / state->offset_width;
    h_word = ppu->vram[
        bg_tilemap_address(ppu, 2, map_x, state->h_map_y)];
    if (state->mode == 4) {
        v_word = (h_word & 0x8000u) != 0u ? h_word : 0u;
        if (v_word != 0u) h_word = 0u;
    } else {
        v_word = ppu->vram[
            bg_tilemap_address(ppu, 2, map_x, state->v_map_y)];
    }
    if ((h_word & state->enable) != 0u)
        *h_scroll = (h_word & 0x03f8u) | state->fine;
    if ((v_word & state->enable) != 0u)
        *v_scroll = v_word & 0x03ffu;
}

static inline void bg_vram_world_position_resolved(const Ppu *ppu,
        const BgOffsetPerTileState *state,
        int source_x, int sample_y, int *world_x, int *world_y) {
    int h_scroll, v_scroll;
    bg_offset_per_tile_scroll_resolved(
        ppu, state, source_x, &h_scroll, &v_scroll);
    *world_x = source_x + h_scroll;
    *world_y = sample_y + v_scroll;
}

static void bg_vram_world_position(const Ppu *ppu, int layer,
        int source_x, int sample_y, int *world_x, int *world_y) {
    BgOffsetPerTileState state;
    if (bg_offset_per_tile_state(ppu, layer, &state)) {
        bg_vram_world_position_resolved(
            ppu, &state, source_x, sample_y, world_x, world_y);
    } else {
        *world_x = source_x + ppu->hScroll[layer];
        *world_y = sample_y + ppu->vScroll[layer];
    }
}

static unsigned layer_rank_mode(const Ppu *ppu) {
    unsigned mode = PPU_mode(ppu);
    if (mode == 1 && PPU_bg3priority(ppu)) mode = 8;
    if (mode == 7 && PPU_m7extBg(ppu)) mode = 9;
    return mode;
}

static uint8_t layer_rank_for_mode(unsigned mode, int layer, int priority) {
    static const uint8_t ranks[10][5][4] = {
        {{9,12,0,0}, {8,11,0,0}, {3,6,0,0}, {2,5,0,0}, {4,7,10,13}},
        {{7,10,0,0}, {6,9,0,0}, {2,4,0,0}, {0,0,0,0}, {3,5,8,11}},
        {{4,8,0,0}, {2,6,0,0}, {0,0,0,0}, {0,0,0,0}, {3,5,7,9}},
        {{4,8,0,0}, {2,6,0,0}, {0,0,0,0}, {0,0,0,0}, {3,5,7,9}},
        {{4,8,0,0}, {2,6,0,0}, {0,0,0,0}, {0,0,0,0}, {3,5,7,9}},
        {{4,8,0,0}, {2,6,0,0}, {0,0,0,0}, {0,0,0,0}, {3,5,7,9}},
        {{3,6,0,0}, {0,0,0,0}, {0,0,0,0}, {0,0,0,0}, {2,4,5,7}},
        {{3,0,0,0}, {0,0,0,0}, {0,0,0,0}, {0,0,0,0}, {2,4,5,6}},
        {{6,9,0,0}, {5,8,0,0}, {2,11,0,0}, {0,0,0,0}, {3,4,7,10}},
        {{4,0,0,0}, {2,6,0,0}, {0,0,0,0}, {0,0,0,0}, {3,5,7,8}}
    };
    if (mode >= 10u || (unsigned)layer >= 5u || (unsigned)priority >= 4u) return 0u;
    return ranks[mode][layer][priority];
}

static uint8_t layer_rank(const Ppu *ppu, int layer, int priority) {
    return layer_rank_for_mode(layer_rank_mode(ppu), layer, priority);
}

static bool window_inside(const Ppu *ppu, int layer, int screen_x) {
    unsigned flags = (ppu->windowsel >> (layer * 4)) & 15u;
    bool first = false, second = false;
    int x = clamp_int(screen_x, 0, 255);
    if ((flags & kWindow1Enabled) != 0u) {
        first = x >= ppu->window1left && x <= ppu->window1right;
        if ((flags & kWindow1Inversed) != 0u) first = !first;
    }
    if ((flags & kWindow2Enabled) != 0u) {
        second = x >= ppu->window2left && x <= ppu->window2right;
        if ((flags & kWindow2Inversed) != 0u) second = !second;
    }
    if ((flags & kWindow1Enabled) == 0u) return second;
    if ((flags & kWindow2Enabled) == 0u) return first;
    switch ((ppu->wbgobjlog >> (layer * 2)) & 3u) {
        case 0: return first || second;
        case 1: return first && second;
        case 2: return first != second;
        default: return first == second;
    }
}

/* Native-window output can only change at the two inclusive endpoints of each
 * hardware interval.  Probe those transitions once per line so uniform
 * windows are hoisted out of all tiled pixel loops without allocating a mask. */
static int native_window_uniform(const Ppu *ppu, int layer) {
    unsigned flags = (ppu->windowsel >> (layer * 4)) & 15u;
    int expected = window_inside(ppu, layer, 0) ? 1 : 0;
    int transitions[4];
    int count = 0;
    if ((flags & kWindow1Enabled) != 0u) {
        if (ppu->window1left > 0u) transitions[count++] = ppu->window1left;
        if (ppu->window1right < 255u)
            transitions[count++] = ppu->window1right + 1;
    }
    if ((flags & kWindow2Enabled) != 0u) {
        if (ppu->window2left > 0u) transitions[count++] = ppu->window2left;
        if (ppu->window2right < 255u)
            transitions[count++] = ppu->window2right + 1;
    }
    for (int index = 0; index < count; ++index) {
        if ((window_inside(ppu, layer, transitions[index]) ? 1 : 0) != expected)
            return -1;
    }
    return expected;
}

typedef struct NativeWindowRuns {
    uint16_t edges[6];
    uint8_t inside[5];
    uint8_t count;
} NativeWindowRuns;

static void native_window_runs(const Ppu *ppu, int layer,
                               NativeWindowRuns *runs) {
    unsigned flags = (ppu->windowsel >> (layer * 4)) & 15u;
    int edge_count = 1;
    runs->edges[0] = 0u;
    if ((flags & kWindow1Enabled) != 0u) {
        if (ppu->window1left > 0u)
            runs->edges[edge_count++] = ppu->window1left;
        if (ppu->window1right < 255u)
            runs->edges[edge_count++] = (uint16_t)(ppu->window1right + 1u);
    }
    if ((flags & kWindow2Enabled) != 0u) {
        if (ppu->window2left > 0u)
            runs->edges[edge_count++] = ppu->window2left;
        if (ppu->window2right < 255u)
            runs->edges[edge_count++] = (uint16_t)(ppu->window2right + 1u);
    }
    runs->edges[edge_count++] = kPpuXPixels;
    for (int index = 1; index < edge_count; ++index) {
        uint16_t edge = runs->edges[index];
        int sorted = index;
        while (sorted > 0 && runs->edges[sorted - 1] > edge) {
            runs->edges[sorted] = runs->edges[sorted - 1];
            --sorted;
        }
        runs->edges[sorted] = edge;
    }
    {
        int unique = 1;
        for (int index = 1; index < edge_count; ++index) {
            if (runs->edges[index] != runs->edges[unique - 1])
                runs->edges[unique++] = runs->edges[index];
        }
        runs->count = (uint8_t)(unique - 1);
    }
    for (int index = 0; index < runs->count; ++index)
        runs->inside[index] = window_inside(ppu, layer, runs->edges[index]);
}

static bool layer_position(Ppu *ppu, int layer, int screen_x, int screen_y,
                           bool overlay_padding, int *source_x) {
    /* Native pixels never need widescreen extent or fill-policy resolution. */
    if ((unsigned)screen_x < kPpuXPixels &&
        (unsigned)screen_y < kPpuYPixels) {
        *source_x = screen_x;
        return true;
    }
    int row = clamp_int(screen_y, 0, kPpuYPixels - 1);
    PpuWidescreenLayerPolicy policy;
    uint16_t cap;
    if (screen_y < 0) {
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            -screen_y > ppu->verticalMarginTopRows[layer]) return false;
        if (ppu->wsLayerExtentTop[layer] != kPpuWidescreenExtentAvailable &&
            -screen_y > ppu->wsLayerExtentTop[layer]) return false;
    } else if (screen_y >= kPpuYPixels) {
        int distance = screen_y - (kPpuYPixels - 1);
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            distance > ppu->verticalMarginBottomRows[layer]) return false;
        if (ppu->wsLayerExtentBottom[layer] != kPpuWidescreenExtentAvailable &&
            distance > ppu->wsLayerExtentBottom[layer]) return false;
    }
    if (screen_x < 0) {
        cap = ppu->wsLayerExtentLeft[layer][row];
        if (cap != kPpuWidescreenExtentAvailable && -screen_x > cap) return false;
    } else if (screen_x >= kPpuXPixels) {
        cap = ppu->wsLayerExtentRight[layer][row];
        if (cap != kPpuWidescreenExtentAvailable &&
            screen_x - (kPpuXPixels - 1) > cap) return false;
    }
    if (layer == 2 && screen_x != clamp_int(screen_x, 0, 255) &&
        (ppu->wsBg3WidenY == 0u || row < ppu->wsBg3WidenY)) return false;
    policy = PpuResolveWidescreenLayerPolicy(ppu, (uint8_t)layer, screen_y);
    if (overlay_padding && ppu->wsPadCapturedToBudget &&
        (policy.fill == kPpuWidescreenBandFill_Mirror ||
         policy.fill == kPpuWidescreenBandFill_Repeat)) {
        return PpuMapWidescreenLayerXWithPolicy(ppu, (uint8_t)layer,
                                                screen_x, source_x, &policy);
    }
    return PpuMapWidescreenLayerXWithPolicy(ppu, (uint8_t)layer,
                                            screen_x, source_x, &policy);
}

bool PpuResolveBackgroundCoordinate(
        Ppu *ppu, uint8_t layer, int screen_x, int screen_y,
        int *source_x, int *sample_y,
        PpuWidescreenLayerPolicy *out_policy, bool *out_mosaic) {
    int fetch_x = screen_x;
    int fetch_y = screen_y + 1;
    bool mosaic;
    if (ppu == NULL || layer >= 4u || source_x == NULL || sample_y == NULL)
        return false;
    mosaic = PPU_mosaicEnabled(ppu, layer) && PPU_mosaicSize(ppu) > 1;
    if (mosaic) {
        int size = PPU_mosaicSize(ppu);
        fetch_x -= ((fetch_x % size) + size) % size;
        fetch_y -= ((fetch_y % size) + size) % size;
    }
    if (out_policy != NULL)
        *out_policy = PpuResolveWidescreenLayerPolicy(
            ppu, layer, screen_y);
    if (out_mosaic != NULL) *out_mosaic = mosaic;
    *sample_y = fetch_y;
    return layer_position(
        ppu, layer, fetch_x, screen_y, false, source_x);
}

static int mode7_clipped_scroll(int value) {
    return (value & 0x2000) != 0 ? value | ~1023 : value & 1023;
}

static int32_t mode7_rounded_product(int left, int right) {
    return (int32_t)((uint32_t)(left * right) & ~UINT32_C(63));
}

/* Mode 7 applies the center/scroll correction to 8.8 fixed-point products,
 * rounding each term independently to the hardware's 6-bit precision before
 * adding the per-scanline and per-pixel contributions.  Keeping the result in
 * wrapping unsigned fixed-point form also preserves large-field detection for
 * negative coordinates. */
static void mode7_line_transform(const Ppu *ppu, int sample_y,
        uint32_t *start_x, uint32_t *start_y, int *step_x, int *step_y) {
    int a = ppu->m7matrix[0], b = ppu->m7matrix[1];
    int c = ppu->m7matrix[2], d = ppu->m7matrix[3];
    int cx = sign13((uint16_t)ppu->m7matrix[4]);
    int cy = sign13((uint16_t)ppu->m7matrix[5]);
    int h = sign13((uint16_t)ppu->m7matrix[6]);
    int v = sign13((uint16_t)ppu->m7matrix[7]);
    int clipped_h = mode7_clipped_scroll(h - cx);
    int clipped_v = mode7_clipped_scroll(v - cy);
    int row = PPU_m7yFlip(ppu) ? 255 - sample_y : sample_y;
    int first_x = PPU_m7xFlip(ppu) ? 255 : 0;
    int32_t origin_x = mode7_rounded_product(a, clipped_h) +
        mode7_rounded_product(b, row) +
        mode7_rounded_product(b, clipped_v) + cx * 256;
    int32_t origin_y = mode7_rounded_product(c, clipped_h) +
        mode7_rounded_product(d, row) +
        mode7_rounded_product(d, clipped_v) + cy * 256;
    *start_x = (uint32_t)(origin_x + a * first_x);
    *start_y = (uint32_t)(origin_y + c * first_x);
    *step_x = PPU_m7xFlip(ppu) ? -a : a;
    *step_y = PPU_m7xFlip(ppu) ? -c : c;
}

static void mode7_sample_coordinates(Ppu *ppu, int x, int sample_y,
        uint32_t *source_x, uint32_t *source_y) {
    PpuMode7SampleCache *cache = &ppu->mode7SampleCache;
    if (!cache->valid || cache->sample_y != sample_y) {
        mode7_line_transform(ppu, sample_y, &cache->source_x,
                             &cache->source_y, &cache->step_x,
                             &cache->step_y);
        cache->screen_x = 0;
        cache->sample_y = sample_y;
        cache->valid = true;
    }
    if (x == cache->screen_x + 1) {
        cache->source_x += (uint32_t)cache->step_x;
        cache->source_y += (uint32_t)cache->step_y;
    } else if (x != cache->screen_x) {
        uint32_t start_x, start_y;
        int step_x, step_y;
        mode7_line_transform(ppu, sample_y, &start_x, &start_y,
                             &step_x, &step_y);
        cache->source_x = start_x + (uint32_t)(step_x * x);
        cache->source_y = start_y + (uint32_t)(step_y * x);
        cache->step_x = step_x;
        cache->step_y = step_y;
    }
    cache->screen_x = x;
    *source_x = cache->source_x;
    *source_y = cache->source_y;
}

static unsigned mode7_texel(const Ppu *ppu, uint32_t px, uint32_t py) {
    int tile;
    if (PPU_m7largeField(ppu) && (px | py) > UINT32_C(0x3ffff)) {
        if (!PPU_m7charFill(ppu)) return 0;
        tile = 0;
    } else {
        tile = ppu->vram[
            (((py >> 11) & 0x7fu) * 128u + ((px >> 11) & 0x7fu)) &
            0x7fffu] & 0xff;
    }
    return ppu->vram[
        (tile * 64 + ((py >> 8) & 7u) * 8u + ((px >> 8) & 7u)) &
        0x7fffu] >> 8;
}

static bool sample_mode7(Ppu *ppu, int layer, int x, int y, SrPpuPixel *out) {
    /* TM/TS bits do not create absent Mode 7 backgrounds. This also prevents
     * observational captures from exporting the affine map as BG3/BG4. */
    if (layer > 1 || (layer == 1 && !PPU_m7extBg(ppu))) return false;
    uint32_t px, py;
    mode7_sample_coordinates(ppu, x, y, &px, &py);
    unsigned pixel = mode7_texel(ppu, px, py);
    if (pixel == 0) return false;
    out->valid = true; out->color = ppu->cgram[pixel]; out->layer = (uint8_t)layer;
    out->priority = layer == 1 ? (pixel >> 7) : 0;
    out->rank = layer_rank(ppu, layer, out->priority);
    out->palette = (uint8_t)pixel; out->band = 0xffu;
    return true;
}

static void sample_bg_vram_tile(Ppu *ppu, int layer, int source_x,
                                int sample_y, uint16_t *entry,
                                int *in_x, int *in_y) {
    int world_x, world_y;
    int tile_size = PPU_bigTiles(ppu, layer) ? 16 : 8;
    int map_x, map_y;
    bg_vram_world_position(
        ppu, layer, source_x, sample_y, &world_x, &world_y);
    map_x = floor_div_size(world_x, tile_size);
    map_y = floor_div_size(world_y, tile_size);
    *in_x = world_x - map_x * tile_size;
    *in_y = world_y - map_y * tile_size;
    *entry = ppu->vram[bg_tilemap_address(ppu, layer, map_x, map_y)];
}

static bool sample_bg(Ppu *ppu, int layer, int screen_x, int screen_y,
                      bool overlay_padding, SrPpuPixel *out) {
    int source_x, bpp, tile_size, map_x, map_y, in_x, in_y;
    int tile_address, pixel, palette;
    uint16_t entry;
    PpuVirtualTilemapBinding *binding;
    bool use_virtual, padding_from_authentic;
    uint8_t band = 0xffu;
    int sample_x = screen_x;
    /* The public scanline contract is one-based for BG/Mode-7 fetches even
     * though framebuffer and OBJ coordinates are zero-based. */
    int sample_y = screen_y + 1;
    if (PPU_mosaicEnabled(ppu, layer) && PPU_mosaicSize(ppu) > 1) {
        int size = PPU_mosaicSize(ppu);
        /* Mosaic groups are anchored in display space.  Quantizing after
         * scroll/policy mapping moves every group whenever HScroll changes. */
        sample_x -= ((sample_x % size) + size) % size;
        sample_y -= ((sample_y % size) + size) % size;
    }
    if (!layer_position(ppu, layer, sample_x, screen_y, overlay_padding,
                        &source_x)) return false;
    if (PPU_mode(ppu) == 7)
        return sample_mode7(ppu, layer, source_x, sample_y, out);
    bpp = bpp_for_mode(PPU_mode(ppu), layer);
    if (bpp == 0) return false;
    binding = &ppu->virtualTilemap[layer];
    /* Repeat and mirror are padding policies, not additional world spans.
     * Their source is the already-resolved authentic viewport.  A virtual
     * binding without IncludeAuthentic owns raw offscreen world coordinates,
     * but must not be consulted after a padding policy has remapped a margin
     * coordinate back into [0,255].  The legacy scanline contract makes this
     * ordering explicit by rendering the authentic layer first and copying
     * from it; preserve that ownership in the direct sampler. */
    {
        PpuWidescreenLayerPolicy policy =
            PpuResolveWidescreenLayerPolicy(ppu, (uint8_t)layer, screen_y);
        padding_from_authentic =
            (screen_x < 0 || screen_x >= kPpuXPixels) &&
            screen_y >= 0 && screen_y < kPpuYPixels &&
            (binding->flags & kPpuVirtualTilemapFlag_IncludeAuthentic) == 0u &&
            (policy.fill == kPpuWidescreenBandFill_Mirror ||
             policy.fill == kPpuWidescreenBandFill_Repeat);
    }
    use_virtual = PPU_mode(ppu) == 1 && binding->lookup != NULL &&
        !padding_from_authentic &&
        (screen_x < 0 || screen_x >= kPpuXPixels || screen_y < 0 ||
         screen_y >= kPpuYPixels ||
         (binding->flags & kPpuVirtualTilemapFlag_IncludeAuthentic) != 0u);
    if (use_virtual) {
        PpuVirtualSampleCache *cache = &ppu->virtualSampleCache[layer];
        PpuVirtualTilemapLookupResult result;
        bool cache_enabled =
            (ppu->renderFlags &
             kPpuRenderFlags_ReferencePixelRenderer) == 0u;
        int world_x = binding->camera_x + source_x +
            wrapped_delta10(ppu->hScroll[layer], binding->hscroll_anchor);
        /* Synthetic vertical rows continue through the virtual world just as
         * VRAM-backed tilemap rows do.  Clamping here held the first/last
         * authentic tile row across the diorama apron, producing visibly
         * stretched tiles instead of letting finite-world extents cut the
         * layer off at its authored boundary. */
        int world_y = binding->camera_y + sample_y +
            wrapped_delta10(ppu->vScroll[layer], binding->vscroll_anchor);
        map_x = floor_div8(world_x); map_y = floor_div8(world_y);
        in_x = world_x - map_x * 8; in_y = world_y - map_y * 8;
        if (cache_enabled && cache->valid &&
            cache->tile_x == map_x && cache->tile_y == map_y) {
            result = cache->result;
            entry = cache->entry;
            band = cache->band;
        } else {
            result = binding->lookup(
                binding->context, map_x, map_y, &entry);
            if (cache_enabled) {
                cache->tile_x = map_x;
                cache->tile_y = map_y;
                cache->result = (uint8_t)result;
                cache->valid = true;
            }
            if (result == kPpuVirtualTilemapLookup_Found &&
                binding->band_lookup != NULL)
                (void)binding->band_lookup(
                    binding->context, map_x, map_y, entry, &band);
            if (cache_enabled) {
                cache->entry = entry;
                cache->band = band;
            }
        }
        if (result == kPpuVirtualTilemapLookup_Transparent)
            return false;
        if (result == kPpuVirtualTilemapLookup_FallbackAuthentic) {
            sample_bg_vram_tile(
                ppu, layer, source_x, sample_y, &entry, &in_x, &in_y);
            band = 0xffu;
        } else if (result != kPpuVirtualTilemapLookup_Found) {
            return false;
        }
    } else {
        sample_bg_vram_tile(
            ppu, layer, source_x, sample_y, &entry, &in_x, &in_y);
    }
    tile_size = PPU_bigTiles(ppu, layer) ? 16 : 8;
    if ((entry & 0x4000u) != 0u) in_x = tile_size - 1 - in_x;
    if ((entry & 0x8000u) != 0u) in_y = tile_size - 1 - in_y;
    tile_address = PPU_bgTileAdr(ppu, layer);
    pixel = tile_pixel(ppu, tile_address,
        (entry & 0x3ffu) + (in_x >> 3) + ((in_y >> 3) << 4),
        in_y & 7, in_x & 7, bpp);
    if (pixel == 0) return false;
    if (bpp == 2) palette = (PPU_mode(ppu) == 0 ? layer * 32 : 0) +
                            ((entry >> 10) & 7u) * 4 + pixel;
    else if (bpp == 4) palette = ((entry >> 10) & 7u) * 16 + pixel;
    else palette = pixel;
    out->valid = true; out->color = ppu->cgram[palette & 0xff];
    out->rank = layer_rank(ppu, layer, (entry >> 13) & 1u);
    out->layer = (uint8_t)layer; out->priority = (entry >> 13) & 1u;
    out->palette = (uint8_t)palette; out->band = band;
    return true;
}

static bool slot_in_range(unsigned slot, unsigned first, unsigned count) {
    return count != 0u && slot >= first && slot < first + count;
}

/* Pure-C bit iteration keeps OBJ scanout portable while allowing compilers to
 * lower this recognized de-Bruijn form to their target's count-zero primitive. */
#if SNESRECOMP_PPU_BIT_WORD_BITS == 64
static unsigned lowest_set_bit_index(uint64_t value) {
    static const uint8_t indices[64] = {
         0,  1, 48,  2, 57, 49, 28,  3,
        61, 58, 50, 42, 38, 29, 17,  4,
        62, 55, 59, 36, 53, 51, 43, 22,
        45, 39, 33, 30, 24, 18, 12,  5,
        63, 47, 56, 27, 60, 41, 37, 16,
        54, 35, 52, 21, 44, 32, 23, 11,
        46, 26, 40, 15, 34, 20, 31, 10,
        25, 14, 19,  9, 13,  8,  7,  6
    };
    uint64_t isolated = value & (UINT64_C(0) - value);
    return indices[(isolated * UINT64_C(0x03f79d71b4cb0a89)) >> 58];
}
#else
static unsigned lowest_set_bit_index(uint32_t value) {
    static const uint8_t indices[32] = {
         0,  1, 28,  2, 29, 14, 24,  3,
        30, 22, 20, 15, 25, 17,  4,  8,
        31, 27, 13, 23, 21, 19, 16,  7,
        26, 12, 18,  6, 11,  5, 10,  9
    };
    uint32_t isolated = value & (0u - value);
    return indices[(isolated * UINT32_C(0x077cb531)) >> 27];
}
#endif

static unsigned append_obj_slots(PpuBitWord mask, unsigned base,
                                 uint8_t *slots, unsigned count) {
    while (mask != 0u) {
        unsigned bit = lowest_set_bit_index(mask);
        slots[count++] = (uint8_t)(base + bit);
        mask &= mask - 1u;
    }
    return count;
}

/* Handoff is bounded to the same rectangle whose pixels are captured. Native
 * evaluation still establishes the eligible sprites/slivers before filtering,
 * so removing a presentation owner cannot admit sprites dropped by hardware. */
static bool obj_handoff_on_line(const Ppu *ppu, int y) {
    const PpuObjRangeCapture *range = &ppu->objRangeCapture;
    return range->handoff && range->count && range->pixels &&
        y >= range->y0 && y < range->y1;
}

static bool obj_handoff_at(const Ppu *ppu, int x, unsigned slot) {
    const PpuObjRangeCapture *range = &ppu->objRangeCapture;
    return x >= range->x0 && x < range->x1 &&
        slot_in_range(slot, range->first, range->count);
}

static void build_obj_sample_cache(Ppu *ppu, PpuObjSampleCache *cache,
                                   int screen_y, int x_offset,
                                   int include_first, int include_count,
                                   int exclude_first, int exclude_count, bool handoff) {
    unsigned start = (ppu->oamaddh & 0x80u) != 0u
        ? ppu->oamaddl >> 1 : 0u;
    const PpuBitWord *eligible = obj_scanline_masks(ppu, screen_y);
    uint8_t ordered_slots[128];
    unsigned slot_count = 0u;
    bool margin = screen_y < 0 || screen_y >= kPpuYPixels;
    memset(cache->pixels.data, 0, sizeof(cache->pixels.data));
    memset(cache->opaque, 0, sizeof(cache->opaque));
    cache->opaque_left = kPpuXPixels + kPpuExtraLeftRight;
    cache->opaque_right = -kPpuExtraLeftRight;
    if (eligible == NULL) goto finish;
#if SNESRECOMP_PPU_BIT_WORD_BITS == 64
    if (start < 64u) {
        slot_count = append_obj_slots(
            eligible[0] & (~UINT64_C(0) << start), 0u,
            ordered_slots, slot_count);
        slot_count = append_obj_slots(
            eligible[1], 64u, ordered_slots, slot_count);
        if (start != 0u)
            slot_count = append_obj_slots(
                eligible[0] & ((UINT64_C(1) << start) - 1u), 0u,
                ordered_slots, slot_count);
    } else {
        unsigned offset = start - 64u;
        slot_count = append_obj_slots(
            eligible[1] & (~UINT64_C(0) << offset), 64u,
            ordered_slots, slot_count);
        slot_count = append_obj_slots(
            eligible[0], 0u, ordered_slots, slot_count);
        if (offset != 0u)
            slot_count = append_obj_slots(
                eligible[1] & ((UINT64_C(1) << offset) - 1u), 64u,
                ordered_slots, slot_count);
    }
#else
    {
        unsigned start_word = start / kPpuBitWordBits;
        unsigned start_bit = start % kPpuBitWordBits;
        PpuBitWord at_or_above = eligible[start_word] &
            ((PpuBitWord)~(PpuBitWord)0u << start_bit);
        slot_count = append_obj_slots(
            at_or_above, start_word * kPpuBitWordBits,
            ordered_slots, slot_count);
        for (unsigned step = 1u; step < kPpuObjMaskWords; ++step) {
            unsigned word = (start_word + step) & (kPpuObjMaskWords - 1u);
            slot_count = append_obj_slots(
                eligible[word], word * kPpuBitWordBits,
                ordered_slots, slot_count);
        }
        if (start_bit != 0u) {
            PpuBitWord below = eligible[start_word] &
                (((PpuBitWord)1u << start_bit) - 1u);
            slot_count = append_obj_slots(
                below, start_word * kPpuBitWordBits,
                ordered_slots, slot_count);
        }
    }
#endif
    for (unsigned step = 0; step < slot_count; ++step) {
        unsigned slot = ordered_slots[step];
        PpuObjPart part;
        uint8_t rank;
        int palette_base, local_y, tile_y, tile_row;
        int tile_columns, tile_address, base_tile;
        bool hflip;
        if (include_count > 0 &&
            !slot_in_range(slot, (unsigned)include_first,
                           (unsigned)include_count)) continue;
        if (exclude_count > 0 &&
            slot_in_range(slot, (unsigned)exclude_first,
                          (unsigned)exclude_count)) continue;
        if (margin && !ppu->objPosValid[slot]) continue;
        if (!PpuResolveObjSlot(ppu, (uint8_t)slot, &part)) continue;
        if (ppu->objCameraRelative[slot]) part.x += x_offset;
        rank = layer_rank(ppu, 4, (part.tile_attr >> 12) & 3u);
        palette_base = 0x80 + ((part.tile_attr >> 9) & 7u) * 16;
        local_y = screen_y - part.y;
        if ((part.tile_attr & 0x8000u) != 0u)
            local_y = part.size - 1 - local_y;
        tile_y = local_y >> 3;
        tile_row = local_y & 7;
        tile_columns = part.size >> 3;
        tile_address = (part.tile_attr & 0x100u) != 0u ?
            ((ppu->obsel & 7u) << 13) + (((ppu->obsel & 0x18u) + 8u) << 9) :
            ((ppu->obsel & 7u) << 13);
        base_tile = part.tile_attr & 0xff;
        hflip = (part.tile_attr & 0x4000u) != 0u;
        for (int output_tile = 0; output_tile < tile_columns; ++output_tile) {
            int source_tile = hflip ? tile_columns - 1 - output_tile
                                    : output_tile;
            int tile = (((base_tile >> 4) + tile_y) << 4) |
                       (((base_tile & 15) + source_tile) & 15);
            uint32_t decoded = decoded_4bpp_row(
                ppu, tile_address + tile * 16 + tile_row);
            int output_x = part.x + output_tile * 8;
            for (int tile_x = 0; tile_x < 8; ++tile_x) {
                int x = output_x + tile_x;
                if (handoff && obj_handoff_at(ppu, x, slot)) continue;
                int source_x = hflip ? 7 - tile_x : tile_x;
                int pixel, index;
                PpuZbufType current;
                if (x < -kPpuExtraLeftRight ||
                    x >= kPpuXPixels + kPpuExtraLeftRight) continue;
                pixel = (decoded >> (source_x * 4)) & 15u;
                if (pixel == 0) continue;
                index = x + kPpuExtraLeftRight;
                current = cache->pixels.data[index];
                if ((current & 0xffu) == 0u || rank > (current >> 8)) {
                    if (x < cache->opaque_left) cache->opaque_left = (int16_t)x;
                    if (x >= cache->opaque_right) cache->opaque_right = (int16_t)(x + 1);
                    cache->slots[index] = (uint8_t)slot;
                    cache->pixels.data[index] = (PpuZbufType)(
                        ((PpuZbufType)rank << 8) | (palette_base + pixel));
                    if ((unsigned)x < kPpuXPixels)
                        cache->opaque[(unsigned)x / kPpuBitWordBits] |=
                            (PpuBitWord)1u <<
                            ((unsigned)x % kPpuBitWordBits);
                }
            }
        }
    }
finish:
    cache->screen_y = (int16_t)screen_y;
    cache->x_offset = (int16_t)x_offset;
    cache->include_first = (uint8_t)include_first;
    cache->include_count = (uint8_t)include_count;
    cache->exclude_first = (uint8_t)exclude_first;
    cache->exclude_count = (uint8_t)exclude_count;
    cache->handoff = handoff;
    cache->valid = true;
}

static PpuObjSampleCache *get_obj_sample_cache_internal(Ppu *ppu, int screen_y,
        int x_offset, int include_first, int include_count,
        int exclude_first, int exclude_count, bool handoff) {
    handoff = handoff && obj_handoff_on_line(ppu, screen_y);
    PpuObjSampleCache *cache = NULL;
    for (int slot = 0; slot < kPpuObjSampleCacheCount; ++slot) {
        PpuObjSampleCache *candidate = &ppu->objSampleCache[slot];
        if (candidate->valid && candidate->screen_y == screen_y &&
            candidate->x_offset == x_offset &&
            candidate->include_first == include_first &&
            candidate->include_count == include_count &&
            candidate->exclude_first == exclude_first &&
            candidate->exclude_count == exclude_count &&
            candidate->handoff == handoff) {
            cache = candidate;
            break;
        }
        if (!candidate->valid && cache == NULL) cache = candidate;
    }
    if (cache != NULL && !cache->valid)
        build_obj_sample_cache(ppu, cache, screen_y, x_offset,
                               include_first, include_count,
                               exclude_first, exclude_count, handoff);
    return cache;
}

static PpuObjSampleCache *get_obj_sample_cache(Ppu *ppu, int y, int offset,
        int first, int count, int exclude_first, int exclude_count) {
    return get_obj_sample_cache_internal(ppu, y, offset, first, count,
        exclude_first, exclude_count, false);
}

static PpuObjSampleCache *get_scene_obj_sample_cache(Ppu *ppu, int y, int offset,
        int first, int count, int exclude_first, int exclude_count) {
    return get_obj_sample_cache_internal(ppu, y, offset, first, count,
        exclude_first, exclude_count, true);
}

static bool sample_obj_cached(Ppu *ppu, int screen_x, int screen_y,
        int x_offset, int include_first, int include_count,
        int exclude_first, int exclude_count, bool handoff,
        SrPpuPixel *out, bool *handled) {
    PpuObjSampleCache *cache;
    int index = screen_x + kPpuExtraLeftRight;
    *handled = true;
    if (index < 0 || index >= kPpuBufWidth) return false;
    cache = get_obj_sample_cache_internal(ppu, screen_y, x_offset,
                                 include_first, include_count,
                                 exclude_first, exclude_count, handoff);
    if (cache == NULL) {
        *handled = false;
        return false;
    }
    {
        PpuZbufType encoded = cache->pixels.data[index];
        int palette_index = encoded & 0xffu;
        uint8_t rank = (uint8_t)(encoded >> 8);
        if (palette_index == 0) return false;
        memset(out, 0, sizeof(*out));
        out->valid = true;
        out->color = ppu->cgram[palette_index];
        out->rank = rank;
        out->layer = 4u;
        out->palette = (uint8_t)((palette_index - 0x80) >> 4);
        out->band = 0xffu;
        for (uint8_t priority = 0; priority < 4u; ++priority) {
            if (layer_rank(ppu, 4, priority) == rank) {
                out->priority = priority;
                break;
            }
        }
        return true;
    }
}

static bool sample_obj_filtered_internal(Ppu *ppu, int screen_x, int screen_y,
        int x_offset, int include_first, int include_count,
        int exclude_first, int exclude_count, bool handoff, SrPpuPixel *out,
        int *out_slot) {
    unsigned start = (ppu->oamaddh & 0x80u) != 0u ? ppu->oamaddl >> 1 : 0u;
    bool margin = screen_y < 0 || screen_y >= kPpuYPixels;
    memset(out, 0, sizeof(*out));
    handoff = handoff && obj_handoff_on_line(ppu, screen_y);
    /* A capture of OAM 0..127 is the complete OBJ source, not a filtered
     * source.  Canonicalize it before selecting the sampler so full-scene
     * layer capture shares the scanline cache with ordinary composition.
     * Leaving it spelled as a range turned the same 128-slot walk into an
     * inner-pixel loop in diorama/action mode. */
    if ((ppu->renderFlags &
         kPpuRenderFlags_ReferencePixelRenderer) == 0u &&
        include_first == 0 && include_count == 128) include_count = 0;
    /* Conversely, removing OAM 0..127 is an empty source.  Do not prove that
     * by walking all 128 slots once for every destination pixel. */
    if ((ppu->renderFlags &
         kPpuRenderFlags_ReferencePixelRenderer) == 0u &&
        exclude_first == 0 && exclude_count == 128) return false;
    if (out_slot == NULL &&
        (ppu->renderFlags & kPpuRenderFlags_ReferencePixelRenderer) == 0u) {
        bool handled;
        bool found = sample_obj_cached(
            ppu, screen_x, screen_y, x_offset,
            include_first, include_count, exclude_first, exclude_count, handoff,
            out, &handled);
        if (handled) return found;
    }
    for (unsigned step = 0; step < 128u; ++step) {
        unsigned slot = (start + step) & 127u;
        if (handoff && obj_handoff_at(ppu, screen_x, slot)) continue;
        PpuObjPart part;
        int pixel, palette;
        uint8_t rank;
        if (include_count > 0 &&
            !slot_in_range(slot, (unsigned)include_first,
                           (unsigned)include_count)) continue;
        if (exclude_count > 0 &&
            slot_in_range(slot, (unsigned)exclude_first,
                          (unsigned)exclude_count)) continue;
        if (margin && !ppu->objPosValid[slot]) continue;
        if (!PpuResolveObjSlot(ppu, (uint8_t)slot, &part)) continue;
        if (ppu->objCameraRelative[slot]) part.x += x_offset;
        pixel = obj_pixel(ppu, &part, screen_x, screen_y);
        if (pixel == 0) continue;
        rank = layer_rank(ppu, 4, (part.tile_attr >> 12) & 3u);
        if (out->valid && rank <= out->rank) continue;
        palette = 0x80 + ((part.tile_attr >> 9) & 7u) * 16 + pixel;
        out->valid = true; out->color = ppu->cgram[palette & 0xff];
        out->rank = rank; out->layer = 4u;
        out->priority = (part.tile_attr >> 12) & 3u;
        out->palette = (part.tile_attr >> 9) & 7u; out->band = 0xffu;
        if (out_slot != NULL) *out_slot = (int)slot;
    }
    return out->valid;
}

static bool sample_obj_filtered(Ppu *ppu, int x, int y, int offset,
        int first, int count, int exclude_first, int exclude_count,
        SrPpuPixel *out, int *slot) {
    return sample_obj_filtered_internal(ppu, x, y, offset, first, count,
        exclude_first, exclude_count, false, out, slot);
}

static bool sample_scene_obj_filtered(Ppu *ppu, int x, int y, int offset,
        int first, int count, int exclude_first, int exclude_count,
        SrPpuPixel *out, int *slot) {
    return sample_obj_filtered_internal(ppu, x, y, offset, first, count,
        exclude_first, exclude_count, true, out, slot);
}

static bool capture_active(const PpuOverlayCapture *capture, int x, int y) {
    return capture->x1 > capture->x0 && capture->y1 > capture->y0 &&
           x >= capture->x0 && x < capture->x1 &&
           y >= capture->y0 && y < capture->y1;
}

/* Capture removal must fail open when the host has no destination surface.
 * Pure-headless builds intentionally create no presentation textures, but the
 * game-side policy can still describe its ordinary HUD split.  Treating that
 * unbound policy as destructive would erase the source without exporting it. */
static bool capture_surface_bound(const Ppu *ppu, int source) {
    return ppu->overlayRenderBuffer[source] != NULL &&
           ppu->overlayRenderPitch[source] != 0u;
}

/* The main-screen winner mask is observable only through a bound capture
 * surface. Ordinary scanout binds none, so filling it for every pixel of every
 * scanline is work nothing can read. */
static bool capture_masks_wanted(const Ppu *ppu) {
    for (int source = 0; source < kPpuOverlaySource_Count; ++source)
        if (capture_surface_bound(ppu, source)) return true;
    return (ppu->objRangeCapture.pixels != NULL &&
            ppu->objRangeCapture.count != 0u) ||
           (ppu->objWinnerCapture.pixels != NULL &&
            ppu->objWinnerCapture.count != 0u);
}

static uint32_t *background_packet_row(Ppu *ppu, unsigned source, int screen_y) {
    if (!ppu->backgroundPacket || source >= 2) return NULL;
    const int y = overlay_row(&ppu->overlayCaptures[source], screen_y);
    if (y < 0 || y >= (int)ppu->backgroundPacket->words[1]) return NULL;
    const unsigned row = SrPpuBgPacket_Row(source, (unsigned)y);
    if (!ppu->backgroundPacket->words[SR_PPU_BG_PACKET_HEADER_WORDS +
            row * SR_PPU_BG_PACKET_ROW_WORDS]) return NULL;
    const uint32_t offset = ppu->backgroundPacket->words[SR_PPU_BG_PACKET_HEADER_WORDS +
        row * SR_PPU_BG_PACKET_ROW_WORDS + 7];
    return offset ? ppu->backgroundPacket->words + offset : NULL;
}

static void background_packet_write(uint32_t *row, unsigned x,
        unsigned band, unsigned code) {
    const unsigned shift = band * 9;
    row[x] = (row[x] & ~(511u << shift)) | (code << shift);
}

static bool background_packet_palette(Ppu *ppu, unsigned source, unsigned y, unsigned flags) {
    SrPpuBgPacket *packet = ppu->backgroundPacket;
    const uint32_t key = PPU_brightness(ppu) | ((uint32_t)ppu->fixedColor << 4) | (flags << 20);
    if (packet->last_palette[source] && ppu->backgroundPaletteKey[source] == key &&
        !memcmp(ppu->backgroundPaletteCgram[source], ppu->cgram, sizeof(ppu->cgram))) {
        SrPpuBgPacket_Meta(packet, source, y)[6] = packet->last_palette[source];
        return true;
    }
    uint32_t colors[256];
    const unsigned alpha = flags & kPpuOverlayFlag_MarkBgHalfAdd ? 0x80000000u : 0xff000000u;
    for (unsigned i = 0; i < 256; ++i) {
        const uint16_t color = flags & kPpuOverlayFlag_ApplyBgFixedColorSubtract
            ? color_math(ppu->cgram[i], ppu->fixedColor, true, false) : ppu->cgram[i];
        colors[i] = color_rgb(ppu, color) | alpha;
    }
    if (!SrPpuBgPacket_SetPalette(packet, source, y, colors)) return false;
    ppu->backgroundPaletteKey[source] = key;
    memcpy(ppu->backgroundPaletteCgram[source], ppu->cgram, sizeof(ppu->cgram));
    return true;
}

static void background_packet_begin_row(Ppu *ppu, unsigned source, int screen_y, bool defer) {
    SrPpuBgPacket *packet = ppu->backgroundPacket;
    if (!packet || source >= 2) return;
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    const int y = overlay_row(capture, screen_y);
    if (y < 0 || y >= (int)packet->words[1] || y >= SR_PPU_BG_PACKET_HEIGHT) return;
    const unsigned row = SrPpuBgPacket_Row(source, (unsigned)y);
    uint32_t *meta = packet->words + SR_PPU_BG_PACKET_HEADER_WORDS +
        row * SR_PPU_BG_PACKET_ROW_WORDS;
    const unsigned allowed = kPpuOverlayFlag_RemoveFromGame |
        kPpuOverlayFlag_MarkBgHalfAdd | kPpuOverlayFlag_ApplyBgFixedColorSubtract |
        ((packet->request_flags & SR_PPU_BG_PACKET_FULL_ADD) ? kPpuOverlayFlag_MarkFullAddSubscreen : 0);
    if ((capture->flags & ~allowed) || PPU_mode(ppu) != 1 ||
        packet->words[0] > SR_PPU_BG_PACKET_WIDTH ||
        ppu->overlayRenderPitch[source] / 4 != packet->words[0] ||
        ppu->overlayRenderBands[source][2] != NULL ||
        capture->y0 != -(int)ppu->extraTopCur) return;
    const int origin = surface_origin_x(ppu, ppu->overlayRenderPitch[source]);
    const int left = origin + capture->x0, right = origin + capture->x1;
    if (left < 0 || right < left || right > (int)packet->words[0]) return;
    const bool tiles = defer && (packet->request_flags & SR_PPU_BG_PACKET_TILES);
    /* Reflected margins reverse the tile phase at the authentic-frame edge.
     * Use the existing aligned bitplane cells for those rows; repeating a
     * 256-pixel page preserves the compact native eight-pixel alignment. */
    const bool mirror = tiles && !ppu->virtualTilemap[source].lookup &&
        !PPU_bigTiles(ppu, source) &&
        (!PPU_mosaicEnabled(ppu, source) || PPU_mosaicSize(ppu) == 1) &&
        PpuResolveWidescreenLayerPolicy(ppu, source, screen_y).fill == kPpuWidescreenBandFill_Mirror;
    const unsigned format = !tiles ? 1u : mirror ? 2u :
        (ppu->captureTiles[source].lookup || ppu->captureTiles[source].apron ? 4u : 3u);
    if (meta[0] != format) meta[4] = meta[5] = meta[7] = 0;
    meta[0] = format;
    meta[1] = screen_y >= capture->y0 && screen_y < capture->y1
        ? PpuOverlayTransparentFillColor(ppu, source) : 0;
    meta[2] = (unsigned)left; meta[3] = (unsigned)right;
    packet->words[2] |= 1u << source;
    if (!background_packet_palette(ppu, source, (unsigned)y, capture->flags) ||
        !SrPpuBgPacket_AllocatePixels(packet, source, (unsigned)y)) meta[0] = 0;
}

static void clear_overlay_row(Ppu *ppu, int source, int screen_y, bool defer) {
    PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    bool active = capture->x1 > capture->x0 && capture->y1 > capture->y0;
    bool last_line =
        screen_y == kPpuYPixels - 1 + ppu->extraBottomCur;
    int row;
    uint32_t fill;
    if (ppu->overlayRenderBuffer[source] == NULL ||
        (!active && !ppu->overlayRenderMaybeDirty[source])) return;
    /* Validation clears CPU pixels alongside an already allocated tile row.
     * Reinitializing that row as indexed data would discard its offsets and
     * allocate twice, exhausting the packet arena in extended captures. */
    if (defer || source >= 2 || !(ppu->backgroundTileSources & (1u << source)))
        background_packet_begin_row(ppu, (unsigned)source, screen_y, defer);
    row = overlay_row(capture, screen_y);
    if (last_line) ppu->overlayRenderMaybeDirty[source] = active;
    if (row < 0 || row >= kPpuBufHeight) return;
    if (defer && source < 2 && active && screen_y >= capture->y0 && screen_y < capture->y1 &&
        ppu->backgroundPacket && (ppu->backgroundPacket->request_flags & SR_PPU_BG_PACKET_TILES)) {
        ppu->backgroundDeferredClear |= (uint8_t)(1u << source);
        return;
    }
    ppu->backgroundDeferredClear &= (uint8_t)~(1u << source);
    const bool precleared = source == kPpuOverlaySource_Obj &&
        ppu->objOverlayClearBindingGeneration != 0 &&
        ppu->objOverlayClearBindingGeneration == ppu->surfaceBindingGeneration &&
        ppu->objOverlayPrecleared[row];
    if (source == kPpuOverlaySource_Obj) ppu->objOverlayPrecleared[row] = 0;
    if (!precleared) {
        memset(ppu->overlayRenderBuffer[source] +
               (size_t)row * ppu->overlayRenderPitch[source], 0,
               ppu->overlayRenderPitch[source]);
        for (int band = 0; band < 3; ++band) if (ppu->overlayRenderBands[source][band])
            memset(ppu->overlayRenderBands[source][band] +
                   (size_t)row * ppu->overlayRenderPitch[source], 0,
                   ppu->overlayRenderPitch[source]);
        if (source == kPpuOverlaySource_Obj)
            for (unsigned band = 0; band < 4; ++band)
                if (ppu->objAttributes.pixels[band] &&
                    ((uint64_t)row+1)*ppu->overlayRenderPitch[source] <= ppu->objAttributes.pixel_byte_size[band])
                    memset(ppu->objAttributes.pixels[band] +
                        (size_t)row * ppu->overlayRenderPitch[source], 0,
                        ppu->overlayRenderPitch[source]);
    }
    if (screen_y < capture->y0 || screen_y >= capture->y1) return;
    fill = (capture->flags & (kPpuOverlayFlag_MarkMainScreenWinner |
                              kPpuOverlayFlag_MarkOwningScreenWinner |
                              kPpuOverlayFlag_MarkVisibleMainWinner)) != 0u
        ? 0xff000000u
        : PpuOverlayTransparentFillColor(ppu, (PpuOverlaySource)source);
    if (fill != 0u) {
        uint32_t *pixels = (uint32_t *)(ppu->overlayRenderBuffer[source] +
            (size_t)row * ppu->overlayRenderPitch[source]);
        int origin = surface_origin_x(ppu, ppu->overlayRenderPitch[source]);
        for (int x = capture->x0; x < capture->x1; ++x) pixels[origin + x] = fill;
        if ((ppu->screenEnabled[0] & (1u << source)) != 0u ||
            (ppu->screenEnabled[1] & (1u << source)) != 0u)
            ppu->overlayRenderContentMask[source] |= 1u;
    }
}

static void write_overlay(Ppu *ppu, int source, int x, int y,
                          const SrPpuPixel *pixel, uint32_t override_color) {
    PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    uint8_t *surface;
    int band = 0, row, origin;
    uint32_t color;
    if (ppu->overlayRenderBuffer[source] == NULL ||
        !capture_active(capture, x, y)) return;
    if (source == kPpuOverlaySource_Obj) band = pixel->priority;
    else if (pixel->band != 0xffu && source < 2) {
        /* Virtual tilemap classifications are semantic presentation bands:
         * 1 is ordinary, 2 is high, and 0 is the far/background plane. */
        band = pixel->band == 1u ? 0 : pixel->band == 2u ? 1 : 2;
    }
    else if (pixel->band != 0xffu) band = pixel->band;
    else band = pixel->priority;
    surface = band > 0 && band <= 3 && ppu->overlayRenderBands[source][band - 1]
        ? ppu->overlayRenderBands[source][band - 1]
        : ppu->overlayRenderBuffer[source];
    if (surface == ppu->overlayRenderBuffer[source]) band = 0;
    row = overlay_row(capture, y);
    origin = surface_origin_x(ppu, ppu->overlayRenderPitch[source]);
    if (source < 2 && (ppu->captureTileCoverage[source][origin + x] &
                      (1u << band))) return;
    /* The reference sampler can also append mirror/repeat guard pixels after
     * native scanout. Its colour has no retained palette index, so invalidate
     * this export row instead of publishing an incomplete GPU capture. */
    if (source < 2 && background_packet_row(ppu, (unsigned)source, y))
        ppu->backgroundPacket->words[SR_PPU_BG_PACKET_HEADER_WORDS +
            SrPpuBgPacket_Row((unsigned)source, (unsigned)row) *
            SR_PPU_BG_PACKET_ROW_WORDS] = 0;
    color = override_color != 0u ? override_color : color_argb(ppu,
        (capture->flags & kPpuOverlayFlag_ApplyBgFixedColorSubtract) != 0u &&
                source < 4
            ? color_math(pixel->color, ppu->fixedColor, true, false)
            : pixel->color);
    if(source==kPpuOverlaySource_Obj && ppu->objColorTransformsActive &&
        capture->oamFirst==0 && capture->oamCount==128 && !override_color)
        color=transform_obj_color(ppu,x,y,color);
    if ((capture->flags & kPpuOverlayFlag_MarkObjColorMath) != 0u &&
        source == kPpuOverlaySource_Obj && pixel->palette >= 4u)
        color = (color & 0x00ffffffu) | 0x80000000u;
    if ((capture->flags & kPpuOverlayFlag_MarkBgHalfAdd) != 0u && source < 4)
        color = (color & 0x00ffffffu) | 0x80000000u;
    ((uint32_t *)(surface + (size_t)row * ppu->overlayRenderPitch[source]))
        [origin + x] = color;
    if (source == kPpuOverlaySource_Obj && !override_color)
        write_obj_attribute(ppu, x, y, (unsigned)band, row, origin);
    ppu->overlayRenderContentMask[source] |= (uint8_t)(1u << band);
}

static bool source_visible_on_screen(const Ppu *ppu, int source, bool sub,
                                     int x) {
    unsigned screen = sub ? 1u : 0u;
    return (ppu->screenEnabled[screen] & (1u << source)) != 0u &&
           ((ppu->screenWindowed[screen] & (1u << source)) == 0u ||
            !window_inside(ppu, source, x));
}

/* Authored capture pixels are presentation-only, but still take part in the
 * captured scene's main/sub winner selection. In particular, extending a
 * finite main-screen BG must not leave a hole in the subscreen OBJ addend.
 * Read the already decoded rows; never change the authentic source buffers. */
typedef struct CaptureEditLine {
    uint32_t *pixels[3], *packet;
    const uint8_t *coverage;
    uint8_t rank[3];
    int origin;
    bool backing;
} CaptureEditLine;

enum {
    kCaptureTileOwnedBands = 15u,
    kCaptureTileWinnerShift = 4,
    kCaptureTileOpaque = 64u,
};

static void capture_edit_line(Ppu *ppu, unsigned source, int y,
                              CaptureEditLine *line) {
    *line = (CaptureEditLine){0};
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    if (!ppu->captureTiles[source].lookup || !capture_surface_bound(ppu, source) ||
        y < capture->y0 || y >= capture->y1) return;
    const size_t pitch = ppu->overlayRenderPitch[source];
    const size_t offset = (size_t)overlay_row(capture, y) * pitch;
    line->origin = surface_origin_x(ppu, pitch);
    line->coverage = ppu->captureTileCoverage[source] + line->origin;
    line->packet = background_packet_row(ppu, source, y);
    if (ppu->backgroundTileSources & (1u << source)) line->packet = NULL;
    line->backing = PpuOverlayTransparentFillColor(ppu, (PpuOverlaySource)source) != 0;
    for (unsigned band = 0; band < 3; ++band) {
        uint8_t *pixels = band ? ppu->overlayRenderBands[source][band - 1]
                              : ppu->overlayRenderBuffer[source];
        line->pixels[band] = pixels ? (uint32_t *)(pixels + offset) : NULL;
        line->rank[band] = layer_rank(ppu, source, band == 1);
    }
}

static unsigned capture_edit_band(const CaptureEditLine *line,
                                  unsigned rank, uint8_t semantic) {
    unsigned band = semantic == 0xffu ? (rank == line->rank[1]) :
        semantic == 1u ? 0u : semantic == 2u ? 1u : 2u;
    return line->pixels[band] ? band : 0u;
}

static unsigned capture_edit_rank(const CaptureEditLine *line, int x,
                                  unsigned rank, uint8_t *semantic) {
    const unsigned coverage = line->coverage ? line->coverage[x] : 0;
    if (!coverage) return rank;
    if ((coverage & kCaptureTileOwnedBands) == kCaptureTileOwnedBands ||
        (coverage & (1u << capture_edit_band(line, rank, *semantic)))) rank = 0;
    /* The tile decoder already knows the winning owned band. Keep that small
     * tag with coverage instead of reading three RGB planes again per pixel. */
    const unsigned band = (coverage >> kCaptureTileWinnerShift) & 3u;
    if ((coverage & kCaptureTileOpaque) && line->rank[band] > rank) {
        rank = line->rank[band];
        *semantic = band == 0 ? 1u : band == 1 ? 2u : 0u;
    }
    return rank;
}

static void capture_edit_keep_addend(const CaptureEditLine *line, int x,
                                     bool keep, unsigned rank, uint8_t semantic) {
    const unsigned coverage = line->coverage ? line->coverage[x] : 0;
    if (!(coverage & kCaptureTileOpaque)) return;
    const unsigned winner = keep ? capture_edit_band(line, rank, semantic) : 3u;
    if (!line->backing) {
        /* A decoded tile or a black mask writes only one owned band when
         * there is no extra backing. Usually it already is the winner. */
        const unsigned band = (coverage >> kCaptureTileWinnerShift) & 3u;
        if (band != winner) {
            line->pixels[band][line->origin + x] = 0;
            if (line->packet) background_packet_write(line->packet,
                (unsigned)(line->origin + x), band, 0);
        }
        return;
    }
    for (unsigned band = 0; band < 3; ++band) {
        if (!(coverage & (1u << band)) || band == winner || !line->pixels[band]) continue;
        line->pixels[band][line->origin + x] = 0;
        if (line->packet) background_packet_write(line->packet,
            (unsigned)(line->origin + x), band, 0);
    }
}

static void capture_apron_line_state(Ppu *ppu, int y) {
    const int index = y + kPpuExtraTopBottom;
    if ((unsigned)index >= kPpuObjScanlineMaskRows) return;
    PpuCaptureApronLine *line = &ppu->captureApronLines[index];
    *line = (PpuCaptureApronLine){0};
    if (!ppu->captureTiles[0].apron && !ppu->captureTiles[1].apron) return;
    for (unsigned source = 0; source < kPpuOverlaySource_Count; ++source) {
        const PpuOverlayCapture *cap = &ppu->overlayCaptures[source];
        if (capture_surface_bound(ppu, source) && y >= cap->y0 && y < cap->y1 &&
            (cap->flags & kPpuOverlayFlag_MarkFullAddSubscreen))
            line->full_add |= 1u << source;
    }
    if (!line->full_add) return;
    ppu->captureApronBindingGeneration = ppu->surfaceBindingGeneration;
    line->rank_mode = (uint8_t)layer_rank_mode(ppu);
    if (PPU_forcedBlank(ppu)) return;
    line->math = PPU_mathEnabled(ppu);
    for (unsigned side = 0; side < 2; ++side) {
        /* SNES windows clamp to the native edge throughout each apron. */
        const int x = side ? kPpuXPixels : -1;
        for (unsigned source = 0; source < kPpuOverlaySource_Count; ++source) {
            if (source_visible_on_screen(ppu, source, false, x)) line->main[side] |= 1u << source;
            if (source_visible_on_screen(ppu, source, true, x)) line->sub[side] |= 1u << source;
        }
    }
}

/* Captured guard tiles and host-rasterized OBJ parts are isolated sources.
 * Full add needs one subscreen winner, just like the main capture, otherwise
 * a sprite crossing that boundary suddenly receives both its own colour and
 * the terrain behind it. Resolve after OAM first-writer ownership is complete:
 * hiding an early OBJ before that step could incorrectly expose a later OBJ.
 * This touches only the two guards, never scanout or authentic output. */
bool PpuResolveCaptureApronsWithPacket(Ppu *ppu, SrPpuBgPacket *packet) {
    if (!ppu) return false;
    if (!ppu->captureApronBindingGeneration) return true;
    if (ppu->captureApronBindingGeneration != ppu->surfaceBindingGeneration) return false;
    int base = ppu->captureTiles[0].apron ? 0 : 1;
    const PpuOverlayCapture *bounds = &ppu->overlayCaptures[base];
    const int apron = ppu->captureTiles[base].apron;
    if (!apron) return true;
    const int width = (int)(ppu->overlayRenderPitch[base] / sizeof(uint32_t));
    const int origin = surface_origin_x(ppu, ppu->overlayRenderPitch[base]);
    if (packet &&
        (!SrPpuBgPacket_Valid(packet) || packet->words[0] != (unsigned)width ||
         packet->words[1] < (unsigned)overlay_row(bounds, bounds->y1))) return false;
    if (apron > kPpuObjApron || width > kPpuSurfaceWidth ||
        bounds->x0 < -ppu->extraLeftRight || bounds->x1 > kPpuXPixels + ppu->extraLeftRight ||
        bounds->x1 <= bounds->x0 || bounds->x0 - apron + origin < 0 ||
        bounds->x1 + apron + origin > width) return false;

    /* Guard providers support BG1/BG2; OBJ is supplied by the host. Validate
     * all participating storage before changing anything. HUD captures may
     * have independent geometry and do not contribute guard pixels. */
    const unsigned sources[] = {kPpuOverlaySource_Bg1, kPpuOverlaySource_Bg2, kPpuOverlaySource_Obj};
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned source = sources[i];
        if (!capture_surface_bound(ppu, source)) continue;
        const PpuOverlayCapture *cap = &ppu->overlayCaptures[source];
        if (cap->x0 != bounds->x0 || cap->x1 != bounds->x1 ||
            cap->y0 != bounds->y0 || cap->y1 != bounds->y1 ||
            ppu->overlayRenderPitch[source] != ppu->overlayRenderPitch[base] ||
            cap->y1 <= cap->y0 || (ppu->overlayRenderHeight[source] &&
             overlay_row(cap, cap->y1 - 1) >= (int)ppu->overlayRenderHeight[source]) ||
            !ppu->overlayRenderBands[source][0] ||
            (source == kPpuOverlaySource_Obj &&
             (!ppu->overlayRenderBands[source][1] || !ppu->overlayRenderBands[source][2]))) return false;
    }
    for (int y = bounds->y0; y < bounds->y1; ++y) {
        const int line_index = y + kPpuExtraTopBottom;
        if ((unsigned)line_index >= kPpuObjScanlineMaskRows) continue;
        const PpuCaptureApronLine *line = &ppu->captureApronLines[line_index];
        if (!line->full_add) continue;
        const int row = overlay_row(bounds, y);
        if (row < 0) continue;
        uint32_t *gpu = packet ? SrPpuBgPacket_FullAddRow(packet, (unsigned)row) : NULL;
        if (gpu && gpu[0]) {
            const bool validate = (packet->request_flags & SR_PPU_BG_PACKET_VALIDATE_TILES) != 0;
            for (unsigned side = 0; side < 2; ++side) {
                const int first = origin + (side ? bounds->x1 : bounds->x0 - apron), end = first + apron;
                for (int x = first; x < end; ++x) {
                    unsigned object = 0;
                    for (unsigned band = 0; band < 4; ++band) {
                        const uint8_t *pixels = band ? ppu->overlayRenderBands[kPpuOverlaySource_Obj][band - 1]
                            : ppu->overlayRenderBuffer[kPpuOverlaySource_Obj];
                        if (pixels && ((const uint32_t *)(pixels + row * ppu->overlayRenderPitch[kPpuOverlaySource_Obj]))[x]) {
                            const unsigned key = (layer_rank_for_mode(line->rank_mode, kPpuOverlaySource_Obj, band) << 3) | kPpuOverlaySource_Obj;
                            if (key > object) object = key;
                        }
                    }
                    const unsigned main = object && (line->main[side] & 16u) ? object : 13u;
                    const unsigned sub = object && (line->sub[side] & 16u) ? object : 13u;
                    gpu[4 + x] = main | (sub << 8) | ((line->main[side] & 3u) << 16) | ((line->sub[side] & 3u) << 18);
                    if (!validate && object && (line->full_add & 16u) &&
                        (SrPpuBgPacket_FullAddWinner(packet, gpu, (unsigned)x, (unsigned)row) & 7u) != kPpuOverlaySource_Obj) {
                        for (unsigned band = 0; band < 4; ++band) {
                            uint8_t *pixels = band ? ppu->overlayRenderBands[kPpuOverlaySource_Obj][band - 1]
                                : ppu->overlayRenderBuffer[kPpuOverlaySource_Obj];
                            const size_t offset = (size_t)row * ppu->overlayRenderPitch[kPpuOverlaySource_Obj];
                            if (pixels) ((uint32_t *)(pixels + offset))[x] = 0;
                            if (ppu->objAttributes.pixels[band] && offset + ppu->overlayRenderPitch[kPpuOverlaySource_Obj] <= ppu->objAttributes.pixel_byte_size[band])
                                ((uint32_t *)(ppu->objAttributes.pixels[band] + offset))[x] = 0;
                        }
                    }
                }
            }
            if (!validate) continue;
        }
        struct Candidate {
            uint32_t *pixels, *attributes, *packet;
            uint8_t source, rank, band;
        } candidates[10];
        unsigned count = 0;
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned source = sources[i];
            if (!capture_surface_bound(ppu, source)) continue;
            /* Authentic comparison and unsupported full-add rows retain CPU
             * rasterization, but still export indexed BG pixels to the GPU.
             * Keep that export in sync with the late guard winner resolve.
             * Tile-owned rows already use the full-add state updated above. */
            uint32_t *packet_pixels = NULL;
            if (packet && source < 2) {
                const uint32_t *meta = SrPpuBgPacket_Meta(packet, source, (unsigned)row);
                if (meta[0] == 1 && meta[7]) packet_pixels = packet->words + meta[7];
            }
            for (unsigned band = 0; band < (source == kPpuOverlaySource_Obj ? 4u : 3u); ++band) {
                uint8_t *pixels = band ? ppu->overlayRenderBands[source][band - 1] : ppu->overlayRenderBuffer[source];
                if (!pixels) continue;
                const size_t offset = (size_t)row * ppu->overlayRenderPitch[source];
                uint8_t *attributes = source == kPpuOverlaySource_Obj &&
                    offset + ppu->overlayRenderPitch[source] <= ppu->objAttributes.pixel_byte_size[band]
                    ? ppu->objAttributes.pixels[band] : NULL;
                /* A presentation-only far band has ordinary BG priority. */
                const unsigned priority = source == kPpuOverlaySource_Obj ? band : band == 1;
                candidates[count++] = (struct Candidate){
                    (uint32_t *)(pixels + offset), attributes ? (uint32_t *)(attributes + offset) : NULL,
                    packet_pixels, (uint8_t)source,
                    layer_rank_for_mode(line->rank_mode, source, priority), (uint8_t)band,
                };
            }
        }
        /* Resolve front to back, so the pixel loop needs no priority lookup
         * or second sweep. Most guard bands are empty (especially OBJ); the
         * contiguous OR below lets the compiler skip them a vector at a time. */
        for (unsigned i = 1; i < count; ++i) {
            const struct Candidate candidate = candidates[i];
            unsigned j = i;
            while (j && candidates[j - 1].rank < candidate.rank) {
                candidates[j] = candidates[j - 1]; --j;
            }
            candidates[j] = candidate;
        }
        for (unsigned side = 0; side < 2; ++side) {
            const int first = origin + (side ? bounds->x1 : bounds->x0 - apron);
            const int end = first + apron;
            struct Main { uint32_t *pixels; bool math; } main[10];
            struct Sub {
                uint32_t *pixels, *attributes, *packet;
                uint8_t band;
                bool visible, clear;
            } sub[10];
            unsigned main_count = 0, sub_count = 0;
            for (unsigned i = 0; i < count; ++i) {
                const struct Candidate *c = &candidates[i];
                const unsigned bit = 1u << c->source;
                if (!((line->main[side] | line->sub[side] | line->full_add) & bit)) continue;
                uint32_t occupied = 0;
                for (int x = first; x < end; ++x) occupied |= c->pixels[x];
                if (!occupied) continue;
                if ((line->main[side] & bit) && c->rank > 1)
                    main[main_count++] = (struct Main){c->pixels, (line->math & bit) != 0};
                if ((line->sub[side] | line->full_add) & bit)
                    sub[sub_count++] = (struct Sub){c->pixels, c->attributes, c->packet, c->band,
                        (line->sub[side] & bit) && c->rank > 1, (line->full_add & bit) != 0};
            }
            for (int x = first; x < end; ++x) {
                bool math = false, found = false;
                for (unsigned i = 0; i < main_count; ++i) {
                    if (!main[i].pixels[x]) continue;
                    math = main[i].math; break;
                }
                for (unsigned i = 0; i < sub_count; ++i) {
                    const struct Sub *c = &sub[i];
                    if (!c->pixels[x]) continue;
                    if (math && c->visible && !found) { found = true; continue; }
                    if (c->clear) {
                        c->pixels[x] = 0;
                        if (c->attributes) c->attributes[x] = 0;
                        if (c->packet) background_packet_write(c->packet, (unsigned)x, c->band, 0);
                    }
                }
            }
        }
    }
    return true;
}

bool PpuResolveCaptureAprons(Ppu *ppu) {
    return PpuResolveCaptureApronsWithPacket(ppu, ppu ? ppu->backgroundPacket : NULL);
}

/* The packed capture path resolves MarkFullAddSubscreen itself (see the
 * full-add export in render_native_capture_line), so such a line no longer has
 * to be handed to the per-pixel reference sampler. Pure main-winner masks
 * use pre-removal packed sources even alongside ordinary extraction. Owning-
 * screen masks also reuse pre-removal winners; combined policies retain the
 * reference resolves. Visible main masks reuse the final packed winners after
 * extraction. */
static bool capture_needs_reference_sampler(
        const PpuOverlayCapture *capture) {
    return ((capture->flags & kPpuOverlayFlag_MarkOwningScreenWinner) != 0u &&
         capture->flags != kPpuOverlayFlag_MarkOwningScreenWinner) ||
        ((capture->flags & kPpuOverlayFlag_MarkMainScreenWinner) != 0u &&
         capture->flags != kPpuOverlayFlag_MarkMainScreenWinner) ||
        ((capture->flags & kPpuOverlayFlag_MarkVisibleMainWinner) != 0u &&
         capture->flags != kPpuOverlayFlag_MarkVisibleMainWinner);
}

static bool capture_is_deferred(const PpuOverlayCapture *capture) {
    return (capture->flags & (kPpuOverlayFlag_MarkFullAddSubscreen |
                              kPpuOverlayFlag_MarkMainScreenWinner |
                              kPpuOverlayFlag_MarkOwningScreenWinner |
                              kPpuOverlayFlag_MarkVisibleMainWinner)) != 0u;
}

static void capture_obj_sources(Ppu *ppu, int x, int y, int obj_offset) {
    PpuOverlayCapture *capture =
        &ppu->overlayCaptures[kPpuOverlaySource_Obj];
    bool owner_sub = (ppu->screenEnabled[0] & 0x10u) == 0u;
    if (ppu->objRangeCapture.count != 0u &&
        x >= ppu->objRangeCapture.x0 && x < ppu->objRangeCapture.x1 &&
        y >= ppu->objRangeCapture.y0 && y < ppu->objRangeCapture.y1) {
        SrPpuPixel pixel;
        if (sample_obj_filtered(ppu, x, y, obj_offset,
                ppu->objRangeCapture.first, ppu->objRangeCapture.count,
                0, 0, &pixel, NULL)) {
            int origin = surface_origin_x(ppu, ppu->objRangeCapture.pitch);
            uint32_t *row = (uint32_t *)(ppu->objRangeCapture.pixels +
                (size_t)y * ppu->objRangeCapture.pitch);
            row[origin + x] = color_argb(ppu, pixel.color);
        }
    }
    const PpuObjRangeCapture *winners = &ppu->objWinnerCapture;
    if (winners->count && x >= winners->x0 && x < winners->x1 &&
        y >= winners->y0 && y < winners->y1) {
        SrPpuPixel pixel;
        int slot = -1;
        if (sample_obj_filtered(ppu, x, y, obj_offset, 0, 0, 0, 0,
                                &pixel, &slot) &&
            slot >= winners->first && slot < winners->first + winners->count) {
            int origin = surface_origin_x(ppu, winners->pitch);
            uint32_t *row = (uint32_t *)(winners->pixels + (size_t)y * winners->pitch);
            row[origin + x] = color_argb(ppu, pixel.color);
        }
    }
    if (!capture_surface_bound(ppu, kPpuOverlaySource_Obj) ||
        capture->oamCount == 0u || !capture_active(capture, x, y) ||
        capture_is_deferred(capture) ||
        !source_visible_on_screen(ppu, kPpuOverlaySource_Obj, owner_sub, x))
        return;
    {
        SrPpuPixel pixel;
        if (sample_scene_obj_filtered(ppu, x, y, obj_offset,
                capture->oamFirst, capture->oamCount, 0, 0,
                &pixel, NULL))
            write_overlay(ppu, kPpuOverlaySource_Obj, x, y, &pixel, 0u);
    }
}

static SrPpuPixel resolve_screen(Ppu *ppu, int x, int y, bool sub,
        bool capture, int obj_offset, bool honor_removal,
        int excluded_source, bool exclude_relocated_obj,
        SrPpuPixel *unremoved_out, const CaptureEditLine *edits) {
    SrPpuPixel result = {ppu->cgram[0], 1u, 5u, 0u, 0u, 0xffu, true};
    SrPpuPixel unremoved = result;
    for (int layer = 0; layer < 4; ++layer) {
        SrPpuPixel pixel = {0};
        PpuOverlayCapture *cap = &ppu->overlayCaptures[layer];
        bool enabled, export_this_pass, removed;
        if (layer == excluded_source) continue;
        enabled = source_visible_on_screen(ppu, layer, sub, x);
        /* Disabled layers cannot win this screen or be exported from it.
         * Reject them before the comparatively expensive tile fetch. */
        if (!enabled) continue;
        (void)sample_bg(ppu, layer, x, y, capture, &pixel);
        if (edits && layer < 2) {
            pixel.rank = capture_edit_rank(&edits[layer], x,
                pixel.valid ? pixel.rank : 0u, &pixel.band);
            pixel.valid = pixel.rank > 1;
            pixel.layer = (uint8_t)layer;
        }
        if (!pixel.valid) continue;
        export_this_pass = enabled &&
            (!sub || (ppu->screenEnabled[0] & (1u << layer)) == 0u);
        if (capture && export_this_pass && capture_active(cap, x, y) &&
            !capture_is_deferred(cap))
            write_overlay(ppu, layer, x, y, &pixel, 0u);
        if (unremoved_out != NULL && enabled && pixel.rank > unremoved.rank)
            unremoved = pixel;
        removed = honor_removal && capture_surface_bound(ppu, layer) &&
                  capture_active(cap, x, y) &&
                  (cap->flags & kPpuOverlayFlag_RemoveFromGame) != 0u;
        if (removed) continue;
        if (pixel.rank > result.rank) result = pixel;
    }
    if (excluded_source != kPpuOverlaySource_Obj &&
        source_visible_on_screen(ppu, kPpuOverlaySource_Obj, sub, x)) {
        PpuOverlayCapture *cap =
            &ppu->overlayCaptures[kPpuOverlaySource_Obj];
        int exclude_first = 0, exclude_count = 0;
        SrPpuPixel pixel = {0};
        SrPpuPixel original_pixel = {0};
        bool original_found = false;
        if (unremoved_out != NULL) {
            original_found = sample_obj_filtered(
                ppu, x, y, obj_offset, 0, 0, 0, 0, &original_pixel, NULL);
            if (original_found && original_pixel.rank > unremoved.rank)
                unremoved = original_pixel;
        }
        if (exclude_relocated_obj && ppu->overlayObjRelocatedCount != 0u) {
            exclude_first = ppu->overlayObjRelocatedFirst;
            exclude_count = ppu->overlayObjRelocatedCount;
        } else if (honor_removal &&
                   capture_surface_bound(ppu, kPpuOverlaySource_Obj) &&
                   capture_active(cap, x, y) &&
                   (cap->flags & kPpuOverlayFlag_RemoveFromGame) != 0u) {
            exclude_first = cap->oamFirst;
            exclude_count = cap->oamCount;
        }
        if (exclude_count == 0 && !obj_handoff_on_line(ppu, y) &&
            unremoved_out != NULL) {
            pixel = original_pixel;
        } else {
            (void)sample_scene_obj_filtered(ppu, x, y, obj_offset, 0, 0,
                                      exclude_first, exclude_count,
                                      &pixel, NULL);
        }
        if (pixel.valid &&
            pixel.rank > result.rank)
            result = pixel;
    }
    if (unremoved_out != NULL) *unremoved_out = unremoved;
    return result;
}

/* Resolve the ordinary main/sub pair with one tile/OBJ sample per source.
 * The two screens usually share BG1 for color math; resolving them separately
 * needlessly repeated every address calculation and planar tile fetch. */
static void resolve_screen_pair(Ppu *ppu, int x, int y, bool capture,
        int obj_offset, bool honor_removal, bool want_sub,
        bool want_unremoved, SrPpuPixel *main_out, SrPpuPixel *sub_out,
        SrPpuPixel *unremoved_main_out, SrPpuPixel *unremoved_sub_out) {
    SrPpuPixel backdrop = {ppu->cgram[0], 1u, 5u, 0u, 0u, 0xffu, true};
    SrPpuPixel main = backdrop, sub = backdrop;
    SrPpuPixel unremoved_main = backdrop, unremoved_sub = backdrop;
    for (int layer = 0; layer < 4; ++layer) {
        PpuOverlayCapture *cap = &ppu->overlayCaptures[layer];
        SrPpuPixel pixel = {0};
        bool main_enabled = source_visible_on_screen(ppu, layer, false, x);
        bool sub_enabled = want_sub &&
            source_visible_on_screen(ppu, layer, true, x);
        bool removed;
        if ((!main_enabled && !sub_enabled) ||
            !sample_bg(ppu, layer, x, y, capture, &pixel)) continue;
        if (capture && capture_active(cap, x, y) &&
            !capture_is_deferred(cap) &&
            (main_enabled || (sub_enabled &&
                (ppu->screenEnabled[0] & (1u << layer)) == 0u)))
            write_overlay(ppu, layer, x, y, &pixel, 0u);
        if (want_unremoved) {
            if (main_enabled && pixel.rank > unremoved_main.rank)
                unremoved_main = pixel;
            if (sub_enabled && pixel.rank > unremoved_sub.rank)
                unremoved_sub = pixel;
        }
        removed = honor_removal && capture_surface_bound(ppu, layer) &&
                  capture_active(cap, x, y) &&
                  (cap->flags & kPpuOverlayFlag_RemoveFromGame) != 0u;
        if (removed) continue;
        if (main_enabled && pixel.rank > main.rank) main = pixel;
        if (sub_enabled && pixel.rank > sub.rank) sub = pixel;
    }
    {
        const int source = kPpuOverlaySource_Obj;
        PpuOverlayCapture *cap = &ppu->overlayCaptures[source];
        bool main_enabled = source_visible_on_screen(ppu, source, false, x);
        bool sub_enabled = want_sub &&
            source_visible_on_screen(ppu, source, true, x);
        SrPpuPixel original = {0}, pixel = {0};
        int exclude_first = 0, exclude_count = 0;
        if (main_enabled || sub_enabled) {
            bool found = sample_obj_filtered(ppu, x, y, obj_offset,
                                             0, 0, 0, 0, &original, NULL);
            if (found && want_unremoved) {
                if (main_enabled && original.rank > unremoved_main.rank)
                    unremoved_main = original;
                if (sub_enabled && original.rank > unremoved_sub.rank)
                    unremoved_sub = original;
            }
            if (honor_removal && capture_surface_bound(ppu, source) &&
                capture_active(cap, x, y) &&
                (cap->flags & kPpuOverlayFlag_RemoveFromGame) != 0u) {
                exclude_first = cap->oamFirst;
                exclude_count = cap->oamCount;
            }
            if (exclude_count == 0 &&
                !(honor_removal && obj_handoff_on_line(ppu, y))) {
                pixel = original;
            } else {
                (void)sample_scene_obj_filtered(ppu, x, y, obj_offset, 0, 0,
                                          exclude_first, exclude_count,
                                          &pixel, NULL);
            }
            if (pixel.valid) {
                if (main_enabled && pixel.rank > main.rank) main = pixel;
                if (sub_enabled && pixel.rank > sub.rank) sub = pixel;
            }
        }
    }
    *main_out = main;
    *sub_out = sub;
    if (want_unremoved) {
        *unremoved_main_out = unremoved_main;
        *unremoved_sub_out = unremoved_sub;
    }
}

static uint16_t final_color(Ppu *ppu, int x, const SrPpuPixel *main,
                            const SrPpuPixel *sub) {
    uint16_t color = main->color;
    bool color_window = window_inside(ppu, 5, x);
    unsigned clip = PPU_clipMode(ppu);
    unsigned prevent = PPU_preventMathMode(ppu);
    bool clipped = clip == 3u || (clip == 2u && color_window) ||
                   (clip == 1u && !color_window);
    bool prevented = prevent == 3u || (prevent == 2u && color_window) ||
                     (prevent == 1u && !color_window);
    /* Layer 5 is the backdrop, selected by CGADSUB bit 5. */
    bool eligible = main->layer <= 5u &&
                    (PPU_mathEnabled(ppu) & (1u << main->layer)) != 0u;
    if (main->layer == 4u && main->palette < 4u) eligible = false;
    if (clipped) color = 0u;
    if (eligible && !prevented) {
        bool use_sub = PPU_addSubscreen(ppu) && sub->layer != 5u;
        color = color_math(color, use_sub ? sub->color : ppu->fixedColor,
                           PPU_subtractColor(ppu),
                           PPU_halfColor(ppu) && (use_sub || !PPU_addSubscreen(ppu)));
    }
    return color;
}

/* The canvas override is presentation-only: leave both native buffers intact
 * and export a fully composited, opaque subpixel wherever the replacement
 * rectangle covers the screen. Outside it, alpha zero reveals native output.
 * This avoids erasing a whole SNES pixel at a fractional transformed edge or
 * leaking the old lettering through transparent replacement texels. */
static bool mode7_override_texel(const PpuMode7Override *art,
        uint32_t x, uint32_t y, uint32_t *color) {
    if (art->wrap) {
        x &= UINT32_C(0x3ffff);
        y &= UINT32_C(0x3ffff);
    }
    uint32_t left = (uint32_t)art->canvasX0 * 256u;
    uint32_t top = (uint32_t)art->canvasY0 * 256u;
    uint32_t width = (uint32_t)(art->canvasX1 - art->canvasX0) * 256u;
    uint32_t height = (uint32_t)(art->canvasY1 - art->canvasY0) * 256u;
    /* Unsigned subtraction also rejects negative/unwrapped coordinates. */
    x -= left;
    y -= top;
    if (x >= width || y >= height) return false;
    if (color) {
        size_t tx = (size_t)((uint64_t)x * (unsigned)art->width / width);
        size_t ty = (size_t)((uint64_t)y * (unsigned)art->height / height);
        *color = art->rgba[ty * (size_t)art->width + tx];
    }
    return true;
}

static unsigned mode7_native_component(uint16_t color, unsigned channel) {
    unsigned value = (color >> ((2u - channel) * 5u)) & 31u;
    return (value << 3) | (value >> 2);
}

/* Retain the artwork's 8-bit components, but apply the same screen/window,
 * add/subtract/half and brightness policy as native composition. */
static uint32_t mode7_override_rgb(Ppu *ppu, int x, uint32_t art,
        SrPpuPixel main, SrPpuPixel sub, bool main_hd, bool sub_hd) {
    if (!main_hd && !sub_hd)
        return color_rgb(ppu, final_color(ppu, x, &main, &sub));
    if (main_hd) { main.layer = 0u; main.palette = 0u; }
    if (sub_hd) sub.layer = 0u;
    bool inside = window_inside(ppu, 5, x);
    unsigned clip = PPU_clipMode(ppu), prevent = PPU_preventMathMode(ppu);
    bool clipped = clip == 3u || (clip == 2u && inside) || (clip == 1u && !inside);
    bool prevented = prevent == 3u || (prevent == 2u && inside) ||
                     (prevent == 1u && !inside);
    bool math = !prevented && main.layer <= 5u &&
        (PPU_mathEnabled(ppu) & (1u << main.layer)) != 0u &&
        !(main.layer == 4u && main.palette < 4u);
    bool use_sub = PPU_addSubscreen(ppu) && sub.layer != 5u;
    if (!main_hd && !(math && use_sub && sub_hd))
        return color_rgb(ppu, final_color(ppu, x, &main, &sub));
    uint32_t rgb = 0u;
    for (unsigned channel = 0; channel < 3; ++channel) {
        unsigned shift = channel * 8u;
        int value = clipped ? 0 : main_hd ? (int)((art >> shift) & 255u)
            : (int)mode7_native_component(main.color, channel);
        if (math) {
            int other = use_sub && sub_hd ? (int)((art >> shift) & 255u)
                : (int)mode7_native_component(
                    use_sub ? sub.color : ppu->fixedColor, channel);
            value += PPU_subtractColor(ppu) ? -other : other;
            if (PPU_halfColor(ppu) && (use_sub || !PPU_addSubscreen(ppu)))
                value /= 2;
        }
        value = clamp_int(value, 0, 255) * PPU_brightness(ppu) / 15;
        rgb |= (uint32_t)value << shift;
    }
    return rgb;
}

/* Filter only winning BG1 pixels. Zero marks a sprite, menu, window or
 * missing neighbor. The one-row delay lets Scale2x see the actual next
 * scanline, including its scroll and palette changes. Unchanged quadrants
 * are transparent so the original framebuffer remains authoritative. */
static void scale2x_bg1_line(Ppu *ppu, int y, int row, int origin, int width) {
    uint32_t *south = ppu->scale2xRows[row % 3];
    memset(south, 0, sizeof(ppu->scale2xRows[0]));
    if (PPU_forcedBlank(ppu) || PPU_mode(ppu) != 1 ||
        (PPU_mosaicEnabled(ppu, 0) && PPU_mosaicSize(ppu) > 1) ||
        !ppu->renderBuffer || (unsigned)row >= ppu->renderHeight) return;
    int base = surface_origin_x(ppu, ppu->renderPitch);
    const uint32_t *line = (const uint32_t *)(ppu->renderBuffer +
        (size_t)row * ppu->renderPitch);
    int left = -ppu->extraLeftCur, right = kPpuXPixels + ppu->extraRightCur;
    for (int x = left; x < right; ++x) {
        SrPpuPixel winner = resolve_screen(ppu, x, y, false, false, 0,
                                            true, -1, false, NULL, NULL);
        if (winner.layer == 0 && (unsigned)(base + x) < ppu->renderPitch / 4u)
            south[x + kPpuExtraLeftRight] = 0xff000000u | line[base + x];
    }
    if (row < 2) return;
    const uint32_t *north = ppu->scale2xRows[(row + 1) % 3];
    const uint32_t *mid = ppu->scale2xRows[(row + 2) % 3];
    uint8_t *dest = ppu->m7OverlayBuffer + (size_t)(row - 1) * 4 * ppu->m7OverlayPitch;
    for (int x = left + 1; x < right - 1; ++x) {
        int i = x + kPpuExtraLeftRight, col = origin + 4 * x;
        uint32_t n = north[i], s = south[i], w = mid[i-1], e = mid[i+1];
        if (!mid[i] || !n || !s || !w || !e || n == s || w == e ||
            col < 0 || col + 4 > width) continue;
        for (int dy = 0; dy < 4; ++dy) {
            uint32_t v = dy < 2 ? n : s;
            uint32_t *out = (uint32_t *)(dest + dy * ppu->m7OverlayPitch) + col;
            if (v == mid[i] || (v != w && v != e)) continue;
            ppu->scaledBg1Content = true;
            if (v == w) out[0] = out[1] = v;
            if (v == e) out[2] = out[3] = v;
        }
    }
}

typedef struct Mode7SubpixelOffset { uint32_t x, y; } Mode7SubpixelOffset;

/* Sample the native affine plane on a 4x4 grid and box-filter each group
 * of four samples into one of the four output quadrants. Resolve other
 * sources once per original pixel so objects and windows stay pixel aligned. */
static void hd_mode7_cell(Ppu *ppu, int x, int y, uint32_t px, uint32_t py,
        const Mode7SubpixelOffset (*offsets)[4], bool on_main, bool on_sub,
        bool no_math, uint8_t *surface, unsigned rows) {
    SrPpuPixel main = resolve_screen(ppu, x, y, false, false, 0, true, 0, false, NULL, NULL);
    int rank = layer_rank(ppu, 0, 0);
    on_main = on_main && rank > main.rank;
    SrPpuPixel sub = {.layer = 5u};
    if ((!no_math && PPU_addSubscreen(ppu)) || (on_sub && !on_main))
        sub = resolve_screen(ppu, x, y, true, false, 0, true, 0, false, NULL, NULL);
    on_sub = on_sub && rank > sub.rank;
    if (!on_main && !on_sub) return;
    ppu->scaledBg1Content = true;
    bool clipped = false;
    uint32_t under = 0u;
    if (no_math) {
        const unsigned clip = PPU_clipMode(ppu);
        clipped = clip == 3u || (clip == 2u && window_inside(ppu, 5, x)) ||
            (clip == 1u && !window_inside(ppu, 5, x));
        under = clipped ? 0u : color_rgb(ppu, main.color);
    }
    for (unsigned qy = 0; qy < rows; qy += 2) {
        for (unsigned qx = 0; qx < 4; qx += 2) {
            unsigned rb = 0, green = 0;
            for (unsigned sy = qy; sy < qy + 2; ++sy) {
                for (unsigned sx = qx; sx < qx + 2; ++sx) {
                    unsigned index = mode7_texel(ppu,
                        px + offsets[sy][sx].x, py + offsets[sy][sx].y);
                    uint32_t rgb;
                    if (no_math) {
                        rgb = !clipped && index && on_main ? ppu->cgramRgb[index] : under;
                    } else {
                        SrPpuPixel bg = {.color = ppu->cgram[index], .layer = 0};
                        rgb = color_rgb(ppu, final_color(ppu, x,
                            index && on_main ? &bg : &main, index && on_sub ? &bg : &sub));
                    }
                    rb += rgb & 0xff00ffu;
                    green += rgb & 0xff00u;
                }
            }
            uint32_t color = 0xff000000u | ((rb >> 2) & 0xff00ffu) | ((green >> 2) & 0xff00u);
            for (unsigned r = qy; r < qy + 2 && r < rows; ++r) {
                uint32_t *out = (uint32_t *)(surface + r * ppu->m7OverlayPitch);
                out[qx] = out[qx + 1] = color;
            }
        }
    }
}

static bool capture_mode7_packet_line(Ppu *ppu, int screen_y, unsigned row,
        int origin, int width, bool native) {
    SrPpuMode7Packet *packet = ppu->m7Packet;
    const unsigned scale = ppu->m7OverlayScale;
    const PpuMode7Override *art = &ppu->m7Override;
    if (!packet || !packet->enabled || row >= SR_PPU_SURFACE_MAX_HEIGHT ||
        width > (int)(SR_PPU_SURFACE_MAX_WIDTH * scale) || width % (int)scale || origin % (int)scale ||
        ppu->m7PacketVramChanged || ppu->scale2xBg1 || PPU_m7extBg(ppu) ||
        (ppu->renderFlags & kPpuRenderFlags_ReferencePixelRenderer) ||
        (PPU_mosaicEnabled(ppu, 0) && PPU_mosaicSize(ppu) > 1)) return false;
    /* The shader's texture-coordinate products fit in 32 bits. Unusually
     * large or changing art bindings can still use the ordinary CPU path. */
    if (art->rgba && ((uint64_t)(art->canvasX1 - art->canvasX0) * 256u * art->width > UINT32_MAX ||
        (uint64_t)(art->canvasY1 - art->canvasY0) * 256u * art->height > UINT32_MAX)) return false;
    if (packet->rows && (packet->art != art->rgba ||
        packet->width != (unsigned)width / scale || packet->scale != scale)) return false;

    uint32_t *line = packet->words + SR_MODE7_PACKET_VRAM_WORDS + row * SR_MODE7_PACKET_LINE_WORDS;
    const bool add_sub = PPU_addSubscreen(ppu);
    const unsigned math = PPU_mathEnabled(ppu), prevent = PPU_preventMathMode(ppu);
    const unsigned clip = PPU_clipMode(ppu);
    const unsigned rank = layer_rank(ppu, 0, 0);
    const unsigned obj_bit = 1u << kPpuOverlaySource_Obj;
    const bool bg_window = ((ppu->screenWindowed[0] | ppu->screenWindowed[1]) & 1u) != 0u;
    const bool obj_window = ((ppu->screenWindowed[0] | ppu->screenWindowed[1]) & obj_bit) != 0u;
    const bool need_color_window = clip == 1u || clip == 2u || prevent == 1u || prevent == 2u;
    const bool authentic_y = (unsigned)screen_y < kPpuYPixels;
    const PpuOverlayCapture *cap = &ppu->overlayCaptures[0];
    const bool removes_bg = capture_surface_bound(ppu, 0) &&
        (cap->flags & kPpuOverlayFlag_RemoveFromGame) != 0u &&
        screen_y >= cap->y0 && screen_y < cap->y1;
    const PpuOverlayCapture *obj = &ppu->overlayCaptures[kPpuOverlaySource_Obj];
    const bool removes_obj = capture_surface_bound(ppu, kPpuOverlaySource_Obj) &&
        (obj->flags & kPpuOverlayFlag_RemoveFromGame) && obj->oamCount &&
        screen_y >= obj->y0 && screen_y < obj->y1;
    /* Ordinary Mode 7 has only BG1 and OBJ. The scanline already evaluated
     * sprite ownership and priority, so both screens can read the same cache. */
    const PpuObjSampleCache *sprites = NULL, *filtered = NULL;
    if ((ppu->screenEnabled[0] | ppu->screenEnabled[1]) & obj_bit) {
        sprites = get_scene_obj_sample_cache(ppu, screen_y, 0, 0, 0, 0, 0);
        if (!sprites) return false;
        if (removes_obj && obj->oamCount < 128u) {
            filtered = get_scene_obj_sample_cache(ppu, screen_y, 0, 0, 0, obj->oamFirst, obj->oamCount);
            if (!filtered) return false;
        }
    }
    /* With a uniform BG window, only the sprite span needs per-pixel input.
     * Save a default backdrop and affine span for the rest of the scanline. */
    const int uniform_bg = bg_window ? native_window_uniform(ppu, 0) : 0;
    const int uniform_color = need_color_window ? native_window_uniform(ppu, 5) : 0;
    const bool simple_line = authentic_y && !ppu->extraLeftCur && !ppu->extraRightCur &&
        uniform_bg >= 0 && uniform_color >= 0 && !removes_bg;
    uint32_t default_control = 0u;
    int left = -ppu->extraLeftCur, right = kPpuXPixels + ppu->extraRightCur;
    unsigned first_column = 0u, last_column = (unsigned)width / scale;
    if (simple_line) {
        const bool main = (ppu->screenEnabled[0] & 1u) && !(uniform_bg && (ppu->screenWindowed[0] & 1u));
        const bool sub = (ppu->screenEnabled[1] & 1u) && !(uniform_bg && (ppu->screenWindowed[1] & 1u));
        if (!main && !sub) return true;
        const bool clipped = clip == 3u || (clip == 2u && uniform_color) || (clip == 1u && !uniform_color);
        const bool allowed = !(prevent == 3u || (prevent == 2u && uniform_color) || (prevent == 1u && !uniform_color));
        default_control = SR_MODE7_CELL_ACTIVE | SR_MODE7_CELL_SUB_BACKDROP |
            (main ? SR_MODE7_CELL_MAIN : 0u) | (sub && (native || (add_sub && math)) ? SR_MODE7_CELL_SUB : 0u) |
            (clipped ? SR_MODE7_CELL_CLIP : 0u) |
            (allowed && (math & (1u << 5)) ? SR_MODE7_CELL_MAIN_MATH : 0u) |
            (allowed && (math & 1u) ? SR_MODE7_CELL_BG_MATH : 0u);
        left = sprites ? clamp_int(sprites->opaque_left, 0, kPpuXPixels) : 0;
        right = sprites ? clamp_int(sprites->opaque_right, left, kPpuXPixels) : 0;
        first_column = (unsigned)origin / scale + (unsigned)left;
        last_column = (unsigned)origin / scale + (unsigned)right;
    }
    const unsigned cell_words = (last_column - first_column) * 2u;
    if (packet->cell_words > SR_MODE7_PACKET_CELL_WORDS - cell_words) return false;
    const unsigned cell_address = SR_MODE7_PACKET_CELLS + packet->cell_words;
    uint32_t *cells = packet->words + cell_address;
    memset(cells, 0, cell_words * sizeof(*cells));
    bool have_cells = simple_line;
    for (int x = left; x < right; ++x) {
        const int column = origin + x * (int)scale;
        if (column < 0 || column + (int)scale > width ||
            (removes_bg && capture_active(cap, x, screen_y))) continue;
        const bool bg_inside = bg_window && window_inside(ppu, 0, x);
        bool on_main = (ppu->screenEnabled[0] & 1u) && !(bg_inside && (ppu->screenWindowed[0] & 1u));
        bool on_sub = (ppu->screenEnabled[1] & 1u) && !(bg_inside && (ppu->screenWindowed[1] & 1u));
        if (!on_main && !on_sub) continue;
        int source_x = x;
        if ((!authentic_y || (unsigned)x >= kPpuXPixels) &&
            !layer_position(ppu, 0, x, screen_y, false, &source_x)) continue;
        const PpuObjSampleCache *cache = removes_obj && x >= obj->x0 && x < obj->x1 ? filtered : sprites;
        const unsigned sprite = cache ? cache->pixels.data[x + kPpuExtraLeftRight] : 0u;
        const unsigned sprite_palette = sprite & 255u, sprite_rank = sprite >> 8;
        const bool obj_inside = sprite_rank > 1u && obj_window && window_inside(ppu, kPpuOverlaySource_Obj, x);
        const bool obj_main = sprite_rank > 1u && (ppu->screenEnabled[0] & obj_bit) &&
            !(obj_inside && (ppu->screenWindowed[0] & obj_bit));
        const bool obj_sub = sprite_rank > 1u && (ppu->screenEnabled[1] & obj_bit) &&
            !(obj_inside && (ppu->screenWindowed[1] & obj_bit));
        on_main = on_main && (!obj_main || rank > sprite_rank);
        on_sub = on_sub && (!obj_sub || rank > sprite_rank) && (native || (add_sub && math));
        if (native && !on_main && !on_sub) continue;
        const bool inside = need_color_window && window_inside(ppu, 5, x);
        const bool clipped = clip == 3u || (clip == 2u && inside) || (clip == 1u && !inside);
        const bool allowed = !(prevent == 3u || (prevent == 2u && inside) || (prevent == 1u && !inside));
        const bool main_math = allowed && (obj_main ? (math & obj_bit) && sprite_palette >= 0xc0u :
            (math & (1u << 5)) != 0u);
        uint32_t *cell = cells + ((unsigned)column / scale - first_column) * 2u;
        cell[0] = (uint16_t)source_x | SR_MODE7_CELL_ACTIVE |
            (on_main ? SR_MODE7_CELL_MAIN : 0u) | (on_sub ? SR_MODE7_CELL_SUB : 0u) |
            (clipped ? SR_MODE7_CELL_CLIP : 0u) | (main_math ? SR_MODE7_CELL_MAIN_MATH : 0u) |
            (allowed && (math & 1u) ? SR_MODE7_CELL_BG_MATH : 0u) |
            (!obj_sub ? SR_MODE7_CELL_SUB_BACKDROP : 0u);
        cell[1] = (uint32_t)ppu->cgram[obj_main ? sprite_palette : 0u] |
            (obj_sub ? (uint32_t)ppu->cgram[sprite_palette] << 16 : 0u);
        have_cells = true;
    }
    if (!have_cells) return true;
    if (!packet->rows) {
        if (native) {
            for (unsigned i = 0; i < SR_MODE7_PACKET_VRAM_WORDS; ++i)
                packet->words[i] = (uint32_t)ppu->vram[i * 2] | (uint32_t)ppu->vram[i * 2 + 1] << 16;
        }
        packet->width = (unsigned)width / scale;
        packet->scale = scale;
        packet->art = art->rgba;
        packet->art_width = art->width;
        packet->art_height = art->height;
        packet->art_x0 = art->canvasX0;
        packet->art_y0 = art->canvasY0;
        packet->art_x1 = art->canvasX1;
        packet->art_y1 = art->canvasY1;
        packet->art_wrap = art->wrap;
    }
    const bool flip_x = PPU_m7xFlip(ppu) != 0, flip_y = PPU_m7yFlip(ppu) != 0;
    line[0] = SR_MODE7_LINE_ACTIVE | (simple_line ? SR_MODE7_LINE_DEFAULT : 0u) |
        (flip_x ? SR_MODE7_LINE_FLIP_X : 0u) |
        (flip_y ? SR_MODE7_LINE_FLIP_Y : 0u) | (PPU_m7largeField(ppu) ? SR_MODE7_LINE_LARGE : 0u) |
        (PPU_m7charFill(ppu) ? SR_MODE7_LINE_CHAR_FILL : 0u) | (add_sub ? SR_MODE7_LINE_ADD_SUB : 0u) |
        (PPU_halfColor(ppu) ? SR_MODE7_LINE_HALF : 0u) | (PPU_subtractColor(ppu) ? SR_MODE7_LINE_SUBTRACT : 0u);
    line[1] = (uint32_t)ppu->fixedColor | (uint32_t)PPU_brightness(ppu) << 16;
    int step_x, step_y;
    mode7_line_transform(ppu, screen_y + 1, &line[2], &line[3], &step_x, &step_y);
    line[4] = (uint32_t)step_x;
    line[5] = (uint32_t)step_y;
    line[6] = (uint32_t)(flip_y ? -ppu->m7matrix[1] : ppu->m7matrix[1]);
    line[7] = (uint32_t)(flip_y ? -ppu->m7matrix[3] : ppu->m7matrix[3]);
    line[8] = default_control;
    line[9] = ppu->cgram[0];
    line[10] = (unsigned)origin / scale;
    line[11] = first_column;
    line[12] = last_column;
    line[13] = cell_address;
    packet->cell_words += cell_words;
    if (native) {
        for (unsigned i = 0; i < SR_MODE7_PACKET_PALETTE_WORDS; ++i)
            line[SR_MODE7_PACKET_LINE_HEADER + i] = (uint32_t)ppu->cgram[i * 2] |
                (uint32_t)ppu->cgram[i * 2 + 1] << 16;
    }
    if (row >= packet->rows) packet->rows = row + 1;
    ppu->scaledBg1Content = true;
    return true;
}

static void render_mode7_override_line(Ppu *ppu, int screen_y) {
    unsigned scale = ppu->m7OverlayScale;
    int row = output_row(ppu, screen_y);
    bool native = scale == 4 && !ppu->m7Override.rgba && (ppu->hdMode7 || ppu->scale2xBg1);
    if (ppu->m7OverlayBuffer == NULL || scale == 0u || row < 0 ||
        (!native && !ppu->m7Override.rgba && !ppu->m7OverlayMaybeDirty)) return;
    unsigned start = (unsigned)row * scale;
    if (start >= ppu->m7OverlayHeight) return;
    unsigned rows = ppu->m7OverlayHeight - start;
    if (rows > scale) rows = scale;
    uint8_t *surface = ppu->m7OverlayBuffer + (size_t)start * ppu->m7OverlayPitch;
    /* GPU scanlines leave the CPU overlay transparent. Clear only rows
     * that the CPU might have written or that came from a new binding. */
    if (ppu->m7OverlayDirtyRows[row]) {
        memset(surface, 0, (size_t)rows * ppu->m7OverlayPitch);
        ppu->m7OverlayDirtyRows[row] = 0u;
    }
    /* Optional surfaces may end before scanout (or partway through a scaled
     * row). Retire the clear at that boundary too: later rows return above. */
    if (start + rows == ppu->m7OverlayHeight ||
        screen_y == kPpuYPixels - 1 + ppu->extraBottomCur)
        ppu->m7OverlayMaybeDirty = native || ppu->m7Override.rgba != NULL;
    int width = (int)(ppu->m7OverlayPitch / sizeof(uint32_t));
    int span = (kPpuXPixels + 2 * ppu->extraLeftRight) * (int)scale;
    int origin = (width > span ? (width - span) / 2 : 0) +
        ppu->extraLeftRight * (int)scale;
    if (native && ppu->scale2xBg1) {
        if (ppu->m7Packet) ppu->m7Packet->cpu_rows = 1u;
        scale2x_bg1_line(ppu, screen_y, row, origin, width);
        if (row >= 2) ppu->m7OverlayDirtyRows[row - 1] = 1u;
    }
    if (PPU_forcedBlank(ppu) || PPU_mode(ppu) != 7 ||
        (!ppu->m7Override.rgba && (!native || !ppu->hdMode7 || PPU_m7extBg(ppu)))) return;
    /* At 1:1 every subsample hits the same native texel. Leave the settled
     * title and its menu on the original framebuffer without a texture upload. */
    if (native && ppu->m7matrix[0] == 256 && ppu->m7matrix[1] == 0 &&
        ppu->m7matrix[2] == 0 && ppu->m7matrix[3] == 256) return;
    if (rows == scale && capture_mode7_packet_line(ppu, screen_y,
            (unsigned)row, origin, width, native)) return;
    if (ppu->m7Packet) ppu->m7Packet->cpu_rows = 1u;
    ppu->m7OverlayDirtyRows[row] = 1u;
    int rank = layer_rank(ppu, 0, 0);
    const bool flip_x = PPU_m7xFlip(ppu) != 0;
    const bool flip_y = PPU_m7yFlip(ppu) != 0;
    const int xstep_x = flip_x ? -ppu->m7matrix[0] : ppu->m7matrix[0];
    const int xstep_y = flip_x ? -ppu->m7matrix[2] : ppu->m7matrix[2];
    const int ystep_x = flip_y ? -ppu->m7matrix[1] : ppu->m7matrix[1];
    const int ystep_y = flip_y ? -ppu->m7matrix[3] : ppu->m7matrix[3];
    const int scale2 = (int)scale * 2;
    Mode7SubpixelOffset offsets[4][4];
    /* Fractional displacements depend on the HDMA-latched matrix for this
     * line. Cache them before walking the pixels to avoid per-sample division. */
    for (unsigned sy = 0; sy < scale; ++sy) {
        const int fy = (int)(2u * sy + 1u) - (flip_y ? scale2 : 0);
        for (unsigned sx = 0; sx < scale; ++sx) {
            const int fx = (int)(2u * sx + 1u) - (flip_x ? scale2 : 0);
            offsets[sy][sx] = (Mode7SubpixelOffset){
                (uint32_t)((xstep_x * fx + ystep_x * fy) / scale2),
                (uint32_t)((xstep_y * fx + ystep_y * fy) / scale2),
            };
        }
    }
    const bool no_math = !PPU_mathEnabled(ppu) || PPU_preventMathMode(ppu) == 3u;
    if (native && no_math && !ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
    const bool use_subscreen = PPU_addSubscreen(ppu) && PPU_mathEnabled(ppu);
    for (int x = -ppu->extraLeftCur; x < kPpuXPixels + ppu->extraRightCur; ++x) {
        int column = origin + x * (int)scale;
        if (column < 0 || column + (int)scale > width) continue;
        bool on_main = source_visible_on_screen(ppu, 0, false, x);
        bool on_sub = source_visible_on_screen(ppu, 0, true, x);
        PpuOverlayCapture *cap = &ppu->overlayCaptures[0];
        if ((!on_main && !on_sub) ||
            (capture_surface_bound(ppu, 0) && capture_active(cap, x, screen_y) &&
             (cap->flags & kPpuOverlayFlag_RemoveFromGame))) continue;
        int source_x, sample_y;
        bool mosaic;
        if (!PpuResolveBackgroundCoordinate(ppu, 0u, x, screen_y,
                &source_x, &sample_y, NULL, &mosaic)) continue;
        uint32_t px, py;
        mode7_sample_coordinates(ppu, source_x, sample_y, &px, &py);
        if (native) {
            if (!mosaic)
                hd_mode7_cell(ppu, x, screen_y, px, py, offsets,
                    on_main, on_sub, no_math, surface + (size_t)column * 4, rows);
            continue;
        }
        bool native_covered = mode7_override_texel(&ppu->m7Override, px, py, NULL);
        bool resolved = false, main_hd = false, sub_hd = false;
        SrPpuPixel main = {0}, sub = {.layer = 5u};
        bool under_ready = false;
        uint32_t under = 0u;
        for (unsigned sy = 0; sy < rows; ++sy) {
            uint32_t *dest = (uint32_t *)(surface + (size_t)sy * ppu->m7OverlayPitch);
            for (unsigned sx = 0; sx < scale; ++sx) {
                uint32_t tx = px, ty = py, art;
                if (!mosaic) {
                    tx += offsets[sy][sx].x;
                    ty += offsets[sy][sx].y;
                }
                bool covered = mode7_override_texel(&ppu->m7Override, tx, ty, &art);
                if (!covered && !native_covered) continue;
                if (!resolved) {
                    main = resolve_screen(ppu, x, screen_y, false,
                        false, 0, true, 0, false, NULL, NULL);
                    if (use_subscreen)
                        sub = resolve_screen(ppu, x, screen_y, true,
                            false, 0, true, 0, false, NULL, NULL);
                    main_hd = on_main && rank > main.rank;
                    sub_hd = use_subscreen && on_sub && rank > sub.rank;
                    resolved = true;
                }
                const unsigned alpha = covered ? art >> 24 : 0u;
                if (alpha != 255u && !under_ready) {
                    under = color_rgb(ppu, final_color(ppu, x, &main, &sub));
                    under_ready = true;
                }
                /* Remove the coarse native pixel's footprint too: otherwise
                 * its old lettering fringes outside the finer affine edge. */
                if (alpha == 0u) {
                    dest[column + (int)sx] = 0xff000000u | under;
                    continue;
                }
                uint32_t rgb = mode7_override_rgb(ppu, x, art, main, sub, main_hd, sub_hd);
                if (alpha != 255u) {
                    uint32_t mixed = 0u;
                    for (unsigned shift = 0; shift <= 16; shift += 8) {
                        unsigned component = (((rgb >> shift) & 255u) * alpha +
                            ((under >> shift) & 255u) * (255u - alpha) + 127u) / 255u;
                        mixed |= component << shift;
                    }
                    rgb = mixed;
                }
                dest[column + (int)sx] = 0xff000000u | rgb;
            }
        }
    }
}

/* Native scanlines have no reason to build a separate pixel record for every
 * BG layer.  A packed resolved pixel keeps the CGRAM index, priority rank, and
 * winning source in one word while sources are decoded directly into the
 * final main/sub scanlines. */
static uint16_t native_pack_pixel(unsigned palette, unsigned rank,
                                  unsigned layer) {
    /* Ranks are unique across the competing sources in tiled modes, so keep
     * the rank in the most-significant nibble.  A packed pixel can then serve
     * directly as its winner-selection key without extracting the rank in
     * every inner-loop comparison. */
    return (uint16_t)((palette & 0xffu) | ((layer & 7u) << 8) |
                      ((rank & 15u) << 12));
}

static unsigned native_pixel_rank(uint16_t pixel) {
    return pixel >> 12;
}

static unsigned native_pixel_layer(uint16_t pixel) {
    return (pixel >> 8) & 7u;
}

#if SR_PPU_TILE_SIMD
/* Turn the compact cached 2/4-bpp rows into one pixel per byte. The scalar
 * spreading is cheaper than eight independent extracts and gives both NEON
 * and SSE2 a naturally ordered vector without increasing the decoded-row
 * caches, which are deliberately kept cache-friendly. */
static uint64_t native_expand_tile_pixels(uint64_t pixels, int bpp) {
    if (bpp == 4) {
        pixels = (pixels | (pixels << 16)) & UINT64_C(0x0000ffff0000ffff);
        pixels = (pixels | (pixels << 8)) & UINT64_C(0x00ff00ff00ff00ff);
        return (pixels | (pixels << 4)) & UINT64_C(0x0f0f0f0f0f0f0f0f);
    }
    if (bpp == 2) {
        pixels = (pixels | (pixels << 24)) & UINT64_C(0x000000ff000000ff);
        pixels = (pixels | (pixels << 12)) & UINT64_C(0x000f000f000f000f);
        return (pixels | (pixels << 6)) & UINT64_C(0x0303030303030303);
    }
    return pixels;
}

/* Complete, unwindowed tiles dominate ordinary Modes 0-6. Do their eight
 * transparent/priority tests in parallel for either resolved screen.
 * Architecture choice is compile-time only: unsupported targets keep the
 * scalar implementation below, with no runtime dispatch or probe latency. */
static void native_apply_tile_simd(uint16_t *destination,
        uint16_t packed_base, uint64_t decoded_pixels, int bpp, bool hflip) {
    uint64_t expanded = native_expand_tile_pixels(decoded_pixels, bpp);
#if SR_SIMD_NEON
    uint16x8_t values = vmovl_u8(vcreate_u8(expanded));
    uint16x8_t current;
    uint16x8_t packed;
    uint16x8_t replace;
    if (hflip) {
        values = vcombine_u16(vrev64_u16(vget_high_u16(values)),
                              vrev64_u16(vget_low_u16(values)));
    }
    current = vld1q_u16(destination);
    packed = vaddq_u16(values, vdupq_n_u16(packed_base));
    replace = vandq_u16(vcgtq_u16(values, vdupq_n_u16(0u)),
                        vcgtq_u16(packed, current));
    vst1q_u16(destination, vbslq_u16(replace, packed, current));
#else
    __m128i values = _mm_unpacklo_epi8(
        _mm_cvtsi64_si128((long long)expanded), _mm_setzero_si128());
    __m128i current;
    __m128i packed;
    __m128i replace;
    const __m128i sign = _mm_set1_epi16((short)0x8000);
    if (hflip) {
        values = _mm_shufflelo_epi16(values, _MM_SHUFFLE(0, 1, 2, 3));
        values = _mm_shufflehi_epi16(values, _MM_SHUFFLE(0, 1, 2, 3));
        values = _mm_shuffle_epi32(values, _MM_SHUFFLE(1, 0, 3, 2));
    }
    current = _mm_loadu_si128((const __m128i *)destination);
    packed = _mm_add_epi16(values, _mm_set1_epi16((short)packed_base));
    replace = _mm_and_si128(
        _mm_cmpgt_epi16(values, _mm_setzero_si128()),
        _mm_cmpgt_epi16(_mm_xor_si128(packed, sign),
                        _mm_xor_si128(current, sign)));
    _mm_storeu_si128((__m128i *)destination,
        _mm_or_si128(_mm_and_si128(replace, packed),
                     _mm_andnot_si128(replace, current)));
#endif
}
#endif

/* Virtual Mode-1 providers already return a complete 4-bpp tile word.  Keep
 * the common unwindowed, full-tile winner operation as compact as the VRAM
 * path while retaining an exact scalar implementation for every target that
 * does not enable a compile-time SIMD backend. */
static void native_apply_virtual_4bpp_tile(uint16_t *destination,
        uint16_t packed_base, uint32_t decoded, bool hflip) {
#if SR_PPU_TILE_SIMD
    native_apply_tile_simd(
        destination, packed_base, decoded, 4, hflip);
#else
#define APPLY_VIRTUAL_PIXEL(offset_, value_) do {                          \
        unsigned value = (unsigned)(value_);                               \
        if (value != 0u) {                                                  \
            uint16_t packed = (uint16_t)(packed_base + value);              \
            if (packed > destination[(offset_)])                            \
                destination[(offset_)] = packed;                            \
        }                                                                   \
    } while (0)
    if (hflip) {
        APPLY_VIRTUAL_PIXEL(0, (decoded >> 28) & 15u);
        APPLY_VIRTUAL_PIXEL(1, (decoded >> 24) & 15u);
        APPLY_VIRTUAL_PIXEL(2, (decoded >> 20) & 15u);
        APPLY_VIRTUAL_PIXEL(3, (decoded >> 16) & 15u);
        APPLY_VIRTUAL_PIXEL(4, (decoded >> 12) & 15u);
        APPLY_VIRTUAL_PIXEL(5, (decoded >> 8) & 15u);
        APPLY_VIRTUAL_PIXEL(6, (decoded >> 4) & 15u);
        APPLY_VIRTUAL_PIXEL(7, decoded & 15u);
    } else {
        APPLY_VIRTUAL_PIXEL(0, decoded & 15u);
        APPLY_VIRTUAL_PIXEL(1, (decoded >> 4) & 15u);
        APPLY_VIRTUAL_PIXEL(2, (decoded >> 8) & 15u);
        APPLY_VIRTUAL_PIXEL(3, (decoded >> 12) & 15u);
        APPLY_VIRTUAL_PIXEL(4, (decoded >> 16) & 15u);
        APPLY_VIRTUAL_PIXEL(5, (decoded >> 20) & 15u);
        APPLY_VIRTUAL_PIXEL(6, (decoded >> 24) & 15u);
        APPLY_VIRTUAL_PIXEL(7, decoded >> 28);
    }
#undef APPLY_VIRTUAL_PIXEL
#endif
}

static bool native_capture_intersects(const PpuOverlayCapture *capture,
                                      int screen_y) {
    return capture->x1 > capture->x0 && capture->y1 > capture->y0 &&
           capture->x1 > 0 && capture->x0 < kPpuXPixels &&
           screen_y >= capture->y0 && screen_y < capture->y1;
}

static bool native_capture_line_needed(const Ppu *ppu, int screen_y) {
    const PpuObjRangeCapture *range = &ppu->objRangeCapture;
    if (range->count != 0u && range->pixels != NULL &&
        range->x1 > 0 && range->x0 < kPpuXPixels &&
        screen_y >= range->y0 && screen_y < range->y1)
        return true;
    range = &ppu->objWinnerCapture;
    if (range->count != 0u && range->pixels != NULL &&
        range->x1 > 0 && range->x0 < kPpuXPixels &&
        screen_y >= range->y0 && screen_y < range->y1)
        return true;
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        if (capture_surface_bound(ppu, source) &&
            native_capture_intersects(
                &ppu->overlayCaptures[source], screen_y))
            return true;
    }
    return false;
}

static bool native_capture_policy_on_line(const Ppu *ppu, int screen_y,
                                         int excluded_source) {
    const PpuObjRangeCapture *range = &ppu->objRangeCapture;
    if (range->count != 0u && range->pixels != NULL &&
        screen_y >= range->y0 && screen_y < range->y1)
        return true;
    range = &ppu->objWinnerCapture;
    if (range->count != 0u && range->pixels != NULL &&
        screen_y >= range->y0 && screen_y < range->y1)
        return true;
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        if (source == excluded_source) continue;
        const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
        if (capture_surface_bound(ppu, source) &&
            capture->x1 > capture->x0 && capture->y1 > capture->y0 &&
            screen_y >= capture->y0 && screen_y < capture->y1)
            return true;
    }
    return false;
}

static bool native_fast_eligible(const Ppu *ppu, int screen_y,
                                 bool capture) {
    uint8_t visible_layers = ppu->screenEnabled[0] | ppu->screenEnabled[1];
    int mode = PPU_mode(ppu);
    if ((ppu->renderFlags & kPpuRenderFlags_ReferencePixelRenderer) != 0u)
        return false;
    /* The packed capture path can mix tile-span sources with the reference
     * sampler for sources that need an unusual padding policy.  That makes it
     * safe for synthetic vertical rows too; ordinary non-capture scanout still
     * has no destination storage outside the authentic 224 lines. */
    if ((screen_y < 0 || screen_y >= kPpuYPixels) && !capture)
        return false;
    for (int layer = 0; layer < 4; ++layer) {
        const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[layer];
        if (bpp_for_mode(mode, layer) == 0 &&
            !(mode == 7 && layer == 1 && PPU_m7extBg(ppu))) continue;
        /* Mosaic resolves per layer in both tiled modes and Mode 7.
         * Rejecting the complete scanline made every other BG, OBJ, and
         * composition stage pay the reference pixel-renderer cost for a
         * local fetch effect. */
        /* A disabled source cannot affect capture or either screen. Its
         * dormant binding must not deoptimize all the visible sources. */
        if (mode == 1 && (visible_layers & (1u << layer)) != 0u &&
            binding->lookup != NULL &&
            (binding->flags & kPpuVirtualTilemapFlag_IncludeAuthentic) != 0u &&
            PPU_bigTiles(ppu, layer))
            return false;
    }
    if (!capture) return true;
    /* HD Mode-7 overrides composite separately after native scanout. */
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        const PpuOverlayCapture *capture_policy =
            &ppu->overlayCaptures[source];
        if (!capture_surface_bound(ppu, source) ||
            capture_policy->x1 <= capture_policy->x0 ||
            screen_y < capture_policy->y0 || screen_y >= capture_policy->y1)
            continue;
        if (capture_needs_reference_sampler(capture_policy)) return false;
    }
    return true;
}

typedef struct NativeLayerWindowPlan {
    /* 0 = hidden, 1 = always visible, 2 = visible outside window runs. */
    uint8_t main_mode;
    uint8_t sub_mode;
    uint8_t run;
    NativeWindowRuns runs;
} NativeLayerWindowPlan;

static void native_layer_window_plan(const Ppu *ppu, int layer,
                                     bool want_sub,
                                     NativeLayerWindowPlan *plan) {
    unsigned layer_bit = 1u << layer;
    bool main_enabled = (ppu->screenEnabled[0] & layer_bit) != 0u;
    bool sub_enabled = want_sub &&
        (ppu->screenEnabled[1] & layer_bit) != 0u;
    bool main_windowed = (ppu->screenWindowed[0] & layer_bit) != 0u;
    bool sub_windowed = (ppu->screenWindowed[1] & layer_bit) != 0u;
    int uniform = main_windowed || sub_windowed
        ? native_window_uniform(ppu, layer) : 0;
    plan->main_mode = main_enabled
        ? (uint8_t)(!main_windowed || uniform == 0 ? 1 : uniform < 0 ? 2 : 0)
        : 0u;
    plan->sub_mode = sub_enabled
        ? (uint8_t)(!sub_windowed || uniform == 0 ? 1 : uniform < 0 ? 2 : 0)
        : 0u;
    plan->run = 0u;
    if (plan->main_mode == 2u || plan->sub_mode == 2u)
        native_window_runs(ppu, layer, &plan->runs);
}

static bool native_window_plan_inside(NativeLayerWindowPlan *plan, int x) {
    if (plan->main_mode != 2u && plan->sub_mode != 2u) return false;
    while (plan->run + 1u < plan->runs.count &&
           x >= plan->runs.edges[plan->run + 1u])
        ++plan->run;
    return plan->runs.inside[plan->run] != 0u;
}

static void native_resolve_vram_bg_span(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub, bool capture_padding, int left, int right, int origin,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels);

/* Keep eight source pixels in their native bitplanes. Scanout snapshots the
 * two VRAM words, but palette lookup and pixel expansion belong to the GPU.
 * Masks are lane-wise, so a split window/edit never needs a CPU pixel decode. */
static uint32_t reverse_byte_bits(uint32_t v) {
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    return ((v >> 4) & 0x0f0f0f0fu) | ((v & 0x0f0f0f0fu) << 4);
}

/* Compact rows preserve their native tile alignment; only the GPU expands
 * pixels. Shared by the general writer and the prepared virtual-row path. */
static void background_packet_native_tile(uint32_t *pixels, uint32_t *meta,
        unsigned column, int run, int fine_x, uint32_t raw,
        uint16_t entry, unsigned band, unsigned rank, uint8_t *content_mask) {
    meta[4] = ((unsigned)fine_x - column) & 7u;
    uint32_t *tile = pixels + ((column + meta[4]) / 8u) * 2u;
    tile[0] = raw;
    tile[1] = (tile[1] & 0xff00u) | ((entry >> 10) & 7u) |
        (band << 3) | ((entry & 0x4000u) ? 32u : 0u) |
        (rank << 16) |
        (((1u << run) - 1u) << (fine_x + 8));
    const unsigned signal = (raw | (raw >> 8) | (raw >> 16) | (raw >> 24)) & 255u;
    if (signal) *content_mask |= (uint8_t)(1u << band);
}

static void background_packet_tile_to(Ppu *ppu, int layer, unsigned source_row, int origin,
        int x, int run, int fine_x, int fine_y, int step, uint16_t entry,
        unsigned band, bool edit, bool replace, bool blank,
        unsigned black, unsigned transparent, const uint8_t *character) {
    const unsigned packet_source = source_row / SR_PPU_BG_PACKET_HEIGHT;
    uint32_t *pixels = SrPpuBgPacket_AllocatePixels(ppu->backgroundPacket,
        packet_source, source_row % SR_PPU_BG_PACKET_HEIGHT);
    if (!pixels || band > 2u) return;
    const unsigned row = (entry & 0x8000u) ? 7u - (unsigned)fine_y : (unsigned)fine_y;
    const unsigned address = PPU_bgTileAdr(ppu, layer) + (entry & 1023u) * 16u + row;
    uint32_t raw = !blank && (!edit || replace)
        ? character ? (uint32_t)character[row * 2] | ((uint32_t)character[row * 2 + 1] << 8) |
            ((uint32_t)character[row * 2 + 16] << 16) | ((uint32_t)character[row * 2 + 17] << 24)
        : ppu->vram[address & 0x7fffu] | ((uint32_t)ppu->vram[(address + 8) & 0x7fffu] << 16) : 0;
    uint32_t *meta = SrPpuBgPacket_Meta(ppu->backgroundPacket, packet_source,
        source_row % SR_PPU_BG_PACKET_HEIGHT);
    if (meta[0] >= 3u && !edit) {
        background_packet_native_tile(pixels, meta, (unsigned)(origin + x),
            run, fine_x, raw, entry, band, layer_rank(ppu, layer, (entry >> 13) & 1u),
            &ppu->overlayRenderContentMask[layer]);
        return;
    }
    if (meta[0] == 4u) {
        /* Leave native rows in tile space. Only actual authored edits and
         * apron tiles need aligned masks; the shader composes these over the
         * native stream instead of the CPU realigning every ordinary tile. */
        pixels = SrPpuBgPacket_AllocateEdits(ppu->backgroundPacket, meta);
        if (!pixels) {
            ppu->backgroundTileSources &= (uint8_t)~(1u << layer);
            return;
        }
    }
    if (!(entry & 0x4000u)) raw = reverse_byte_bits(raw);
    black = reverse_byte_bits(black) & 255u;
    transparent = reverse_byte_bits(transparent) & 255u;
    if (step < 0) {
        raw = reverse_byte_bits(raw);
        black = reverse_byte_bits(black) & 255u;
        transparent = reverse_byte_bits(transparent) & 255u;
        fine_x = 7 - fine_x;
    }
    const unsigned palette = (entry >> 10) & 7u;
    for (int offset = 0; offset < run;) {
        const int column = origin + x + offset;
        const unsigned lane = (unsigned)column & 7u;
        unsigned count = (unsigned)(run - offset);
        if (count > 8u - lane) count = 8u - lane;
        const unsigned bits = (1u << count) - 1u;
        const unsigned mask = bits << lane;
        const unsigned source = (unsigned)(fine_x + offset);
        uint32_t data = ((raw >> source) & (bits * 0x01010101u)) << lane;
        unsigned b = ((black >> source) & bits) << lane;
        unsigned t = ((transparent >> source) & bits) << lane;
        uint32_t *cell = pixels + ((unsigned)column / 8u) * (packet_source == 2 ? 3 : SR_PPU_BG_PACKET_CELL_WORDS);
        if (edit && replace && packet_source < 2u) {
            const uint32_t lanes = mask * 0x01010101u;
            for (unsigned dest = 0; dest < 3; ++dest) {
                uint32_t *out = cell + dest * 3;
                out[0] &= ~lanes;
                out[1] &= ~(lanes & 0x00ffffffu);
                out[2] = (out[2] & ~lanes) | (mask << 24);
            }
            const unsigned visible = mask & ~t;
            cell[2] |= (mask << 16) | (visible << 8);
            uint32_t *out = cell + band * 3;
            out[0] |= data & (visible * 0x01010101u);
            out[1] |= (palette & 1u ? visible : 0u) |
                (palette & 2u ? visible << 8 : 0u) |
                (palette & 4u ? visible << 16 : 0u);
            out[2] |= b & visible;
            const uint32_t nonzero = out[0] | (out[0] >> 8) | (out[0] >> 16) | (out[0] >> 24);
            if (source_row < 2 * SR_PPU_BG_PACKET_HEIGHT &&
                ((nonzero | out[2] | (out[2] >> 8)) & 255u))
                ppu->overlayRenderContentMask[layer] |= (uint8_t)(1u << band);
            offset += (int)count;
            continue;
        }
        for (unsigned dest = 0; dest < (packet_source == 2 ? 1u : 3u); ++dest) {
            uint32_t *out = cell + dest * 3;
            unsigned write = edit ? (replace ? mask : t | (dest == band ? b : 0u))
                : dest == band ? mask & ~(out[2] >> 24) : 0u;
            if (!write) continue;
            const uint32_t lanes = write * 0x01010101u;
            out[0] &= ~lanes;
            out[1] &= ~(lanes & 0x00ffffffu);
            out[2] &= ~lanes;
            if (edit) {
                out[2] |= write << 24;
                if (dest == 0) {
                    out[2] |= write << 16;
                    if (replace) out[2] |= (write & ~t) << 8;
                }
            }
            if (dest != band) continue;
            const unsigned visible = write & ~t;
            out[0] |= data & (visible * 0x01010101u);
            out[1] |= ((palette & 1u ? visible : 0u) |
                (palette & 2u ? visible << 8 : 0u) |
                (palette & 4u ? visible << 16 : 0u));
            out[2] |= b & visible;
            const uint32_t nonzero = out[0] | (out[0] >> 8) | (out[0] >> 16) | (out[0] >> 24);
            if (source_row < 2 * SR_PPU_BG_PACKET_HEIGHT &&
                ((nonzero | out[2] | (out[2] >> 8)) & 255u))
                ppu->overlayRenderContentMask[layer] |= (uint8_t)(1u << dest);
        }
        offset += (int)count;
    }
}

static void background_packet_tile(Ppu *ppu, int layer, int screen_y,
        int x, int run, int fine_x, int fine_y, int step, uint16_t entry,
        unsigned band, bool edit, bool replace, bool blank,
        unsigned black, unsigned transparent, const uint8_t *character) {
    if (!background_packet_row(ppu, (unsigned)layer, screen_y)) return;
    background_packet_tile_to(ppu, layer,
        SrPpuBgPacket_Row((unsigned)layer, (unsigned)overlay_row(&ppu->overlayCaptures[layer], screen_y)),
        surface_origin_x(ppu, ppu->overlayRenderPitch[layer]),
        x, run, fine_x, fine_y, step, entry, band, edit, replace, blank, black, transparent, character);
}

static unsigned background_packet_band(Ppu *ppu, int layer, uint16_t entry, uint8_t semantic) {
    unsigned band = semantic == 0xffu ? (entry >> 13) & 1u :
        semantic == 1u ? 0u : semantic == 2u ? 1u : 2u;
    if (band && !ppu->overlayRenderBands[layer][band - 1]) band = 0;
    return band;
}

/* Virtual Mode-1 maps expose one 8x8 tile word at a time.  Resolve a complete
 * tile span into the packed scanline just like the VRAM-backed tiled path;
 * calling the general pixel sampler here would throw away both the provider's
 * tile-shaped contract and the native winner buffers. */
static void native_resolve_virtual_bg_span(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub, int left, int right, int origin,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels,
        uint8_t *SR_RESTRICT bands) {
    PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[layer];
    NativeLayerWindowPlan plan;
    PpuWidescreenLayerPolicy policy;
    int extent_row = clamp_int(screen_y, 0, kPpuYPixels - 1);
    int sample_y = screen_y + 1;
    int world_y = binding->camera_y + sample_y +
        wrapped_delta10(ppu->vScroll[layer], binding->vscroll_anchor);
    int tile_y = floor_div8(world_y);
    int fine_y = world_y - tile_y * 8;
    int x_delta = wrapped_delta10(
        ppu->hScroll[layer], binding->hscroll_anchor);
    int tile_address = PPU_bgTileAdr(ppu, layer);
    const uint16_t *batch_entries = NULL;
    ptrdiff_t batch_entry_step = 0;
    size_t batch_remaining = 0u;
    uint16_t extent;
    if (screen_y < 0) {
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            -screen_y > ppu->verticalMarginTopRows[layer]) return;
        if (ppu->wsLayerExtentTop[layer] !=
                kPpuWidescreenExtentAvailable &&
            -screen_y > ppu->wsLayerExtentTop[layer]) return;
    } else if (screen_y >= kPpuYPixels) {
        int distance = screen_y - (kPpuYPixels - 1);
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            distance > ppu->verticalMarginBottomRows[layer]) return;
        if (ppu->wsLayerExtentBottom[layer] !=
                kPpuWidescreenExtentAvailable &&
            distance > ppu->wsLayerExtentBottom[layer]) return;
    }
    if (left < 0) {
        extent = ppu->wsLayerExtentLeft[layer][extent_row];
        if (extent != kPpuWidescreenExtentAvailable && left < -(int)extent)
            left = -(int)extent;
    }
    if (right > kPpuXPixels) {
        extent = ppu->wsLayerExtentRight[layer][extent_row];
        if (extent != kPpuWidescreenExtentAvailable &&
            right > kPpuXPixels + (int)extent)
            right = kPpuXPixels + (int)extent;
    }
    if (left >= right) return;
    policy = PpuResolveWidescreenLayerPolicy(
        ppu, (uint8_t)layer, screen_y);
    native_layer_window_plan(ppu, layer, want_sub, &plan);
    if (plan.main_mode == 0u && plan.sub_mode == 0u) return;
    const bool owner_sub = (ppu->screenEnabled[0] & (1u << layer)) == 0u;
    const unsigned visibility = ppu->backgroundFullAdd
        ? (plan.sub_mode || plan.main_mode ? 1u : 0u)
        : owner_sub ? plan.sub_mode : plan.main_mode;
    uint32_t *packet_pixels = NULL, *packet_meta = NULL;
    int packet_origin = 0;
    if ((ppu->backgroundTileSources & (1u << layer)) && visibility == 1u) {
        const unsigned y = (unsigned)overlay_row(&ppu->overlayCaptures[layer], screen_y);
        packet_meta = SrPpuBgPacket_Meta(ppu->backgroundPacket, (unsigned)layer, y);
        if (packet_meta[0] >= 3u) {
            packet_pixels = background_packet_row(ppu, (unsigned)layer, screen_y);
            packet_origin = surface_origin_x(ppu, ppu->overlayRenderPitch[layer]);
        }
    }
    for (int x = left; x < right;) {
        int source_x;
        int step = 1;
        int segment_right = right;
        if (!PpuMapWidescreenLayerXWithPolicy(
                ppu, (uint8_t)layer, x, &source_x, &policy)) {
            if (x < 0) x = right < 0 ? right : 0;
            else if (x >= kPpuXPixels) break;
            else ++x;
            continue;
        }
        if (x < 0) {
            if (segment_right > 0) segment_right = 0;
            if (policy.fill == kPpuWidescreenBandFill_Mirror) step = -1;
        } else if (x < kPpuXPixels) {
            if (segment_right > kPpuXPixels)
                segment_right = kPpuXPixels;
        } else if (policy.fill == kPpuWidescreenBandFill_Mirror) {
            step = -1;
        }
        int world_x = binding->camera_x + source_x + x_delta;
        int tile_x = floor_div8(world_x);
        int fine_x = world_x - tile_x * 8;
        int run = step > 0 ? 8 - fine_x : fine_x + 1;
        uint16_t entry = 0u;
        uint8_t band = 0xffu;
        PpuVirtualTilemapLookupResult result =
            kPpuVirtualTilemapLookup_Transparent;
        bool batched = false;
        if (run > segment_right - x) run = segment_right - x;
        /* Normal-scroll mirror subtracts twice the live H scroll modulo 256.
         * Split the span where that remapped source wraps from zero to 255;
         * the world coordinate is discontinuous there even if the decoded
         * tile row still has pixels remaining. */
        if (step < 0 &&
            policy.motion == kPpuWidescreenMotion_NormalScroll &&
            run > source_x + 1) run = source_x + 1;
        if (binding->lookup_span != NULL) {
            if (batch_remaining == 0u) {
                /* The request stops at every fill-direction and normal-scroll
                 * wrap boundary.  The returned run is therefore consumed
                 * before source mapping can become discontinuous. */
                int batch_pixels = segment_right - x;
                size_t capacity;
                if (step < 0 &&
                    policy.motion == kPpuWidescreenMotion_NormalScroll &&
                    batch_pixels > source_x + 1)
                    batch_pixels = source_x + 1;
                capacity = (size_t)(step > 0
                    ? fine_x + batch_pixels + 7
                    : 7 - fine_x + batch_pixels + 7) / 8u;
                if (capacity > kPpuSurfaceWidth / 8u + 2u)
                    capacity = kPpuSurfaceWidth / 8u + 2u;
                batch_remaining = binding->lookup_span(
                    binding->context, tile_x, tile_y, step,
                    capacity, &batch_entries, &batch_entry_step);
                if (batch_remaining > capacity) batch_remaining = 0u;
            }
            if (batch_remaining != 0u) {
                if (batch_entries != NULL) {
                    entry = *batch_entries;
                    result = kPpuVirtualTilemapLookup_Found;
                    if (batch_remaining > 1u)
                        batch_entries += batch_entry_step;
                }
                --batch_remaining;
                batched = true;
            }
        }
        if (!batched) {
            result = binding->lookup(
                binding->context, tile_x, tile_y, &entry);
        }
        if (result == kPpuVirtualTilemapLookup_FallbackAuthentic) {
            ppu->backgroundTileSources &= (uint8_t)~(1u << layer);
            native_resolve_vram_bg_span(
                ppu, layer, screen_y, want_sub, false, x, x + run, origin,
                main_pixels, sub_pixels);
            x += run;
            continue;
        }
        if (result != kPpuVirtualTilemapLookup_Found) {
            x += run;
            continue;
        }
        if (bands != NULL && binding->band_lookup != NULL)
            (void)binding->band_lookup(
                binding->context, tile_x, tile_y, entry, &band);
        if (ppu->backgroundTileSources & (1u << layer)) {
            const unsigned band_slot = background_packet_band(ppu, layer, entry, band);
            const unsigned saved_window_run = plan.run;
            if (packet_pixels && step == 1) {
                /* Row ownership has already allocated the fixed packet arena.
                 * Hoist its setup out of the tile loop, but keep VRAM reads and
                 * provider results live for this scanline. A provider fallback
                 * clears backgroundTileSources and bypasses this path. */
                const unsigned row = (entry & 0x8000u) ? 7u - (unsigned)fine_y : (unsigned)fine_y;
                const unsigned address = (unsigned)tile_address + (entry & 1023u) * 16u + row;
                const uint32_t raw = ppu->vram[address & 0x7fffu] |
                    ((uint32_t)ppu->vram[(address + 8u) & 0x7fffu] << 16);
                background_packet_native_tile(packet_pixels, packet_meta,
                    (unsigned)(packet_origin + x), run, fine_x, raw, entry,
                    band_slot, layer_rank(ppu, layer, (entry >> 13) & 1u),
                    &ppu->overlayRenderContentMask[layer]);
            } else {
                for (int at = 0; at < run;) {
                    if (!visibility || (visibility == 2u && native_window_plan_inside(&plan, x + at))) {
                        ++at; continue;
                    }
                    const int start = at++;
                    while (at < run && (visibility != 2u || !native_window_plan_inside(&plan, x + at))) ++at;
                    background_packet_tile(ppu, layer, screen_y, x + start, at - start,
                        fine_x + start * step, fine_y, step, entry, band_slot,
                        false, false, false, 0, 0, NULL);
                }
            }
            if (!(ppu->backgroundCpuSources & (1u << layer))) { x += run; continue; }
            plan.run = (uint8_t)saved_window_run;
        }
        {
            int row = (entry & 0x8000u) != 0u ? 7 - fine_y : fine_y;
            uint32_t decoded = decoded_4bpp_row(
                ppu, tile_address + (entry & 0x3ffu) * 16 + row);
            unsigned palette_base = ((entry >> 10) & 7u) * 16u;
            unsigned rank = layer_rank(
                ppu, layer, (entry >> 13) & 1u);
            if (run == 8 && bands == NULL &&
                plan.main_mode != 2u && plan.sub_mode != 2u) {
                uint16_t packed_base = native_pack_pixel(
                    palette_base, rank, (unsigned)layer);
                bool hflip = ((entry & 0x4000u) != 0u) != (step < 0);
                if (plan.main_mode == 1u)
                    native_apply_virtual_4bpp_tile(
                        main_pixels + origin + x, packed_base,
                        decoded, hflip);
                if (plan.sub_mode == 1u)
                    native_apply_virtual_4bpp_tile(
                        sub_pixels + origin + x, packed_base,
                        decoded, hflip);
                x += run;
                continue;
            }
            for (int offset = 0; offset < run; ++offset) {
                int tile_x_pixel = fine_x + offset * step;
                int destination = origin + x + offset;
                bool inside;
                bool show_main, show_sub;
                unsigned pixel;
                uint16_t packed;
                if ((entry & 0x4000u) != 0u)
                    tile_x_pixel = 7 - tile_x_pixel;
                pixel = (decoded >> (tile_x_pixel * 4)) & 15u;
                if (pixel == 0u) continue;
                inside = native_window_plan_inside(&plan, x + offset);
                show_main = plan.main_mode == 1u ||
                    (plan.main_mode == 2u && !inside);
                show_sub = plan.sub_mode == 1u ||
                    (plan.sub_mode == 2u && !inside);
                packed = native_pack_pixel(
                    palette_base + pixel, rank, (unsigned)layer);
                if (show_main && packed > main_pixels[destination])
                    main_pixels[destination] = packed;
                if (show_sub && packed > sub_pixels[destination])
                    sub_pixels[destination] = packed;
                if (bands != NULL) bands[destination] = band;
            }
        }
        x += run;
    }
}

static void native_resolve_virtual_bg(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels,
        uint8_t *SR_RESTRICT bands) {
    native_resolve_virtual_bg_span(
        ppu, layer, screen_y, want_sub, 0, kPpuXPixels, 0,
        main_pixels, sub_pixels, bands);
}

static bool native_virtual_bg_span_eligible(const Ppu *ppu, int layer) {
    const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[layer];
    return PPU_mode(ppu) == 1 && layer < 2 && binding->lookup != NULL &&
        !PPU_bigTiles(ppu, layer) &&
        (!PPU_mosaicEnabled(ppu, layer) || PPU_mosaicSize(ppu) == 1);
}

/* Resolve an arbitrary display-space span of a VRAM-backed tiled layer.  The
 * authentic renderer already walks tiles, but synthesized margins used to
 * fall back to sample_bg for every pixel.  Hoist policy, extent, window and
 * tile-row work to the span while retaining the exact display-to-source map
 * used by the reference renderer. */
static void native_resolve_vram_bg_span(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub, bool capture_padding, int left, int right, int origin,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels) {
    NativeLayerWindowPlan plan;
    PpuWidescreenLayerPolicy policy;
    int mode = PPU_mode(ppu);
    int bpp = bpp_for_mode(mode, layer);
    int tile_size = PPU_bigTiles(ppu, layer) ? 16 : 8;
    int sample_y = screen_y + 1;
    int row = clamp_int(screen_y, 0, kPpuYPixels - 1);
    int tile_address = PPU_bgTileAdr(ppu, layer);
    int tile_words = bpp * 4;
    BgOffsetPerTileState offset_state;
    bool offset_per_tile =
        bg_offset_per_tile_state(ppu, layer, &offset_state);
    uint16_t extent;
    if (bpp == 0 || left >= right) return;
    if (screen_y < 0) {
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            -screen_y > ppu->verticalMarginTopRows[layer]) return;
        if (ppu->wsLayerExtentTop[layer] !=
                kPpuWidescreenExtentAvailable &&
            -screen_y > ppu->wsLayerExtentTop[layer]) return;
    } else if (screen_y >= kPpuYPixels) {
        int distance = screen_y - (kPpuYPixels - 1);
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            distance > ppu->verticalMarginBottomRows[layer]) return;
        if (ppu->wsLayerExtentBottom[layer] !=
                kPpuWidescreenExtentAvailable &&
            distance > ppu->wsLayerExtentBottom[layer]) return;
    }
    if (left < 0) {
        extent = ppu->wsLayerExtentLeft[layer][row];
        if (extent != kPpuWidescreenExtentAvailable && left < -(int)extent)
            left = -(int)extent;
    }
    if (right > kPpuXPixels) {
        extent = ppu->wsLayerExtentRight[layer][row];
        if (extent != kPpuWidescreenExtentAvailable &&
            right > kPpuXPixels + (int)extent)
            right = kPpuXPixels + (int)extent;
    }
    /* BG3 HUD rows retain their authentic width. */
    if (layer == 2 &&
        (ppu->wsBg3WidenY == 0u || row < ppu->wsBg3WidenY)) {
        if (left < 0) left = 0;
        if (right > kPpuXPixels) right = kPpuXPixels;
    }
    if (left >= right) return;
    if (capture_padding) {
        /* Padding is a presentation copy of the source, independent of the
         * main/subscreen windows, just like sample_bg(..., true). */
        plan.main_mode = plan.sub_mode = 1u;
        plan.run = 0u;
    } else native_layer_window_plan(ppu, layer, want_sub, &plan);
    if (plan.main_mode == 0u && plan.sub_mode == 0u) return;
    policy = PpuResolveWidescreenLayerPolicy(
        ppu, (uint8_t)layer, screen_y);
    const bool owner_sub = (ppu->screenEnabled[0] & (1u << layer)) == 0u;
    const unsigned visibility = ppu->backgroundFullAdd
        ? (plan.sub_mode || plan.main_mode ? 1u : 0u)
        : owner_sub ? plan.sub_mode : plan.main_mode;
    uint32_t *packet_pixels = NULL, *packet_meta = NULL;
    int packet_origin = 0;
    if ((ppu->backgroundTileSources & (1u << layer)) && visibility == 1u &&
            mode == 1 && bpp == 4 && tile_size == 8 && !offset_per_tile) {
        packet_pixels = background_packet_row(ppu, (unsigned)layer, screen_y);
        if (packet_pixels) {
            const unsigned y = (unsigned)overlay_row(&ppu->overlayCaptures[layer], screen_y);
            packet_meta = SrPpuBgPacket_Meta(ppu->backgroundPacket, (unsigned)layer, y);
            packet_origin = surface_origin_x(ppu, ppu->overlayRenderPitch[layer]);
            if (packet_meta[0] < 3u) packet_pixels = NULL;
        }
    }
    for (int x = left; x < right;) {
        int source_x;
        int step = 1;
        int segment_right = right;
        int world_x, world_y, map_x, map_y, fine_x, in_y;
        int map_address, sample_x, sample_row, tile, tile_base;
        int run;
        uint16_t entry;
        uint64_t decoded;
        unsigned palette_base, rank;
        if (!PpuMapWidescreenLayerXWithPolicy(
                ppu, (uint8_t)layer, x, &source_x, &policy)) {
            if (x < 0) x = right < 0 ? right : 0;
            else if (x >= kPpuXPixels) break;
            else ++x;
            continue;
        }
        if (x < 0) {
            if (segment_right > 0) segment_right = 0;
            if (policy.fill == kPpuWidescreenBandFill_Mirror) step = -1;
        } else if (x < kPpuXPixels) {
            if (segment_right > kPpuXPixels)
                segment_right = kPpuXPixels;
        } else if (policy.fill == kPpuWidescreenBandFill_Mirror) {
            step = -1;
        }
        if (offset_per_tile) {
            bg_vram_world_position_resolved(
                ppu, &offset_state, source_x, sample_y,
                &world_x, &world_y);
        } else {
            world_x = source_x + ppu->hScroll[layer];
            world_y = sample_y + ppu->vScroll[layer];
        }
        map_x = floor_div_size(world_x, tile_size);
        map_y = floor_div_size(world_y, tile_size);
        fine_x = world_x - map_x * tile_size;
        in_y = world_y - map_y * tile_size;
        run = step > 0 ? 8 - (fine_x & 7) : (fine_x & 7) + 1;
        if (offset_per_tile) {
            int phase = ((source_x + offset_state.fine) % 8 + 8) % 8;
            int opt_run = step > 0 ? 8 - phase : phase + 1;
            if (run > opt_run) run = opt_run;
        }
        if (run > segment_right - x) run = segment_right - x;
        if (step < 0 &&
            policy.motion == kPpuWidescreenMotion_NormalScroll &&
            run > source_x + 1) run = source_x + 1;
        map_address = bg_tilemap_address(ppu, layer, map_x, map_y);
        entry = ppu->vram[map_address];
        sample_x = fine_x;
        sample_row = in_y;
        if ((entry & 0x4000u) != 0u)
            sample_x = tile_size - 1 - sample_x;
        if ((entry & 0x8000u) != 0u)
            sample_row = tile_size - 1 - sample_row;
        tile = (entry & 0x3ffu) + (sample_x >> 3) +
               ((sample_row >> 3) << 4);
        tile_base = tile_address + tile * tile_words + (sample_row & 7);
        if (ppu->backgroundTileSources & (1u << layer)) {
            /* An extracted Mode-1 8x8 VRAM background uses the same immutable
             * bitplane packet as a virtual map. Preserve each scanline's VRAM,
             * scroll and owner-window state; do not expand its pixels on CPU. */
            const unsigned saved_window_run = plan.run;
            const unsigned band = background_packet_band(ppu, layer, entry, 0xffu);
            if (packet_pixels && step == 1) {
                /* The scanline already owns its compact packet row. Keep tile
                 * fetches live while reusing the resolved destination. */
                const uint32_t raw = ppu->vram[tile_base & 0x7fff] |
                    ((uint32_t)ppu->vram[(tile_base + 8) & 0x7fff] << 16);
                background_packet_native_tile(packet_pixels, packet_meta,
                    (unsigned)(packet_origin + x), run, fine_x, raw, entry, band,
                    layer_rank(ppu, layer, (entry >> 13) & 1u),
                    &ppu->overlayRenderContentMask[layer]);
            } else {
                for (int at = 0; at < run;) {
                    if (!visibility || (visibility == 2u && native_window_plan_inside(&plan, x + at))) {
                        ++at; continue;
                    }
                    const int start = at++;
                    while (at < run && (visibility != 2u || !native_window_plan_inside(&plan, x + at))) ++at;
                    background_packet_tile(ppu, layer, screen_y, x + start, at - start,
                        fine_x + start * step, in_y, step, entry, band, false, false, false, 0, 0, NULL);
                }
            }
            if (!(ppu->backgroundCpuSources & (1u << layer))) { x += run; continue; }
            plan.run = (uint8_t)saved_window_run;
        }
        if (bpp == 2) decoded = decoded_2bpp_row(ppu, tile_base);
        else if (bpp == 4) decoded = decoded_4bpp_row(ppu, tile_base);
        else {
            uint16_t planes[4];
            decoded = 0u;
            for (int plane = 0; plane < 4; ++plane)
                planes[plane] = ppu->vram[(tile_base + plane * 8) & 0x7fff];
            for (int tile_x = 0; tile_x < 8; ++tile_x) {
                int bit = 7 - tile_x;
                unsigned value = 0u;
                for (int plane = 0; plane < 4; ++plane) {
                    value |= ((planes[plane] >> bit) & 1u) << (plane * 2);
                    value |= ((planes[plane] >> (bit + 8)) & 1u) <<
                             (plane * 2 + 1);
                }
                decoded |= (uint64_t)value << (tile_x * 8);
            }
        }
        if (bpp == 2)
            palette_base = (mode == 0 ? (unsigned)layer * 32u : 0u) +
                           ((entry >> 10) & 7u) * 4u;
        else if (bpp == 4)
            palette_base = ((entry >> 10) & 7u) * 16u;
        else
            palette_base = 0u;
        rank = layer_rank(ppu, layer, (entry >> 13) & 1u);
#if SR_PPU_TILE_SIMD
        if (run == 8 && plan.main_mode != 2u && plan.sub_mode != 2u) {
            const uint16_t base = native_pack_pixel(palette_base, rank, (unsigned)layer);
            const bool reverse = ((entry & 0x4000u) != 0u) != (step < 0);
            if (plan.main_mode)
                native_apply_tile_simd(main_pixels + origin + x, base, decoded, bpp, reverse);
            if (plan.sub_mode)
                native_apply_tile_simd(sub_pixels + origin + x, base, decoded, bpp, reverse);
            x += run;
            continue;
        }
#endif
        for (int offset = 0; offset < run; ++offset) {
            int source_pixel = fine_x + offset * step;
            int decoded_x;
            int destination = origin + x + offset;
            bool inside, show_main, show_sub;
            unsigned pixel;
            uint16_t packed;
            if ((entry & 0x4000u) != 0u)
                source_pixel = tile_size - 1 - source_pixel;
            decoded_x = source_pixel & 7;
            pixel = bpp == 2
                ? (unsigned)((decoded >> (decoded_x * 2)) & 3u)
                : bpp == 4
                    ? (unsigned)((decoded >> (decoded_x * 4)) & 15u)
                    : (unsigned)((decoded >> (decoded_x * 8)) & 0xffu);
            if (pixel == 0u) continue;
            inside = native_window_plan_inside(&plan, x + offset);
            show_main = plan.main_mode == 1u ||
                (plan.main_mode == 2u && !inside);
            show_sub = plan.sub_mode == 1u ||
                (plan.sub_mode == 2u && !inside);
            packed = native_pack_pixel(
                palette_base + pixel, rank, (unsigned)layer);
            if (show_main && packed > main_pixels[destination])
                main_pixels[destination] = packed;
            if (show_sub && packed > sub_pixels[destination])
                sub_pixels[destination] = packed;
        }
        x += run;
    }
}

/* Resolve uncommon margin fetches into the same packed source buffers.
 * Mosaic is display-anchored: all destinations in a group share one sample,
 * but windows still test each destination. Split at the authentic boundaries
 * because a margin-only virtual binding changes source ownership there. */
static void native_resolve_sampled_bg_span(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub, int left, int right, int origin,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels,
        uint8_t *SR_RESTRICT bands) {
    NativeLayerWindowPlan plan;
    int size = PPU_mosaicEnabled(ppu, layer) ? PPU_mosaicSize(ppu) : 1;
    native_layer_window_plan(ppu, layer, want_sub, &plan);
    if (plan.main_mode == 0u && plan.sub_mode == 0u) return;
    for (int x = left; x < right;) {
        SrPpuPixel pixel = {0};
        int end = x + size - ((x % size) + size) % size;
        if (end > right) end = right;
        if (x < 0 && end > 0) end = 0;
        if (x < kPpuXPixels && end > kPpuXPixels) end = kPpuXPixels;
        if (!sample_bg(ppu, layer, x, screen_y, true, &pixel)) {
            x = end;
            continue;
        }
        uint16_t packed = native_pack_pixel(
            pixel.palette, pixel.rank, pixel.layer);
        for (; x < end; ++x) {
            int destination = origin + x;
            bool inside = native_window_plan_inside(&plan, x);
            if (plan.main_mode == 1u || (plan.main_mode == 2u && !inside))
                main_pixels[destination] = packed;
            if (plan.sub_mode == 1u || (plan.sub_mode == 2u && !inside))
                sub_pixels[destination] = packed;
            if (bands != NULL) bands[destination] = pixel.band;
        }
    }
}

static void native_resolve_bg_mosaic(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels,
        uint8_t *SR_RESTRICT bands);

static bool mode7_layer_mosaic(const Ppu *ppu, int layer) {
    return PPU_mosaicEnabled(ppu, layer) && PPU_mosaicSize(ppu) > 1;
}

/* Only the ordinary authentic scanline has a Mode 7 mosaic kernel; capture
 * and margin spans still take the reference affine sampler for it. */
static bool native_mode7_mosaic_visible(const Ppu *ppu) {
    uint8_t visible_layers = ppu->screenEnabled[0] | ppu->screenEnabled[1];
    if (PPU_mode(ppu) != 7) return false;
    return ((visible_layers & 1u) != 0u && mode7_layer_mosaic(ppu, 0)) ||
        (PPU_m7extBg(ppu) && (visible_layers & 2u) != 0u &&
         mode7_layer_mosaic(ppu, 1));
}

/* Mode 7's transform changes linearly across a scanline.  Advance the two
 * affine numerators instead of recomputing four multiplies for every layer,
 * screen, and pixel as the general reference sampler must.  A mosaic layer
 * instead samples once per display-anchored group through the shared mosaic
 * kernel; BG1 and EXTBG select mosaic independently, so the other layer keeps
 * the linear walk.  Winner merges are order-independent maxima. */
static void native_resolve_mode7(Ppu *SR_RESTRICT ppu, int screen_y,
                                 bool want_sub,
                                 uint16_t *SR_RESTRICT main_pixels,
                                 uint16_t *SR_RESTRICT sub_pixels) {
    NativeLayerWindowPlan plans[2];
    uint32_t source_x, source_y;
    int x_step, y_step;
    unsigned rank0 = layer_rank(ppu, 0, 0);
    unsigned rank1[2];
    bool extbg = PPU_m7extBg(ppu);
    bool layer0_visible, layer1_visible;
    if (mode7_layer_mosaic(ppu, 0)) {
        native_resolve_bg_mosaic(ppu, 0, screen_y, want_sub,
                                 main_pixels, sub_pixels, NULL);
        layer0_visible = false;
    } else {
        native_layer_window_plan(ppu, 0, want_sub, &plans[0]);
        layer0_visible =
            plans[0].main_mode != 0u || plans[0].sub_mode != 0u;
    }
    layer1_visible = false;
    if (extbg && mode7_layer_mosaic(ppu, 1)) {
        native_resolve_bg_mosaic(ppu, 1, screen_y, want_sub,
                                 main_pixels, sub_pixels, NULL);
    } else if (extbg) {
        native_layer_window_plan(ppu, 1, want_sub, &plans[1]);
        layer1_visible =
            plans[1].main_mode != 0u || plans[1].sub_mode != 0u;
        rank1[0] = layer_rank(ppu, 1, 0);
        rank1[1] = layer_rank(ppu, 1, 1);
    }
    if (!layer0_visible && !layer1_visible) return;
    mode7_line_transform(ppu, screen_y + 1, &source_x, &source_y,
                         &x_step, &y_step);
    for (int x = 0; x < kPpuXPixels;
         ++x, source_x += (uint32_t)x_step,
         source_y += (uint32_t)y_step) {
        int tile, pixel;
        bool inside;
        uint16_t packed;
        if (PPU_m7largeField(ppu) &&
            (source_x | source_y) > UINT32_C(0x3ffff)) {
            if (!PPU_m7charFill(ppu)) continue;
            tile = 0;
        } else {
            tile = ppu->vram[
                (((source_y >> 11) & 0x7fu) * 128u +
                 ((source_x >> 11) & 0x7fu)) & 0x7fffu] & 0xff;
        }
        pixel = ppu->vram[
            (tile * 64 + ((source_y >> 8) & 7u) * 8u +
             ((source_x >> 8) & 7u)) & 0x7fffu] >> 8;
        if (pixel == 0) continue;
        if (layer0_visible) {
            inside = native_window_plan_inside(&plans[0], x);
            packed = native_pack_pixel((unsigned)pixel, rank0, 0u);
            if ((plans[0].main_mode == 1u ||
                 (plans[0].main_mode == 2u && !inside)) &&
                packed > main_pixels[x])
                main_pixels[x] = packed;
            if ((plans[0].sub_mode == 1u ||
                 (plans[0].sub_mode == 2u && !inside)) &&
                packed > sub_pixels[x])
                sub_pixels[x] = packed;
        }
        if (layer1_visible) {
            inside = native_window_plan_inside(&plans[1], x);
            packed = native_pack_pixel((unsigned)pixel,
                rank1[(unsigned)pixel >> 7], 1u);
            if ((plans[1].main_mode == 1u ||
                 (plans[1].main_mode == 2u && !inside)) &&
                packed > main_pixels[x])
                main_pixels[x] = packed;
            if ((plans[1].sub_mode == 1u ||
                 (plans[1].sub_mode == 2u && !inside)) &&
                packed > sub_pixels[x])
                sub_pixels[x] = packed;
        }
    }
}

/* Capture-aware Mode 7 needs each affine source in its own packed plane rather
 * than merged directly into the final winner.  Resolve a complete synthetic
 * span with one transform setup, advancing the affine coordinates linearly
 * between policy boundaries. */
static void native_resolve_mode7_layer_span(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub, int left, int right, int origin,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels) {
    NativeLayerWindowPlan plan;
    PpuWidescreenLayerPolicy policy;
    uint32_t start_x, start_y;
    int affine_step_x, affine_step_y;
    int row = clamp_int(screen_y, 0, kPpuYPixels - 1);
    unsigned ranks[2];
    bool large_field = PPU_m7largeField(ppu) != 0;
    bool char_fill = PPU_m7charFill(ppu) != 0;
    uint16_t extent;
    if (left >= right || (layer == 1 && !PPU_m7extBg(ppu))) return;
    if (screen_y < 0) {
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            -screen_y > ppu->verticalMarginTopRows[layer]) return;
        if (ppu->wsLayerExtentTop[layer] !=
                kPpuWidescreenExtentAvailable &&
            -screen_y > ppu->wsLayerExtentTop[layer]) return;
    } else if (screen_y >= kPpuYPixels) {
        int distance = screen_y - (kPpuYPixels - 1);
        if ((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
            distance > ppu->verticalMarginBottomRows[layer]) return;
        if (ppu->wsLayerExtentBottom[layer] !=
                kPpuWidescreenExtentAvailable &&
            distance > ppu->wsLayerExtentBottom[layer]) return;
    }
    if (left < 0) {
        extent = ppu->wsLayerExtentLeft[layer][row];
        if (extent != kPpuWidescreenExtentAvailable && left < -(int)extent)
            left = -(int)extent;
    }
    if (right > kPpuXPixels) {
        extent = ppu->wsLayerExtentRight[layer][row];
        if (extent != kPpuWidescreenExtentAvailable &&
            right > kPpuXPixels + (int)extent)
            right = kPpuXPixels + (int)extent;
    }
    if (left >= right) return;
    native_layer_window_plan(ppu, layer, want_sub, &plan);
    if (plan.main_mode == 0u && plan.sub_mode == 0u) return;
    policy = PpuResolveWidescreenLayerPolicy(
        ppu, (uint8_t)layer, screen_y);
    ranks[0] = layer_rank(ppu, layer, 0u);
    ranks[1] = layer_rank(ppu, layer, 1u);
    mode7_line_transform(ppu, screen_y + 1, &start_x, &start_y,
                         &affine_step_x, &affine_step_y);
    for (int x = left; x < right;) {
        int source_x;
        int source_step = 1;
        int segment_right = right;
        int run;
        int delta_x, delta_y;
        uint32_t sample_x, sample_y;
        if (!PpuMapWidescreenLayerXWithPolicy(
                ppu, (uint8_t)layer, x, &source_x, &policy)) {
            if (x < 0) x = right < 0 ? right : 0;
            else if (x >= kPpuXPixels) break;
            else ++x;
            continue;
        }
        if (x < 0) {
            if (segment_right > 0) segment_right = 0;
            if (policy.fill == kPpuWidescreenBandFill_Mirror)
                source_step = -1;
        } else if (x < kPpuXPixels) {
            if (segment_right > kPpuXPixels)
                segment_right = kPpuXPixels;
        } else if (policy.fill == kPpuWidescreenBandFill_Mirror) {
            source_step = -1;
        }
        run = segment_right - x;
        if (source_step < 0 &&
            policy.motion == kPpuWidescreenMotion_NormalScroll &&
            run > source_x + 1) run = source_x + 1;
        sample_x = start_x + (uint32_t)(affine_step_x * source_x);
        sample_y = start_y + (uint32_t)(affine_step_y * source_x);
        delta_x = affine_step_x * source_step;
        delta_y = affine_step_y * source_step;
        for (int offset = 0; offset < run; ++offset,
                 sample_x += (uint32_t)delta_x,
                 sample_y += (uint32_t)delta_y) {
            int tile, pixel;
            bool inside, show_main, show_sub;
            uint16_t packed;
            if (large_field &&
                (sample_x | sample_y) > UINT32_C(0x3ffff)) {
                if (!char_fill) continue;
                tile = 0;
            } else {
                tile = ppu->vram[
                    (((sample_y >> 11) & 0x7fu) * 128u +
                     ((sample_x >> 11) & 0x7fu)) & 0x7fffu] & 0xff;
            }
            pixel = ppu->vram[
                (tile * 64 + ((sample_y >> 8) & 7u) * 8u +
                 ((sample_x >> 8) & 7u)) & 0x7fffu] >> 8;
            if (pixel == 0) continue;
            inside = native_window_plan_inside(&plan, x + offset);
            show_main = plan.main_mode == 1u ||
                (plan.main_mode == 2u && !inside);
            show_sub = plan.sub_mode == 1u ||
                (plan.sub_mode == 2u && !inside);
            packed = native_pack_pixel(
                (unsigned)pixel,
                ranks[layer == 1 ? (unsigned)pixel >> 7 : 0u],
                (unsigned)layer);
            if (show_main && packed > main_pixels[origin + x + offset])
                main_pixels[origin + x + offset] = packed;
            if (show_sub && packed > sub_pixels[origin + x + offset])
                sub_pixels[origin + x + offset] = packed;
        }
        x += run;
    }
}

/* Mosaic is a fetch-coordinate effect on one BG, not a scanline rendering
 * mode.  Sample each display-anchored mosaic group once, then apply that
 * source to the layer's main/sub winner buffers while evaluating windows at
 * the destination coordinate.  Keeping this as a per-layer kernel lets OBJ,
 * other BGs, color math, and capture stay on their packed native paths.
 *
 * The general sampler remains the source of truth for this first kernel.  It
 * is invoked at most once per group (2-16 pixels) rather than once per source,
 * screen, and destination pixel; a future decoded-row sampler can replace the
 * single fetch here without changing the raster contract. */
static void native_resolve_bg_mosaic(Ppu *SR_RESTRICT ppu, int layer,
        int screen_y, bool want_sub,
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels,
        uint8_t *SR_RESTRICT bands) {
    NativeLayerWindowPlan plan;
    int size = PPU_mosaicSize(ppu);
    native_layer_window_plan(ppu, layer, want_sub, &plan);
    if (plan.main_mode == 0u && plan.sub_mode == 0u) return;
    for (int x = 0; x < kPpuXPixels; x += size) {
        SrPpuPixel pixel = {0};
        int right = x + size;
        uint16_t packed;
        if (right > kPpuXPixels) right = kPpuXPixels;
        if (!sample_bg(ppu, layer, x, screen_y, false, &pixel)) continue;
        packed = native_pack_pixel(pixel.palette, pixel.rank, pixel.layer);
        for (int destination = x; destination < right; ++destination) {
            bool inside = native_window_plan_inside(&plan, destination);
            bool show_main = plan.main_mode == 1u ||
                (plan.main_mode == 2u && !inside);
            bool show_sub = plan.sub_mode == 1u ||
                (plan.sub_mode == 2u && !inside);
            if (show_main && packed > main_pixels[destination])
                main_pixels[destination] = packed;
            if (show_sub && packed > sub_pixels[destination])
                sub_pixels[destination] = packed;
            if (bands != NULL) bands[destination] = pixel.band;
        }
    }
}

static void native_resolve_bg(Ppu *SR_RESTRICT ppu, int layer, int screen_y,
                              bool want_sub,
                              uint16_t *SR_RESTRICT main_pixels,
                              uint16_t *SR_RESTRICT sub_pixels,
                              uint8_t *SR_RESTRICT bands) {
    unsigned layer_bit = 1u << layer;
    bool main_enabled = (ppu->screenEnabled[0] & layer_bit) != 0u;
    bool sub_enabled = want_sub &&
        (ppu->screenEnabled[1] & layer_bit) != 0u;
    bool main_windowed = (ppu->screenWindowed[0] & layer_bit) != 0u;
    bool sub_windowed = (ppu->screenWindowed[1] & layer_bit) != 0u;
    int uniform_window = main_windowed || sub_windowed
        ? native_window_uniform(ppu, layer) : 0;
    bool main_always = main_enabled &&
        (!main_windowed || uniform_window == 0);
    bool sub_always = sub_enabled &&
        (!sub_windowed || uniform_window == 0);
    bool main_variable = main_enabled && main_windowed && uniform_window < 0;
    bool sub_variable = sub_enabled && sub_windowed && uniform_window < 0;
    NativeWindowRuns window_runs;
    int window_run = 0;
    int mode = PPU_mode(ppu);
    int bpp = bpp_for_mode(mode, layer);
    unsigned pixel_mask = (1u << bpp) - 1u;
    int tile_size = PPU_bigTiles(ppu, layer) ? 16 : 8;
    int tile_shift = tile_size == 16 ? 4 : 3;
    int base_world_y = screen_y + 1 + ppu->vScroll[layer];
    int base_map_y = base_world_y >> tile_shift;
    int base_in_y = base_world_y & (tile_size - 1);
    int h_scroll = ppu->hScroll[layer];
    int base_map_row_address = PPU_bgTilemapAdr(ppu, layer) +
                               ((base_map_y & 31) << 5);
    BgOffsetPerTileState offset_state;
    bool offset_per_tile =
        bg_offset_per_tile_state(ppu, layer, &offset_state);
    int tile_address = PPU_bgTileAdr(ppu, layer);
    int tile_words = bpp * 4;
    int x = 0;
    if (PPU_mosaicEnabled(ppu, layer) && PPU_mosaicSize(ppu) > 1) {
        native_resolve_bg_mosaic(ppu, layer, screen_y, want_sub,
                                 main_pixels, sub_pixels, bands);
        return;
    }
    if (mode == 1 && layer < 2 &&
        ppu->virtualTilemap[layer].lookup != NULL &&
        (ppu->virtualTilemap[layer].flags &
         kPpuVirtualTilemapFlag_IncludeAuthentic) != 0u) {
        native_resolve_virtual_bg(ppu, layer, screen_y, want_sub,
                                  main_pixels, sub_pixels, bands);
        return;
    }
    if ((base_map_y & 32) != 0 && PPU_bgTilemapHigher(ppu, layer))
        base_map_row_address +=
            PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
    if ((!main_always && !main_variable) &&
        (!sub_always && !sub_variable)) return;
    if (main_variable || sub_variable)
        native_window_runs(ppu, layer, &window_runs);
    /* A tile's rank depends only on the mode, the layer and the entry's
     * priority bit. None of those change inside one scanline, so resolve both
     * ranks here instead of walking the rank table for every tile. */
    const uint8_t rank_for_priority[2] = {
        layer_rank(ppu, layer, 0), layer_rank(ppu, layer, 1)
    };
    while (x < kPpuXPixels) {
        int world_x, world_y;
        int map_x, map_y, in_x, in_y;
        int map_address;
        int sample_y;
        int run;
        uint16_t entry;
        uint64_t decoded_pixels = 0u;
        unsigned palette_base, rank;
        int tile, tile_base;
        if (offset_per_tile) {
            bg_vram_world_position_resolved(
                ppu, &offset_state, x, screen_y + 1,
                &world_x, &world_y);
            map_x = world_x >> tile_shift;
            map_y = world_y >> tile_shift;
            in_x = world_x & (tile_size - 1);
            in_y = world_y & (tile_size - 1);
            map_address = bg_tilemap_address(
                ppu, layer, map_x, map_y);
        } else {
            world_x = x + h_scroll;
            map_x = world_x >> tile_shift;
            map_y = base_map_y;
            in_x = world_x & (tile_size - 1);
            in_y = base_in_y;
            map_address = base_map_row_address + (map_x & 31);
            if ((map_x & 32) != 0 &&
                PPU_bgTilemapWider(ppu, layer))
                map_address += 0x400;
            map_address &= 0x7fff;
        }
        sample_y = in_y;
        run = 8 - (world_x & 7);
        entry = ppu->vram[map_address];
        if ((entry & 0x8000u) != 0u) sample_y = tile_size - 1 - sample_y;
        {
            int sample_x = (entry & 0x4000u) != 0u
                ? tile_size - 1 - in_x : in_x;
            tile = (entry & 0x3ffu) + (sample_x >> 3) +
                   ((sample_y >> 3) << 4);
        }
        tile_base = tile_address + tile * tile_words;
        if (bpp == 2) {
            decoded_pixels = decoded_2bpp_row(
                ppu, tile_base + (sample_y & 7));
        } else if (bpp == 4) {
            decoded_pixels = decoded_4bpp_row(
                ppu, tile_base + (sample_y & 7));
        } else {
            uint16_t planes[4];
            int row_address = tile_base + (sample_y & 7);
            for (int plane = 0; plane < 4; ++plane)
                planes[plane] = ppu->vram[
                    (row_address + plane * 8) & 0x7fff];
            for (int tile_x = 0; tile_x < 8; ++tile_x) {
                int bit = 7 - tile_x;
                unsigned value = 0u;
                for (int plane = 0; plane < 4; ++plane) {
                    value |= ((planes[plane] >> bit) & 1u) << (plane * 2);
                    value |= ((planes[plane] >> (bit + 8)) & 1u) <<
                             (plane * 2 + 1);
                }
                decoded_pixels |= (uint64_t)value << (tile_x * 8);
            }
        }
        if (bpp == 2)
            palette_base = (mode == 0 ? (unsigned)layer * 32u : 0u) +
                           ((entry >> 10) & 7u) * 4u;
        else if (bpp == 4)
            palette_base = ((entry >> 10) & 7u) * 16u;
        else
            palette_base = 0u;
        rank = rank_for_priority[(entry >> 13) & 1u];
        if (run > kPpuXPixels - x) run = kPpuXPixels - x;
        /* Most ordinary scanlines do not request a subscreen.  Keep that
         * invariant outside the eight-pixel group so its fixed-shift stores
         * do not retest main/sub visibility for every decoded pixel. */
        if (run == 8 && main_always && !sub_always &&
            !main_variable && !sub_variable) {
            uint16_t packed_base = native_pack_pixel(
                palette_base, rank, (unsigned)layer);
#if SR_PPU_TILE_SIMD
            native_apply_tile_simd(main_pixels + x, packed_base,
                                   decoded_pixels, bpp,
                                   (entry & 0x4000u) != 0u);
#else
#define APPLY_NATIVE_MAIN_PIXEL(offset_, value_) do {                     \
                unsigned value = (unsigned)(value_);                       \
                uint16_t packed = (uint16_t)(packed_base + value);          \
                uint16_t current = main_pixels[x + (offset_)];              \
                main_pixels[x + (offset_)] = value != 0u && packed > current\
                    ? packed : current;                                    \
            } while (0)
            if (bpp == 4) {
                uint32_t pixels = (uint32_t)decoded_pixels;
                if ((entry & 0x4000u) != 0u) {
                    APPLY_NATIVE_MAIN_PIXEL(0, (pixels >> 28) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(1, (pixels >> 24) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(2, (pixels >> 20) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(3, (pixels >> 16) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(4, (pixels >> 12) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(5, (pixels >> 8) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(6, (pixels >> 4) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(7, pixels & 15u);
                } else {
                    APPLY_NATIVE_MAIN_PIXEL(0, pixels & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(1, (pixels >> 4) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(2, (pixels >> 8) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(3, (pixels >> 12) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(4, (pixels >> 16) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(5, (pixels >> 20) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(6, (pixels >> 24) & 15u);
                    APPLY_NATIVE_MAIN_PIXEL(7, pixels >> 28);
                }
            } else if (bpp == 2) {
                uint16_t pixels = (uint16_t)decoded_pixels;
                if ((entry & 0x4000u) != 0u) {
                    APPLY_NATIVE_MAIN_PIXEL(0, (pixels >> 14) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(1, (pixels >> 12) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(2, (pixels >> 10) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(3, (pixels >> 8) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(4, (pixels >> 6) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(5, (pixels >> 4) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(6, (pixels >> 2) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(7, pixels & 3u);
                } else {
                    APPLY_NATIVE_MAIN_PIXEL(0, pixels & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(1, (pixels >> 2) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(2, (pixels >> 4) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(3, (pixels >> 6) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(4, (pixels >> 8) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(5, (pixels >> 10) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(6, (pixels >> 12) & 3u);
                    APPLY_NATIVE_MAIN_PIXEL(7, pixels >> 14);
                }
            } else {
                uint64_t pixels = decoded_pixels;
                if ((entry & 0x4000u) != 0u) {
                    APPLY_NATIVE_MAIN_PIXEL(0, (pixels >> 56) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(1, (pixels >> 48) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(2, (pixels >> 40) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(3, (pixels >> 32) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(4, (pixels >> 24) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(5, (pixels >> 16) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(6, (pixels >> 8) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(7, pixels & 0xffu);
                } else {
                    APPLY_NATIVE_MAIN_PIXEL(0, pixels & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(1, (pixels >> 8) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(2, (pixels >> 16) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(3, (pixels >> 24) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(4, (pixels >> 32) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(5, (pixels >> 40) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(6, (pixels >> 48) & 0xffu);
                    APPLY_NATIVE_MAIN_PIXEL(7, pixels >> 56);
                }
            }
#undef APPLY_NATIVE_MAIN_PIXEL
#endif
            x += 8;
            continue;
        }
#if SR_PPU_TILE_SIMD
        /* The main-only case above remains separate because it dominates
         * ordinary scanout. Extend the same exact winner operation to modes
         * that expose a subscreen without adding branches to that hot case. */
        if (run == 8 && !main_variable && !sub_variable) {
            uint16_t packed_base = native_pack_pixel(
                palette_base, rank, (unsigned)layer);
            if (main_always)
                native_apply_tile_simd(main_pixels + x, packed_base,
                                       decoded_pixels, bpp,
                                       (entry & 0x4000u) != 0u);
            if (sub_always)
                native_apply_tile_simd(sub_pixels + x, packed_base,
                                       decoded_pixels, bpp,
                                       (entry & 0x4000u) != 0u);
            x += 8;
            continue;
        }
#endif
        /* After the one scroll-clipped tile at the left edge, ordinary tiled
         * scanlines consist almost entirely of complete 8-pixel runs.  Spell
         * those fixed shifts out so every compiler can fold the source-index
         * arithmetic; the variable-span loop remains the window/clipping
         * fallback. */
        if (run == 8 && !main_variable && !sub_variable) {
            uint16_t packed_base = native_pack_pixel(
                palette_base, rank, (unsigned)layer);
#define APPLY_NATIVE_BG_PIXEL(offset_, value_) do {                         \
                unsigned value = (unsigned)(value_);                        \
                if (value != 0u) {                                          \
                    uint16_t packed = (uint16_t)(packed_base + value);       \
                    if (main_always && packed > main_pixels[x + (offset_)])  \
                        main_pixels[x + (offset_)] = packed;                 \
                    if (sub_always && packed > sub_pixels[x + (offset_)])    \
                        sub_pixels[x + (offset_)] = packed;                  \
                }                                                           \
            } while (0)
            if (bpp == 4) {
                uint32_t pixels = (uint32_t)decoded_pixels;
                if ((entry & 0x4000u) != 0u) {
                    APPLY_NATIVE_BG_PIXEL(0, (pixels >> 28) & 15u);
                    APPLY_NATIVE_BG_PIXEL(1, (pixels >> 24) & 15u);
                    APPLY_NATIVE_BG_PIXEL(2, (pixels >> 20) & 15u);
                    APPLY_NATIVE_BG_PIXEL(3, (pixels >> 16) & 15u);
                    APPLY_NATIVE_BG_PIXEL(4, (pixels >> 12) & 15u);
                    APPLY_NATIVE_BG_PIXEL(5, (pixels >> 8) & 15u);
                    APPLY_NATIVE_BG_PIXEL(6, (pixels >> 4) & 15u);
                    APPLY_NATIVE_BG_PIXEL(7, pixels & 15u);
                } else {
                    APPLY_NATIVE_BG_PIXEL(0, pixels & 15u);
                    APPLY_NATIVE_BG_PIXEL(1, (pixels >> 4) & 15u);
                    APPLY_NATIVE_BG_PIXEL(2, (pixels >> 8) & 15u);
                    APPLY_NATIVE_BG_PIXEL(3, (pixels >> 12) & 15u);
                    APPLY_NATIVE_BG_PIXEL(4, (pixels >> 16) & 15u);
                    APPLY_NATIVE_BG_PIXEL(5, (pixels >> 20) & 15u);
                    APPLY_NATIVE_BG_PIXEL(6, (pixels >> 24) & 15u);
                    APPLY_NATIVE_BG_PIXEL(7, pixels >> 28);
                }
            } else if (bpp == 2) {
                uint16_t pixels = (uint16_t)decoded_pixels;
                if ((entry & 0x4000u) != 0u) {
                    APPLY_NATIVE_BG_PIXEL(0, (pixels >> 14) & 3u);
                    APPLY_NATIVE_BG_PIXEL(1, (pixels >> 12) & 3u);
                    APPLY_NATIVE_BG_PIXEL(2, (pixels >> 10) & 3u);
                    APPLY_NATIVE_BG_PIXEL(3, (pixels >> 8) & 3u);
                    APPLY_NATIVE_BG_PIXEL(4, (pixels >> 6) & 3u);
                    APPLY_NATIVE_BG_PIXEL(5, (pixels >> 4) & 3u);
                    APPLY_NATIVE_BG_PIXEL(6, (pixels >> 2) & 3u);
                    APPLY_NATIVE_BG_PIXEL(7, pixels & 3u);
                } else {
                    APPLY_NATIVE_BG_PIXEL(0, pixels & 3u);
                    APPLY_NATIVE_BG_PIXEL(1, (pixels >> 2) & 3u);
                    APPLY_NATIVE_BG_PIXEL(2, (pixels >> 4) & 3u);
                    APPLY_NATIVE_BG_PIXEL(3, (pixels >> 6) & 3u);
                    APPLY_NATIVE_BG_PIXEL(4, (pixels >> 8) & 3u);
                    APPLY_NATIVE_BG_PIXEL(5, (pixels >> 10) & 3u);
                    APPLY_NATIVE_BG_PIXEL(6, (pixels >> 12) & 3u);
                    APPLY_NATIVE_BG_PIXEL(7, pixels >> 14);
                }
            } else {
                uint64_t pixels = decoded_pixels;
                if ((entry & 0x4000u) != 0u) {
                    APPLY_NATIVE_BG_PIXEL(0, (pixels >> 56) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(1, (pixels >> 48) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(2, (pixels >> 40) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(3, (pixels >> 32) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(4, (pixels >> 24) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(5, (pixels >> 16) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(6, (pixels >> 8) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(7, pixels & 0xffu);
                } else {
                    APPLY_NATIVE_BG_PIXEL(0, pixels & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(1, (pixels >> 8) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(2, (pixels >> 16) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(3, (pixels >> 24) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(4, (pixels >> 32) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(5, (pixels >> 40) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(6, (pixels >> 48) & 0xffu);
                    APPLY_NATIVE_BG_PIXEL(7, pixels >> 56);
                }
            }
#undef APPLY_NATIVE_BG_PIXEL
            x += 8;
            continue;
        }
        for (int offset = 0; offset < run;) {
            bool inside = false;
            int span_end = run;
            if (main_variable || sub_variable) {
                int screen_x = x + offset;
                while (window_run + 1 < window_runs.count &&
                       screen_x >= window_runs.edges[window_run + 1])
                    ++window_run;
                inside = window_runs.inside[window_run] != 0u;
                if (span_end > window_runs.edges[window_run + 1] - x)
                    span_end = window_runs.edges[window_run + 1] - x;
            }
            {
                bool show_main = main_always || (main_variable && !inside);
                bool show_sub = sub_always || (sub_variable && !inside);
                if (!show_main && !show_sub) {
                    offset = span_end;
                    continue;
                }
                for (; offset < span_end; ++offset) {
                    int source_x = (world_x + offset) & (tile_size - 1);
                    unsigned pixel, palette;
                    uint16_t packed;
                    if ((entry & 0x4000u) != 0u)
                        source_x = tile_size - 1 - source_x;
                    pixel = (unsigned)(decoded_pixels >>
                            ((source_x & 7) * bpp)) & pixel_mask;
                    if (pixel == 0u) continue;
                    palette = palette_base + pixel;
                    packed = native_pack_pixel(
                        palette, rank, (unsigned)layer);
                    if (show_main && packed > main_pixels[x + offset])
                        main_pixels[x + offset] = packed;
                    if (show_sub && packed > sub_pixels[x + offset])
                        sub_pixels[x + offset] = packed;
                }
            }
        }
        x += run;
    }
}

static void native_resolve_obj(Ppu *SR_RESTRICT ppu, int screen_y,
                               int obj_offset, bool want_sub,
                               uint16_t *SR_RESTRICT main_pixels,
                               uint16_t *SR_RESTRICT sub_pixels) {
    const unsigned obj_bit = 1u << kPpuOverlaySource_Obj;
    bool main_enabled = (ppu->screenEnabled[0] & obj_bit) != 0u;
    bool sub_enabled = want_sub &&
        (ppu->screenEnabled[1] & obj_bit) != 0u;
    bool main_windowed = (ppu->screenWindowed[0] & obj_bit) != 0u;
    bool sub_windowed = (ppu->screenWindowed[1] & obj_bit) != 0u;
    int uniform_window = main_windowed || sub_windowed
        ? native_window_uniform(ppu, kPpuOverlaySource_Obj) : 0;
    bool main_always = main_enabled &&
        (!main_windowed || uniform_window == 0);
    bool sub_always = sub_enabled &&
        (!sub_windowed || uniform_window == 0);
    bool main_variable = main_enabled && main_windowed && uniform_window < 0;
    bool sub_variable = sub_enabled && sub_windowed && uniform_window < 0;
    NativeWindowRuns window_runs;
    PpuObjSampleCache *cache;
    if ((!main_always && !main_variable) &&
        (!sub_always && !sub_variable)) return;
    cache = get_obj_sample_cache(ppu, screen_y, obj_offset, 0, 0, 0, 0);
    if (cache == NULL) return;
    if (main_variable || sub_variable)
        native_window_runs(ppu, kPpuOverlaySource_Obj, &window_runs);
    for (int run = 0;
         run < (main_variable || sub_variable ? window_runs.count : 1);
         ++run) {
        bool inside = (main_variable || sub_variable) &&
            window_runs.inside[run] != 0u;
        bool show_main = main_always || (main_variable && !inside);
        bool show_sub = sub_always || (sub_variable && !inside);
        int left = main_variable || sub_variable ? window_runs.edges[run] : 0;
        int right = main_variable || sub_variable
            ? window_runs.edges[run + 1] : kPpuXPixels;
        if (!show_main && !show_sub) continue;
        for (unsigned word = (unsigned)left / kPpuBitWordBits;
             word <= ((unsigned)right - 1u) / kPpuBitWordBits; ++word) {
            unsigned word_x = word * kPpuBitWordBits;
            PpuBitWord opaque = cache->opaque[word];
            if ((unsigned)left > word_x)
                opaque &= (PpuBitWord)~(PpuBitWord)0u <<
                    ((unsigned)left - word_x);
            if ((unsigned)right < word_x + kPpuBitWordBits)
                opaque &= ((PpuBitWord)1u <<
                    ((unsigned)right - word_x)) - 1u;
            while (opaque != 0u) {
                int x = (int)(word_x + lowest_set_bit_index(opaque));
                PpuZbufType encoded =
                    cache->pixels.data[x + kPpuExtraLeftRight];
                unsigned palette = encoded & 0xffu;
                unsigned rank = encoded >> 8;
                uint16_t packed = native_pack_pixel(
                    palette, rank, kPpuOverlaySource_Obj);
                if (show_main && packed > main_pixels[x])
                    main_pixels[x] = packed;
                if (show_sub && packed > sub_pixels[x])
                    sub_pixels[x] = packed;
                opaque &= opaque - 1u;
            }
        }
    }
}

static uint32_t native_final_rgb(const Ppu *ppu, uint16_t main, uint16_t sub,
                                 bool clipped, unsigned math_enabled,
                                 bool add_subscreen, bool subtract, bool half) {
    unsigned main_palette = main & 0xffu;
    unsigned main_layer = native_pixel_layer(main);
    /* Layer 5 is the backdrop, selected by CGADSUB bit 5. */
    bool eligible = main_layer <= 5u &&
        (math_enabled & (1u << main_layer)) != 0u;
    if (main_layer == kPpuOverlaySource_Obj && main_palette < 0xc0u)
        eligible = false;
    if (!eligible) return clipped ? 0u : ppu->cgramRgb[main_palette];

    const bool use_sub = add_subscreen && native_pixel_layer(sub) != 5u;
    const uint32_t color = clipped ? 0u : ppu->cgramColorMath[main_palette];
    const uint32_t second = use_sub
        ? ppu->cgramColorMath[sub & 0xffu] : pack_color_math(ppu->fixedColor);
    const uint8_t *map = half && (use_sub || !add_subscreen)
        ? ppu->brightnessMultHalf : ppu->brightnessMult;
    uint32_t channels;
    if (subtract) {
        /* The high bit in each lane prevents borrowing into its neighbor.
         * After subtraction it marks a nonnegative channel. Keep only the
         * five color bits of those channels and clamp the others to zero. */
        const uint32_t guards = (1u << 5) | (1u << 11) | (1u << 17);
        const uint32_t difference = (color | guards) - second;
        channels = difference & (((difference & guards) >> 5) * 31u);
    } else {
        channels = color + second;
    }
    return ((uint32_t)map[channels & 63u] << 16) |
           ((uint32_t)map[(channels >> 6) & 63u] << 8) |
           map[channels >> 12];
}

static uint16_t native_obj_cache_pixel(const PpuObjSampleCache *cache, int x) {
    PpuZbufType encoded;
    unsigned palette, rank;
    if (cache == NULL || x < -kPpuExtraLeftRight ||
        x >= kPpuXPixels + kPpuExtraLeftRight) return 0u;
    encoded = cache->pixels.data[x + kPpuExtraLeftRight];
    palette = encoded & 0xffu;
    if (palette == 0u) return 0u;
    rank = encoded >> 8;
    return native_pack_pixel(palette, rank, kPpuOverlaySource_Obj);
}

static uint32_t transform_obj_color(Ppu *ppu,int x,int y,uint32_t argb) {
    if(!ppu->objColorTransformsActive)return argb;
    PpuObjSampleCache *cache=get_scene_obj_sample_cache(ppu,y,0,0,0,0,0);
    if(!cache || !native_obj_cache_pixel(cache,x))return argb;
    const unsigned slot=cache->slots[x+kPpuExtraLeftRight];
    if(slot>=128)return argb;
    const SrPpuObjColorTransform *t=&ppu->objColorTransforms[slot];
    uint32_t result=argb&0xff000000u;
    for(unsigned c=0;c<3;++c) {
        const unsigned shift=16-8*c;
        unsigned value=((argb>>shift)&255u)*t->multiply[c]/256u+
            t->add[c]*ppu->brightnessMult[31]/255u;
        if(value>255)value=255;result|=value<<shift;
    }
    return result;
}

static void write_obj_attribute(Ppu *ppu, int x, int y, unsigned band,
                                int row, int origin) {
    if (!ppu->objAttributes.pixels[band] || row<0 ||
        ((uint64_t)row+1)*ppu->overlayRenderPitch[kPpuOverlaySource_Obj] > ppu->objAttributes.pixel_byte_size[band] ||
        ppu->overlayCaptures[kPpuOverlaySource_Obj].oamFirst != 0 ||
        ppu->overlayCaptures[kPpuOverlaySource_Obj].oamCount != 128) return;
    PpuObjSampleCache *cache = get_scene_obj_sample_cache(ppu,y,0,0,0,0,0);
    if (!cache || !native_obj_cache_pixel(cache,x)) return;
    const unsigned slot = cache->slots[x+kPpuExtraLeftRight];
    if (slot >= 128) return;
    uint32_t *out = (uint32_t *)(ppu->objAttributes.pixels[band] +
        (size_t)row * ppu->overlayRenderPitch[kPpuOverlaySource_Obj]);
    out[origin+x] = ppu->objAttributes.values[slot];
}

static void native_merge_packed_span(
        uint16_t *SR_RESTRICT main_pixels,
        uint16_t *SR_RESTRICT sub_pixels,
        const uint16_t *SR_RESTRICT source_main,
        const uint16_t *SR_RESTRICT source_sub, int count,
        bool merge_sub) {
    if (!merge_sub) {
        for (int offset = 0; offset < count; ++offset)
            if (source_main[offset] > main_pixels[offset])
                main_pixels[offset] = source_main[offset];
        return;
    }
    for (int offset = 0; offset < count; ++offset) {
        if (source_main[offset] > main_pixels[offset])
            main_pixels[offset] = source_main[offset];
        if (source_sub[offset] > sub_pixels[offset])
            sub_pixels[offset] = source_sub[offset];
    }
}

typedef struct NativeOverlayLinePlan {
    uint32_t *primary;
    uint32_t *packet_row;
    bool tile_packet, cpu_pixels, guard;
    uint8_t *tile_coverage;
    uint32_t *bands[3];
    uint8_t slot_for_rank[16];
    uint8_t slot_for_semantic[4];
    uint32_t *destinations[4];
    uint32_t *attributes[4];
    const PpuObjSampleCache *obj_samples;
    const uint8_t *coverage;
    bool transform_obj;
    const uint32_t *colors;
    uint32_t color_or;
    uint32_t custom_colors[kPpuCgramEntries];
    int origin, screen_y;
} NativeOverlayLinePlan;

static void native_overlay_palette(Ppu *ppu, int source, NativeOverlayLinePlan *plan) {
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    /* Share the current RGB palette for ordinary capture. Building a separate
     * 256-entry ARGB table for every source on every scanline was more work
     * than exporting the pixels. This remains line-local: CGRAM/brightness
     * changes are handled by the existing RGB cache, and fixed-color math is
     * still evaluated from this line's state. */
    plan->colors = ppu->cgramRgb;
    plan->color_or = 0xff000000u;
    if (capture->flags == kPpuOverlayFlag_MarkMainScreenWinner ||
        capture->flags == kPpuOverlayFlag_MarkVisibleMainWinner ||
        capture->flags == kPpuOverlayFlag_MarkOwningScreenWinner) {
        plan->color_or = 0xffffffffu;
        return;
    }
    if (source < kPpuOverlaySource_Obj) {
        if ((capture->flags & kPpuOverlayFlag_MarkBgHalfAdd) != 0u)
            plan->color_or = 0x80000000u;
        if ((capture->flags & kPpuOverlayFlag_ApplyBgFixedColorSubtract) != 0u) {
            for (unsigned palette = 0; palette < kPpuCgramEntries; ++palette)
                plan->custom_colors[palette] = color_rgb(ppu,
                    color_math(ppu->cgram[palette], ppu->fixedColor, true, false));
            plan->colors = plan->custom_colors;
        }
    } else if ((capture->flags & kPpuOverlayFlag_MarkObjColorMath) != 0u) {
        for (unsigned palette = 0; palette < kPpuCgramEntries; ++palette)
            plan->custom_colors[palette] = ppu->cgramRgb[palette] |
                (((palette - 0x80u) >> 4) >= 4u ? 0x80000000u : 0xff000000u);
        plan->colors = plan->custom_colors;
        plan->color_or = 0u;
    }
}

static void native_overlay_line_plan(Ppu *ppu, int source, int screen_y,
                                     NativeOverlayLinePlan *plan) {
    PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    int row;
    plan->screen_y=screen_y;
    plan->guard = false;
    plan->tile_coverage = source < 2 ? ppu->captureTileCoverage[source] : NULL;
    plan->tile_packet = source < 2 && (ppu->backgroundTileSources & (1u << source));
    plan->cpu_pixels = !plan->tile_packet || (ppu->backgroundCpuSources & (1u << source));
    /* Leave scratch palette storage untouched; only captures with special
     * color policies need it, and unbound rows are never exported. */
    plan->primary = NULL;
    plan->packet_row = background_packet_row(ppu, (unsigned)source, screen_y);
    plan->origin = 0;
    memset(plan->bands, 0, sizeof(plan->bands));
    memset(plan->attributes, 0, sizeof(plan->attributes));
    plan->obj_samples = NULL;
    if (ppu->overlayRenderBuffer[source] == NULL ||
        screen_y < capture->y0 || screen_y >= capture->y1) return;
    row = overlay_row(capture, screen_y);
    if (row < 0 || row >= kPpuBufHeight) return;
    plan->origin = surface_origin_x(
        ppu, ppu->overlayRenderPitch[source]);
    plan->primary = (uint32_t *)(ppu->overlayRenderBuffer[source] +
        (size_t)row * ppu->overlayRenderPitch[source]);
    /* Attribute destinations and OAM ownership are scanline invariants. The
     * pixel loop only needs the already-resolved winner and its value. Keep
     * this generic: the caller assigns the meaning of each attribute. */
    if (source == kPpuOverlaySource_Obj && capture->oamFirst == 0 &&
        capture->oamCount == 128) {
        const size_t pitch = ppu->overlayRenderPitch[source];
        for (unsigned band = 0; band < 4; ++band) {
            if (!ppu->objAttributes.pixels[band] ||
                ((uint64_t)row + 1) * pitch > ppu->objAttributes.pixel_byte_size[band])
                continue;
            plan->attributes[band] = (uint32_t *)(ppu->objAttributes.pixels[band] + row * pitch);
            if (!plan->obj_samples)
                plan->obj_samples = get_scene_obj_sample_cache(ppu, screen_y, 0, 0, 0, 0, 0);
        }
    }
    for (int band = 0; band < 3; ++band) {
        if (ppu->overlayRenderBands[source][band] != NULL)
            plan->bands[band] = (uint32_t *)(
                ppu->overlayRenderBands[source][band] +
                (size_t)row * ppu->overlayRenderPitch[source]);
    }
    plan->destinations[0] = plan->primary;
    for (unsigned band = 1; band < 4; ++band)
        plan->destinations[band] = plan->bands[band - 1] == plan->primary
            ? NULL : plan->bands[band - 1];
    memset(plan->slot_for_rank, 0, sizeof(plan->slot_for_rank));
    for (uint8_t priority = 0; priority < 4; ++priority)
        plan->slot_for_rank[layer_rank(ppu, source, priority) & 15u] =
            plan->destinations[priority] ? priority : 0u;
    for (unsigned semantic = 0; semantic < 4; ++semantic) {
        const unsigned band = source < 2
            ? (semantic == 1u ? 0u : semantic == 2u ? 1u : 2u) : semantic;
        plan->slot_for_semantic[semantic] = plan->destinations[band] ? band : 0u;
    }
    plan->coverage = source < 2
        ? ppu->captureTileCoverage[source] + plan->origin : NULL;
    plan->transform_obj = source == kPpuOverlaySource_Obj &&
        ppu->objColorTransformsActive && capture->oamFirst == 0 &&
        capture->oamCount == 128 &&
        !(capture->flags & (kPpuOverlayFlag_MarkMainScreenWinner |
            kPpuOverlayFlag_MarkOwningScreenWinner | kPpuOverlayFlag_MarkVisibleMainWinner));
    native_overlay_palette(ppu, source, plan);
}

static uint32_t native_overlay_color(const NativeOverlayLinePlan *plan,
                                      unsigned palette) {
    return plan->colors[palette] | plan->color_or;
}

static void native_write_overlay_packed(
        Ppu *ppu, int source, int x, uint16_t packed,
        uint8_t semantic_band, NativeOverlayLinePlan *plan) {
    if (plan->primary == NULL || !plan->cpu_pixels) return;
    /* Destination routing and capture policy do not change between pixels.
     * The row plan also folds unbound bands back into the primary surface. */
    unsigned band = source == kPpuOverlaySource_Obj || semantic_band == 0xffu
        ? plan->slot_for_rank[native_pixel_rank(packed) & 15u]
        : semantic_band < 4u ? plan->slot_for_semantic[semantic_band]
        : source < 2 ? plan->slot_for_semantic[0] : 0u;
    const uint8_t bit = (uint8_t)(1u << band);
    if (plan->coverage && (plan->coverage[x] & bit)) return;
    uint32_t *packet_row = plan->packet_row;
    if (packet_row && !plan->tile_packet)
        background_packet_write(packet_row, (unsigned)(plan->origin + x), band,
            (packed & 0xffu) + 1u);
    uint32_t color = native_overlay_color(plan, packed & 0xffu);
    if (plan->transform_obj)
        color = transform_obj_color(ppu, x, plan->screen_y, color);
    plan->destinations[band][plan->origin + x] = color;
    if (plan->attributes[band] && plan->obj_samples &&
        native_obj_cache_pixel(plan->obj_samples, x)) {
        const unsigned slot = plan->obj_samples->slots[x + kPpuExtraLeftRight];
        if (slot < 128)
            plan->attributes[band][plan->origin + x] = ppu->objAttributes.values[slot];
    }
    ppu->overlayRenderContentMask[source] |= bit;
}

/* Resolve authored tiles once per tile run directly into the BG capture.
 * Ordinary export skips the owned bands, so no completed frame is repainted.
 * Base source/winner buffers remain available to authentic output and maths. */
static void native_capture_tile_run(Ppu *ppu, int layer, int x, int run,
        int fine_x, int fine_y, int step, const SrPpuCaptureTile *tile,
        NativeOverlayLinePlan *plan, uint32_t backing) {
    const bool replace = (tile->flags & SR_PPU_CAPTURE_TILE_REPLACE) != 0u;
    /* A band-only provider can return a tile without changing its pixels.
     * Empty rows own no lanes, so they need neither a packet edit overlay nor
     * CPU capture work. Keep native source/band resolution independent. */
    if (!replace && !(tile->black_rows[fine_y] | tile->transparent_rows[fine_y]))
        return;
    const bool blank = (tile->flags & SR_PPU_CAPTURE_TILE_BLANK) != 0u;
    const uint8_t *character = (tile->flags & SR_PPU_CAPTURE_TILE_CHARACTER) ? tile->character : NULL;
    const int band = tile->band == 1u ? 0 : tile->band == 2u ? 1 : 2;
    uint32_t *target = band ? plan->bands[band - 1] : plan->primary;
    if (plan->tile_packet) {
        background_packet_tile(ppu, layer, plan->screen_y, x, run, fine_x, fine_y,
            step, tile->entry, (unsigned)band, true, replace, blank,
            tile->black_rows[fine_y], tile->transparent_rows[fine_y], character);
        if (!plan->cpu_pixels) return;
    }
    unsigned row = (tile->entry & 0x8000u) ? 7 - fine_y : fine_y;
    uint32_t decoded = replace && !blank && !character ? decoded_4bpp_row(ppu,
        PPU_bgTileAdr(ppu, layer) + (tile->entry & 1023u) * 16 + row) : 0u;
    if (replace && !blank && character)
        for (unsigned x = 0; x < 8; ++x) {
            const unsigned bit = 7 - x;
            const unsigned pixel = ((character[row * 2] >> bit) & 1u) |
                (((character[row * 2 + 1] >> bit) & 1u) << 1) |
                (((character[row * 2 + 16] >> bit) & 1u) << 2) |
                (((character[row * 2 + 17] >> bit) & 1u) << 3);
            decoded |= pixel << (x * 4);
        }
    unsigned palette = ((tile->entry >> 10) & 7u) * 16u;
    uint32_t *packet_row = plan->tile_packet ? NULL : plan->packet_row;
    for (int offset = 0; offset < run; ++offset) {
        const int px = fine_x + offset * step;
        const int column = plan->origin + x + offset;
        const bool black = (tile->black_rows[fine_y] & (0x80u >> px)) != 0u;
        const bool transparent = (tile->transparent_rows[fine_y] & (0x80u >> px)) != 0u;
        if (transparent) {
            if (packet_row) packet_row[column] = UINT32_C(0x80000000);
            plan->tile_coverage[column] = kCaptureTileOwnedBands;
            plan->primary[column] = 0u;
            for (unsigned priority = 0; priority < 3; ++priority)
                if (plan->bands[priority]) plan->bands[priority][column] = 0u;
            continue;
        }
        if (!replace && !black) continue;
        unsigned coverage = replace ? kCaptureTileOwnedBands : (1u << band);
        if (replace) {
            if (packet_row) {
                packet_row[column] |= UINT32_C(0x80000000);
                background_packet_write(packet_row, (unsigned)column, 0,
                    backing ? 258u : 0u);
            }
            plan->primary[column] = backing;
            if (backing) {
                if (!plan->guard) ppu->overlayRenderContentMask[layer] |= 1u;
                coverage |= kCaptureTileOpaque;
            }
        }
        unsigned character_x = (tile->entry & 0x4000u) ? 7 - px : px;
        unsigned pixel = (decoded >> (character_x * 4)) & 15u;
        if (target != NULL && (black || pixel)) {
            if (packet_row) background_packet_write(packet_row, (unsigned)column,
                (unsigned)band, black ? 257u : palette + pixel + 1u);
            target[column] = black ? 0xff000000u : native_overlay_color(plan, palette + pixel);
            if (!plan->guard) ppu->overlayRenderContentMask[layer] |= (uint8_t)(1u << band);
            /* An ordinary opaque backing ties with a far-band edit. High
             * priority wins over it; otherwise ordinary precedes far. */
            if (!(coverage & kCaptureTileOpaque) || band != 2)
                coverage = (coverage & kCaptureTileOwnedBands) | kCaptureTileOpaque |
                    ((unsigned)band << kCaptureTileWinnerShift);
        }
        plan->tile_coverage[column] = (uint8_t)coverage;
    }
}

static bool native_capture_tile_lookup(Ppu *ppu, unsigned layer,
        int32_t x, int32_t y, SrPpuCaptureTile *tile) {
    const SrPpuCaptureTileBinding *binding = &ppu->captureTiles[layer];
    PpuCaptureTileCacheEntry *cache = NULL;
    if (ppu->captureTileStableMask & (1u << layer)) {
        /* One screen-width of columns, tagged by both coordinates. Collisions
         * only cause another callback; negative coordinates wrap unsigned. */
        cache = &ppu->captureTileCache[layer][(uint32_t)x % kPpuCaptureTileCacheSize];
        if (cache->valid && cache->x == x && cache->y == y) {
            *tile = cache->tile;
            return cache->found;
        }
    }
    *tile = (SrPpuCaptureTile){0};
    bool found = binding->lookup && binding->lookup(binding->user_data, x, y, tile);
    if (tile->band > 2 || (tile->flags & ~15u) ||
        ((tile->flags & (SR_PPU_CAPTURE_TILE_FOLLOW_POLICY | SR_PPU_CAPTURE_TILE_CHARACTER)) &&
         !(tile->flags & SR_PPU_CAPTURE_TILE_REPLACE))) found = false;
    if (cache) *cache = (PpuCaptureTileCacheEntry){
        .tile = *tile, .x = x, .y = y, .valid = true, .found = found,
    };
    return found;
}

static bool native_capture_tile_extends_source(const SrPpuCaptureTile *tile) {
    return (tile->flags & SR_PPU_CAPTURE_TILE_REPLACE) &&
        !(tile->flags & SR_PPU_CAPTURE_TILE_FOLLOW_POLICY);
}

static void native_capture_tiles_line(Ppu *ppu, int layer, int screen_y,
                                       NativeOverlayLinePlan *colors) {
    const SrPpuCaptureTileBinding *edits = &ppu->captureTiles[layer];
    const PpuVirtualTilemapBinding *world = &ppu->virtualTilemap[layer];
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[layer];
    NativeLayerWindowPlan windows;
    PpuWidescreenLayerPolicy policy;
    SrPpuCaptureTile cached = {0};
    SrPpuCaptureTile authored = {0};
    int last_tx = INT_MIN, last_ty = INT_MIN;
    int last_authored_tx = INT_MIN;
    bool found = false;
    bool authored_found = false;
    if ((!edits->lookup && !edits->apron) || !world->lookup ||
        PPU_forcedBlank(ppu) || bpp_for_mode(PPU_mode(ppu), layer) != 4 ||
        !capture_surface_bound(ppu, layer) ||
        screen_y < capture->y0 || screen_y >= capture->y1) return;
    /* Native guard columns obey per-layer limits so a short repeating BG
     * cannot wrap into the vertical margins. Explicit authored tiles may
     * extend those limits: capture/framing already includes their bounds. */
    bool native_visible = true;
    if (screen_y < 0) {
        if (((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
             -screen_y > ppu->verticalMarginTopRows[layer]) ||
            (ppu->wsLayerExtentTop[layer] != kPpuWidescreenExtentAvailable &&
             -screen_y > ppu->wsLayerExtentTop[layer])) native_visible = false;
    } else if (screen_y >= kPpuYPixels) {
        const int distance = screen_y - (kPpuYPixels - 1);
        if (((ppu->verticalMarginLayerClip & (1u << layer)) != 0u &&
             distance > ppu->verticalMarginBottomRows[layer]) ||
            (ppu->wsLayerExtentBottom[layer] != kPpuWidescreenExtentAvailable &&
             distance > ppu->wsLayerExtentBottom[layer])) native_visible = false;
    }
    if (!native_visible && !edits->lookup) return;
    if (!colors->primary) return;
    native_layer_window_plan(ppu, layer, true, &windows);
    const bool owner_sub = (ppu->screenEnabled[0] & (1u << layer)) == 0u;
    const unsigned visibility = owner_sub ? windows.sub_mode : windows.main_mode;
    if (!visibility) return;
    policy = PpuResolveWidescreenLayerPolicy(ppu, (uint8_t)layer, screen_y);
    const int mosaic = PPU_mosaicEnabled(ppu, layer) ? PPU_mosaicSize(ppu) : 1;
    int sample_y = screen_y + 1;
    sample_y -= ((sample_y % mosaic) + mosaic) % mosaic;
    const int wy = world->camera_y + sample_y +
        wrapped_delta10(ppu->vScroll[layer], world->vscroll_anchor);
    const int ty = floor_div8(wy), fy = wy - ty * 8;
    const int dx = world->camera_x +
        wrapped_delta10(ppu->hScroll[layer], world->hscroll_anchor);
    const uint32_t backing = PpuOverlayTransparentFillColor(ppu, layer);
    const int left = capture->x0 - (int)edits->apron;
    const int right = capture->x1 + (int)edits->apron;
    const int extent_row = clamp_int(screen_y, 0, kPpuYPixels - 1);
    const unsigned extent_left = ppu->wsLayerExtentLeft[layer][extent_row];
    const unsigned extent_right = ppu->wsLayerExtentRight[layer][extent_row];
    const int native_left = extent_left == kPpuWidescreenExtentAvailable ?
        left : -(int)extent_left;
    const int native_right = extent_right == kPpuWidescreenExtentAvailable ?
        right : kPpuXPixels + (int)extent_right;
    /* Bindings are checked at the ABI boundary, but also defend against a
     * later surface rebind or component-level caller shrinking storage. */
    const int width = (int)(ppu->overlayRenderPitch[layer] / sizeof(uint32_t));
    if (left + colors->origin < 0 || right + colors->origin > width ||
        width > kPpuSurfaceWidth) return;
    for (int x = left; x < right;) {
        if (!edits->lookup && x == capture->x0) x = capture->x1;
        if (x >= right) break;
        int end = x < capture->x0 ? capture->x0 :
            x < capture->x1 ? capture->x1 : right;
        if (x < 0 && end > 0) end = 0;
        if (x < kPpuXPixels && end > kPpuXPixels) end = kPpuXPixels;
        if (x < native_left && end > native_left) end = native_left;
        if (x < native_right && end > native_right) end = native_right;
        int fetch_x = x - ((x % mosaic) + mosaic) % mosaic;
        int source_x = fetch_x;
        const bool mapped = x >= native_left && x < native_right &&
            PpuMapWidescreenLayerXWithPolicy(ppu, (uint8_t)layer,
                fetch_x, &source_x, &policy);
        bool authored_replace = false;
        int authored_run = INT_MAX;
        if (edits->lookup && (!mapped || source_x != fetch_x)) {
            /* Explicit scenery belongs to its unreflected world position.
             * The edge policy fills gaps only; folding first would replace
             * painted extensions with a copy of the original room. Cache
             * misses too, and stop at the next authored tile boundary even
             * when the fallback's reflected tile ends somewhere else. */
            const int wx = dx + fetch_x, tx = floor_div8(wx);
            authored_run = mosaic > 1 ? mosaic - (((x % mosaic) + mosaic) % mosaic) :
                8 - (wx - tx * 8);
            if (tx != last_authored_tx) {
                authored_found = native_capture_tile_lookup(ppu, (unsigned)layer, tx, ty, &authored);
                last_authored_tx = tx;
            }
            authored_replace = authored_found && native_capture_tile_extends_source(&authored);
            if (authored_replace) source_x = fetch_x;
        }
        if (!mapped && !authored_replace) {
            x += authored_run < end - x ? authored_run : end - x;
            continue;
        }
        int wx = dx + source_x, tx = floor_div8(wx), fx = wx - tx * 8;
        int step = mosaic > 1 ? 0 :
            !authored_replace && (x < 0 || x >= kPpuXPixels) &&
            policy.fill == kPpuWidescreenBandFill_Mirror ? -1 : 1;
        int run = mosaic > 1 ? mosaic - (((x % mosaic) + mosaic) % mosaic) :
            step > 0 ? 8 - fx : fx + 1;
        if (run > authored_run) run = authored_run;
        if (run > end - x) run = end - x;
        if (step < 0 && policy.motion == kPpuWidescreenMotion_NormalScroll &&
            run > source_x + 1) run = source_x + 1;
        if (!authored_replace && (tx != last_tx || ty != last_ty)) {
            found = native_capture_tile_lookup(ppu, (unsigned)layer, tx, ty, &cached);
            last_tx = tx; last_ty = ty;
        }
        SrPpuCaptureTile tile = authored_replace ? authored : cached;
        bool draw = (authored_replace || found) &&
            (native_visible || native_capture_tile_extends_source(&tile));
        if (native_visible && (!draw || !(tile.flags & SR_PPU_CAPTURE_TILE_REPLACE)) &&
            (x < capture->x0 || x >= capture->x1)) {
            if (!draw) tile = (SrPpuCaptureTile){0};
            uint16_t entry;
            if (world->lookup(world->context, tx, ty, &entry) == kPpuVirtualTilemapLookup_Found) {
                tile.flags = SR_PPU_CAPTURE_TILE_REPLACE;
                tile.entry = entry;
                tile.band = (entry & 0x2000u) ? 2u : 1u;
                draw = true;
                if (world->band_lookup)
                    (void)world->band_lookup(world->context, tx, ty, entry, &tile.band);
                if (tile.band > 2) draw = false;
            }
            /* A finite source ending here does not erase an authored black
             * or transparent pixel mask. It still owns those guard pixels. */
        }
        if (draw && visibility == 1u) {
            native_capture_tile_run(ppu, layer, x, run, fx, fy, step,
                                    &tile, colors, backing);
        } else if (draw) {
            /* Windows can split a tile; decode only visible runs. */
            int offset = 0;
            while (offset < run) {
                if (visibility == 2u && native_window_plan_inside(&windows, x + offset)) {
                    ++offset; continue;
                }
                int start = offset++;
                while (offset < run && (visibility != 2u ||
                       !native_window_plan_inside(&windows, x + offset))) ++offset;
                native_capture_tile_run(ppu, layer, x + start, offset - start,
                    fx + start * step, fy, step, &tile, colors, backing);
            }
        }
        x += run;
    }
}

static void native_write_obj_range_capture(Ppu *ppu, int screen_y,
        int obj_offset, PpuObjRangeCapture *capture, bool winners) {
    PpuObjSampleCache *cache;
    uint32_t *row;
    int origin, left, right;
    if (capture->count == 0u || capture->pixels == NULL ||
        screen_y < capture->y0 || screen_y >= capture->y1 ||
        capture->x1 <= 0 || capture->x0 >= kPpuXPixels) return;
    cache = get_obj_sample_cache(
        ppu, screen_y, obj_offset,
        winners ? 0 : capture->first, winners ? 0 : capture->count, 0, 0);
    if (cache == NULL) return;
    row = (uint32_t *)(capture->pixels +
        (size_t)screen_y * capture->pitch);
    origin = surface_origin_x(ppu, capture->pitch);
    left = capture->x0 < 0 ? 0 : capture->x0;
    right = capture->x1 > kPpuXPixels ? kPpuXPixels : capture->x1;
    for (int x = left; x < right; ++x) {
        uint16_t packed = native_obj_cache_pixel(cache, x);
        if (packed == 0u) continue;
        const unsigned slot = cache->slots[x + kPpuExtraLeftRight];
        if (!winners ||
            (slot >= capture->first && slot < capture->first + capture->count))
            row[origin + x] = color_argb(ppu, ppu->cgram[packed & 0xffu]);
    }
}

/* The tile resolvers update packed winners in place. When nothing needs
 * individual layer pixels, the same scratch rows can hold every source. */
static void native_resolve_wide_tiled_layers(Ppu *ppu, int screen_y,
        bool want_sub, int left, int right, uint16_t *main, uint16_t *sub,
        unsigned excluded_layers) {
    const int origin = kPpuExtraLeftRight;
    const unsigned visible = ppu->screenEnabled[0] |
        (want_sub ? ppu->screenEnabled[1] : 0u);
    for (int layer = 0; layer < 3; ++layer) {
        if (!((visible & ~excluded_layers) & (1u << layer))) continue;
        const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[layer];
        if (binding->flags & kPpuVirtualTilemapFlag_IncludeAuthentic && binding->lookup) {
            native_resolve_virtual_bg_span(ppu, layer, screen_y, want_sub,
                left, right, origin, main, sub, NULL);
            continue;
        }
        native_resolve_bg(ppu, layer, screen_y, want_sub,
            main + origin, sub + origin, NULL);
        const PpuWidescreenLayerPolicy policy =
            PpuResolveWidescreenLayerPolicy(ppu, (uint8_t)layer, screen_y);
        if (binding->lookup && policy.fill != kPpuWidescreenBandFill_Mirror &&
                policy.fill != kPpuWidescreenBandFill_Repeat) {
            native_resolve_virtual_bg_span(ppu, layer, screen_y, want_sub,
                left, 0, origin, main, sub, NULL);
            native_resolve_virtual_bg_span(ppu, layer, screen_y, want_sub,
                kPpuXPixels, right, origin, main, sub, NULL);
        } else {
            native_resolve_vram_bg_span(ppu, layer, screen_y, want_sub, false,
                left, 0, origin, main, sub);
            native_resolve_vram_bg_span(ppu, layer, screen_y, want_sub, false,
                kPpuXPixels, right, origin, main, sub);
        }
    }
}

static bool render_native_wide_line(Ppu *ppu, int screen_y,
        uint32_t *row, int origin, bool dual_authentic,
        uint32_t *authentic_row, int authentic_origin, bool extract_bg3) {
    uint16_t *main_pixels = ppu->nativeLineScratch.mainPixels;
    uint16_t *sub_pixels = ppu->nativeLineScratch.subPixels;
    uint16_t backdrop = native_pack_pixel(0u, 1u, 5u);
    const bool mode7 = PPU_mode(ppu) == 7;
    bool want_sub = PPU_addSubscreen(ppu) || PPU_pseudoHires(ppu) ||
        (mode7 && ppu->screenEnabled[1] != 0u);
    bool authentic_y = screen_y >= 0 && screen_y < kPpuYPixels;
    int left = -ppu->extraLeftCur;
    int right = kPpuXPixels + ppu->extraRightCur;
    const bool capture_masks = capture_masks_wanted(ppu);
    if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
    for (int x = left; x < right; ++x) {
        int index = x + kPpuExtraLeftRight;
        main_pixels[index] = backdrop;
        if (want_sub) sub_pixels[index] = backdrop;
    }
    if (mode7) {
        native_resolve_mode7_layer_span(
            ppu, 0, screen_y, want_sub, left, right,
            kPpuExtraLeftRight, main_pixels, sub_pixels);
        if (PPU_m7extBg(ppu))
            native_resolve_mode7_layer_span(ppu, 1, screen_y, want_sub,
                left, right, kPpuExtraLeftRight, main_pixels, sub_pixels);
    } else {
        native_resolve_wide_tiled_layers(ppu, screen_y, want_sub,
            left, right, main_pixels, sub_pixels,
            extract_bg3 ? 1u << kPpuOverlaySource_Bg3 : 0u);
    }
    if (authentic_y)
        native_resolve_obj(
            ppu, screen_y, 0, want_sub,
            main_pixels + kPpuExtraLeftRight,
            sub_pixels + kPpuExtraLeftRight);
    if (left < 0 || right > kPpuXPixels) {
        NativeLayerWindowPlan obj_visibility;
        if (!mode7) native_layer_window_plan(ppu, kPpuOverlaySource_Obj,
            want_sub, &obj_visibility);
        PpuObjSampleCache *obj_cache = NULL;
        for (int side = 0; side < 2; ++side) {
            int span_left = side == 0 ? left : kPpuXPixels;
            int span_right = side == 0 ? 0 : right;
            if (span_left >= span_right) continue;
            bool show_main, show_sub;
            if (mode7) {
                show_main = source_visible_on_screen(ppu, kPpuOverlaySource_Obj, false, span_left);
                show_sub = want_sub && source_visible_on_screen(ppu, kPpuOverlaySource_Obj, true, span_left);
            } else {
                const bool inside = native_window_plan_inside(&obj_visibility, span_left);
                show_main = obj_visibility.main_mode == 1u ||
                    (obj_visibility.main_mode == 2u && !inside);
                show_sub = obj_visibility.sub_mode == 1u ||
                    (obj_visibility.sub_mode == 2u && !inside);
            }
            /* The PPU window state is constant beyond each authentic edge. */
            if (!show_main && !show_sub) continue;
            if (!obj_cache) obj_cache = get_obj_sample_cache(ppu, screen_y, 0, 0, 0, 0, 0);
            for (int x = span_left; x < span_right; ++x) {
                int index = x + kPpuExtraLeftRight;
                uint16_t packed = native_obj_cache_pixel(obj_cache, x);
                if (show_main && packed > main_pixels[index])
                    main_pixels[index] = packed;
                if (show_sub && packed > sub_pixels[index])
                    sub_pixels[index] = packed;
            }
        }
    }
    {
        NativeWindowRuns color_runs;
        unsigned clip = PPU_clipMode(ppu);
        unsigned prevent = PPU_preventMathMode(ppu);
        unsigned math_enabled = PPU_mathEnabled(ppu);
        bool add_subscreen = PPU_addSubscreen(ppu);
        bool subtract = PPU_subtractColor(ppu);
        bool half = PPU_halfColor(ppu);
        native_window_runs(ppu, 5, &color_runs);
        for (int run = 0; run < color_runs.count; ++run) {
            bool inside = color_runs.inside[run] != 0u;
            bool clipped = clip == 3u || (clip == 2u && inside) ||
                           (clip == 1u && !inside);
            bool prevented = prevent == 3u || (prevent == 2u && inside) ||
                             (prevent == 1u && !inside);
            bool simple_color = prevented || math_enabled == 0u ||
                (!add_subscreen && ppu->fixedColor == 0u && !half);
            for (int x = color_runs.edges[run];
                 x < color_runs.edges[run + 1]; ++x) {
                int index = x + kPpuExtraLeftRight;
                uint16_t main = main_pixels[index];
                uint16_t sub = add_subscreen ? sub_pixels[index] : backdrop;
                uint32_t color = simple_color
                    ? (clipped ? 0u : ppu->cgramRgb[main & 0xffu])
                    : native_final_rgb(
                        ppu, main, sub, clipped, math_enabled,
                        add_subscreen, subtract, half);
                unsigned palette = main & 0xffu;
                if (native_pixel_layer(main) == kPpuOverlaySource_Obj)
                    palette = (palette - 0x80u) >> 4;
                row[origin + x] = color;
                if (capture_masks)
                    ppu->bgBuffers[0].data[index] = (PpuZbufType)(
                        (native_pixel_rank(main) << 8) | palette);
                if (dual_authentic)
                    authentic_row[authentic_origin + x] = color;
            }
        }
        for (int side = 0; side < 2; ++side) {
            int span_left = side == 0 ? left : kPpuXPixels;
            int span_right = side == 0 ? 0 : right;
            bool clipped = clip == 3u || clip == 1u;
            bool prevented = prevent == 3u || prevent == 1u;
            bool simple_color = prevented || math_enabled == 0u ||
                (!add_subscreen && ppu->fixedColor == 0u && !half);
            for (int x = span_left; x < span_right; ++x) {
                int index = x + kPpuExtraLeftRight;
                uint16_t main = main_pixels[index];
                uint16_t sub = add_subscreen ? sub_pixels[index] : backdrop;
                unsigned palette = main & 0xffu;
                row[origin + x] = simple_color
                    ? (clipped ? 0u : ppu->cgramRgb[palette])
                    : native_final_rgb(
                        ppu, main, sub, clipped, math_enabled,
                        add_subscreen, subtract, half);
                if (native_pixel_layer(main) == kPpuOverlaySource_Obj)
                    palette = (palette - 0x80u) >> 4;
                if (capture_masks)
                    ppu->bgBuffers[0].data[index] = (PpuZbufType)(
                        (native_pixel_rank(main) << 8) | palette);
            }
        }
    }
    return true;
}

/* A full-width BG3 HUD is the only source that needs an individual row.
 * Export it independently and resolve the world into shared winner rows. */
static void native_extract_bg3_line(Ppu *ppu, int screen_y) {
    const int source = kPpuOverlaySource_Bg3;
    const bool owner_sub = (ppu->screenEnabled[0] & (1u << source)) == 0u;
    const uint16_t *capture_row;
    uint16_t *main = ppu->nativeLineScratch.layerMain[source];
    uint16_t *sub = ppu->nativeLineScratch.layerSub[source];
    capture_row = owner_sub ? sub : main;
    if (!(ppu->screenEnabled[owner_sub] & (1u << source))) return;
    memset(owner_sub ? sub : main, 0, kPpuXPixels * sizeof(*main));
    native_resolve_bg(ppu, source, screen_y, owner_sub, main, sub, NULL);
    NativeOverlayLinePlan plan;
    native_overlay_line_plan(ppu, source, screen_y, &plan);
    for (int x = 0; x < kPpuXPixels; ++x)
        if (capture_row[x]) native_write_overlay_packed(ppu, source, x,
            capture_row[x], 0xffu, &plan);
}

/* Capture-aware native scanout.  Resolve each source once into a packed
 * scanline, export requested source pixels, then merge the surviving sources.
 * This preserves overlay/removal ownership while keeping tile and OAM walks
 * outside the destination-pixel loop. */
static bool render_native_capture_line(Ppu *ppu, int screen_y,
        uint32_t *row, int origin, bool authentic, bool dual_authentic,
        uint32_t *authentic_row, int authentic_origin) {
    PpuNativeLineScratch *scratch = &ppu->nativeLineScratch;
    uint16_t (*layer_main)[kPpuBufWidth] = scratch->layerMain;
    uint16_t (*layer_sub)[kPpuBufWidth] = scratch->layerSub;
    uint16_t *main_pixels = scratch->mainPixels;
    uint16_t *sub_pixels = scratch->subPixels;
    uint16_t *original_main = scratch->originalMain;
    uint16_t *original_sub = scratch->originalSub;
    uint8_t (*bands)[kPpuBufWidth] = scratch->bands;
    bool bg_active[4] = {false};
    bool resolved_span[kPpuOverlaySource_Count] = {false};
    uint8_t source_mask = (uint8_t)(1u << kPpuOverlaySource_Obj);
    NativeOverlayLinePlan overlay_plans[kPpuOverlaySource_Count];
    uint16_t backdrop = native_pack_pixel(0u, 1u, 5u);
    const bool capture_masks = capture_masks_wanted(ppu);
    /* The composed subscreen is read only where colour math or a hires mode
     * can consume it.  A single source additionally needs its own subscreen
     * rendering when the overlay capture owns it there: Marahna authors BG1
     * subscreen-only and adds it to main-screen BG2 with colour math, so the
     * capture contract cannot equate "capture" with "the main pass" (see the
     * owner_sub export below).  Tracking that need per source keeps ordinary
     * main-only layers on the single-store path across a line where one other
     * source is subscreen-owned. */
    bool output_needs_sub = PPU_addSubscreen(ppu) || PPU_pseudoHires(ppu) ||
        PPU_mode(ppu) == 5 || PPU_mode(ppu) == 6;
    bool source_needs_sub[kPpuOverlaySource_Count];
    uint8_t full_add_mask = 0u, main_winner_mask = 0u, visible_winner_mask = 0u;
    uint8_t sub_winner_mask = 0u;
    bool removes_source = false;
    int obj_offset = authentic ? ppu->authenticObjOffsetX : 0;
    int left = authentic ? 0 : -ppu->extraLeftCur;
    int right = authentic ? kPpuXPixels
                            : kPpuXPixels + ppu->extraRightCur;
    PpuObjSampleCache *obj_capture_cache = NULL;
    PpuObjSampleCache *obj_removed_cache = NULL;
    PpuOverlayCapture *obj_capture =
        &ppu->overlayCaptures[kPpuOverlaySource_Obj];
    NativeLayerWindowPlan obj_visibility;
    bool authentic_y = screen_y >= 0 && screen_y < kPpuYPixels;
    if (PPU_mode(ppu) == 7) {
        source_mask |= 1u;
        if (PPU_m7extBg(ppu)) source_mask |= 2u;
    } else {
        for (int layer = 0; layer < 4; ++layer)
            if (bpp_for_mode(PPU_mode(ppu), layer) != 0)
                source_mask |= (uint8_t)(1u << layer);
    }
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        const PpuOverlayCapture *source_capture =
            &ppu->overlayCaptures[source];
        bool source_capture_line = capture_surface_bound(ppu, source) &&
            source_capture->x1 > source_capture->x0 &&
            screen_y >= source_capture->y0 &&
            screen_y < source_capture->y1 &&
            (source != kPpuOverlaySource_Obj ||
             source_capture->oamCount != 0u);
        bool source_owner_sub =
            (ppu->screenEnabled[0] & (1u << source)) == 0u;
        source_needs_sub[source] = output_needs_sub ||
            (source_capture_line && source_owner_sub);
        if (source_capture_line && (source_capture->flags &
                kPpuOverlayFlag_MarkFullAddSubscreen) != 0u)
            full_add_mask |= (uint8_t)(1u << source);
        if (source_capture_line && (source_capture->flags &
                kPpuOverlayFlag_RemoveFromGame) != 0u)
            removes_source = true;
        if (capture_surface_bound(ppu, source) &&
                source_capture->x1 > source_capture->x0 &&
                screen_y >= source_capture->y0 && screen_y < source_capture->y1 &&
                (source_capture->flags == kPpuOverlayFlag_MarkMainScreenWinner ||
                 source_capture->flags == kPpuOverlayFlag_MarkVisibleMainWinner ||
                 source_capture->flags == kPpuOverlayFlag_MarkOwningScreenWinner)) {
            if (source_capture->flags == kPpuOverlayFlag_MarkVisibleMainWinner)
                visible_winner_mask |= (uint8_t)(1u << source);
            else if (source_capture->flags == kPpuOverlayFlag_MarkOwningScreenWinner &&
                     source_owner_sub) sub_winner_mask |= (uint8_t)(1u << source);
            else main_winner_mask |= (uint8_t)(1u << source);
        }
    }
    /* The full-add export compares the complete pre-removal subscreen winner
     * against the main-screen winner, so every source on such a line needs its
     * subscreen plane resolved regardless of what composition will read.
     * Owning-screen masks need the same complete subscreen competition even
     * when color math is disabled. */
    if ((full_add_mask | sub_winner_mask) != 0u)
        for (int source = 0; source < kPpuOverlaySource_Count; ++source)
            source_needs_sub[source] = true;
    ppu->backgroundTileSources = ppu->backgroundCpuSources = 0;
    ppu->backgroundFullAdd = ppu->backgroundPacket &&
        (ppu->backgroundPacket->request_flags & SR_PPU_BG_PACKET_FULL_ADD) &&
        (full_add_mask & 3u) && !(full_add_mask & ~0x13u) &&
        !(main_winner_mask | sub_winner_mask | visible_winner_mask) &&
        !authentic && !dual_authentic && PPU_mode(ppu) == 1;
    if (ppu->backgroundFullAdd) for (unsigned source = 0; source < 2; ++source) {
        NativeLayerWindowPlan windows;
        native_layer_window_plan(ppu, (int)source, true, &windows);
        if (windows.main_mode == 2u || windows.sub_mode == 2u) ppu->backgroundFullAdd = false;
    }
    if (ppu->backgroundPacket && (ppu->backgroundPacket->request_flags & SR_PPU_BG_PACKET_TILES) &&
        !authentic && !dual_authentic &&
        (!(full_add_mask | main_winner_mask | sub_winner_mask | visible_winner_mask) ||
         ppu->backgroundFullAdd)) {
        for (unsigned layer = 0; layer < 2; ++layer) {
            const PpuOverlayCapture *cap = &ppu->overlayCaptures[layer];
            const PpuWidescreenLayerPolicy policy = PpuResolveWidescreenLayerPolicy(ppu, layer, screen_y);
            const bool virtual_source = native_virtual_bg_span_eligible(ppu, (int)layer) &&
                (ppu->virtualTilemap[layer].flags & kPpuVirtualTilemapFlag_IncludeAuthentic);
            const bool vram_source = PPU_mode(ppu) == 1 && !ppu->virtualTilemap[layer].lookup &&
                !PPU_bigTiles(ppu, layer) &&
                (!PPU_mosaicEnabled(ppu, layer) || PPU_mosaicSize(ppu) == 1);
            if (!background_packet_row(ppu, layer, screen_y) ||
                (!virtual_source && !vram_source) ||
                !(cap->flags & kPpuOverlayFlag_RemoveFromGame) ||
                cap->x0 > left || cap->x1 < right || screen_y < cap->y0 || screen_y >= cap->y1 ||
                (!vram_source && (policy.fill == kPpuWidescreenBandFill_Mirror ||
                                   policy.fill == kPpuWidescreenBandFill_Repeat)))
                continue;
            ppu->backgroundTileSources |= (uint8_t)(1u << layer);
            if (ppu->backgroundPacket->request_flags & SR_PPU_BG_PACKET_VALIDATE_TILES)
                ppu->backgroundCpuSources |= (uint8_t)(1u << layer);
            const unsigned packet_row = SrPpuBgPacket_Row(layer, (unsigned)overlay_row(cap, screen_y));
            uint32_t *meta = ppu->backgroundPacket->words + SR_PPU_BG_PACKET_HEADER_WORDS +
                packet_row * SR_PPU_BG_PACKET_ROW_WORDS;
            if (meta[0] < 3u) meta[0] = 2;
        }
    }
    if (ppu->backgroundFullAdd) {
        bool supported = ppu->backgroundTileSources == 3;
        const PpuOverlayCapture *first = &ppu->overlayCaptures[0];
        for (unsigned source = 0; supported && source < 2; ++source) {
            const PpuOverlayCapture *cap = &ppu->overlayCaptures[source];
            const unsigned row = (unsigned)overlay_row(cap, screen_y);
            supported = SrPpuBgPacket_Meta(ppu->backgroundPacket, source, row)[0] >= 3 &&
                cap->x0 == first->x0 && cap->x1 == first->x1 && cap->y0 == first->y0 &&
                ppu->overlayRenderPitch[source] == ppu->overlayRenderPitch[0] &&
                ppu->overlayRenderBands[source][0];
        }
        if (supported) supported = SrPpuBgPacket_AllocateFullAdd(ppu->backgroundPacket,
            (unsigned)overlay_row(first, screen_y)) != NULL;
        if (!supported) {
            ppu->backgroundFullAdd = false;
            ppu->backgroundTileSources = ppu->backgroundCpuSources = 0;
        }
    }
    for (unsigned layer = 0; layer < 2; ++layer) {
        if (!(ppu->backgroundDeferredClear & (1u << layer))) continue;
        if (!(ppu->backgroundTileSources & (1u << layer)) || (ppu->backgroundCpuSources & (1u << layer))) {
            clear_overlay_row(ppu, (int)layer, screen_y, false);
        } else {
            const uint32_t *meta = SrPpuBgPacket_Meta(ppu->backgroundPacket, layer,
                (unsigned)overlay_row(&ppu->overlayCaptures[layer], screen_y));
            if (meta[1] && ((ppu->screenEnabled[0] | ppu->screenEnabled[1]) & (1u << layer)))
                ppu->overlayRenderContentMask[layer] |= 1u;
        }
    }
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        if ((source_mask & (1u << source)) == 0u) continue;
        memset(layer_main[source], 0, sizeof(layer_main[source]));
        if (source_needs_sub[source])
            memset(layer_sub[source], 0, sizeof(layer_sub[source]));
    }
    memset(bands, 0xff, sizeof(scratch->bands));
    if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
    for (int source = 0; source < kPpuOverlaySource_Count; ++source)
        native_overlay_line_plan(
            ppu, source, screen_y, &overlay_plans[source]);
    for (int layer = 0; layer < 2; ++layer)
        native_capture_tiles_line(ppu, layer, screen_y, &overlay_plans[layer]);
    native_layer_window_plan(
        ppu, kPpuOverlaySource_Obj,
        source_needs_sub[kPpuOverlaySource_Obj], &obj_visibility);
    if (PPU_mode(ppu) == 7) {
        bg_active[0] = true;
        resolved_span[0] = true;
        native_resolve_mode7_layer_span(
            ppu, 0, screen_y, source_needs_sub[0], left, right,
            kPpuExtraLeftRight, layer_main[0], layer_sub[0]);
        if (PPU_m7extBg(ppu)) {
            bg_active[1] = true;
            resolved_span[1] = true;
            native_resolve_mode7_layer_span(
                ppu, 1, screen_y, source_needs_sub[1], left, right,
                kPpuExtraLeftRight, layer_main[1], layer_sub[1]);
        }
    } else {
        for (int layer = 0; layer < 4; ++layer) {
            if (bpp_for_mode(PPU_mode(ppu), layer) == 0) continue;
            bg_active[layer] = true;
            if (native_virtual_bg_span_eligible(ppu, layer)) {
                const PpuVirtualTilemapBinding *binding =
                    &ppu->virtualTilemap[layer];
                /* Hardware priority needs no custom band output: the scratch
                 * row already contains its 0xff sentinel. Requesting bands
                 * without a classifier only rewrites that sentinel and keeps
                 * otherwise ordinary captures off the whole-tile path. */
                uint8_t *layer_bands = binding->band_lookup != NULL
                    ? bands[layer] : NULL;
                if (!authentic_y || (binding->flags &
                        kPpuVirtualTilemapFlag_IncludeAuthentic) != 0u) {
                    native_resolve_virtual_bg_span(
                        ppu, layer, screen_y, source_needs_sub[layer],
                        left, right, kPpuExtraLeftRight,
                        layer_main[layer], layer_sub[layer], layer_bands);
                } else {
                    /* A margin-only provider preserves native VRAM patches
                     * in the authentic rectangle. It still owns every pixel
                     * of synthetic vertical rows (above), and raw horizontal
                     * margins. Mirror/repeat on authentic rows copy VRAM,
                     * matching sample_bg's padding_from_authentic rule. */
                    PpuWidescreenLayerPolicy policy =
                        PpuResolveWidescreenLayerPolicy(
                            ppu, (uint8_t)layer, screen_y);
                    native_resolve_bg(
                        ppu, layer, screen_y, source_needs_sub[layer],
                        layer_main[layer] + kPpuExtraLeftRight,
                        layer_sub[layer] + kPpuExtraLeftRight,
                        bands[layer] + kPpuExtraLeftRight);
                    if (policy.fill == kPpuWidescreenBandFill_Mirror ||
                        policy.fill == kPpuWidescreenBandFill_Repeat) {
                        native_resolve_vram_bg_span(
                            ppu, layer, screen_y, source_needs_sub[layer], false,
                            left, 0, kPpuExtraLeftRight,
                            layer_main[layer], layer_sub[layer]);
                        native_resolve_vram_bg_span(
                            ppu, layer, screen_y, source_needs_sub[layer], false,
                            kPpuXPixels, right, kPpuExtraLeftRight,
                            layer_main[layer], layer_sub[layer]);
                    } else {
                        native_resolve_virtual_bg_span(
                            ppu, layer, screen_y, source_needs_sub[layer],
                            left, 0, kPpuExtraLeftRight,
                            layer_main[layer], layer_sub[layer], layer_bands);
                        native_resolve_virtual_bg_span(
                            ppu, layer, screen_y, source_needs_sub[layer],
                            kPpuXPixels, right, kPpuExtraLeftRight,
                            layer_main[layer], layer_sub[layer], layer_bands);
                    }
                }
                if (overlay_plans[layer].tile_packet && !(ppu->backgroundTileSources & (1u << layer))) {
                    /* A provider requested authentic VRAM midway through the
                     * row. Restart the row on CPU; never publish half a tile
                     * program or stale pixels from a previous frame. */
                    uint32_t *packet_row = background_packet_row(ppu, (unsigned)layer, screen_y);
                    if (packet_row) memset(packet_row, 0, SrPpuBgPacket_RowWords(
                        SrPpuBgPacket_Meta(ppu->backgroundPacket, (unsigned)layer,
                            (unsigned)overlay_row(&ppu->overlayCaptures[layer], screen_y)), (unsigned)layer) * sizeof(uint32_t));
                    clear_overlay_row(ppu, layer, screen_y, false);
                    memset(ppu->captureTileCoverage[layer], 0, sizeof(ppu->captureTileCoverage[layer]));
                    memset(layer_main[layer], 0, sizeof(layer_main[layer]));
                    if (source_needs_sub[layer]) memset(layer_sub[layer], 0, sizeof(layer_sub[layer]));
                    native_overlay_line_plan(ppu, layer, screen_y, &overlay_plans[layer]);
                    native_capture_tiles_line(ppu, layer, screen_y, &overlay_plans[layer]);
                    native_resolve_virtual_bg_span(ppu, layer, screen_y, source_needs_sub[layer],
                        left, right, kPpuExtraLeftRight, layer_main[layer], layer_sub[layer], layer_bands);
                }
                resolved_span[layer] = true;
            } else if (ppu->virtualTilemap[layer].lookup == NULL) {
                bool mosaic = PPU_mosaicEnabled(ppu, layer) &&
                    PPU_mosaicSize(ppu) > 1;
                if (ppu->backgroundTileSources & (1u << layer)) {
                    native_resolve_vram_bg_span(ppu, layer, screen_y, source_needs_sub[layer], false,
                        left, right, kPpuExtraLeftRight, layer_main[layer], layer_sub[layer]);
                } else if (authentic_y) {
                    native_resolve_bg(
                        ppu, layer, screen_y, source_needs_sub[layer],
                        layer_main[layer] + kPpuExtraLeftRight,
                        layer_sub[layer] + kPpuExtraLeftRight,
                        layer < 2 ? bands[layer] + kPpuExtraLeftRight : NULL);
                    if (!mosaic) {
                        native_resolve_vram_bg_span(
                            ppu, layer, screen_y, source_needs_sub[layer], false,
                            left, 0,
                            kPpuExtraLeftRight, layer_main[layer],
                            layer_sub[layer]);
                        native_resolve_vram_bg_span(
                            ppu, layer, screen_y, source_needs_sub[layer], false,
                            kPpuXPixels, right, kPpuExtraLeftRight,
                            layer_main[layer], layer_sub[layer]);
                    }
                } else if (!mosaic) {
                    native_resolve_vram_bg_span(
                        ppu, layer, screen_y, source_needs_sub[layer], false,
                        left, right,
                        kPpuExtraLeftRight, layer_main[layer],
                        layer_sub[layer]);
                }
                /* Margin policy can remap a destination to a different
                 * display-space mosaic group.  Until the arbitrary-span
                 * resolver understands that phase, leave only those margins
                 * to the reference sampler. */
                resolved_span[layer] = !mosaic;
            } else if (authentic_y) {
                native_resolve_bg(
                    ppu, layer, screen_y, source_needs_sub[layer],
                    layer_main[layer] + kPpuExtraLeftRight,
                    layer_sub[layer] + kPpuExtraLeftRight,
                    layer < 2 ? bands[layer] + kPpuExtraLeftRight : NULL);
            }
            if ((ppu->backgroundTileSources & (1u << layer)) &&
                !(ppu->backgroundCpuSources & (1u << layer))) {
                source_mask &= (uint8_t)~(1u << layer);
                ppu->backgroundPacket->owned_sources |= 1u << layer;
            }
        }
    }
    if (ppu->backgroundFullAdd && ppu->backgroundTileSources != 3) {
        /* A provider can fall back halfway through a row. Both competing BGs
         * must then be re-resolved on CPU, even if the other already emitted
         * valid tiles. The request bit bounds this retry to one attempt. */
        const uint32_t flags = ppu->backgroundPacket->request_flags;
        ppu->backgroundPacket->request_flags &= ~SR_PPU_BG_PACKET_FULL_ADD;
        ppu->backgroundPacket->words[ppu->backgroundPacket->words[7] +
            (unsigned)overlay_row(&ppu->overlayCaptures[0], screen_y)] = 0;
        ppu->backgroundTileSources = 0;
        for (unsigned source = 0; source < 2; ++source) {
            SrPpuBgPacket_Meta(ppu->backgroundPacket, source,
                (unsigned)overlay_row(&ppu->overlayCaptures[source], screen_y))[0] = 0;
            clear_overlay_row(ppu, (int)source, screen_y, false);
        }
        const bool result = render_native_capture_line(ppu, screen_y, row, origin,
            authentic, dual_authentic, authentic_row, authentic_origin);
        ppu->backgroundPacket->request_flags = flags;
        return result;
    }
    if (authentic_y) {
        native_resolve_obj(ppu, screen_y, obj_offset,
                           source_needs_sub[kPpuOverlaySource_Obj],
                           layer_main[kPpuOverlaySource_Obj] +
                               kPpuExtraLeftRight,
                           layer_sub[kPpuOverlaySource_Obj] +
                               kPpuExtraLeftRight);
    }
    /* Unusual source formats and mosaic margins retain the general sampler,
     * fetching once per display group. Composition and captures still use
     * packed sources, while OBJ margins reuse the scanline's sprite cache. */
    {
        bool bg_fallback = false;
        PpuObjSampleCache *obj_cache = NULL;
        NativeLayerWindowPlan obj_margin_visibility = obj_visibility;
        for (int layer = 0; layer < 4; ++layer)
            if (bg_active[layer] && !resolved_span[layer])
                bg_fallback = true;
        if (bg_fallback) {
            int span_left[2] = {left, authentic_y ? kPpuXPixels : right};
            int span_right[2] = {authentic_y ? 0 : right, right};
            int span_count = authentic_y ? 2 : 1;
            for (int layer = 0; layer < 4; ++layer) {
                if (!bg_active[layer] || resolved_span[layer]) continue;
                for (int span = 0; span < span_count; ++span)
                    native_resolve_sampled_bg_span(
                        ppu, layer, screen_y, source_needs_sub[layer],
                        span_left[span], span_right[span], kPpuExtraLeftRight,
                        layer_main[layer], layer_sub[layer],
                        layer < 2 ? bands[layer] : NULL);
            }
        }
        if (obj_margin_visibility.main_mode != 0u ||
            obj_margin_visibility.sub_mode != 0u)
            obj_cache = get_obj_sample_cache(
                ppu, screen_y, obj_offset, 0, 0, 0, 0);
#define RESOLVE_OBJ_MARGIN_SPAN(begin_, end_) do {                         \
            for (int x = (begin_); x < (end_); ++x) {                     \
                int index = x + kPpuExtraLeftRight;                       \
                uint16_t packed = native_obj_cache_pixel(obj_cache, x);   \
                if (packed != 0u) {                                       \
                    bool inside = native_window_plan_inside(              \
                        &obj_margin_visibility, x);                        \
                    if (obj_margin_visibility.main_mode == 1u ||          \
                        (obj_margin_visibility.main_mode == 2u &&         \
                         !inside))                                        \
                        layer_main[kPpuOverlaySource_Obj][index] = packed;\
                    if (obj_margin_visibility.sub_mode == 1u ||           \
                        (obj_margin_visibility.sub_mode == 2u &&          \
                         !inside))                                        \
                        layer_sub[kPpuOverlaySource_Obj][index] = packed; \
                }                                                         \
            }                                                             \
        } while (0)
        if (obj_cache != NULL) {
            if (authentic_y) {
                RESOLVE_OBJ_MARGIN_SPAN(left, 0);
                RESOLVE_OBJ_MARGIN_SPAN(kPpuXPixels, right);
            } else {
                RESOLVE_OBJ_MARGIN_SPAN(left, right);
            }
        }
#undef RESOLVE_OBJ_MARGIN_SPAN
    }
    /* Preserve the unmodified OBJ source for authentic comparison, then resolve
     * the scene under the transferred range. Only the affected line/rectangle
     * needs a second source sample; no post-scanout erasure or raster repair. */
    const bool handoff = obj_handoff_on_line(ppu, screen_y);
    if (handoff) {
        const int obj = kPpuOverlaySource_Obj;
        if (dual_authentic) {
            memcpy(scratch->authenticObjMain, layer_main[obj] + kPpuExtraLeftRight,
                   sizeof(scratch->authenticObjMain));
            if (output_needs_sub)
                memcpy(scratch->authenticObjSub, layer_sub[obj] + kPpuExtraLeftRight,
                       sizeof(scratch->authenticObjSub));
        }
        PpuObjSampleCache *scene = get_scene_obj_sample_cache(
            ppu, screen_y, obj_offset, 0, 0, 0, 0);
        int begin = ppu->objRangeCapture.x0 > left ? ppu->objRangeCapture.x0 : left;
        int end = ppu->objRangeCapture.x1 < right ? ppu->objRangeCapture.x1 : right;
        for (int x = begin; x < end; ++x) {
            int index = x + kPpuExtraLeftRight;
            uint16_t pixel = native_obj_cache_pixel(scene, x);
            layer_main[obj][index] = source_visible_on_screen(ppu, obj, false, x)
                ? pixel : 0u;
            if (source_needs_sub[obj])
                layer_sub[obj][index] = source_visible_on_screen(ppu, obj, true, x)
                    ? pixel : 0u;
        }
    }
    native_write_obj_range_capture(ppu, screen_y, obj_offset,
                                   &ppu->objRangeCapture, false);
    native_write_obj_range_capture(ppu, screen_y, obj_offset,
                                   &ppu->objWinnerCapture, true);
    if (capture_surface_bound(ppu, kPpuOverlaySource_Obj) &&
        native_capture_intersects(obj_capture, screen_y) &&
        obj_capture->oamCount != 0u) {
        if (obj_capture->oamFirst == 0u && obj_capture->oamCount == 128u) {
            obj_capture_cache = get_scene_obj_sample_cache(
                ppu, screen_y, obj_offset, 0, 0, 0, 0);
        } else {
            obj_capture_cache = get_scene_obj_sample_cache(
                ppu, screen_y, obj_offset,
                obj_capture->oamFirst, obj_capture->oamCount, 0, 0);
            if ((obj_capture->flags & kPpuOverlayFlag_RemoveFromGame) != 0u)
                obj_removed_cache = get_scene_obj_sample_cache(
                    ppu, screen_y, obj_offset, 0, 0,
                    obj_capture->oamFirst, obj_capture->oamCount);
        }
    }
    for (int x = left; x < right; ++x)
        main_pixels[x + kPpuExtraLeftRight] = backdrop;
    if (output_needs_sub) {
        for (int x = left; x < right; ++x)
            sub_pixels[x + kPpuExtraLeftRight] = backdrop;
    }
    for (int layer = 0; layer < kPpuOverlaySource_Obj; ++layer) {
        PpuOverlayCapture *capture;
        bool capture_line, owner_sub, remove;
        int capture_left, capture_right;
        if ((source_mask & (1u << layer)) == 0u) continue;
        capture = &ppu->overlayCaptures[layer];
        capture_line = capture_surface_bound(ppu, layer) &&
            capture->x1 > capture->x0 &&
            screen_y >= capture->y0 && screen_y < capture->y1;
        owner_sub = (ppu->screenEnabled[0] & (1u << layer)) == 0u;
        remove = (capture->flags &
                  kPpuOverlayFlag_RemoveFromGame) != 0u;
        capture_left = capture_line && capture->x0 > left
            ? capture->x0 : left;
        capture_right = capture_line && capture->x1 < right
            ? capture->x1 : right;
        if (!capture_line || capture_left >= capture_right)
            capture_left = capture_right = right;
        /* Export and composition have independent, line-constant policies.
         * Keep the packed max-merge loops vectorizable, and do no composition
         * work at all where a captured source is removed from the game plane. */
        int index = left + kPpuExtraLeftRight;
        native_merge_packed_span(main_pixels + index, sub_pixels + index,
            layer_main[layer] + index, layer_sub[layer] + index,
            capture_left - left, output_needs_sub);
        if (((full_add_mask | main_winner_mask | sub_winner_mask |
              visible_winner_mask) & (1u << layer)) == 0u) {
            const uint16_t *captured = owner_sub
                ? layer_sub[layer] : layer_main[layer];
            for (int x = capture_left; x < capture_right; ++x) {
                index = x + kPpuExtraLeftRight;
                if (captured[index] != 0u)
                    native_write_overlay_packed(ppu, layer, x, captured[index],
                        layer < 2 ? bands[layer][index] : 0xffu,
                        &overlay_plans[layer]);
            }
        }
        if (!remove) {
            index = capture_left + kPpuExtraLeftRight;
            native_merge_packed_span(main_pixels + index, sub_pixels + index,
                layer_main[layer] + index, layer_sub[layer] + index,
                capture_right - capture_left, output_needs_sub);
        }
        index = capture_right + kPpuExtraLeftRight;
        native_merge_packed_span(main_pixels + index, sub_pixels + index,
            layer_main[layer] + index, layer_sub[layer] + index,
            right - capture_right, output_needs_sub);
    }
    {
        const int layer = kPpuOverlaySource_Obj;
        PpuOverlayCapture *capture = &ppu->overlayCaptures[layer];
        bool capture_line = capture_surface_bound(ppu, layer) &&
            capture->x1 > capture->x0 &&
            screen_y >= capture->y0 && screen_y < capture->y1 &&
            capture->oamCount != 0u;
        bool owner_sub =
            (ppu->screenEnabled[0] & (1u << layer)) == 0u;
        bool remove = (capture->flags &
                       kPpuOverlayFlag_RemoveFromGame) != 0u;
        NativeLayerWindowPlan obj_capture_visibility = obj_visibility;
        if (!capture_line) {
            int index = left + kPpuExtraLeftRight;
            native_merge_packed_span(
                main_pixels + index, sub_pixels + index,
                layer_main[layer] + index, layer_sub[layer] + index,
                right - left, output_needs_sub);
        } else {
            /* Whole-source extraction with uniform windows needs no per-pixel
             * composition decisions. Export only the occupied sprite span,
             * including synthetic margins; merge the remaining spans in bulk.
             * Partial OAM ranges and window/winner masks retain the general path. */
            const bool simple_capture = capture->oamFirst == 0u &&
                capture->oamCount == 128u && obj_capture_cache != NULL &&
                obj_capture_visibility.main_mode != 2u &&
                obj_capture_visibility.sub_mode != 2u &&
                ((full_add_mask | main_winner_mask | sub_winner_mask |
                  visible_winner_mask) & (1u << layer)) == 0u;
            if (simple_capture) {
                int capture_left = capture->x0 > left ? capture->x0 : left;
                int capture_right = capture->x1 < right ? capture->x1 : right;
                if (capture_left >= capture_right)
                    capture_left = capture_right = right;
                const bool visible = owner_sub
                    ? obj_capture_visibility.sub_mode == 1u
                    : obj_capture_visibility.main_mode == 1u;
                if (visible) {
                    int export_left = capture_left > obj_capture_cache->opaque_left
                        ? capture_left : obj_capture_cache->opaque_left;
                    int export_right = capture_right < obj_capture_cache->opaque_right
                        ? capture_right : obj_capture_cache->opaque_right;
                    for (int x = export_left; x < export_right; ++x) {
                        uint16_t captured = native_obj_cache_pixel(obj_capture_cache, x);
                        if (captured != 0u)
                            native_write_overlay_packed(ppu, layer, x, captured,
                                0xffu, &overlay_plans[layer]);
                    }
                }
                int index = left + kPpuExtraLeftRight;
                native_merge_packed_span(main_pixels + index, sub_pixels + index,
                    layer_main[layer] + index, layer_sub[layer] + index,
                    remove ? capture_left - left : right - left, output_needs_sub);
                if (remove) {
                    index = capture_right + kPpuExtraLeftRight;
                    native_merge_packed_span(main_pixels + index, sub_pixels + index,
                        layer_main[layer] + index, layer_sub[layer] + index,
                        right - capture_right, output_needs_sub);
                }
            } else {
                for (int x = left; x < right; ++x) {
                    int index = x + kPpuExtraLeftRight;
                    uint16_t source_main = layer_main[layer][index];
                    uint16_t source_sub = source_needs_sub[layer]
                        ? layer_sub[layer][index] : 0u;
                    if (x >= capture->x0 && x < capture->x1) {
                        bool inside = native_window_plan_inside(
                            &obj_capture_visibility, x);
                        bool show_main =
                            obj_capture_visibility.main_mode == 1u ||
                            (obj_capture_visibility.main_mode == 2u && !inside);
                        bool show_sub =
                            obj_capture_visibility.sub_mode == 1u ||
                            (obj_capture_visibility.sub_mode == 2u && !inside);
                        uint16_t captured = (owner_sub ? show_sub : show_main)
                            ? native_obj_cache_pixel(obj_capture_cache, x) : 0u;
                        if (captured != 0u &&
                            ((full_add_mask | main_winner_mask | sub_winner_mask | visible_winner_mask) & (1u << layer)) == 0u)
                            native_write_overlay_packed(
                                ppu, layer, x, captured, 0xffu,
                                &overlay_plans[layer]);
                        if (remove) {
                            if (capture->oamFirst == 0u &&
                                capture->oamCount == 128u) {
                                source_main = source_sub = 0u;
                            } else {
                                uint16_t remaining =
                                    native_obj_cache_pixel(obj_removed_cache, x);
                                source_main = show_main ? remaining : 0u;
                                source_sub = show_sub ? remaining : 0u;
                            }
                        }
                    }
                    if (source_main > main_pixels[index])
                        main_pixels[index] = source_main;
                    if (output_needs_sub && source_sub > sub_pixels[index])
                        sub_pixels[index] = source_sub;
                }
            }
        }
    }
    /* Observational masks see pre-removal winners, including native text/OBJ
     * subsequently extracted by the host. Reuse resolved packed sources;
     * sampling the original screen again costs five source fetches per pixel.
     * With no removal the final main winners already describe that screen. */
    if (main_winner_mask != 0u) {
        const uint16_t *winners = main_pixels;
        if (removes_source) {
            const int begin = left + kPpuExtraLeftRight;
            const int end = right + kPpuExtraLeftRight;
            for (int index = begin; index < end; ++index) original_main[index] = backdrop;
            for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
                if ((source_mask & (1u << source)) == 0u) continue;
                for (int index = begin; index < end; ++index)
                    if (layer_main[source][index] > original_main[index])
                        original_main[index] = layer_main[source][index];
            }
            winners = original_main;
        }
        for (int x = left; x < right; ++x) {
            int index = x + kPpuExtraLeftRight;
            uint16_t winner = winners[index];
            unsigned source = native_pixel_layer(winner);
            if (source >= kPpuOverlaySource_Count ||
                (main_winner_mask & (1u << source)) == 0u ||
                !capture_active(&ppu->overlayCaptures[source], x, screen_y))
                continue;
            native_write_overlay_packed(ppu, (int)source, x, winner,
                source < 2u ? bands[source][index] : 0xffu,
                &overlay_plans[source]);
        }
    }
    /* Subscreen-owned observational masks use the complete pre-removal
     * winner too. Resolving only the captured source would miss occlusion by
     * another subscreen layer, including when output color math is disabled. */
    if (sub_winner_mask != 0u) {
        const int begin = left + kPpuExtraLeftRight;
        const int end = right + kPpuExtraLeftRight;
        for (int index = begin; index < end; ++index) original_sub[index] = backdrop;
        for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
            if ((source_mask & (1u << source)) == 0u) continue;
            for (int index = begin; index < end; ++index)
                if (layer_sub[source][index] > original_sub[index])
                    original_sub[index] = layer_sub[source][index];
        }
        for (int x = left; x < right; ++x) {
            const int index = x + kPpuExtraLeftRight;
            const uint16_t winner = original_sub[index];
            const unsigned source = native_pixel_layer(winner);
            if (source >= kPpuOverlaySource_Count ||
                (sub_winner_mask & (1u << source)) == 0u ||
                !capture_active(&ppu->overlayCaptures[source], x, screen_y)) continue;
            native_write_overlay_packed(ppu, (int)source, x, winner,
                source < 2u ? bands[source][index] : 0xffu, &overlay_plans[source]);
        }
    }
    /* Effects composited onto the extracted scene need its remaining winners,
     * not HUD glyphs at their former native positions. No extra source fetches. */
    if (visible_winner_mask != 0u) {
        for (int x = left; x < right; ++x) {
            int index = x + kPpuExtraLeftRight;
            uint16_t winner = main_pixels[index];
            unsigned source = native_pixel_layer(winner);
            if (source >= kPpuOverlaySource_Count ||
                (visible_winner_mask & (1u << source)) == 0u ||
                !capture_active(&ppu->overlayCaptures[source], x, screen_y))
                continue;
            native_write_overlay_packed(ppu, (int)source, x, winner,
                source < 2u ? bands[source][index] : 0xffu,
                &overlay_plans[source]);
        }
    }
    if (ppu->backgroundFullAdd) {
        SrPpuBgPacket *packet = ppu->backgroundPacket;
        const unsigned y = (unsigned)overlay_row(&ppu->overlayCaptures[0], screen_y);
        uint32_t *state = SrPpuBgPacket_FullAddRow(packet, y);
        const int capture_origin = surface_origin_x(ppu, ppu->overlayRenderPitch[0]);
        state[0] = full_add_mask | (PPU_mathEnabled(ppu) << 8);
        state[1] = layer_rank(ppu, 0, 0) | (layer_rank(ppu, 0, 1) << 4) |
            (layer_rank(ppu, 1, 0) << 8) | (layer_rank(ppu, 1, 1) << 12);
        state[2] = (unsigned)(capture_origin + left) | ((unsigned)(capture_origin + right) << 16);
        unsigned visibility = 0;
        state[3] = (~ppu->screenEnabled[0]) & 3u;
        for (unsigned source = 0; source < 2; ++source) {
            NativeLayerWindowPlan windows;
            native_layer_window_plan(ppu, (int)source, true, &windows);
            if (windows.main_mode == 1u) visibility |= 1u << (16 + source);
            if (windows.sub_mode == 1u) visibility |= 1u << (18 + source);
        }
        const unsigned empty = (1u << 3) | 5u;
        for (unsigned x = 0; x < packet->words[0]; ++x)
            state[4 + x] = empty | (empty << 8) | visibility;
        PpuObjSampleCache *objects = (ppu->screenEnabled[1] & (1u << kPpuOverlaySource_Obj))
            ? get_scene_obj_sample_cache(ppu, screen_y, 0, 0, 0,
                ppu->overlayObjRelocatedCount ? ppu->overlayObjRelocatedFirst : 0,
                ppu->overlayObjRelocatedCount) : NULL;
        NativeLayerWindowPlan obj_windows = obj_visibility;
        obj_windows.run = 0;
        for (int x = left; x < right; ++x) {
            const int index = x + kPpuExtraLeftRight;
            uint16_t main = backdrop, sub = backdrop;
            for (unsigned source = 2; source < kPpuOverlaySource_Obj; ++source) {
                if (!(source_mask & (1u << source))) continue;
                const bool exclude = source == kPpuOverlaySource_Bg3 &&
                    capture_surface_bound(ppu, source) && capture_active(&ppu->overlayCaptures[source], x, screen_y);
                if (!exclude && layer_main[source][index] > main) main = layer_main[source][index];
                if (layer_sub[source][index] > sub) sub = layer_sub[source][index];
            }
            if (layer_main[kPpuOverlaySource_Obj][index] > main) main = layer_main[kPpuOverlaySource_Obj][index];
            if (objects && obj_windows.sub_mode &&
                !(obj_windows.sub_mode == 2u && native_window_plan_inside(&obj_windows, x))) {
                const uint16_t pixel = native_obj_cache_pixel(objects, x);
                if (pixel > sub) sub = pixel;
            }
            state[4 + capture_origin + x] = visibility |
                (native_pixel_rank(main) << 3) | native_pixel_layer(main) |
                (((native_pixel_rank(sub) << 3) | native_pixel_layer(sub)) << 8);
        }
        if (!ppu->backgroundCpuSources) {
            /* OBJ still supplies attributes and interpolation pixels on CPU.
             * Sample competing BG keys only at occupied OBJ pixels; no full
             * background image or per-pixel BG scanout is produced here. */
            if (objects && (full_add_mask & (1u << kPpuOverlaySource_Obj))) {
                int begin = objects->opaque_left > left ? objects->opaque_left : left;
                int end = objects->opaque_right < right ? objects->opaque_right : right;
                for (int x = begin; x < end; ++x) {
                    const uint16_t pixel = native_obj_cache_pixel(objects, x);
                    if (!pixel || !capture_active(obj_capture, x, screen_y)) continue;
                    const unsigned winner = SrPpuBgPacket_FullAddWinner(packet, state,
                        (unsigned)(capture_origin + x), y);
                    if ((winner & 7u) == kPpuOverlaySource_Obj)
                        native_write_overlay_packed(ppu, kPpuOverlaySource_Obj, x, pixel,
                            0xffu, &overlay_plans[kPpuOverlaySource_Obj]);
                }
            }
            full_add_mask = 0;
        }
    }
    /* MarkFullAddSubscreen: export whichever source wins the COMPLETE
     * pre-removal subscreen, wherever the main-screen winner is a
     * math-bearing layer.  This is the same rule the reference sampler
     * applies in post_capture_masks, but read off the packed per-source
     * planes this line already resolved instead of re-sampling every pixel
     * through resolve_screen.  BG3 is excluded from the main winner inside
     * its own capture rect: it is a separately reinserted foreground plane,
     * and leaving it in punches HUD-glyph-shaped holes out of the addend.
     * The subscreen winner excludes relocated OBJ slots for the same reason
     * the reference pass does.  Only sources in source_mask are considered:
     * a plane outside it was neither cleared nor resolved on this line and
     * still holds whatever the last line that did use it left behind, which a
     * mid-frame BG-mode change makes reachable. */
    if (full_add_mask != 0u) {
        unsigned math_enabled = PPU_mathEnabled(ppu);
        CaptureEditLine edits[2];
        for (unsigned source = 0; source < 2; ++source)
            capture_edit_line(ppu, source, screen_y, &edits[source]);
        const PpuOverlayCapture *bg3_capture =
            &ppu->overlayCaptures[kPpuOverlaySource_Bg3];
        bool bg3_bound = capture_surface_bound(ppu, kPpuOverlaySource_Bg3);
        bool obj_sub_enabled =
            (ppu->screenEnabled[1] & (1u << kPpuOverlaySource_Obj)) != 0u;
        uint8_t (*addend_bands)[kPpuBufWidth] = scratch->addendBands;
        uint16_t *edited_main = scratch->editedMain, *edited_sub = scratch->editedSub;
        const int begin = left + kPpuExtraLeftRight, end = right + kPpuExtraLeftRight;
        for (int index = begin; index < end; ++index)
            original_main[index] = original_sub[index] = backdrop;
        /* Apply edits to scratch rows, then merge in bulk. Keep each source's
         * semantic bands separately so the packed rank comparison can
         * vectorize without conditional band writes in the inner loop.
         * Original source rows remain untouched for authentic output. */
        for (int layer = 0; layer < kPpuOverlaySource_Obj; ++layer) {
            if ((source_mask & (1u << layer)) == 0u) continue;
            NativeLayerWindowPlan visibility;
            native_layer_window_plan(ppu, layer, true, &visibility);
            if (!visibility.main_mode && !visibility.sub_mode) continue;
            const bool exclude_bg3 = layer == kPpuOverlaySource_Bg3 && bg3_bound;
            const CaptureEditLine *edit = layer < 2 ? &edits[layer] : NULL;
            const bool painted = edit && edit->coverage;
            const uint16_t *source_main = layer_main[layer];
            const uint16_t *source_sub = layer_sub[layer];
            if (layer < 2)
                memcpy(addend_bands[layer] + begin, bands[layer] + begin,
                    (size_t)(end - begin));
            if (painted) {
                memcpy(edited_main + begin, source_main + begin,
                    (size_t)(end - begin) * sizeof(uint16_t));
                memcpy(edited_sub + begin, source_sub + begin,
                    (size_t)(end - begin) * sizeof(uint16_t));
                for (int x = left; x < right; ++x) {
                    if (!edit->coverage[x]) continue;
                    const int index = x + kPpuExtraLeftRight;
                    const uint16_t original = source_main[index] > source_sub[index]
                        ? source_main[index] : source_sub[index];
                    const unsigned rank = capture_edit_rank(edit, x,
                        native_pixel_rank(original), &addend_bands[layer][index]);
                    const uint16_t pixel = rank > 1
                        ? native_pack_pixel(original & 0xffu, rank, (unsigned)layer) : 0;
                    const bool masked = native_window_plan_inside(&visibility, x);
                    edited_main[index] = visibility.main_mode &&
                        !(visibility.main_mode == 2u && masked) ? pixel : 0;
                    edited_sub[index] = visibility.sub_mode &&
                        !(visibility.sub_mode == 2u && masked) ? pixel : 0;
                }
                source_main = edited_main;
                source_sub = edited_sub;
            }
            if (exclude_bg3 && screen_y >= bg3_capture->y0 && screen_y < bg3_capture->y1) {
                for (int x = left; x < right; ++x) {
                    const int index = x + kPpuExtraLeftRight;
                    if ((x < bg3_capture->x0 || x >= bg3_capture->x1) &&
                        source_main[index] > original_main[index])
                        original_main[index] = source_main[index];
                    if (source_sub[index] > original_sub[index])
                        original_sub[index] = source_sub[index];
                }
            } else {
                native_merge_packed_span(original_main + begin, original_sub + begin,
                    source_main + begin, source_sub + begin, end - begin, true);
            }
        }
        for (int index = begin; index < end; ++index)
            if (layer_main[kPpuOverlaySource_Obj][index] > original_main[index])
                original_main[index] = layer_main[kPpuOverlaySource_Obj][index];
        PpuObjSampleCache *sub_obj_cache = obj_sub_enabled
            ? get_scene_obj_sample_cache(
                  ppu, screen_y, 0, 0, 0,
                  ppu->overlayObjRelocatedCount != 0u
                      ? ppu->overlayObjRelocatedFirst : 0u,
                  ppu->overlayObjRelocatedCount)
            : NULL;
        NativeLayerWindowPlan sub_obj_visibility = obj_visibility;
        sub_obj_visibility.run = 0;
        for (int x = left; x < right; ++x) {
            int index = x + kPpuExtraLeftRight;
            uint16_t full_sub = original_sub[index];
            const unsigned main_layer = native_pixel_layer(original_main[index]);
            const bool math = main_layer < 5u && (math_enabled & (1u << main_layer)) != 0u;
            if (sub_obj_cache != NULL && sub_obj_visibility.sub_mode &&
                !(sub_obj_visibility.sub_mode == 2u && native_window_plan_inside(&sub_obj_visibility, x))) {
                uint16_t obj = native_obj_cache_pixel(sub_obj_cache, x);
                if (obj > full_sub) full_sub = obj;
            }
            original_sub[index] = math ? full_sub : native_pack_pixel(0u, 0u, 5u);
        }
        /* Export one source at a time. Its routing, edit ownership and OBJ
         * attribute policy are row-invariant; selecting a different plan for
         * every winning pixel prevents those checks from being hoisted. */
        for (unsigned source = 0; source < kPpuOverlaySource_Count; ++source) {
            if (!(full_add_mask & (1u << source))) continue;
            const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
            NativeOverlayLinePlan *plan = &overlay_plans[source];
            const CaptureEditLine *edit = source < 2 ? &edits[source] : NULL;
            const uint8_t *source_bands = source < 2 ? addend_bands[source] : NULL;
            for (int x = left; x < right; ++x) {
                const int index = x + kPpuExtraLeftRight;
                const uint16_t winner = original_sub[index];
                const bool keep = native_pixel_layer(winner) == source;
                const uint8_t band = keep && source_bands ? source_bands[index] : 0xffu;
                if (edit)
                    capture_edit_keep_addend(edit, x, keep, native_pixel_rank(winner), band);
                if (keep && capture_active(capture, x, screen_y))
                    native_write_overlay_packed(ppu, (int)source, x, winner, band, plan);
            }
        }
    }
    if (dual_authentic) {
        for (int x = 0; x < kPpuXPixels; ++x) {
            int index = x + kPpuExtraLeftRight;
            original_main[index] = backdrop;
            if (output_needs_sub) original_sub[index] = backdrop;
        }
        for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
            if ((source_mask & (1u << source)) == 0u) continue;
            for (int x = 0; x < kPpuXPixels; ++x) {
                int index = x + kPpuExtraLeftRight;
                uint16_t source_main = handoff && source == kPpuOverlaySource_Obj
                    ? scratch->authenticObjMain[x] : layer_main[source][index];
                if (source_main > original_main[index])
                    original_main[index] = source_main;
                if (output_needs_sub) {
                    uint16_t source_sub = handoff && source == kPpuOverlaySource_Obj
                        ? scratch->authenticObjSub[x] : layer_sub[source][index];
                    if (source_sub > original_sub[index])
                        original_sub[index] = source_sub;
                }
            }
        }
    }
    {
        NativeWindowRuns color_runs;
        unsigned clip = PPU_clipMode(ppu);
        unsigned prevent = PPU_preventMathMode(ppu);
        unsigned math_enabled = PPU_mathEnabled(ppu);
        bool add_subscreen = PPU_addSubscreen(ppu);
        bool subtract = PPU_subtractColor(ppu);
        bool half = PPU_halfColor(ppu);
        native_window_runs(ppu, 5, &color_runs);
        for (int run = 0; run < color_runs.count; ++run) {
            bool inside = color_runs.inside[run] != 0u;
            bool clipped = clip == 3u || (clip == 2u && inside) ||
                           (clip == 1u && !inside);
            bool prevented = prevent == 3u || (prevent == 2u && inside) ||
                             (prevent == 1u && !inside);
            bool simple_color = prevented || math_enabled == 0u ||
                (!add_subscreen && ppu->fixedColor == 0u && !half);
            int run_left = color_runs.edges[run] > left
                ? color_runs.edges[run] : left;
            int run_right = color_runs.edges[run + 1] < right
                ? color_runs.edges[run + 1] : right;
            for (int x = run_left; x < run_right; ++x) {
                int index = x + kPpuExtraLeftRight;
                uint16_t main = main_pixels[index];
                uint16_t sub = add_subscreen ? sub_pixels[index] : backdrop;
                row[origin + x] = simple_color
                    ? (clipped ? 0u : ppu->cgramRgb[main & 0xffu])
                    : native_final_rgb(
                        ppu, main, sub, clipped, math_enabled,
                        add_subscreen, subtract, half);
                if(!authentic && ppu->objColorTransformsActive && native_pixel_layer(main)==kPpuOverlaySource_Obj)
                    row[origin+x]=transform_obj_color(ppu,x,screen_y,row[origin+x]);
                if (capture_masks) {
                    unsigned palette = main & 0xffu;
                    if (native_pixel_layer(main) ==
                        kPpuOverlaySource_Obj)
                        palette = (palette - 0x80u) >> 4;
                    ppu->bgBuffers[0].data[x + kPpuExtraLeftRight] =
                        (PpuZbufType)(
                            (native_pixel_rank(main) << 8) | palette);
                }
                if (dual_authentic) {
                    uint16_t authentic_main = original_main[index];
                    uint16_t authentic_sub = add_subscreen
                        ? original_sub[index] : backdrop;
                    authentic_row[authentic_origin + x] = simple_color
                        ? (clipped ? 0u
                                   : ppu->cgramRgb[
                                       authentic_main & 0xffu])
                        : native_final_rgb(
                            ppu, authentic_main, authentic_sub, clipped,
                            math_enabled, add_subscreen, subtract, half);
                }
            }
        }
        /* Color-window runs cover authentic X.  SNES windows do not extend
         * into synthetic margins, so emit those two spans with outside-window
         * state while retaining the same color-math mode. */
        for (int side = 0; side < 2; ++side) {
            int span_left = side == 0 ? left : kPpuXPixels;
            int span_right = side == 0 ? 0 : right;
            bool inside = false;
            bool clipped = clip == 3u || (clip == 2u && inside) ||
                           (clip == 1u && !inside);
            bool prevented = prevent == 3u || (prevent == 2u && inside) ||
                             (prevent == 1u && !inside);
            bool simple_color = prevented || math_enabled == 0u ||
                (!add_subscreen && ppu->fixedColor == 0u && !half);
            for (int x = span_left; x < span_right; ++x) {
                int index = x + kPpuExtraLeftRight;
                uint16_t main = main_pixels[index];
                uint16_t sub = add_subscreen ? sub_pixels[index] : backdrop;
                row[origin + x] = simple_color
                    ? (clipped ? 0u : ppu->cgramRgb[main & 0xffu])
                    : native_final_rgb(
                        ppu, main, sub, clipped, math_enabled,
                        add_subscreen, subtract, half);
                if(!authentic && ppu->objColorTransformsActive && native_pixel_layer(main)==kPpuOverlaySource_Obj)
                    row[origin+x]=transform_obj_color(ppu,x,screen_y,row[origin+x]);
                if (capture_masks) {
                    unsigned palette = main & 0xffu;
                    if (native_pixel_layer(main) ==
                        kPpuOverlaySource_Obj)
                        palette = (palette - 0x80u) >> 4;
                    ppu->bgBuffers[0].data[index] = (PpuZbufType)(
                        (native_pixel_rank(main) << 8) | palette);
                }
            }
        }
    }
    return true;
}

static bool render_native_fast_line(Ppu *ppu, int screen_y,
        uint32_t *row, int origin, bool capture, bool authentic,
        bool dual_authentic, uint32_t *authentic_row, int authentic_origin) {
    uint16_t *main_pixels = ppu->nativeLineScratch.mainPixels;
    uint16_t *sub_pixels = ppu->nativeLineScratch.subPixels;
    uint16_t backdrop = native_pack_pixel(0u, 1u, 5u);
    bool want_sub;
    NativeWindowRuns color_runs;
    int obj_offset = authentic ? ppu->authenticObjOffsetX : 0;
    if (!native_fast_eligible(ppu, screen_y, capture)) return false;
    const bool wide = ppu->extraLeftCur != 0u || ppu->extraRightCur != 0u;
    const bool vertical_margin = screen_y < 0 || screen_y >= kPpuYPixels;
    if (capture) {
        if (PPU_mode(ppu) == 7 && (wide || vertical_margin) &&
                !native_capture_policy_on_line(ppu, screen_y, -1))
            return !native_mode7_mosaic_visible(ppu) &&
                render_native_wide_line(ppu, screen_y, row, origin,
                    dual_authentic, authentic_row, authentic_origin, false);
        const unsigned enabled_bg = (ppu->screenEnabled[0] | ppu->screenEnabled[1]) & 7u;
        const bool mosaicked = PPU_mosaicSize(ppu) > 1 && (ppu->mosaic & enabled_bg);
        if (PPU_mode(ppu) == 1 && !vertical_margin && !mosaicked &&
            !ppu->backgroundDeferredClear && !ppu->objColorTransformsActive) {
            const int source = kPpuOverlaySource_Bg3;
            const PpuOverlayCapture *bg3 = &ppu->overlayCaptures[source];
            const bool extract_bg3 = !dual_authentic && capture_surface_bound(ppu, source) &&
                bg3->flags == kPpuOverlayFlag_RemoveFromGame &&
                bg3->x0 == 0 && bg3->x1 == kPpuXPixels &&
                screen_y >= bg3->y0 && screen_y < bg3->y1 &&
                (!wide || ppu->wsBg3WidenY == 0u || screen_y < ppu->wsBg3WidenY);
            if ((wide || extract_bg3) &&
                    !native_capture_policy_on_line(ppu, screen_y, extract_bg3 ? source : -1)) {
                const bool rendered = render_native_wide_line(ppu, screen_y, row, origin,
                    dual_authentic, authentic_row, authentic_origin, extract_bg3);
                if (extract_bg3) native_extract_bg3_line(ppu, screen_y);
                return rendered;
            }
        }
    }
    if (capture && (native_capture_line_needed(ppu, screen_y) ||
                    ppu->extraLeftCur != 0u ||
                    ppu->extraRightCur != 0u ||
                    screen_y < 0 || screen_y >= kPpuYPixels))
        return !native_mode7_mosaic_visible(ppu) &&
            render_native_capture_line(
            ppu, screen_y, row, origin, authentic, dual_authentic,
            authentic_row, authentic_origin);
    want_sub = PPU_addSubscreen(ppu) || PPU_pseudoHires(ppu) ||
        PPU_mode(ppu) == 5 || PPU_mode(ppu) == 6;
    const bool capture_masks = capture && capture_masks_wanted(ppu);
    for (int x = 0; x < kPpuXPixels; ++x)
        main_pixels[x] = backdrop;
    if (want_sub) {
        for (int x = 0; x < kPpuXPixels; ++x)
            sub_pixels[x] = backdrop;
    }
    if (PPU_mode(ppu) == 7) {
        native_resolve_mode7(ppu, screen_y, want_sub,
                             main_pixels, sub_pixels);
    } else {
        for (int layer = 0; layer < 4; ++layer) {
            if (bpp_for_mode(PPU_mode(ppu), layer) != 0)
                native_resolve_bg(ppu, layer, screen_y, want_sub,
                                  main_pixels, sub_pixels, NULL);
        }
    }
    native_resolve_obj(ppu, screen_y, obj_offset, want_sub,
                       main_pixels, sub_pixels);
    native_window_runs(ppu, 5, &color_runs);
    {
        unsigned clip = PPU_clipMode(ppu);
        unsigned prevent = PPU_preventMathMode(ppu);
        unsigned math_enabled = PPU_mathEnabled(ppu);
        bool add_subscreen = PPU_addSubscreen(ppu);
        bool subtract = PPU_subtractColor(ppu);
        bool half = PPU_halfColor(ppu);
        for (int run = 0; run < color_runs.count; ++run) {
            bool inside = color_runs.inside[run] != 0u;
            bool clipped = clip == 3u || (clip == 2u && inside) ||
                           (clip == 1u && !inside);
            bool prevented = prevent == 3u || (prevent == 2u && inside) ||
                             (prevent == 1u && !inside);
            bool simple_color = prevented || math_enabled == 0u ||
                (!add_subscreen && ppu->fixedColor == 0u && !half);
            if (simple_color) {
                if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
                for (int x = color_runs.edges[run];
                     x < color_runs.edges[run + 1]; ++x) {
                    uint16_t main = main_pixels[x];
                    row[origin + x] = clipped
                        ? 0u : ppu->cgramRgb[main & 0xffu];
                    if (capture_masks) {
                        unsigned palette = main & 0xffu;
                        if (native_pixel_layer(main) ==
                            kPpuOverlaySource_Obj)
                            palette = (palette - 0x80u) >> 4;
                        ppu->bgBuffers[0].data[x + kPpuExtraLeftRight] =
                            (PpuZbufType)(
                                (native_pixel_rank(main) << 8) | palette);
                    }
                }
            } else {
                if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
                for (int x = color_runs.edges[run];
                     x < color_runs.edges[run + 1]; ++x) {
                    uint16_t main = main_pixels[x];
                    uint32_t color = native_final_rgb(
                        ppu, main,
                        add_subscreen ? sub_pixels[x] : backdrop,
                        clipped, math_enabled,
                        add_subscreen, subtract, half);
                    row[origin + x] = color;
                    if (capture_masks) {
                        unsigned palette = main & 0xffu;
                        if (native_pixel_layer(main) ==
                            kPpuOverlaySource_Obj)
                            palette = (palette - 0x80u) >> 4;
                        ppu->bgBuffers[0].data[x + kPpuExtraLeftRight] =
                            (PpuZbufType)(
                                (native_pixel_rank(main) << 8) | palette);
                    }
                }
            }
        }
    }
    if (dual_authentic) {
        memcpy(authentic_row + authentic_origin, row + origin,
               kPpuXPixels * sizeof(*row));
    }
    return true;
}

static void post_capture_masks(Ppu *ppu, int x, int y,
        const SrPpuPixel *main, const SrPpuPixel *sub,
        const SrPpuPixel *full_main, const SrPpuPixel *full_sub,
        const SrPpuPixel *visible_main) {
    for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
        PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
        if (!capture_surface_bound(ppu, source) ||
            !capture_active(capture, x, y)) continue;
        if ((capture->flags & kPpuOverlayFlag_MarkVisibleMainWinner) != 0u) {
            if (visible_main->layer == source)
                write_overlay(ppu, source, x, y, visible_main, 0xffffffffu);
        } else if ((capture->flags & kPpuOverlayFlag_MarkMainScreenWinner) != 0u) {
            if (main->layer == source) write_overlay(ppu, source, x, y, main,
                                                     0xffffffffu);
        } else if ((capture->flags & kPpuOverlayFlag_MarkOwningScreenWinner) != 0u) {
            const SrPpuPixel *owner = (ppu->screenEnabled[0] & (1u << source))
                ? main : sub;
            if (owner->layer == source) write_overlay(ppu, source, x, y, owner,
                                                      0xffffffffu);
        } else if ((capture->flags & kPpuOverlayFlag_MarkFullAddSubscreen) != 0u) {
            if (full_sub->layer == source && full_main->layer <= 5u &&
                (PPU_mathEnabled(ppu) & (1u << full_main->layer)) != 0u)
                write_overlay(ppu, source, x, y, full_sub, 0u);
        }
    }
}

static bool authentic_sampling_matches(const Ppu *ppu, int screen_y) {
    int row_index = output_row(ppu, screen_y);
    if (!PpuAuthenticSurfaceReady(ppu) || row_index < 0 ||
        row_index >= (int)ppu->authenticRenderHeight || screen_y < 0 ||
        screen_y >= kPpuYPixels || ppu->authenticObjOffsetX != 0)
        return false;
    for (int layer = 0; layer < 2; ++layer) {
        if ((ppu->authenticHScrollMask & (1u << layer)) != 0u &&
            ppu->authenticHScroll[layer][screen_y] != ppu->hScroll[layer])
            return false;
    }
    return true;
}

/* Scanout overwrites the active span. Clear only its guard columns, avoiding
 * a full-width zero pass immediately followed by full-width RGB stores. */
static void clear_rgb_guards(uint32_t *row, size_t pitch, int left, int right) {
    const int width = (int)(pitch / sizeof(*row));
    left = clamp_int(left, 0, width);
    right = clamp_int(right, left, width);
    if (left) memset(row, 0, (size_t)left * sizeof(*row));
    if (right < width) memset(row + right, 0, pitch - (size_t)right * sizeof(*row));
}

static bool render_line_to(Ppu *ppu, int screen_y, uint8_t *buffer,
                           size_t pitch, uint32_t height,
                           bool capture, bool authentic) {
    int origin = surface_origin_x(ppu, pitch);
    int row_index = output_row(ppu, screen_y);
    uint32_t *row;
    bool deferred_capture = false;
    bool full_add_capture = false;
    CaptureEditLine edits[2] = {0};
    bool dual_authentic = capture && !authentic &&
        authentic_sampling_matches(ppu, screen_y);
    uint32_t *authentic_row = NULL;
    int authentic_origin = 0;
    int left = authentic ? 0 : -ppu->extraLeftCur;
    int right = authentic ? kPpuXPixels : kPpuXPixels + ppu->extraRightCur;
    bool native_center = false;
    const bool capture_masks = capture && capture_masks_wanted(ppu);
    if (buffer == NULL || pitch == 0u || row_index < 0 ||
        row_index >= (int)height || row_index >= kPpuBufHeight)
        return false;
    row = (uint32_t *)(buffer + (size_t)row_index * pitch);
    if (PPU_forcedBlank(ppu)) memset(row, 0, pitch);
    else clear_rgb_guards(row, pitch, origin + left, origin + right);
    if (dual_authentic) {
        authentic_row = (uint32_t *)(ppu->authenticRenderBuffer +
            (size_t)row_index * ppu->authenticRenderPitch);
        authentic_origin = surface_origin_x(ppu, ppu->authenticRenderPitch);
        if (PPU_forcedBlank(ppu)) memset(authentic_row, 0, ppu->authenticRenderPitch);
        else clear_rgb_guards(authentic_row, ppu->authenticRenderPitch,
            authentic_origin, authentic_origin + kPpuXPixels);
    }
    if (PPU_forcedBlank(ppu)) {
        if (capture) for (int source = 0; source < 2; ++source)
            if (ppu->backgroundDeferredClear & (1u << source)) clear_overlay_row(ppu, source, screen_y, false);
        return dual_authentic;
    }
    if (capture) {
        for (int source = 0; source < kPpuOverlaySource_Count; ++source) {
            const PpuOverlayCapture *cap = &ppu->overlayCaptures[source];
            if (!capture_surface_bound(ppu, source) ||
                screen_y < cap->y0 || screen_y >= cap->y1) continue;
            if (capture_is_deferred(cap)) deferred_capture = true;
            if ((cap->flags & kPpuOverlayFlag_MarkFullAddSubscreen) != 0u)
                full_add_capture = true;
        }
    } else {
        /* Tile export belongs only to the capture pass. A separate authentic
         * pass may use a different camera: retaining these flags would both
         * overwrite the captured GPU row and omit its own CPU background. */
        ppu->backgroundTileSources = ppu->backgroundCpuSources = 0;
    }
    native_center = render_native_fast_line(
        ppu, screen_y, row, origin, capture,
        authentic, dual_authentic, authentic_row, authentic_origin);
    if (native_center &&
        (capture || (left == 0 && right == kPpuXPixels)))
        return dual_authentic;
    if (capture && !native_center) {
        for (int source = 0; source < 2; ++source)
            if (ppu->backgroundDeferredClear & (1u << source)) clear_overlay_row(ppu, source, screen_y, false);
        /* The general pixel sampler can export winner-dependent colours.
         * Keep its CPU row instead of publishing a partial indexed capture. */
        if (ppu->backgroundPacket) for (unsigned source = 0; source < 2; ++source) {
            const int y = overlay_row(&ppu->overlayCaptures[source], screen_y);
            if (y >= 0 && y < (int)ppu->backgroundPacket->words[1])
                ppu->backgroundPacket->words[SR_PPU_BG_PACKET_HEADER_WORDS +
                    SrPpuBgPacket_Row(source, (unsigned)y) * SR_PPU_BG_PACKET_ROW_WORDS] = 0;
        }
        if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
        for (int layer = 0; layer < 2; ++layer) {
            if (!ppu->captureTiles[layer].lookup && !ppu->captureTiles[layer].apron) continue;
            NativeOverlayLinePlan colors;
            native_overlay_line_plan(ppu, layer, screen_y, &colors);
            native_capture_tiles_line(ppu, layer, screen_y, &colors);
        }
        if (full_add_capture)
            for (unsigned source = 0; source < 2; ++source)
                capture_edit_line(ppu, source, screen_y, &edits[source]);
    }
    for (int x = left; x < right; ++x) {
        int obj_offset = authentic ? ppu->authenticObjOffsetX : 0;
        if (native_center && x >= 0 && x < kPpuXPixels) continue;
        SrPpuPixel main, sub;
        SrPpuPixel original_main, original_sub, full_main, full_sub;
        bool want_sub = (capture && ppu->screenEnabled[1] != 0u) ||
            PPU_addSubscreen(ppu) || PPU_pseudoHires(ppu) ||
            PPU_mode(ppu) == 5 || PPU_mode(ppu) == 6;
        if (capture) capture_obj_sources(ppu, x, screen_y, obj_offset);
        resolve_screen_pair(ppu, x, screen_y, capture, obj_offset, capture,
                            want_sub, dual_authentic, &main, &sub,
                            &original_main, &original_sub);
        row[origin + x] = color_rgb(ppu, final_color(ppu, x, &main, &sub));
        if(capture && !authentic && main.layer==kPpuOverlaySource_Obj && ppu->objColorTransformsActive)
            row[origin+x]=transform_obj_color(ppu,x,screen_y,row[origin+x]);
        if (dual_authentic && x >= 0 && x < kPpuXPixels)
            authentic_row[authentic_origin + x] = color_rgb(
                ppu, final_color(ppu, x, &original_main, &original_sub));
        if (capture) {
            int index = x + kPpuExtraLeftRight;
            if (capture_masks && index >= 0 && index < kPpuBufWidth)
                ppu->bgBuffers[0].data[index] =
                    (PpuZbufType)((main.rank << 8) | main.palette);
            if (!dual_authentic) {
                original_main = main;
                original_sub = sub;
            }
            full_main = main;
            full_sub = sub;
            if (deferred_capture && (!dual_authentic || obj_handoff_on_line(ppu, screen_y))) {
                original_main = resolve_screen(ppu, x, screen_y, false, false,
                                               obj_offset, false, -1, false,
                                               NULL, NULL);
                original_sub = resolve_screen(ppu, x, screen_y, true, false,
                                              0, false, -1, false, NULL, NULL);
                full_main = original_main;
                full_sub = original_sub;
            } else if (deferred_capture) {
                full_main = original_main;
                full_sub = original_sub;
            }
            if (full_add_capture) {
                int excluded = capture_surface_bound(
                    ppu, kPpuOverlaySource_Bg3) && capture_active(
                    &ppu->overlayCaptures[kPpuOverlaySource_Bg3], x, screen_y)
                    ? kPpuOverlaySource_Bg3 : -1;
                full_main = resolve_screen(ppu, x, screen_y, false, false,
                                           obj_offset, false, excluded, false,
                                           NULL, edits);
                full_sub = resolve_screen(ppu, x, screen_y, true, false,
                                          0, false, -1, true, NULL, edits);
                const bool math = full_main.layer < 5u &&
                    (PPU_mathEnabled(ppu) & (1u << full_main.layer)) != 0u;
                for (unsigned source = 0; source < 2; ++source)
                    if (ppu->overlayCaptures[source].flags & kPpuOverlayFlag_MarkFullAddSubscreen)
                        capture_edit_keep_addend(&edits[source], x,
                            math && full_sub.layer == source, full_sub.rank, full_sub.band);
            }
            post_capture_masks(ppu, x, screen_y,
                               &original_main, &original_sub,
                               &full_main, &full_sub, &main);
        }
    }
    return dual_authentic;
}

static void render_authentic(Ppu *ppu, int screen_y) {
    uint16_t saved_h0, saved_h1;
    uint8_t saved_left, saved_right, saved_budget;
    if (!PpuAuthenticSurfaceReady(ppu) || screen_y < 0 || screen_y >= kPpuYPixels)
        return;
    saved_h0 = ppu->hScroll[0]; saved_h1 = ppu->hScroll[1];
    saved_left = ppu->extraLeftCur; saved_right = ppu->extraRightCur;
    saved_budget = ppu->extraLeftRight;
    if ((ppu->authenticHScrollMask & kPpuAuthenticCameraLayer_Bg1) != 0u)
        ppu->hScroll[0] = ppu->authenticHScroll[0][screen_y];
    if ((ppu->authenticHScrollMask & kPpuAuthenticCameraLayer_Bg2) != 0u)
        ppu->hScroll[1] = ppu->authenticHScroll[1][screen_y];
    ppu->extraLeftCur = ppu->extraRightCur = 0u;
    (void)render_line_to(ppu, screen_y, ppu->authenticRenderBuffer,
                         ppu->authenticRenderPitch,
                         ppu->authenticRenderHeight, false, true);
    ppu->hScroll[0] = saved_h0; ppu->hScroll[1] = saved_h1;
    ppu->extraLeftCur = saved_left; ppu->extraRightCur = saved_right;
    ppu->extraLeftRight = saved_budget;
}

/* Complete a GPU-owned source through the fixed capture budget. Appending
 * reference pixels would invalidate its packet after CPU scanout was skipped,
 * leaving an incomplete fallback image at a collapsed live margin. */
static void native_capture_vram_padding(Ppu *ppu, int source, int screen_y,
        int left, int right) {
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
    if (screen_y < capture->y0 || screen_y >= capture->y1) return;
    if (left < capture->x0) left = capture->x0;
    if (right > capture->x1) right = capture->x1;
    if (left >= right) return;
    uint16_t *main = ppu->nativeLineScratch.layerMain[source];
    uint16_t *sub = ppu->nativeLineScratch.layerSub[source];
    const bool cpu = (ppu->backgroundCpuSources & (1u << source)) != 0u;
    const bool owner_sub = (ppu->screenEnabled[0] & (1u << source)) == 0u;
    if (cpu) {
        memset(main + kPpuExtraLeftRight + left, 0, (size_t)(right - left) * sizeof(*main));
        memset(sub + kPpuExtraLeftRight + left, 0, (size_t)(right - left) * sizeof(*sub));
    }
    native_resolve_vram_bg_span(ppu, source, screen_y, owner_sub, true,
        left, right, kPpuExtraLeftRight, main, sub);
    if (cpu) {
        NativeOverlayLinePlan plan;
        native_overlay_line_plan(ppu, source, screen_y, &plan);
        const uint16_t *pixels = owner_sub ? sub : main;
        for (int x = left; x < right; ++x) {
            const uint16_t pixel = pixels[kPpuExtraLeftRight + x];
            if (pixel) native_write_overlay_packed(ppu, source, x, pixel, 0xffu, &plan);
        }
    }
}

static void render_line(Ppu *ppu, int line) {
    int screen_y = line - 1;
    ppu->backgroundTileSources = ppu->backgroundCpuSources = ppu->backgroundDeferredClear = 0;
    ppu->backgroundFullAdd = false;
    for (int slot = 0; slot < kPpuObjSampleCacheCount; ++slot)
        ppu->objSampleCache[slot].valid = false;
    for (int layer = 0; layer < 2; ++layer)
        ppu->virtualSampleCache[layer].valid = false;
    ppu->mode7SampleCache.valid = false;
    update_brightness(ppu);
    capture_apron_line_state(ppu, screen_y);
    for (int source = 0; source < kPpuOverlaySource_Count; ++source)
        clear_overlay_row(ppu, source, screen_y, true);
    if (ppu->objRangeCapture.count != 0u && screen_y >= ppu->objRangeCapture.y0 &&
        screen_y < ppu->objRangeCapture.y1)
        memset(ppu->objRangeCapture.pixels +
               (size_t)screen_y * ppu->objRangeCapture.pitch, 0,
               ppu->objRangeCapture.pitch);
    if (ppu->objWinnerCapture.count != 0u && screen_y >= ppu->objWinnerCapture.y0 &&
        screen_y < ppu->objWinnerCapture.y1)
        memset(ppu->objWinnerCapture.pixels +
               (size_t)screen_y * ppu->objWinnerCapture.pitch, 0,
               ppu->objWinnerCapture.pitch);
    for (int layer = 0; layer < 2; ++layer) {
        if (ppu->captureTiles[layer].lookup || ppu->captureTiles[layer].apron) {
            memset(ppu->captureTileCoverage[layer], 0,
                   sizeof(ppu->captureTileCoverage[layer]));
        }
    }
    bool authentic_done = render_line_to(
        ppu, screen_y, ppu->renderBuffer, ppu->renderPitch,
        ppu->renderHeight, true, false);
    /* Captured synthesized padding may extend beyond the live game margin. */
    if (ppu->wsPadCapturedToBudget) {
        for (int source = 0; source < 4; ++source) {
            PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
            PpuWidescreenLayerPolicy policy =
                PpuResolveWidescreenLayerPolicy(
                    ppu, (uint8_t)source, screen_y);
            if (ppu->overlayRenderBuffer[source] == NULL) continue;
            /* The fixed capture budget widens synthesized mirror/repeat
             * padding only.  Raw-wrap, transparent and clamped layers retain
             * the live finite-world margin.  In particular, a BG3 HUD split
             * may legitimately occupy the live margin but must not leak
             * wrapped HUD tiles into a side that has collapsed to black. */
            if (policy.fill != kPpuWidescreenBandFill_Mirror &&
                policy.fill != kPpuWidescreenBandFill_Repeat) continue;
            if (source < 2 && (ppu->backgroundTileSources & (1u << source))) {
                native_capture_vram_padding(ppu, source, screen_y,
                    -ppu->extraLeftRight, -ppu->extraLeftCur);
                native_capture_vram_padding(ppu, source, screen_y,
                    kPpuXPixels + ppu->extraRightCur, kPpuXPixels + ppu->extraLeftRight);
                continue;
            }
            for (int x = -ppu->extraLeftRight; x < -ppu->extraLeftCur; ++x) {
                SrPpuPixel pixel = {0};
                if (capture_active(capture, x, screen_y) &&
                    sample_bg(ppu, source, x, screen_y, true, &pixel))
                    write_overlay(ppu, source, x, screen_y, &pixel, 0u);
            }
            for (int x = kPpuXPixels + ppu->extraRightCur;
                 x < kPpuXPixels + ppu->extraLeftRight; ++x) {
                SrPpuPixel pixel = {0};
                if (capture_active(capture, x, screen_y) &&
                    sample_bg(ppu, source, x, screen_y, true, &pixel))
                    write_overlay(ppu, source, x, screen_y, &pixel, 0u);
            }
        }
    }
    if (!authentic_done) render_authentic(ppu, screen_y);
    render_mode7_override_line(ppu, screen_y);
}

static uint32_t *background_packet_view_row(Ppu *ppu,
        const SrPpuBackgroundViewRequest *view, unsigned y, uint32_t fill) {
    SrPpuBgPacket *p = ppu->backgroundPacket;
    if (!p || !(p->request_flags & SR_PPU_BG_PACKET_TILES) ||
        view->width > SR_PPU_BG_PACKET_WIDTH || view->height > SR_PPU_BG_PACKET_HEIGHT ||
        y >= view->height) return NULL;
    p->words[4] = view->width; p->words[5] = view->height; p->words[6] = view->layer;
    const unsigned index = SrPpuBgPacket_Row(2, y);
    uint32_t *meta = p->words + SR_PPU_BG_PACKET_HEADER_WORDS + index * SR_PPU_BG_PACKET_ROW_WORDS;
    meta[0] = 2; meta[1] = fill; meta[2] = 0; meta[3] = view->width;
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[view->layer];
    if (!background_packet_palette(ppu, 2, y, capture->flags)) { meta[0] = 0; return NULL; }
    p->words[2] |= 4u;
    if (!(p->request_flags & SR_PPU_BG_PACKET_VALIDATE_TILES)) p->owned_sources |= 4u;
    return meta;
}

bool PpuRenderBackgroundViewLine(Ppu *ppu,
        const SrPpuBackgroundViewRequest *view, int screen_y) {
    if (screen_y < view->screen_y0 ||
        screen_y >= view->screen_y0 + (int)view->height) return true;
    uint32_t *row = (uint32_t *)((uint8_t *)view->pixels +
        (size_t)(screen_y - view->screen_y0) * (size_t)view->pitch_bytes);
    const unsigned view_y = (unsigned)(screen_y - view->screen_y0);
    if (PPU_forcedBlank(ppu)) {
        const uint32_t *meta = background_packet_view_row(ppu, view, view_y, 0);
        if (!meta || !(ppu->backgroundPacket->owned_sources & 4u))
            memset(row, 0, view->width * sizeof(*row));
        return true;
    }
    int layer = (int)view->layer;
    const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[layer];
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[layer];
    const unsigned supported_flags = kPpuOverlayFlag_RemoveFromGame |
        kPpuOverlayFlag_MarkBgHalfAdd | kPpuOverlayFlag_ApplyBgFixedColorSubtract;
    bool owner_sub = (ppu->screenEnabled[0] & (1u << layer)) == 0u;
    int window = (ppu->screenWindowed[owner_sub ? 1 : 0] & (1u << layer))
        ? native_window_uniform(ppu, layer) : 0;
    PpuWidescreenLayerPolicy policy =
        PpuResolveWidescreenLayerPolicy(ppu, (uint8_t)layer, screen_y);
    if (PPU_mode(ppu) != 1 || PPU_bigTiles(ppu, layer) ||
        (PPU_mosaicEnabled(ppu, layer) && PPU_mosaicSize(ppu) > 1) ||
        binding->lookup == NULL || binding->band_lookup != NULL ||
        !(binding->flags & kPpuVirtualTilemapFlag_IncludeAuthentic) ||
        window < 0 ||
        !capture_surface_bound(ppu, layer) ||
        (capture->flags & ~supported_flags) != 0u ||
        (policy.fill != kPpuWidescreenBandFill_RawWrap &&
         policy.fill != kPpuWidescreenBandFill_LiveWorld))
        return false;
    uint32_t fill = PpuOverlayTransparentFillColor(ppu, (PpuOverlaySource)layer);
    uint32_t *view_meta = background_packet_view_row(ppu, view, view_y, fill);
    const bool gpu_view = view_meta && (ppu->backgroundPacket->owned_sources & 4u);
    if (!gpu_view) {
        if (fill) for (unsigned x = 0; x < view->width; ++x) row[x] = fill;
        else memset(row, 0, view->width * sizeof(*row));
    }
    if (window || !(ppu->screenEnabled[owner_sub ? 1 : 0] & (1u << layer)))
        return true;
    int64_t world_row = (int64_t)binding->camera_y + screen_y + 1 +
        wrapped_delta10(ppu->vScroll[layer], binding->vscroll_anchor);
    if (world_row < 0 || world_row >= view->world_height) return true;
    int world_y = (int)world_row;
    int64_t camera_x = (int64_t)binding->camera_x +
        wrapped_delta10(ppu->hScroll[layer], binding->hscroll_anchor);
    int64_t left = SrPpuBackgroundView_WorldLeft(view, camera_x);
    int64_t source_x0 = left - camera_x;

    /* Preserve the ordinary primary capture exactly wherever it already
     * covers this view. Only the newly exposed edge requires tile decoding;
     * there is no second scanout, register mutation or per-pixel PPU clone. */
    int extent_y = clamp_int(screen_y, 0, kPpuYPixels - 1);
    int copy_left = -ppu->extraLeftCur;
    int copy_right = kPpuXPixels + ppu->extraRightCur;
    if (ppu->wsLayerExtentLeft[layer][extent_y] != kPpuWidescreenExtentAvailable &&
        copy_left < -(int)ppu->wsLayerExtentLeft[layer][extent_y])
        copy_left = -(int)ppu->wsLayerExtentLeft[layer][extent_y];
    if (ppu->wsLayerExtentRight[layer][extent_y] != kPpuWidescreenExtentAvailable &&
        copy_right > kPpuXPixels + ppu->wsLayerExtentRight[layer][extent_y])
        copy_right = kPpuXPixels + ppu->wsLayerExtentRight[layer][extent_y];
    if (copy_left < capture->x0) copy_left = capture->x0;
    if (copy_right > capture->x1) copy_right = capture->x1;
    int64_t copy_begin = copy_left - source_x0;
    int64_t copy_end = copy_right - source_x0;
    int begin = copy_begin < 0 ? 0 : copy_begin > view->width
        ? (int)view->width : (int)copy_begin;
    int end = copy_end < begin ? begin : copy_end > view->width
        ? (int)view->width : (int)copy_end;
    int source_row = overlay_row(capture, screen_y);
    if (screen_y < capture->y0 || screen_y >= capture->y1 ||
        source_row < 0 || source_row >= kPpuBufHeight) return false;
    const uint32_t *captured = (const uint32_t *)(ppu->overlayRenderBuffer[layer] +
        (size_t)source_row * ppu->overlayRenderPitch[layer]);
    int origin = surface_origin_x(ppu, ppu->overlayRenderPitch[layer]);
    if (view_meta) {
        const unsigned bg_row = SrPpuBgPacket_Row((unsigned)layer, (unsigned)source_row);
        if (ppu->backgroundPacket->words[SR_PPU_BG_PACKET_HEADER_WORDS +
                bg_row * SR_PPU_BG_PACKET_ROW_WORDS] == 0) {
            view_meta[0] = 0;
            return false;
        }
        view_meta[4] = (unsigned)begin | ((unsigned)end << 16);
        view_meta[5] = (uint32_t)(source_row * SR_PPU_BG_PACKET_WIDTH + origin + source_x0);
    }
    if (!gpu_view && end > begin) {
        if (ppu->backgroundPacket && (ppu->backgroundPacket->owned_sources & (1u << layer))) {
            for (int x = begin; x < end; ++x)
                row[x] = SrPpuBgPacket_Color(ppu->backgroundPacket, (unsigned)layer, 0,
                    (unsigned)(origin + source_x0 + x), (unsigned)source_row);
        } else memcpy(row + begin, captured + origin + source_x0 + begin,
               (size_t)(end - begin) * sizeof(*row));
    }
    if (begin == 0 && end == (int)view->width) return true;

    NativeOverlayLinePlan colors;
    if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
    native_overlay_line_plan(ppu, layer, screen_y, &colors);
    for (int side = 0; side < 2; ++side) {
        int x = side == 0 ? 0 : end;
        int limit = side == 0 ? begin : (int)view->width;
        while (x < limit) {
            int world_x = (int)left + x;
            int fine_x = world_x & 7;
            int run = 8 - fine_x;
            if (run > limit - x) run = limit - x;
            uint16_t entry = 0;
            PpuVirtualTilemapLookupResult found = binding->lookup(
                binding->context, world_x / 8, world_y / 8, &entry);
            if (found == kPpuVirtualTilemapLookup_FallbackAuthentic) return false;
            int tile_y = world_y & 7;
            if (entry & 0x8000u) tile_y = 7 - tile_y;
            if (view_meta && found == kPpuVirtualTilemapLookup_Found) {
                background_packet_tile_to(ppu, layer, SrPpuBgPacket_Row(2, view_y), 0,
                    x, run, fine_x, world_y & 7, 1, entry, 0, false, false,
                    (entry & 0x2000u) && ppu->overlayRenderBands[layer][0], 0, 0, NULL);
            }
            if (gpu_view) { x += run; continue; }
            uint32_t decoded = found == kPpuVirtualTilemapLookup_Found
                ? decoded_4bpp_row(ppu, PPU_bgTileAdr(ppu, layer) +
                    (entry & 0x3ffu) * 16 + tile_y) : 0u;
            /* Primary capture excludes priority-1 art when separately bound. */
            if ((entry & 0x2000u) && ppu->overlayRenderBands[layer][0]) decoded = 0u;
            for (int i = 0; i < run; ++i) {
                int px = fine_x + i;
                if (entry & 0x4000u) px = 7 - px;
                unsigned pixel = (decoded >> (px * 4)) & 15u;
                row[x + i] = pixel
                    ? native_overlay_color(&colors, ((entry >> 10) & 7u) * 16u + pixel) : fill;
            }
            x += run;
        }
    }
    return true;
}

SrPpuBackgroundGuardBandOutput PpuBackgroundGuardOutput(
        const SrPpuBackgroundGuardRequest *guard,
        const SrPpuBackgroundGuardBands *bands, unsigned index) {
    if (!guard || index > 3) return (SrPpuBackgroundGuardBandOutput){0};
    if (index) return bands ? bands->bands[index - 1]
                           : (SrPpuBackgroundGuardBandOutput){0};
    return (SrPpuBackgroundGuardBandOutput){guard->pixels,
        guard->pitch_bytes, guard->pixel_byte_size};
}

static bool guard_storage_overlaps(SrPpuBackgroundGuardBandOutput output,
        unsigned height, const void *pixels, uint64_t bytes) {
    if (!output.pixels || !pixels || !bytes) return false;
    const uintptr_t begin = (uintptr_t)output.pixels, other = (uintptr_t)pixels;
    return begin < other + bytes && other < begin + output.pitch_bytes * height;
}

bool PpuBackgroundGuardStorageValid(const Ppu *ppu,
        const SrPpuBackgroundGuardRequest *guard,
        const SrPpuBackgroundGuardBands *bands) {
    if (bands && ((uintptr_t)bands % _Alignof(SrPpuBackgroundGuardBands) ||
        bands->struct_size < SR_PPU_BACKGROUND_GUARD_BANDS_V1_SIZE ||
        (bands->flags & ~(SR_PPU_BACKGROUND_GUARD_BANDS_REQUIRE_ANCHOR_SCROLL |
                          SR_PPU_BACKGROUND_GUARD_BANDS_WORLD_TERRAIN))))
        return false;
    const bool terrain = bands && (bands->flags & SR_PPU_BACKGROUND_GUARD_BANDS_WORLD_TERRAIN);
    const unsigned max_width = terrain ? SR_PPU_WORLD_TERRAIN_MAXIMUM : kPpuSurfaceWidth;
    const unsigned max_height = terrain ? SR_PPU_WORLD_TERRAIN_MAXIMUM : 64;
    if (!guard || guard->struct_size < sizeof(*guard) ||
        guard->layer >= 2 || !guard->width || guard->width > max_width ||
        !guard->height || guard->height > max_height ||
        (!guard->pixels && (!bands || guard->pitch_bytes || guard->pixel_byte_size)))
        return false;
    for (unsigned i = 0; i < 4; ++i) {
        const SrPpuBackgroundGuardBandOutput output = PpuBackgroundGuardOutput(guard, bands, i);
        if (!i && !output.pixels) continue;
        if (i && !bands) break;
        if (!output.pixels || (uintptr_t)output.pixels % _Alignof(uint32_t) ||
            output.pitch_bytes < (uint64_t)guard->width * 4 ||
            output.pitch_bytes > (uint64_t)max_width * 4 ||
            output.pitch_bytes % 4 ||
            output.pixel_byte_size < output.pitch_bytes * guard->height ||
            output.pitch_bytes * guard->height > UINTPTR_MAX - (uintptr_t)output.pixels)
            return false;
        for (unsigned j = 0; j < i; ++j) {
            const SrPpuBackgroundGuardBandOutput prior = PpuBackgroundGuardOutput(guard, bands, j);
            if (guard_storage_overlaps(output, guard->height, prior.pixels,
                    prior.pitch_bytes * guard->height)) return false;
        }
        if (!ppu) continue;
        if (guard_storage_overlaps(output, guard->height, ppu->renderBuffer,
                (uint64_t)ppu->renderPitch * ppu->renderHeight) ||
            guard_storage_overlaps(output, guard->height, ppu->authenticRenderBuffer,
                (uint64_t)ppu->authenticRenderPitch * ppu->authenticRenderHeight) ||
            guard_storage_overlaps(output, guard->height, ppu->objRangeCapture.pixels,
                (uint64_t)ppu->objRangeCapture.pitch * ppu->objRangeCapture.y1) ||
            guard_storage_overlaps(output, guard->height, ppu->objWinnerCapture.pixels,
                (uint64_t)ppu->objWinnerCapture.pitch * ppu->objWinnerCapture.y1)) return false;
        for (unsigned source = 0; source < kPpuOverlaySource_Count; ++source) {
            const uint64_t bytes = (uint64_t)ppu->overlayRenderPitch[source] * ppu->overlayRenderHeight[source];
            if (guard_storage_overlaps(output, guard->height, ppu->overlayRenderBuffer[source], bytes))
                return false;
            for (unsigned band = 0; band < 3; ++band)
                if (guard_storage_overlaps(output, guard->height,
                        ppu->overlayRenderBands[source][band], bytes)) return false;
        }
    }
    return true;
}

bool PpuBackgroundGuardsStorageOverlap(const SrPpuBackgroundGuardRequest *a,
        const SrPpuBackgroundGuardBands *ab, const SrPpuBackgroundGuardRequest *b,
        const SrPpuBackgroundGuardBands *bb) {
    for (unsigned i = 0; i < 4; ++i) for (unsigned j = 0; j < 4; ++j) {
        const SrPpuBackgroundGuardBandOutput x = PpuBackgroundGuardOutput(a, ab, i);
        const SrPpuBackgroundGuardBandOutput y = PpuBackgroundGuardOutput(b, bb, j);
        if (guard_storage_overlaps(x, a->height, y.pixels, y.pitch_bytes * b->height)) return true;
    }
    return false;
}

void PpuClearBackgroundGuard(const SrPpuBackgroundGuardRequest *guard,
        const SrPpuBackgroundGuardBands *bands) {
    for (unsigned i = 0; i < 4; ++i) {
        const SrPpuBackgroundGuardBandOutput output = PpuBackgroundGuardOutput(guard, bands, i);
        if (output.pixels) for (unsigned y = 0; y < guard->height; ++y)
            memset((uint8_t *)output.pixels + y * output.pitch_bytes, 0, guard->width * 4);
    }
}

bool PpuRenderBackgroundGuard(Ppu *ppu, const SrPpuBackgroundGuardRequest *guard) {
    return PpuRenderBackgroundGuardBands(ppu, guard, NULL);
}

bool PpuRenderBackgroundGuardBands(Ppu *ppu, const SrPpuBackgroundGuardRequest *guard,
        const SrPpuBackgroundGuardBands *output_bands) {
    if (!ppu || !PpuBackgroundGuardStorageValid(ppu, guard, output_bands)) return false;
    PpuClearBackgroundGuard(guard, output_bands);
    if (PPU_forcedBlank(ppu)) return true;
    const unsigned layer = guard->layer;
    const PpuVirtualTilemapBinding *world = &ppu->virtualTilemap[layer];
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[layer];
    if (output_bands && (output_bands->flags & SR_PPU_BACKGROUND_GUARD_BANDS_REQUIRE_ANCHOR_SCROLL) &&
        (wrapped_delta10(ppu->hScroll[layer], world->hscroll_anchor) ||
         wrapped_delta10(ppu->vScroll[layer], world->vscroll_anchor))) return false;
    const unsigned supported_flags = kPpuOverlayFlag_RemoveFromGame |
        kPpuOverlayFlag_MarkBgHalfAdd | kPpuOverlayFlag_ApplyBgFixedColorSubtract;
    const bool sub = !(ppu->screenEnabled[0] & (1u << layer));
    const int window = (ppu->screenWindowed[sub ? 1 : 0] & (1u << layer))
        ? native_window_uniform(ppu, (int)layer) : 0;
    if (PPU_mode(ppu) != 1 || PPU_bigTiles(ppu, layer) ||
        (PPU_mosaicEnabled(ppu, layer) && PPU_mosaicSize(ppu) > 1) ||
        !world->lookup || !(world->flags & kPpuVirtualTilemapFlag_IncludeAuthentic) ||
        window < 0 || (capture->flags & ~supported_flags)) return false;
    if (window || !(ppu->screenEnabled[sub ? 1 : 0] & (1u << layer))) return true;
    /* Top guards run before the first ordinary margin/scanline, so the live
     * frame's fade may not have refreshed the native colour tables yet. */
    update_brightness(ppu);
    if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
    const int64_t source_right = (int64_t)guard->source_x0 + guard->source_width;
    const int64_t source_bottom = (int64_t)guard->source_y0 + guard->source_height;
    const int64_t world_left = (int64_t)world->camera_x + guard->screen_x0 +
        wrapped_delta10(ppu->hScroll[layer], world->hscroll_anchor);
    const uint32_t fill = PpuOverlayTransparentFillColor(ppu, (PpuOverlaySource)layer);
    uint32_t bands[3][SR_PPU_WORLD_TERRAIN_MAXIMUM];
    uint8_t coverage[SR_PPU_WORLD_TERRAIN_MAXIMUM];
    NativeOverlayLinePlan colors = {0};
    colors.primary = bands[0]; colors.bands[0] = bands[1]; colors.bands[1] = bands[2];
    colors.tile_coverage = coverage; colors.guard = true; colors.cpu_pixels = true;
    native_overlay_palette(ppu, (int)layer, &colors);
    for (unsigned y = 0; y < guard->height; ++y) {
        const int sy = guard->screen_y0 + (int)y;
        const PpuWidescreenLayerPolicy policy = PpuResolveWidescreenLayerPolicy(ppu, (uint8_t)layer, sy);
        if (policy.fill != kPpuWidescreenBandFill_LiveWorld &&
            policy.fill != kPpuWidescreenBandFill_RawWrap) return false;
        const int64_t wy64 = (int64_t)world->camera_y + sy + 1 +
            wrapped_delta10(ppu->vScroll[layer], world->vscroll_anchor);
        if (wy64 < guard->source_y0 || wy64 >= source_bottom ||
            wy64 < INT_MIN || wy64 > INT_MAX) continue;
        const int wy = (int)wy64, ty = floor_div8(wy), fy = wy - ty * 8;
        for (unsigned band = 0; band < 3; ++band)
            memset(bands[band], 0, guard->width * sizeof(uint32_t));
        memset(coverage, 0, guard->width);
        colors.screen_y = sy;
        for (unsigned x = 0; x < guard->width;) {
            const int64_t wx64 = world_left + x;
            if (wx64 < guard->source_x0 || wx64 >= source_right ||
                wx64 < INT_MIN || wx64 > INT_MAX) { ++x; continue; }
            const int wx = (int)wx64, tx = floor_div8(wx), fx = wx - tx * 8;
            unsigned run = 8u - (unsigned)fx;
            if (run > guard->width - x) run = guard->width - x;
            if ((int64_t)run > source_right - wx64) run = (unsigned)(source_right - wx64);
            uint16_t entry = 0;
            const PpuVirtualTilemapLookupResult found = world->lookup(world->context, tx, ty, &entry);
            if (found == kPpuVirtualTilemapLookup_FallbackAuthentic) return false;
            uint8_t semantic = (entry & 0x2000u) ? 2u : 1u;
            if (found == kPpuVirtualTilemapLookup_Found && world->band_lookup)
                (void)world->band_lookup(world->context, tx, ty, entry, &semantic);
            if (semantic > 2) return false;
            const unsigned band = semantic == 1 ? 0 : semantic == 2 ? 1 : 2;
            const unsigned row = (entry & 0x8000u) ? 7u - (unsigned)fy : (unsigned)fy;
            const uint32_t decoded = found == kPpuVirtualTilemapLookup_Found
                ? decoded_4bpp_row(ppu, PPU_bgTileAdr(ppu, layer) + (entry & 1023u) * 16 + row) : 0;
            for (unsigned i = 0; i < run; ++i) {
                unsigned px = (unsigned)fx + i;
                if (entry & 0x4000u) px = 7 - px;
                const unsigned ink = (decoded >> (px * 4)) & 15u;
                bands[0][x + i] = fill;
                if (ink) bands[band][x + i] = native_overlay_color(&colors,
                    ((entry >> 10) & 7u) * 16u + ink);
            }
            SrPpuCaptureTile tile;
            if (native_capture_tile_lookup(ppu, layer, tx, ty, &tile) &&
                (!(tile.flags & SR_PPU_CAPTURE_TILE_FOLLOW_POLICY) ||
                 found == kPpuVirtualTilemapLookup_Found)) {
                /* Ordinary scanout resolves replacements before exporting
                 * the native source. Our scratch starts with that source,
                 * so remove all its lanes before applying the same edit. */
                if (tile.flags & SR_PPU_CAPTURE_TILE_REPLACE)
                    for (unsigned b = 0; b < 3; ++b)
                        memset(bands[b] + x, 0, run * sizeof(uint32_t));
                native_capture_tile_run(ppu, (int)layer, (int)x, (int)run,
                    fx, fy, 1, &tile, &colors, fill);
            }
            x += run;
        }
        if (output_bands) for (unsigned b = 0; b < 3; ++b) {
            const SrPpuBackgroundGuardBandOutput *out = &output_bands->bands[b];
            memcpy((uint8_t *)out->pixels + y * out->pitch_bytes, bands[b], guard->width * 4);
        }
        if (guard->pixels) {
            uint32_t *out = (uint32_t *)((uint8_t *)guard->pixels + y * guard->pitch_bytes);
            for (unsigned x = 0; x < guard->width; ++x) {
                uint32_t pixel = bands[2][x];
                if (bands[0][x] >> 24) pixel = bands[0][x];
                if (bands[1][x] >> 24) pixel = bands[1][x];
                out[x] = pixel;
            }
        }
    }
    return true;
}

bool PpuRenderNativeBackgroundView(Ppu *ppu,
        const SrPpuBackgroundViewRequest *view) {
    if (!ppu || !view || view->layer >= 2 || view->width != 256 ||
        view->height != 256 || !view->pixels || view->pitch_bytes < 256 * 4 ||
        view->pixel_byte_size < view->pitch_bytes * 256) return false;
    const unsigned layer = view->layer;
    const PpuOverlayCapture *capture = &ppu->overlayCaptures[layer];
    const unsigned supported_flags = kPpuOverlayFlag_RemoveFromGame |
        kPpuOverlayFlag_MarkBgHalfAdd | kPpuOverlayFlag_ApplyBgFixedColorSubtract;
    const bool owner_sub = (ppu->screenEnabled[0] & (1u << layer)) == 0;
    const int window = (ppu->screenWindowed[owner_sub ? 1 : 0] & (1u << layer))
        ? native_window_uniform(ppu, layer) : 0;
    if (PPU_mode(ppu) != 1 || PPU_bigTiles(ppu, layer) ||
        PPU_bgTilemapWider(ppu, layer) || PPU_bgTilemapHigher(ppu, layer) ||
        (PPU_mosaicEnabled(ppu, layer) && PPU_mosaicSize(ppu) > 1) ||
        ppu->virtualTilemap[layer].lookup || ppu->captureTiles[layer].lookup ||
        (capture->flags & ~supported_flags) || window < 0) return false;
    const uint32_t fill = PpuOverlayTransparentFillColor(ppu, layer);
    const bool blank = PPU_forcedBlank(ppu) || window ||
        !(ppu->screenEnabled[owner_sub ? 1 : 0] & (1u << layer));
    NativeOverlayLinePlan colors;
    if (!ppu->cgramRgbValid) rebuild_cgram_rgb(ppu);
    native_overlay_line_plan(ppu, layer, 0, &colors);
    /* Reuse native decoded 4bpp rows and capture colour policy. This is a
     * fixed-size source snapshot, never another scanout or register write. */
    for (unsigned y = 0; y < 256; ++y) {
        uint32_t *out = (uint32_t *)((uint8_t *)view->pixels + y * view->pitch_bytes);
        uint32_t *view_meta = background_packet_view_row(ppu, view, y, blank ? 0 : fill);
        const bool gpu_view = view_meta && (ppu->backgroundPacket->owned_sources & 4u);
        for (unsigned x = 0; x < 256; x += 8) {
            const uint16_t entry = ppu->vram[(PPU_bgTilemapAdr(ppu, layer) +
                (y / 8) * 32 + x / 8) & 0x7fff];
            const unsigned ty = (entry & 0x8000u) ? 7 - (y & 7) : y & 7;
            if (view_meta) background_packet_tile_to(ppu, (int)layer,
                SrPpuBgPacket_Row(2, y), 0, (int)x, 8, 0, (int)(y & 7), 1,
                entry, 0, false, false, blank ||
                    ((entry & 0x2000u) && ppu->overlayRenderBands[layer][0]), 0, 0, NULL);
            if (gpu_view) continue;
            const uint32_t decoded = blank ||
                ((entry & 0x2000u) && ppu->overlayRenderBands[layer][0]) ? 0 :
                decoded_4bpp_row(ppu, PPU_bgTileAdr(ppu, layer) +
                    (entry & 0x3ffu) * 16 + ty);
            for (unsigned px = 0; px < 8; ++px) {
                const unsigned shift = (entry & 0x4000u) ? 7 - px : px;
                const unsigned pixel = (decoded >> (shift * 4)) & 15u;
                out[x + px] = blank ? 0 : pixel
                    ? native_overlay_color(&colors, ((entry >> 10) & 7u) * 16u + pixel) : fill;
            }
        }
    }
    return true;
}

#if defined(SNESRECOMP_PLATFORM_HOOKS)
void ppu_renderPlatformLine(Ppu *ppu, int line, uint32_t row[256])
{
    if (PPU_forcedBlank(ppu)) {
        memset(row, 0, 256 * sizeof row[0]);
        return;
    }

    const int y = line - 1;
    for (int i = 0; i < kPpuObjSampleCacheCount; ++i)
        ppu->objSampleCache[i].valid = false;
    ppu->mode7SampleCache.valid = false;
    update_brightness(ppu);
    if (render_native_fast_line(ppu, y, row, 0, false, false, false, NULL, 0))
        return;

    const bool want_sub = PPU_addSubscreen(ppu) || PPU_pseudoHires(ppu) ||
        PPU_mode(ppu) == 5 || PPU_mode(ppu) == 6;
    for (int x = 0; x < 256; ++x) {
        SrPpuPixel main, sub, original_main, original_sub;
        resolve_screen_pair(ppu, x, y, false, 0, false, want_sub, false,
                            &main, &sub, &original_main, &original_sub);
        row[x] = color_rgb(ppu, final_color(ppu, x, &main, &sub));
    }
}
#endif

void ppu_runLine(Ppu *ppu, int line) {
    if (ppu == NULL) return;
    if (line == 0) {
        ppu->scaledBg1Content = false;
        if (ppu->m7Packet) {
            for (unsigned y = 0; y < ppu->m7Packet->rows && y < SR_PPU_SURFACE_MAX_HEIGHT; ++y)
                ppu->m7Packet->words[SR_MODE7_PACKET_VRAM_WORDS + y * SR_MODE7_PACKET_LINE_WORDS] = 0u;
            ppu->m7Packet->rows = ppu->m7Packet->cpu_rows = 0u;
            ppu->m7Packet->cell_words = 0u;
            ppu->m7PacketVramChanged = false;
        }
        ppu->objOverlayClearBindingGeneration = 0;
        ppu->captureApronBindingGeneration = 0;
#if defined(SNESRECOMP_PLATFORM_HOOKS)
        if (!g_sr_ppu_headless)  /* see reset_layer_policy */
#endif
        memset(ppu->captureApronLines, 0, sizeof(ppu->captureApronLines));
        /* No cross-frame promise: a host may update immutable lookup data
         * between frames without rebinding the same callback. */
        if (ppu->captureTileStableMask)
            memset(ppu->captureTileCache, 0, sizeof(ppu->captureTileCache));
        /* Public component users may populate exposed OAM storage directly
         * between frames.  Lazy invalidation here preserves that ABI while
         * avoiding a rebuild on frames that never request OBJ scanout. */
        ppu->objScanlineMasksValid = false;
        /* CGRAM is exposed by the same component ABI.  The native output
         * paths cache its brightness-expanded form, so invalidate it at the
         * frame boundary to make direct palette edits visible on the next
         * scanline.  Register writes still update a valid cache in place. */
        ppu->cgramRgbValid = false;
        memset(ppu->overlayRenderContentMask, 0,
               sizeof(ppu->overlayRenderContentMask));
        ppu->mosaicStartLine = 1u;
        ppu->rangeOver = ppu->timeOver = false;
        ppu->evenFrame = !ppu->evenFrame;
        return;
    }
#if defined(SNESRECOMP_PLATFORM_HOOKS)
    if (g_sr_ppu_scanout_line) { g_sr_ppu_scanout_line(ppu, line); return; }
#endif
    render_line(ppu, line);
}

void ppu_runMarginLine(Ppu *ppu, int line) {
#if defined(SNESRECOMP_PLATFORM_HOOKS)
    if (g_sr_ppu_scanout_line) return;
#endif
    if (ppu != NULL) render_line(ppu, line);
}

static inline uint8_t ppu_read_vram_data(Ppu *ppu, bool high) {
    const uint16_t value = ppu->vramReadBuffer;
    if (ppu->vramIncrementOnHigh == high) {
        ppu->vramReadBuffer = ppu->vram[remap_vram(ppu) & 0x7fffu];
        ppu->vramPointer += ppu->vramIncrement;
    }
    return high ? (uint8_t)(value >> 8) : (uint8_t)value;
}

#if defined(SNESRECOMP_PLATFORM_HOOKS)
void ppu_dmaVramLowReadFast(Ppu *ppu, uint8_t *dst, uint32_t bytes) {
    /* Reading the low port leaves the latch alone when VMAIN advances on high. */
    if (ppu->vramIncrementOnHigh) {
        memset(dst, (uint8_t)ppu->vramReadBuffer, bytes);
        return;
    }
    if (ppu->vramRemapMode == 0u && ppu->vramIncrement == 1u) {
        /* Keep the buffered first byte and the prefetch after the final byte. */
        uint16_t pointer = ppu->vramPointer;
        uint16_t latch = ppu->vramReadBuffer;
        for (uint32_t i = 0; i < bytes; ++i, ++pointer) {
            dst[i] = (uint8_t)latch;
            latch = ppu->vram[pointer & 0x7fffu];
        }
        ppu->vramPointer = pointer;
        ppu->vramReadBuffer = latch;
        return;
    }
    for (uint32_t i = 0; i < bytes; ++i) dst[i] = ppu_read_vram_data(ppu, false);
}

/* DMA fast path (g_sr_dma_fast): a general DMA into $2118/$2119 as one loop. Same VRAM pointer, remap and
 * increment rules as ppu_write 0x18/0x19, minus the per-byte call chain. The caller
 * (dma.c) only uses this with runner memory-write events off. `step` is 0 for a
 * fixed-source DMA, 1 otherwise; byte i goes to $2118 when i is even. */
/* DMA fast path: a general DMA into $2104 as one loop. Exactly `bytes` ppu_write(ppu, 0x04, ...)
 * calls with memory-write events off (the caller checks), with the OAM address/latch
 * state held in locals. */
void ppu_dmaOamFast(Ppu *ppu, const uint8_t *src, uint32_t bytes, uint32_t step) {
    uint8_t adr = ppu->oamAdr, buffer = ppu->oamBuffer;
    ++g_sr_ppu_oam_gen;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (step == 1u && adr == 0u && !ppu->oamInHigh && !ppu->oamSecondWrite &&
        bytes == sizeof(ppu->oam) + sizeof(ppu->highOam)) {
        /* A full upload writes 256 little-endian low-table words, then
         * 16 high-table words. Each low word leaves its first byte latched. */
        memcpy(ppu->oam, src, sizeof(ppu->oam));
        memcpy(ppu->highOam, src + sizeof(ppu->oam), sizeof(ppu->highOam));
        ppu->oamAdr = 16u;
        ppu->oamBuffer = src[sizeof(ppu->oam) - 2u];
        ppu->oamInHigh = true;
        ppu->objScanlineMasksValid = false;
        return;
    }
#endif
    bool high = ppu->oamInHigh, second = ppu->oamSecondWrite, wrote = false;
    for (uint32_t i = 0; i < bytes; ++i) {
        const uint8_t value = src[i * step];
        if (high) {
            ppu->highOam[((adr & 15u) << 1) | second] = value;
            wrote = true;
            if (second && ++adr == 0u) high = false;
        } else if (!second) {
            buffer = value;
        } else {
            ppu->oam[adr++] = (uint16_t)(buffer | (uint16_t)value << 8);
            wrote = true;
            if (adr == 0u) high = true;
        }
        second = !second;
    }
    ppu->oamAdr = adr;
    ppu->oamBuffer = buffer;
    ppu->oamInHigh = high;
    ppu->oamSecondWrite = second;
    if (wrote) ppu->objScanlineMasksValid = false;
}

void ppu_dmaVramFast(Ppu *ppu, const uint8_t *src, uint32_t bytes, uint32_t step) {
    /* Games often re-send VRAM that hasn't changed, so a chunk is marked dirty
     * (and reconverted by the DS video) only when its contents really change. */
    if (ppu->vramRemapMode == 0u && ppu->vramIncrementOnHigh && ppu->vramIncrement == 1u &&
        step == 1u && (bytes & 1u) == 0u) {
        /* The usual word upload: low byte, then high byte, pointer +1 per word. */
        uint16_t pointer = ppu->vramPointer;
        for (uint32_t i = 0; i < bytes; i += 2u, src += 2, ++pointer) {
            const uint16_t index = pointer & 0x7fffu;
            const uint16_t word = (uint16_t)(src[0] | (src[1] << 8));
            if (ppu->vram[index] != word) { ppu->vram[index] = word; SR_PPU_VRAM_DIRTY(index); }
        }
        ppu->vramPointer = pointer;
        return;
    }
    for (uint32_t i = 0; i < bytes; ++i, src += step) {
        const uint16_t index = remap_vram(ppu) & 0x7fffu;
        const uint16_t old = ppu->vram[index];
        if ((i & 1u) == 0u) {
            ppu->vram[index] = (old & 0xff00u) | *src;
            if (!ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
        } else {
            ppu->vram[index] = (old & 0x00ffu) | ((uint16_t)*src << 8);
            if (ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
        }
        if (ppu->vram[index] != old) SR_PPU_VRAM_DIRTY(index);
    }
}
#endif

bool ppu_checkOverscan(Ppu *ppu) {
    if (ppu == NULL) return false;
    ppu->frameOverscan = PPU_overscan(ppu);
    return ppu->frameOverscan;
}

void ppu_handleVblank(Ppu *ppu) {
    if (ppu == NULL) return;
    if (!PPU_forcedBlank(ppu)) {
        ppu->oamAdr = ppu->oamaddl;
        ppu->oamInHigh = (ppu->oamaddh & 1u) != 0u;
        ppu->oamSecondWrite = false;
    }
    ppu->frameInterlace = PPU_interlace(ppu);
}

void ppu_latchCounters(Ppu *ppu, uint16_t h_count, uint16_t v_count) {
    if (ppu == NULL) return;
    ppu->hCount = h_count;
    ppu->vCount = v_count;
    ppu->hCountSecond = false;
    ppu->vCountSecond = false;
    ppu->countersLatched = true;
}

uint8_t ppu_read(Ppu *ppu, uint8_t address) {
    uint8_t result = 0u;
    if (ppu == NULL) return 0u;
    switch (address) {
        case 0x34: case 0x35: case 0x36: {
            int product = ppu->m7matrix[0] * (ppu->m7matrix[1] >> 8);
            return (uint8_t)(product >> ((address - 0x34) * 8));
        }
        case 0x37:
            /* The owning Snes advances and supplies the live beam position.
             * A direct PPU-only caller re-latches the most recent position. */
            ppu_latchCounters(ppu, ppu->hCount, ppu->vCount);
            return 0u;
        case 0x38:
            if (ppu->oamInHigh) {
                result = ppu->highOam[((ppu->oamAdr & 15u) << 1) |
                                      ppu->oamSecondWrite];
                if (ppu->oamSecondWrite && ++ppu->oamAdr == 0u) ppu->oamInHigh = false;
            } else if (!ppu->oamSecondWrite) result = (uint8_t)ppu->oam[ppu->oamAdr];
            else { result = (uint8_t)(ppu->oam[ppu->oamAdr++] >> 8);
                   if (ppu->oamAdr == 0u) ppu->oamInHigh = true; }
            ppu->oamSecondWrite = !ppu->oamSecondWrite; return result;
        case 0x39: return ppu_read_vram_data(ppu, false);
        case 0x3a: return ppu_read_vram_data(ppu, true);
        case 0x3b:
            result = !ppu->cgramSecondWrite ? (uint8_t)ppu->cgram[ppu->cgramPointer]
                : (uint8_t)((ppu->cgram[ppu->cgramPointer++] >> 8) & 0x7fu);
            ppu->cgramSecondWrite = !ppu->cgramSecondWrite; return result;
        case 0x3c:
            result = ppu->hCountSecond ? (uint8_t)((ppu->hCount >> 8) & 1u)
                                       : (uint8_t)ppu->hCount;
            ppu->hCountSecond = !ppu->hCountSecond; return result;
        case 0x3d:
            result = ppu->vCountSecond ? (uint8_t)((ppu->vCount >> 8) & 1u)
                                       : (uint8_t)ppu->vCount;
            ppu->vCountSecond = !ppu->vCountSecond; return result;
        case 0x3e: return (uint8_t)(1u | (ppu->rangeOver ? 0x40u : 0u) |
                                     (ppu->timeOver ? 0x80u : 0u));
        case 0x3f:
            result = (uint8_t)(3u | (ppu->countersLatched ? 0x40u : 0u) |
                               (ppu->evenFrame ? 0x80u : 0u));
            ppu->countersLatched = false;
            ppu->hCountSecond = ppu->vCountSecond = false;
            return result;
        default: return 0u;
    }
}

#if SNESRECOMP_ROM_PAGING
void ppu_hdmaWriteCgram(Ppu *ppu, uint8_t address, uint8_t low, uint8_t high) {
    ppu->cgramPointer = (uint8_t)(address + 1u);
    ppu->cgramSecondWrite = false;
    ppu->cgramBuffer = low;
    ppu->cgram[address] = (uint16_t)(low | ((uint16_t)(high & 0x7fu) << 8));
#if defined(SNESRECOMP_PLATFORM_HOOKS)
    g_sr_ppu_cgram_gen += 2u;
#endif
    if (ppu->cgramRgbValid) update_cgram_color(ppu, address);
}
#endif

void ppu_write(Ppu *ppu, uint8_t address, uint8_t value) {
    if (ppu == NULL) return;
#if defined(SNESRECOMP_PLATFORM_HOOKS)
#ifdef SNESRECOMP_PPUW_STATS
    { extern uint32_t g_sr_ppuw_stats[64]; ++g_sr_ppuw_stats[address & 63u]; }
#endif
    if (address < 64u) {
        /* 1: a line-state register (platform_hooks.h lists them); 2: CGRAM data;
         * 4: OAM data; 8: a window or mosaic register. The Mode 7 matrix, which a
         * frame may write on every line, is none of these, so test before touching
         * a counter. */
        static const uint8_t kChange[64] = {
            1, 1, 0, 0, 4, 1, 8, 1, 1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0,
            0, 0, 2, 8, 8, 8, 8, 8, 8, 8, 8, 8, 1, 1, 8, 8,
            1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        const unsigned change = kChange[address];
        if (change != 0u) {
            if (change & 1u) ++g_sr_ppu_reg_gen;
            else if (change & 2u) ++g_sr_ppu_cgram_gen;
            else if (change & 4u) ++g_sr_ppu_oam_gen;
            else ++g_sr_ppu_window_gen;
        }
    }
#endif
    switch (address) {
        case 0x00: ppu->inidisp = value; break;
        case 0x01:
            if (((ppu->obsel ^ value) & 0xe0u) != 0u)
                ppu->objScanlineMasksValid = false;
            ppu->obsel = value; break;
        case 0x02: ppu->oamaddl = value; ppu->oamAdr = value;
                   ppu->oamInHigh = (ppu->oamaddh & 1u) != 0u;
                   ppu->oamSecondWrite = false; break;
        case 0x03: ppu->oamaddh = value; ppu->oamAdr = ppu->oamaddl;
                   ppu->oamInHigh = (value & 1u) != 0u;
                   ppu->oamSecondWrite = false; break;
        case 0x04:
            if (ppu->oamInHigh) {
                unsigned index = ((ppu->oamAdr & 15u) << 1) | ppu->oamSecondWrite;
                if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
                    uint8_t old_value = ppu->highOam[index];
                    ppu->highOam[index] = value;
                    sr_runner_emit_ppu_memory_write(
                        ppu, SR_MEMORY_HIGH_OAM, index,
                        old_value, value, 1u);
                } else {
                    ppu->highOam[index] = value;
                }
                ppu->objScanlineMasksValid = false;
                if (ppu->oamSecondWrite && ++ppu->oamAdr == 0u) ppu->oamInHigh = false;
            } else if (!ppu->oamSecondWrite) ppu->oamBuffer = value;
            else {
                uint16_t word = (uint16_t)(ppu->oamBuffer | ((uint16_t)value << 8));
                if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
                    uint16_t old_value = ppu->oam[ppu->oamAdr];
                    ppu->oam[ppu->oamAdr++] = word;
                    sr_runner_emit_ppu_memory_write(
                        ppu, SR_MEMORY_OAM,
                        (uint32_t)(uint8_t)(ppu->oamAdr - 1u) * 2u,
                        old_value, word, 2u);
                } else {
                    ppu->oam[ppu->oamAdr++] = word;
                }
                ppu->objScanlineMasksValid = false;
                if (ppu->oamAdr == 0u) ppu->oamInHigh = true;
            }
            ppu->oamSecondWrite = !ppu->oamSecondWrite; break;
        case 0x05: ppu->bgmode = value; break;
        case 0x06: ppu->mosaic = value; ppu->mosaicStartLine = 0u; break;
        case 0x07: case 0x08: case 0x09: case 0x0a:
            ppu->bgXsc[address - 7u] = value; break;
        case 0x0b: ppu->bgTileAdr = (ppu->bgTileAdr & 0xff00u) | value; break;
        case 0x0c: ppu->bgTileAdr = (ppu->bgTileAdr & 0x00ffu) |
                                       ((uint16_t)value << 8); break;
        case 0x0d: ppu->m7matrix[6] = (int16_t)(((uint16_t)value << 8 |
                         ppu->m7prev) & 0x1fffu); ppu->m7prev = value;
                   /* fall through */
        case 0x0f: case 0x11: case 0x13:
            ppu->hScroll[(address - 0x0d) / 2] =
                (uint16_t)(((uint16_t)value << 8 | (ppu->scrollPrev & 0xf8u) |
                            (ppu->scrollPrev2 & 7u)) & 0x3ffu);
            ppu->scrollPrev = ppu->scrollPrev2 = value; break;
        case 0x0e: ppu->m7matrix[7] = (int16_t)(((uint16_t)value << 8 |
                         ppu->m7prev) & 0x1fffu); ppu->m7prev = value;
                   /* fall through */
        case 0x10: case 0x12: case 0x14:
            ppu->vScroll[(address - 0x0e) / 2] =
                (uint16_t)(((uint16_t)value << 8 | ppu->scrollPrev) & 0x3ffu);
            ppu->scrollPrev = value; break;
        case 0x15:
            ppu->vramIncrement = (value & 3u) == 0u ? 1u :
                                 (value & 3u) == 1u ? 32u : 128u;
            ppu->vramRemapMode = (value >> 2) & 3u;
            ppu->vramIncrementOnHigh = (value & 0x80u) != 0u; break;
        case 0x16: ppu->vramPointer = (ppu->vramPointer & 0xff00u) | value;
                   ppu->vramReadBuffer = ppu->vram[remap_vram(ppu) & 0x7fffu]; break;
        case 0x17: ppu->vramPointer = (ppu->vramPointer & 0x00ffu) |
                                           ((uint16_t)value << 8);
                   ppu->vramReadBuffer = ppu->vram[remap_vram(ppu) & 0x7fffu]; break;
        case 0x18: {
            uint16_t index = remap_vram(ppu) & 0x7fffu;
            uint8_t old_value = (uint8_t)ppu->vram[index];
            ppu->vram[index] = (ppu->vram[index] & 0xff00u) | value;
            if (ppu->m7Packet && ppu->m7Packet->rows) ppu->m7PacketVramChanged = true;
            if (old_value != value) SR_PPU_VRAM_DIRTY(index);
            if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE))
                sr_runner_emit_ppu_memory_write(
                    ppu, SR_MEMORY_VRAM, (uint32_t)index * 2u,
                    old_value, value, 1u);
            if (!ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
            break;
        }
        case 0x19: {
            uint16_t index = remap_vram(ppu) & 0x7fffu;
            uint8_t old_value = (uint8_t)(ppu->vram[index] >> 8);
            ppu->vram[index] = (ppu->vram[index] & 0x00ffu) |
                               ((uint16_t)value << 8);
            if (ppu->m7Packet && ppu->m7Packet->rows) ppu->m7PacketVramChanged = true;
            if (old_value != value) SR_PPU_VRAM_DIRTY(index);
            if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE))
                sr_runner_emit_ppu_memory_write(
                    ppu, SR_MEMORY_VRAM,
                    (uint32_t)index * 2u + 1u,
                    old_value, value, 1u);
            if (ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
            break;
        }
        case 0x1a: ppu->m7sel = value; break;
        case 0x1b: case 0x1c: case 0x1d: case 0x1e:
            ppu->m7matrix[address - 0x1b] =
                (int16_t)((uint16_t)value << 8 | ppu->m7prev);
            ppu->m7prev = value; break;
        case 0x1f: case 0x20:
            ppu->m7matrix[address - 0x1b] =
                (int16_t)(((uint16_t)value << 8 | ppu->m7prev) & 0x1fffu);
            ppu->m7prev = value; break;
        case 0x21: ppu->cgramPointer = value; ppu->cgramSecondWrite = false; break;
        case 0x22:
            if (!ppu->cgramSecondWrite) ppu->cgramBuffer = value;
            else {
                unsigned index = ppu->cgramPointer++;
                uint16_t new_value = (uint16_t)(ppu->cgramBuffer |
                    ((uint16_t)(value & 0x7fu) << 8));
                if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
                    uint16_t old_value = ppu->cgram[index];
                    ppu->cgram[index] = new_value;
                    sr_runner_emit_ppu_memory_write(
                        ppu, SR_MEMORY_CGRAM, (uint32_t)index * 2u,
                        old_value, new_value, 2u);
                } else {
                    ppu->cgram[index] = new_value;
                }
                if (ppu->cgramRgbValid) update_cgram_color(ppu, index);
            }
            ppu->cgramSecondWrite = !ppu->cgramSecondWrite; break;
        case 0x23: ppu->windowsel = (ppu->windowsel & ~0xffu) | value; break;
        case 0x24: ppu->windowsel = (ppu->windowsel & ~0xff00u) |
                                       ((uint32_t)value << 8); break;
        case 0x25: ppu->windowsel = (ppu->windowsel & ~0xff0000u) |
                                       ((uint32_t)value << 16); break;
        case 0x26: ppu->window1left = value; break;
        case 0x27: ppu->window1right = value; break;
        case 0x28: ppu->window2left = value; break;
        case 0x29: ppu->window2right = value; break;
        case 0x2a: ppu->wbgobjlog = (ppu->wbgobjlog & 0xff00u) | value; break;
        case 0x2b: ppu->wbgobjlog = (ppu->wbgobjlog & 0x00ffu) |
                                       ((uint16_t)value << 8); break;
        case 0x2c: ppu->screenEnabled[0] = value; break;
        case 0x2d: ppu->screenEnabled[1] = value; break;
        case 0x2e: ppu->screenWindowed[0] = value; break;
        case 0x2f: ppu->screenWindowed[1] = value; break;
        case 0x30: ppu->cgwsel = value; break;
        case 0x31: ppu->cgadsub = value; break;
        case 0x32:
            if (value & 0x20u) ppu->fixedColor =
                (ppu->fixedColor & ~0x001fu) | (value & 0x1fu);
            if (value & 0x40u) ppu->fixedColor =
                (ppu->fixedColor & ~0x03e0u) | ((uint16_t)(value & 0x1fu) << 5);
            if (value & 0x80u) ppu->fixedColor =
                (ppu->fixedColor & ~0x7c00u) | ((uint16_t)(value & 0x1fu) << 10);
            break;
        case 0x33: ppu->setini = value; break;
        default: break;
    }
}

int PpuGetCurrentRenderScale(Ppu *ppu, uint32_t render_flags) {
    (void)ppu; (void)render_flags; return 1;
}

void PpuNoteSurfaceViewChange(Ppu *ppu) {
    if (ppu != NULL) note_surface_binding(ppu);
}
