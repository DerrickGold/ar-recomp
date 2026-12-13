#if SNESDS_STOCK_NATIVE_CODE_CACHE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "snesrecomp/game/cpu.h"
#include "snesds_code_cache.h"
#include "snesds_shared.h"
#ifdef ARDS_STOCK_SCENE_ROUTES
#include "actraiser_game.h"
#endif

#ifndef ARDS_CODE_SLOT_BYTES
#define ARDS_CODE_SLOT_BYTES 26624u
#endif
#ifdef ARDS_STOCK_SCENE_ROUTES
enum {
    kSceneBytes = 96 * 1024,
    kSmallSlots = 3,
    kSceneColdBytes = 21 * 1024,
    kPageMagic = 0x45504741u,
};
static const uint32_t kFallbackOffsetFlag = UINT32_C(0x80000000);
_Static_assert(kSceneBytes + kSmallSlots * kSceneColdBytes <= SNESDS_STOCK_CODE_CACHE_SIZE,
               "scene and fallback slots exceed stock reservation");
extern uint8_t g_snesds_code_slots[];

typedef struct {
    unsigned page;
    const uint16_t *routes;
    unsigned count;
} SnesDsScene;

#include ARDS_STOCK_SCENE_ROUTES

static SnesDsCodeSlot scene_slot = {
    .overlay = {.base = g_snesds_code_slots, .capacity = kSceneBytes},
};
static SnesDsCodeSlot small_slots[] = {
    {.overlay = {.base = g_snesds_code_slots + kSceneBytes, .capacity = kSceneColdBytes}},
    {.overlay = {.base = g_snesds_code_slots + kSceneBytes + kSceneColdBytes, .capacity = kSceneColdBytes}},
    {.overlay = {.base = g_snesds_code_slots + kSceneBytes + 2 * kSceneColdBytes, .capacity = kSceneColdBytes}},
};
SnesDsCodeCache g_scene_code_cache = {.slots = &scene_slot, .count = 1};
SnesDsCodeCache g_snesds_code_cache = {.slots = small_slots, .count = kSmallSlots};
static const SnesDsScene *s_loaded_scene;

static int SceneOrdinal(const SnesDsScene *scene, unsigned canonical)
{
    if (!scene) return -1;
    unsigned lo = 0, hi = scene->count;
    while (lo < hi) {
        const unsigned middle = lo + (hi - lo) / 2;
        const unsigned route = scene->routes[middle];
        if (route == canonical) return (int)middle;
        if (route < canonical)
            lo = middle + 1;
        else
            hi = middle;
    }
    return -1;
}

static SnesDsCodeCache *SelectCache(unsigned *page, unsigned *ordinal)
{
    const unsigned key = (unsigned)g_ram[kActRaiserWram_MapGroup] << 8 |
                         g_ram[kActRaiserWram_CurrentMap];
    const SnesDsScene *scene = scene_slot.overlay.pins ? s_loaded_scene : SceneForKey(key);
    const int scene_ordinal = SceneOrdinal(scene, (*page << 8) | *ordinal);
    if (scene_ordinal < 0) return &g_snesds_code_cache;

    *page = scene->page;
    *ordinal = (unsigned)scene_ordinal;
    s_loaded_scene = scene;
    return &g_scene_code_cache;
}

#else
enum { kCodeSlots = SNESDS_STOCK_NATIVE_CODE_SLOTS, kPageMagic = 0x45504741u };
static const uint32_t kFallbackOffsetFlag = UINT32_C(0x80000000);
_Static_assert(kCodeSlots * ARDS_CODE_SLOT_BYTES <= SNESDS_STOCK_CODE_CACHE_SIZE,
               "native slots exceed the reserved stock code cache");
extern uint8_t g_snesds_code_slots[kCodeSlots][ARDS_CODE_SLOT_BYTES];

static SnesDsCodeSlot slots[] = {
    {.overlay = {.base = g_snesds_code_slots[0], .capacity = ARDS_CODE_SLOT_BYTES}},
    {.overlay = {.base = g_snesds_code_slots[1], .capacity = ARDS_CODE_SLOT_BYTES}},
#if SNESDS_STOCK_NATIVE_CODE_SLOTS >= 3
    {.overlay = {.base = g_snesds_code_slots[2], .capacity = ARDS_CODE_SLOT_BYTES}},
#endif
#if SNESDS_STOCK_NATIVE_CODE_SLOTS == 6
    {.overlay = {.base = g_snesds_code_slots[3], .capacity = ARDS_CODE_SLOT_BYTES}},
    {.overlay = {.base = g_snesds_code_slots[4], .capacity = ARDS_CODE_SLOT_BYTES}},
    {.overlay = {.base = g_snesds_code_slots[5], .capacity = ARDS_CODE_SLOT_BYTES}},
#endif
};
SnesDsCodeCache g_snesds_code_cache = {.slots = slots, .count = kCodeSlots};

#endif

static void *AcquireEntry(SnesDsCodeLease *lease, unsigned page, unsigned ordinal, bool fallback)
{
#ifdef ARDS_STOCK_SCENE_ROUTES
    SnesDsCodeCache *cache = SelectCache(&page, &ordinal);
#else
    SnesDsCodeCache *cache = &g_snesds_code_cache;
#endif
    if (SnesDs_CodeAcquire(cache, page, 0, lease)) {
        const uint32_t *words = lease->entry;
        const size_t bytes = lease->overlay->loaded_size;
        if (bytes >= 12 && words[0] == kPageMagic &&
            words[2] == (uintptr_t)lease->overlay->base &&
            words[1] <= (bytes - 12) / 4 && ordinal < words[1]) {
            const uint32_t tagged = words[3 + ordinal];
            const uint32_t offset = tagged & ~kFallbackOffsetFlag;
            if (((tagged & kFallbackOffsetFlag) != 0) == fallback &&
                (offset & 1u) && (offset & ~1u) >= 12 + 4 * words[1] && offset < bytes)
                return lease->overlay->base + offset;
        }
        SnesDs_CodeRelease(lease);
        ++cache->errors;
    }
    fprintf(stderr, "[ARDS] native code page %u entry %u unavailable\n", page, ordinal);
    abort();
}

RecompReturn SnesDs_CodeInvoke(CpuState *cpu, unsigned page, unsigned ordinal)
{
    SnesDsCodeLease lease;
    RecompReturn (*body)(CpuState *) =
        (RecompReturn (*)(CpuState *))AcquireEntry(&lease, page, ordinal, false);
    RecompReturn result = body(cpu);
    SnesDs_CodeRelease(&lease);
    return result;
}

RecompReturn SnesDs_CodeInvokeFallback(CpuState *cpu, unsigned page, unsigned ordinal, uint32_t context)
{
    SnesDsCodeLease lease;
    RecompReturn (*body)(CpuState *, uint32_t) =
        (RecompReturn (*)(CpuState *, uint32_t))AcquireEntry(&lease, page, ordinal, true);
    RecompReturn result = body(cpu, context);
    SnesDs_CodeRelease(&lease);
    return result;
}
#endif
