/* ROM-free tests for the ActRaiser-specific half of SPEC-bg-hle BH2: capture
 * the two low-WRAM layer records and compare an authentic viewport against the
 * exact 64x64 native VRAM ring layout. */

#include "support/test_environment.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "action/action_room_scene.h"
#include "action/action_room_terrain.h"
#include "action/action_voxel.h"
#include "action/action_voxel_internal.h"
#include "actraiser/actraiser_action_bg.h"
#include "actraiser_game.h"
#include "diorama/diorama_layer_order.h"
#include "snes/ppu.h"

static int failures;
static uint8_t voxel_terrain;
static bool animation_audit;
uint8_t g_ram[kActRaiserWramSize];
#define CHECK(e) do { if (!(e)) { \
  fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); failures++; \
} } while (0)

enum {
  kMapStart = 0x2000,
  kTableStart = 0x1000,
  kVramWords = 0x8000,
};

/* This ROM-free adapter target does not link the scanline renderer. The real
 * PPU seam is exercised end-to-end by ppu_render_pipeline_test; these bounded
 * stubs let this target pin ActRaiser's plan/decoder-to-binding decisions. */
void PpuClearVirtualTilemaps(Ppu *ppu) {
  if (!ppu) return;
  memset(ppu->virtualTilemap, 0, sizeof(ppu->virtualTilemap));
  memset(ppu->abiVirtualTilemap, 0, sizeof(ppu->abiVirtualTilemap));
}

bool PpuAuthenticSurfaceBound(const Ppu *ppu) {
  return ppu && ppu->authenticRenderBuffer && ppu->authenticRenderPitch;
}

void PpuClearAuthenticCameraFrame(Ppu *ppu) {
  if (!ppu) return;
  ppu->authenticHScrollMask = 0;
  ppu->authenticObjOffsetX = 0;
}

bool PpuSetAuthenticCameraFrame(
    Ppu *ppu, uint8_t layer_mask,
    const uint16_t bg1_hscroll[kPpuYPixels],
    const uint16_t bg2_hscroll[kPpuYPixels], int obj_offset_x) {
  (void)bg1_hscroll;
  (void)bg2_hscroll;
  (void)obj_offset_x;
  return ppu && !(layer_mask & ~kPpuAuthenticCameraLayer_All);
}

bool PpuSetVirtualTilemap(Ppu *ppu, uint8_t layer,
                          const PpuVirtualTilemapBinding *binding) {
  if (!ppu || layer >= 2) return false;
  if (!binding) {
    memset(&ppu->virtualTilemap[layer], 0,
           sizeof(ppu->virtualTilemap[layer]));
    return true;
  }
  if (!binding->lookup || binding->hscroll_anchor > 0x3ff ||
      binding->vscroll_anchor > 0x3ff ||
      (binding->flags & ~kPpuVirtualTilemapFlag_IncludeAuthentic))
    return false;
  ppu->virtualTilemap[layer] = *binding;
  return true;
}

void PpuSetWidescreenLayerExtent(Ppu *ppu, uint8_t layer,
                                 uint16_t left, uint16_t right,
                                 uint16_t top, uint16_t bottom) {
  if (!ppu || layer >= 4) return;
  ppu->wsLayerExtentLeftDefault[layer] = left;
  ppu->wsLayerExtentRightDefault[layer] = right;
  ppu->wsLayerExtentTop[layer] = top;
  ppu->wsLayerExtentBottom[layer] = bottom;
  for (int y = 0; y < kPpuYPixels; y++) {
    ppu->wsLayerExtentLeft[layer][y] = left;
    ppu->wsLayerExtentRight[layer][y] = right;
  }
}

void PpuSetWidescreenLayerExtentBand(Ppu *ppu, uint8_t layer,
                                     uint8_t y0, uint8_t y1,
                                     uint16_t left, uint16_t right) {
  if (!ppu || layer >= 4 || y0 >= y1 || y1 > kPpuYPixels) return;
  for (int y = y0; y < y1; y++) {
    ppu->wsLayerExtentLeft[layer][y] = left;
    ppu->wsLayerExtentRight[layer][y] = right;
  }
}

static Ppu *s_fake_ppu;
static int s_fake_runner_storage;

static void SnapshotPpu(const Ppu *ppu, SrPpuStateSnapshot *state) {
  memset(state, 0, sizeof(*state));
  state->struct_size = sizeof(*state);
  state->lifetime_generation = 1u;
  if (!ppu) return;
  state->flags = (ppu->inidisp & 0x80u) != 0u
      ? SR_PPU_STATE_FORCED_BLANK : 0u;
  state->display_control = ppu->inidisp;
  state->bg_mode_control = ppu->bgmode;
  state->bg_mode = ppu->bgmode & 7u;
  state->mosaic_control = ppu->mosaic;
  state->main_screen = ppu->screenEnabled[0];
  state->sub_screen = ppu->screenEnabled[1];
  state->main_windowed = ppu->screenWindowed[0];
  state->sub_windowed = ppu->screenWindowed[1];
  state->color_math_control = ppu->cgwsel;
  state->color_math_designation = ppu->cgadsub;
  state->renderer_flags = PpuAuthenticSurfaceBound(ppu)
      ? SR_PPU_RENDERER_AUTHENTIC_SURFACE_BOUND : 0u;
  for (unsigned layer = 0; layer < 4u; layer++) {
    state->background_tilemap_control[layer] = ppu->bgXsc[layer];
    state->backgrounds[layer].tile_base_word = (uint16_t)PPU_bgTileAdr(ppu,layer);
    state->backgrounds[layer].h_scroll = ppu->hScroll[layer];
    state->backgrounds[layer].v_scroll = ppu->vScroll[layer];
    state->backgrounds[layer].tilemap_base_word =
        (uint16_t)((ppu->bgXsc[layer] & 0xfcu) << 8);
  }
}

static SrResult FakeQueryPpuState(
    SrRunnerHandle *runner, SrPpuStateSnapshot *state) {
  (void)runner;
  if (!state || state->struct_size < SR_PPU_STATE_SNAPSHOT_V2_SIZE ||
      !s_fake_ppu)
    return SR_RESULT_INVALID_ARGUMENT;
  SnapshotPpu(s_fake_ppu, state);
  return SR_RESULT_OK;
}

static SrResult FakeBorrowU16(
    SrRunnerHandle *runner, SrMemoryRegion region,
    SrBorrowedU16Span *span) {
  (void)runner;
  if (!span || span->struct_size < SR_BORROWED_U16_SPAN_V2_SIZE ||
      !s_fake_ppu || (region != SR_MEMORY_VRAM && region != SR_MEMORY_CGRAM))
    return SR_RESULT_INVALID_ARGUMENT;
  *span = (SrBorrowedU16Span) {
    .struct_size = sizeof(*span),
    .region = region,
    .data = region == SR_MEMORY_VRAM ? s_fake_ppu->vram : s_fake_ppu->cgram,
    .element_count = region == SR_MEMORY_VRAM ? kVramWords : 256,
    .lifetime_generation = 1u,
  };
  return SR_RESULT_OK;
}

static SrResult FakeQueryDmaState(
    SrRunnerHandle *runner, SrDmaStateSnapshot *state) {
  (void)runner;
  if (!state || state->struct_size < SR_DMA_STATE_SNAPSHOT_V2_SIZE)
    return SR_RESULT_INVALID_ARGUMENT;
  *state = (SrDmaStateSnapshot) {
    .struct_size = sizeof(*state),
    .lifetime_generation = 1u,
    .channel_count = SR_DMA_CHANNEL_COUNT,
  };
  return SR_RESULT_OK;
}

static SrResult FakeUpdateLayerExtents(
    SrRunnerHandle *runner, const SrPpuLayerExtentRequest *request) {
  (void)runner;
  if (!s_fake_ppu || !request || request->lifetime_generation != 1u)
    return SR_RESULT_INVALID_ARGUMENT;
  for (uint32_t index = 0; index < request->update_count; index++) {
    const SrPpuLayerExtentUpdate *update = &request->updates[index];
    if (update->kind == SR_PPU_LAYER_EXTENT_DEFAULT) {
      PpuSetWidescreenLayerExtent(
          s_fake_ppu, (uint8_t)update->layer,
          (uint16_t)update->left, (uint16_t)update->right,
          (uint16_t)update->top, (uint16_t)update->bottom);
    } else if (update->kind == SR_PPU_LAYER_EXTENT_HORIZONTAL_BAND) {
      PpuSetWidescreenLayerExtentBand(
          s_fake_ppu, (uint8_t)update->layer,
          (uint8_t)update->y0, (uint8_t)update->y1,
          (uint16_t)update->left, (uint16_t)update->right);
    } else {
      return SR_RESULT_INVALID_ARGUMENT;
    }
  }
  return SR_RESULT_OK;
}

static PpuVirtualTilemapLookupResult FakeVirtualLookup(
    const void *context, int32_t tile_x, int32_t tile_y, uint16_t *entry) {
  const SrPpuVirtualTilemapBinding *binding = context;
  if (!binding || !binding->lookup)
    return kPpuVirtualTilemapLookup_Transparent;
  const uint32_t result =
      binding->lookup(binding->user_data, tile_x, tile_y, entry);
  if (result == SR_PPU_VIRTUAL_TILE_FOUND)
    return kPpuVirtualTilemapLookup_Found;
  if (result == SR_PPU_VIRTUAL_TILE_FALLBACK_AUTHENTIC)
    return kPpuVirtualTilemapLookup_FallbackAuthentic;
  return kPpuVirtualTilemapLookup_Transparent;
}

static size_t FakeVirtualSpan(
    const void *context, int32_t tile_x, int32_t tile_y, int32_t tile_step,
    size_t capacity, const uint16_t **entries, ptrdiff_t *entry_step) {
  const SrPpuVirtualTilemapBinding *binding = context;
  int64_t abi_step = 0;
  if (!binding || !binding->lookup_span || capacity > UINT32_MAX)
    return 0;
  uint32_t count = binding->lookup_span(
      binding->user_data, tile_x, tile_y, tile_step, (uint32_t)capacity,
      entries, &abi_step);
  *entry_step = (ptrdiff_t)abi_step;
  return count;
}

static bool FakeVirtualBand(const void *context, int32_t tile_x,
                            int32_t tile_y, uint16_t entry, uint8_t *band) {
  const SrPpuVirtualTilemapBinding *binding = context;
  return binding && binding->band_lookup &&
      binding->band_lookup(
          binding->user_data, tile_x, tile_y, entry, band) != 0u;
}

static SrResult FakeReplaceVirtualTilemaps(
    SrRunnerHandle *runner, const SrPpuVirtualTilemapRequest *request) {
  (void)runner;
  if (!s_fake_ppu || !request || request->lifetime_generation != 1u ||
      request->layer_mask > 3u)
    return SR_RESULT_INVALID_ARGUMENT;
  PpuClearVirtualTilemaps(s_fake_ppu);
  for (unsigned layer = 0; layer < 2u; layer++) {
    if ((request->layer_mask & (1u << layer)) == 0u) continue;
    s_fake_ppu->abiVirtualTilemap[layer] = request->bindings[layer];
    const SrPpuVirtualTilemapBinding *source =
        &s_fake_ppu->abiVirtualTilemap[layer];
    const PpuVirtualTilemapBinding binding = {
      .lookup = FakeVirtualLookup,
      .lookup_span = source->lookup_span ? FakeVirtualSpan : NULL,
      .band_lookup = source->band_lookup ? FakeVirtualBand : NULL,
      .context = source,
      .camera_x = source->camera_x,
      .camera_y = source->camera_y,
      .hscroll_anchor = (uint16_t)source->hscroll_anchor,
      .vscroll_anchor = (uint16_t)source->vscroll_anchor,
      .flags = (uint8_t)source->flags,
    };
    if (!PpuSetVirtualTilemap(s_fake_ppu, (uint8_t)layer, &binding))
      return SR_RESULT_INVALID_ARGUMENT;
  }
  return SR_RESULT_OK;
}

static SrResult FakeUpdateAuthenticCamera(
    SrRunnerHandle *runner, const SrPpuAuthenticCameraRequest *request) {
  (void)runner;
  if (!s_fake_ppu || !request || request->lifetime_generation != 1u)
    return SR_RESULT_INVALID_ARGUMENT;
  if ((request->flags & SR_PPU_AUTHENTIC_CAMERA_CLEAR) != 0u)
    PpuClearAuthenticCameraFrame(s_fake_ppu);
  if (request->layer_mask != 0u && !PpuSetAuthenticCameraFrame(
          s_fake_ppu, (uint8_t)request->layer_mask,
          request->bg1_hscroll, request->bg2_hscroll,
          request->object_offset_x))
    return SR_RESULT_INVALID_ARGUMENT;
  return SR_RESULT_OK;
}

static SrResult FakeReplaceCaptureTiles(SrRunnerHandle *runner,
                                         const SrPpuCaptureTileRequest *request) {
  (void)runner;
  if (!s_fake_ppu || !request || request->lifetime_generation != 1u)
    return SR_RESULT_INVALID_ARGUMENT;
  /* The public runner requires a coordinate binding even when the capture
   * edits a native page and leaves authentic scanout entirely native. */
  for (unsigned bg = 0; bg < 2; bg++)
    if ((request->layer_mask & (1u << bg)) && !s_fake_ppu->virtualTilemap[bg].lookup)
      return SR_RESULT_INVALID_ARGUMENT;
  memset(s_fake_ppu->captureTiles, 0, sizeof(s_fake_ppu->captureTiles));
  for (unsigned bg = 0; bg < 2; ++bg)
    if (request->layer_mask & (1u << bg))
      s_fake_ppu->captureTiles[bg] = request->bindings[bg];
  return SR_RESULT_OK;
}

static const SnesRunnerApi s_fake_api = {
  .abi_version = SR_RUNNER_ABI_VERSION,
  .struct_size = sizeof(SnesRunnerApi),
  .capabilities = SR_RUNNER_CAP_PPU_STATE |
      SR_RUNNER_CAP_BORROWED_U16_SPANS | SR_RUNNER_CAP_DMA_STATE |
      SR_RUNNER_CAP_PPU_BACKGROUND_POLICY | SR_RUNNER_CAP_PPU_CAPTURE_TILES |
      SR_RUNNER_CAP_PPU_CAPTURE_TRANSPARENCY | SR_RUNNER_CAP_PPU_CAPTURE_TILE_POLICY,
  .query_ppu_state = FakeQueryPpuState,
  .borrow_u16_memory = FakeBorrowU16,
  .query_dma_state = FakeQueryDmaState,
  .update_ppu_layer_extents = FakeUpdateLayerExtents,
  .replace_ppu_virtual_tilemaps = FakeReplaceVirtualTilemaps,
  .update_ppu_authentic_camera = FakeUpdateAuthenticCamera,
  .replace_ppu_capture_tiles = FakeReplaceCaptureTiles,
};

const SnesRunnerApi *sr_runner_get_api(uint32_t version) {
  return version == SR_RUNNER_ABI_VERSION ? &s_fake_api : NULL;
}

static void BindFakePpu(Ppu *ppu) {
  s_fake_ppu = ppu;
  ActRaiserActionBg_BindRunner(
      ppu ? (SrRunnerHandle *)(void *)&s_fake_runner_storage : NULL);
}

static bool TestBuildPlan(
    const uint8_t *wram, size_t wram_size, Ppu *ppu,
    bool padding, ActionBgPlan *plan, ActionBgPresentationPolicy *policy) {
  SrPpuStateSnapshot snapshot;
  SnapshotPpu(ppu, &snapshot);
  return ActRaiserActionBg_BuildPlan(
      wram, wram_size, ppu ? &snapshot : NULL, padding, plan, policy);
}

static bool TestCompareFrameLine(
    const ActionRoomSceneFrameState *state, Ppu *ppu, unsigned output_y,
    ActRaiserActionRoomSceneFrameCompareResult *result) {
  SrPpuStateSnapshot snapshot;
  SnapshotPpu(ppu, &snapshot);
  return ActRaiserActionBg_CompareRoomSceneFrameLine(
      state, ppu ? &snapshot : NULL, output_y, result);
}

static bool TestApplyPlanExtents(const ActionBgPlan *plan, Ppu *ppu) {
  BindFakePpu(ppu);
  return ActRaiserActionBg_ApplyPlanExtents(plan);
}

static uint8_t TestBindPlan(
    const uint8_t *wram, size_t wram_size, const ActionBgPlan *plan,
    Ppu *ppu) {
  BindFakePpu(ppu);
  return ActRaiserActionBg_BindPlan(wram, wram_size, plan);
}

static uint8_t TestBindPlanWithVirtualLayers(
    const uint8_t *wram, size_t wram_size, const ActionBgPlan *plan,
    const DioramaRoomOverride *room, Ppu *ppu) {
  BindFakePpu(ppu);
  return ActRaiserActionBg_BindPlanWithVirtualLayers(
      wram, wram_size, plan, room);
}

static void TestObserveFrame(
    const uint8_t *wram, size_t wram_size, Ppu *ppu) {
  BindFakePpu(ppu);
  ActRaiserActionBg_ObserveFrame(wram, wram_size);
}

#define ActRaiserActionBg_BuildPlan TestBuildPlan
#define ActRaiserActionBg_CompareRoomSceneFrameLine TestCompareFrameLine
#define ActRaiserActionBg_ApplyPlanExtents TestApplyPlanExtents
#define ActRaiserActionBg_BindPlan TestBindPlan
#define ActRaiserActionBg_BindPlanWithVirtualLayers \
    TestBindPlanWithVirtualLayers
#define ActRaiserActionBg_ObserveFrame TestObserveFrame

static void ResetExtentStub(Ppu *ppu) {
  memset(ppu->wsLayerExtentLeftDefault, 0xff,
         sizeof(ppu->wsLayerExtentLeftDefault));
  memset(ppu->wsLayerExtentRightDefault, 0xff,
         sizeof(ppu->wsLayerExtentRightDefault));
  memset(ppu->wsLayerExtentTop, 0xff, sizeof(ppu->wsLayerExtentTop));
  memset(ppu->wsLayerExtentBottom, 0xff,
         sizeof(ppu->wsLayerExtentBottom));
  memset(ppu->wsLayerExtentLeft, 0xff, sizeof(ppu->wsLayerExtentLeft));
  memset(ppu->wsLayerExtentRight, 0xff, sizeof(ppu->wsLayerExtentRight));
}

static void Write16(uint8_t *bytes, size_t address, uint16_t value) {
  bytes[address] = (uint8_t)value;
  bytes[address + 1] = (uint8_t)(value >> 8);
}

static uint16_t Read16(const uint8_t *bytes, size_t address) {
  return (uint16_t)(bytes[address] | ((uint16_t)bytes[address + 1] << 8));
}

static void SetLayerState(uint8_t *wram, unsigned layer) {
  const size_t offset = layer * kActRaiserBgLayerStateStride;
  Write16(wram, kActRaiserWram_Bg1CameraX + offset,
          (uint16_t)(13 + layer * 16));
  Write16(wram, kActRaiserWram_Bg1CameraY + offset,
          (uint16_t)(7 + layer * 16));
  Write16(wram, kActRaiserWram_Bg1Width + offset, 512);
  Write16(wram, kActRaiserWram_Bg1Height + offset, 512);
  Write16(wram, kActRaiserWram_BgMapPage + offset,
          (uint16_t)(kMapStart + layer * 0x400));
  Write16(wram, kActRaiserWram_BgTilemapBase + offset,
          (uint16_t)(0x6000 + layer * 0x1000));
  Write16(wram, kActRaiserWram_BgMetatileTable + offset,
          (uint16_t)(kTableStart + layer * 0x800));
  Write16(wram, kActRaiserWram_BgWordMask + offset, 0xFFFF);
  wram[kActRaiserWram_BgAttributes + offset] = (uint8_t)(layer * 0x20);
}

static void FillLayerSource(uint8_t *wram, unsigned layer) {
  const size_t map = kMapStart + layer * 0x400;
  const size_t table = kTableStart + layer * 0x800;
  for (unsigned page = 0; page < 4; page++) {
    for (unsigned metatile = 0; metatile < 256; metatile++)
      wram[map + page * 256 + metatile] =
          (uint8_t)(page * 37 + metatile);
  }
  for (unsigned id = 0; id < 256; id++) {
    for (unsigned quadrant = 0; quadrant < 4; quadrant++) {
      const uint16_t word = (uint16_t)(((id * 4 + quadrant) & 0x3FF) |
          ((quadrant & 1u) ? 0x4000 : 0) |
          ((quadrant & 2u) ? 0x8000 : 0));
      Write16(wram, table + id * 8 + quadrant * 2, word);
    }
  }
}

static uint8_t *BuildWram(void) {
  uint8_t *wram = calloc(1, kActRaiserWramSize);
  CHECK(wram != NULL);
  if (!wram) return NULL;
  for (unsigned layer = 0; layer < 2; layer++) {
    SetLayerState(wram, layer);
    FillLayerSource(wram, layer);
  }
  return wram;
}

static void TestCapture(void) {
  uint8_t *wram = BuildWram();
  uint8_t short_wram[kActRaiserWram_BgAttributes +
                     kActRaiserBgLayerStateStride] = { 0 };
  ActRaiserActionBgLayerSnapshot bg1, bg2;
  CHECK(ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 0, 0x63, &bg1));
  CHECK(ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 1, 0x73, &bg2));
  CHECK(bg1.camera_x == 13 && bg1.camera_y == 7);
  CHECK(bg2.camera_x == 29 && bg2.camera_y == 23);
  CHECK(bg1.decode.world_width == 512 && bg1.decode.world_height == 512);
  CHECK(bg2.decode.map_page == kMapStart + 0x400);
  CHECK(bg1.decode.metatile_table == kTableStart);
  CHECK(bg2.decode.metatile_table == kTableStart + 0x800);
  CHECK(bg1.tilemap_base == 0x6000 && bg2.tilemap_base == 0x7000);
  CHECK(bg1.bgsc == 0x63 && bg2.bgsc == 0x73);
  CHECK(!ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 2, 0, &bg1));
  CHECK(!ActRaiserActionBg_CaptureLayer(NULL, 0, 0, 0, &bg1));
  CHECK(!ActRaiserActionBg_CaptureLayer(
      short_wram, sizeof(short_wram), 1, 0, &bg1));
  CHECK(!ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 0, 0, NULL));
  free(wram);
}

static void TestVerticalMargins(void) {
  int top = -1, bottom = -1;
  ActRaiserActionBg_ResolveVerticalMargins(232, 512, 64, &top, &bottom);
  CHECK(top == 64 && bottom == 55);

  /* The reported 2026-08-10 jump moves the camera from 232 to 184. A 64-row
   * symmetric budget keeps world row 436 visible in both captures; the old
   * top-only capture ended at row 408 after the jump. */
  ActRaiserActionBg_ResolveVerticalMargins(184, 512, 64, &top, &bottom);
  CHECK(top == 64 && bottom == 64);
  CHECK(436 >= 184 - top && 436 < 184 + 224 + bottom);
  CHECK(436 >= 232 - 64 && 436 < 232 + 224 + 55);

  ActRaiserActionBg_ResolveVerticalMargins(0, 512, 64, &top, &bottom);
  CHECK(top == 1 && bottom == 64);
  ActRaiserActionBg_ResolveVerticalMargins(-1, 512, 64, &top, &bottom);
  CHECK(top == 0 && bottom == 64);
  ActRaiserActionBg_ResolveVerticalMargins(287, 512, 64, &top, &bottom);
  CHECK(top == 64 && bottom == 0);
  ActRaiserActionBg_ResolveVerticalMargins(100, 200, 64, &top, &bottom);
  CHECK(top == 64 && bottom == 0);
  ActRaiserActionBg_ResolveVerticalMargins(100, 512, -1, &top, &bottom);
  CHECK(top == 0 && bottom == 0);
  ActRaiserActionBg_ResolveVerticalMargins(8, 512, 4, NULL, &bottom);
  CHECK(bottom == 4);

  /* Auto's square CRT (37), 1240x1080 CRT (18), and square PAR (16)
   * budgets use the same 225-row camera bound, not a changed camera/FOV. */
  const int auto_budgets[] = {37,18,16};
  for (unsigned i=0;i<sizeof(auto_budgets)/sizeof(auto_budgets[0]);++i) {
    const int requested=auto_budgets[i];
    ActRaiserActionBg_ResolveVerticalMargins(3,512,requested,&top,&bottom);
    CHECK(top==4 && bottom==requested);
    ActRaiserActionBg_ResolveVerticalMargins(284,512,requested,&top,&bottom);
    CHECK(top==requested && bottom==3);
    ActRaiserActionBg_ResolveVerticalMargins(0,225,requested,&top,&bottom);
    CHECK(top==1 && bottom==0);
  }

  /* Kassandora's ledge/floor snapshots must retain the same world window:
   * the seven unavailable lower rows move above, rather than losing the top. */
  const int cameras[] = {264, 280, 287, 280};
  for (size_t i = 0; i < sizeof(cameras) / sizeof(cameras[0]); i++) {
    ActRaiserActionBg_ResolveVerticalCaptureMargins(
        cameras[i], 512, 64, &top, &bottom);
    CHECK(top + bottom == 128);
    CHECK(cameras[i] + 1 - top == 160);
    CHECK(cameras[i] + 225 + bottom == 512);
    CHECK(217 >= cameras[i] + 1 - top); /* The brick row above the timer. */
  }
  CHECK(top == 121 && bottom == 7);
  ActRaiserActionBg_ResolveVerticalCaptureMargins(287, 512, 64, &top, &bottom);
  CHECK(top == 128 && bottom == 0);
  ActRaiserActionBg_ResolveVerticalCaptureMargins(0, 512, 64, &top, &bottom);
  CHECK(top == 1 && bottom == 127);
  ActRaiserActionBg_ResolveVerticalCaptureMargins(128, 512, 64, &top, &bottom);
  CHECK(top == 64 && bottom == 64);
  /* A short room cannot manufacture more world, even with a large setting. */
  ActRaiserActionBg_ResolveVerticalCaptureMargins(16, 256, 64, &top, &bottom);
  CHECK(top == 17 && bottom == 15);
  ActRaiserActionBg_ResolveVerticalCaptureMargins(287, 512, 999, &top, &bottom);
  CHECK(top == 128 && bottom == 0);
  ActRaiserActionBg_ResolveVerticalCaptureMargins(287, 512, 0, &top, &bottom);
  CHECK(top == 0 && bottom == 0);
}

static void TestAuthoredVerticalCapture(void) {
  DioramaRoomOverride room = {.used = true, .map_group = 1, .map_number = 4};
  DioramaRoomOverride resolved = {0};
  const char *error = NULL;
  int y0, height, top, bottom;

  /* The reported Fillmore 0104 edit extends a 512x256 room. At camera Y=31
   * the native capture ended at row 255, discarding every new bottom row. */
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-map:us+jp+eu = bounds:-6,-7,32,20", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-stamp:us+jp+eu = cell:0,-7 metatile:42 "
      "words:10C0,10C1,10C0,10C1 bands:1,1,1,1", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-stamp:us+jp+eu = cell:0,19 metatile:42 "
      "words:10C0,10C1,10C0,10C1 bands:1,1,1,1", &error));
  for (unsigned profile = 0; profile < 3; profile++) {
    CHECK(DioramaLayerOrder_ForTerrain(&room, profile, &resolved));
    ActRaiserActionBg_ResolveDioramaVerticalExtent(
        &resolved, 0, 256, &y0, &height);
    CHECK(y0 == -112 && height == 432);
    ActRaiserActionBg_ResolveVerticalCaptureMargins(
        31 - y0, height, 64, &top, &bottom);
    CHECK(top == 64 && bottom == 64);
    CHECK(31 + 1 - top == -32);
    CHECK(31 + 225 + bottom == 320);
    /* BG2 and the native scanout still stop at the native edges. */
    ActRaiserActionBg_ResolveDioramaVerticalExtent(
        &resolved, 1, 256, &y0, &height);
    CHECK(y0 == 0 && height == 256);
    ActRaiserActionBg_ResolveVerticalMargins(31, 256, 64, &top, &bottom);
    CHECK(top == 32 && bottom == 0);
  }

  /* Removing the bottom extension must restore bottom anchoring even if the
   * saved workspace still reaches row 20. Spend those capture rows on the
   * remaining upper extension instead. Undoing the deletion restores both. */
  CHECK(DioramaLayerOrder_ForTerrain(&room, 0, &resolved));
  resolved.stamp_layers[0].count = 1;
  resolved.stamp_layers[0].cells[0].y = -9;
  ActRaiserActionBg_ResolveDioramaVerticalExtent(
      &resolved, 0, 256, &y0, &height);
  CHECK(y0 == -144 && height == 400);
  ActRaiserActionBg_ResolveVerticalCaptureMargins(
      31 - y0, height, 64, &top, &bottom);
  CHECK(top == 128 && bottom == 0);
  CHECK(31 + 225 + bottom == 256);
  resolved.stamp_layers[0].count = 2;
  ActRaiserActionBg_ResolveDioramaVerticalExtent(
      &resolved, 0, 256, &y0, &height);
  CHECK(y0 == -144 && height == 464);
  ActRaiserActionBg_ResolveVerticalCaptureMargins(
      31 - y0, height, 64, &top, &bottom);
  CHECK(top == 64 && bottom == 64);
  resolved.stamp_layers[0].count = 0;
  ActRaiserActionBg_ResolveDioramaVerticalExtent(
      &resolved, 0, 256, &y0, &height);
  CHECK(y0 == 0 && height == 256);

  /* Bounds are optional and cannot crop away native or pasted cells. The
   * regional resolver must run first, so JP's extension cannot leak to US. */
  DioramaLayerOrder_ClearRoom(&room);
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-stamp:jp = cell:0,-2 metatile:42 "
      "words:10C0,10C1,10C0,10C1 bands:1,1,1,1", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-stamp:jp = cell:0,20 metatile:42 "
      "words:10C0,10C1,10C0,10C1 bands:1,1,1,1", &error));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &resolved));
  ActRaiserActionBg_ResolveDioramaVerticalExtent(
      &resolved, 0, 256, &y0, &height);
  CHECK(y0 == -32 && height == 368);
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-map:jp = bounds:1,1,4,4", &error));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &resolved));
  ActRaiserActionBg_ResolveDioramaVerticalExtent(
      &resolved, 0, 256, &y0, &height);
  CHECK(y0 == -32 && height == 368);
  CHECK(DioramaLayerOrder_ForTerrain(&room, 0, &resolved));
  ActRaiserActionBg_ResolveDioramaVerticalExtent(
      &resolved, 0, 256, &y0, &height);
  CHECK(y0 == 0 && height == 256);
  ActRaiserActionBg_ResolveDioramaVerticalExtent(NULL, 0, 256, &y0, &height);
  CHECK(y0 == 0 && height == 256);
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&resolved);
}

static void TestAuthoredHorizontalExtent(void) {
  DioramaRoomOverride room = {.used = true, .map_group = 1, .map_number = 4};
  DioramaRoomOverride resolved = {0};
  const char *error = NULL;
  int x0, width;
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-map:jp = bounds:-10,-9,50,16", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-stamp:jp = cell:-6,0 metatile:00 words:blank bands:1,1,1,1", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-stamp:jp = cell:35,0 metatile:00 words:blank bands:1,1,1,1", &error));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &resolved));
  ActRaiserActionBg_ResolveDioramaHorizontalExtent(
      &resolved, 0, 512, &x0, &width);
  CHECK(x0 == -96 && width == 672);
  /* Deleting cells shrinks the scenery despite the saved workspace. */
  resolved.stamp_layers[0].count = 1;
  ActRaiserActionBg_ResolveDioramaHorizontalExtent(
      &resolved, 0, 512, &x0, &width);
  CHECK(x0 == -96 && width == 608);
  resolved.stamp_layers[0].count = 0;
  ActRaiserActionBg_ResolveDioramaHorizontalExtent(
      &resolved, 0, 512, &x0, &width);
  CHECK(x0 == 0 && width == 512);
  CHECK(DioramaLayerOrder_ForTerrain(&room, 0, &resolved));
  ActRaiserActionBg_ResolveDioramaHorizontalExtent(
      &resolved, 0, 512, &x0, &width);
  CHECK(x0 == 0 && width == 512);
  ActRaiserActionBg_ResolveDioramaHorizontalExtent(NULL, 0, 512, &x0, &width);
  CHECK(x0 == 0 && width == 512);
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&resolved);
}

static void PopulateNativeRing(const ActionBgWorld *world,
                               const ActRaiserActionBgLayerSnapshot *snapshot,
                               uint16_t *vram) {
  /* A resident ring holds 64x64 tiles, not the entire room. Publishing all
   * world cells aliases distant scenery over the visible native viewport. */
  const unsigned x0 = ActionBgWorld_TileWidth(world) <= 64 ? 0 : (snapshot->camera_x >> 3) & ~31u;
  const unsigned y0 = ActionBgWorld_TileHeight(world) <= 64 ? 0 : (snapshot->camera_y >> 3) & ~31u;
  for (unsigned tile_y = y0; tile_y < y0 + 64 && tile_y < ActionBgWorld_TileHeight(world);
       tile_y++) {
    for (unsigned tile_x = x0; tile_x < x0 + 64 && tile_x < ActionBgWorld_TileWidth(world);
         tile_x++) {
      uint16_t entry = 0;
      size_t address = 0;
      CHECK(ActionBgWorld_Lookup(world, (int)tile_x, (int)tile_y, &entry) ==
            kActionBgLookup_Tile);
      CHECK(ActRaiserActionBg_RingAddress(snapshot->tilemap_base,
                                          (int)tile_x, (int)tile_y,
                                          kVramWords, &address));
      vram[address] = entry;
    }
  }
}

static void TestRingAndComparison(void) {
  uint8_t *wram = BuildWram();
  uint16_t *vram = calloc(kVramWords, sizeof(*vram));
  ActionBgWorld *world = ActionBgWorld_Create();
  ActRaiserActionBgLayerSnapshot snapshot;
  CHECK(ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 0, 0x63, &snapshot));
  CHECK(ActRaiserActionBg_WorldRingEligible(&snapshot, kVramWords));
  CHECK(ActionBgWorld_Update(world, &snapshot.decode));
  uint8_t metatile = 0xff;
  CHECK(ActionBgWorld_LookupMetatile(world, 0, 0, &metatile));
  CHECK(metatile == 0);
  CHECK(ActionBgWorld_LookupMetatile(world, 2, 0, &metatile));
  CHECK(metatile == 1);
  CHECK(!ActionBgWorld_LookupMetatile(world, -1, 0, &metatile));
  PopulateNativeRing(world, &snapshot, vram);

  ActRaiserActionBgCompareResult result;
  CHECK(ActRaiserActionBg_CompareLayer(
      world, &snapshot, vram, kVramWords, false, &result));
  /* Authentic x=0..255 and PPU scanlines 1..224 expose 33 by 28 cells at
   * camera phases 13/7. */
  CHECK(result.compared == 33u * 28u);
  CHECK(result.mismatches == 0 && result.outside_world == 0);
  CHECK(result.first_tile_x == -1 && result.first_tile_y == -1);
  CHECK(result.first_outside_tile_x == -1 &&
        result.first_outside_tile_y == -1);

  const int changed_x = snapshot.camera_x >> 3;
  const int changed_y = (snapshot.camera_y + 1) >> 3;
  size_t changed_address = 0;
  CHECK(ActRaiserActionBg_RingAddress(snapshot.tilemap_base,
                                      changed_x, changed_y,
                                      kVramWords, &changed_address));
  vram[changed_address] ^= 1;
  CHECK(ActRaiserActionBg_CompareLayer(
      world, &snapshot, vram, kVramWords, false, &result));
  CHECK(result.mismatches == 1);
  CHECK(result.first_tile_x == changed_x && result.first_tile_y == changed_y);
  CHECK(result.first_hle != result.first_native);
  vram[changed_address] ^= 1;

  /* A finite world edge is reported separately, never compared to wrapped
   * native cells and never promoted to provider failure. */
  snapshot.camera_x = 500;
  CHECK(ActRaiserActionBg_CompareLayer(
      world, &snapshot, vram, kVramWords, false, &result));
  CHECK(result.compared == 2u * 28u);
  CHECK(result.outside_world == 31u * 28u);
  CHECK(result.mismatches == 0);
  CHECK(result.first_outside_tile_x == 64 &&
        result.first_outside_tile_y == 1);

  /* The same public comparator is the production cyclic preflight. Original
   * ring coordinates stay unwrapped while decoded-world lookup wraps X. */
  CHECK(ActRaiserActionBg_CompareLayer(
      world, &snapshot, vram, kVramWords, true, &result));
  CHECK(result.compared == 33u * 28u);
  CHECK(result.outside_world == 0 && result.mismatches == 0);

  snapshot.bgsc = 0x62;
  CHECK(!ActRaiserActionBg_WorldRingEligible(&snapshot, kVramWords));
  snapshot.bgsc = 0x73;
  CHECK(!ActRaiserActionBg_WorldRingEligible(&snapshot, kVramWords));
  snapshot.bgsc = 0x63;
  snapshot.tilemap_base = 0x7C00;
  CHECK(!ActRaiserActionBg_WorldRingEligible(&snapshot, kVramWords));
  size_t address = 0;
  CHECK(!ActRaiserActionBg_RingAddress(0x6000, -1, 0,
                                       kVramWords, &address));
  CHECK(!ActRaiserActionBg_RingAddress(0x7FFF, 63, 63,
                                       kVramWords, &address));

  ActionBgWorld_Destroy(world);
  free(vram);
  free(wram);
}

static void TestImmutableRoomSceneComparison(void) {
  uint8_t *wram = BuildWram();
  ActionBgWorld *world = ActionBgWorld_Create();
  CHECK(wram != NULL && world != NULL);
  if (!wram || !world) {
    ActionBgWorld_Destroy(world);
    free(wram);
    return;
  }

  ActRaiserActionBgLayerSnapshot snapshot;
  CHECK(ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 0, 0x63, &snapshot));
  snapshot.decode.word_mask = kActionRoomSceneTileWordMask;
  snapshot.decode.attributes = kActionRoomSceneBg1AttributeByte;
  CHECK(ActionBgWorld_Update(world, &snapshot.decode));

  ActionRoomScene scene;
  memset(&scene, 0, sizeof(scene));
  scene.have_video_profile = true;
  ActionRoomSceneBg *bg = &scene.bg[0];
  bg->have_map = true;
  bg->have_metatiles = true;
  bg->pages_wide = 2;
  bg->pages_high = 2;
  bg->map_size = 4 * kActionRoomSceneMapPageBytes;
  memcpy(bg->map, wram + kMapStart, bg->map_size);
  for (size_t i = 0; i < kActionRoomSceneMetatileBytes; i += 2) {
    bg->metatiles[i] = wram[kTableStart + i + 1];
    bg->metatiles[i + 1] = wram[kTableStart + i];
  }

  ActRaiserActionRoomSceneCompareResult comparison;
  CHECK(ActRaiserActionBg_CompareRoomSceneLayer(
      &scene, 1, world, &comparison));
  CHECK(comparison.compared == 64u * 64u);
  CHECK(comparison.mismatches == 0);
  CHECK(comparison.first_tile_x == -1 && comparison.first_tile_y == -1);

  /* Command-4/5 HLE primitive: stage exactly the active native ranges, keep
   * every surrounding byte intact, and validate the ROM high-byte-first ->
   * WRAM little-endian metatile conversion independently of tile expansion. */
  uint8_t *staged = malloc(kActRaiserWramSize);
  CHECK(staged != NULL);
  if (staged) {
    memset(staged, 0xCD, kActRaiserWramSize);
    CHECK(ActRaiserActionBg_StageRoomSceneLayer(
        staged, kActRaiserWramSize, &scene, 1));
    CHECK(Read16(staged, kActRaiserWram_Bg1Width) == 512);
    CHECK(Read16(staged, kActRaiserWram_Bg1Height) == 512);
    CHECK(!memcmp(staged + kActRaiserWram_Bg1Map,
                  bg->map, bg->map_size));
    CHECK(staged[kActRaiserWram_Bg1MetatileDefinitions] ==
          bg->metatiles[1]);
    CHECK(staged[kActRaiserWram_Bg1MetatileDefinitions + 1] ==
          bg->metatiles[0]);
    CHECK(staged[kActRaiserWram_Bg1Map - 1] == 0xCD);
    CHECK(staged[kActRaiserWram_Bg1Map + bg->map_size] == 0xCD);

    ActRaiserActionRoomStageCompareResult stage_comparison;
    CHECK(ActRaiserActionBg_CompareRoomSceneStage(
        &scene, 1, staged, kActRaiserWramSize, &stage_comparison));
    CHECK(stage_comparison.compared ==
          4u + bg->map_size + kActionRoomSceneMetatileBytes);
    CHECK(stage_comparison.mismatches == 0);
    CHECK(stage_comparison.first_field ==
          kActRaiserActionRoomStageField_Count);

    staged[kActRaiserWram_Bg1Map + 7] ^= 0x80;
    CHECK(ActRaiserActionBg_CompareRoomSceneStage(
        &scene, 1, staged, kActRaiserWramSize, &stage_comparison));
    CHECK(stage_comparison.mismatches == 1);
    CHECK(stage_comparison.first_field ==
          kActRaiserActionRoomStageField_Map);
    CHECK(stage_comparison.first_offset == 7);
    staged[kActRaiserWram_Bg1Map + 7] ^= 0x80;

    staged[kActRaiserWram_Bg1MetatileDefinitions + 11] ^= 1;
    CHECK(ActRaiserActionBg_CompareRoomSceneStage(
        &scene, 1, staged, kActRaiserWramSize, &stage_comparison));
    CHECK(stage_comparison.mismatches == 1);
    CHECK(stage_comparison.first_field ==
          kActRaiserActionRoomStageField_MetatileDefinitions);
    CHECK(stage_comparison.first_offset == 11);
    staged[kActRaiserWram_Bg1MetatileDefinitions + 11] ^= 1;

    staged[kActRaiserWram_Bg1Width + 1] ^= 1;
    CHECK(ActRaiserActionBg_CompareRoomSceneStage(
        &scene, 1, staged, kActRaiserWramSize, &stage_comparison));
    CHECK(stage_comparison.mismatches == 1);
    CHECK(stage_comparison.first_field ==
          kActRaiserActionRoomStageField_Dimensions);
    CHECK(stage_comparison.first_offset == 1);

    CHECK(!ActRaiserActionBg_StageRoomSceneLayer(
        staged, kActRaiserWram_Bg1Map, &scene, 1));
    CHECK(!ActRaiserActionBg_StageRoomSceneLayer(
        staged, kActRaiserWramSize, &scene, 0));
    CHECK(!ActRaiserActionBg_CompareRoomSceneStage(
        &scene, 1, staged, kActRaiserWram_Bg1Map, &stage_comparison));
    free(staged);
  }

  ActionBgWorld *scene_world = ActionBgWorld_Create();
  CHECK(scene_world != NULL);
  CHECK(ActRaiserActionBg_UpdateWorldFromRoomScene(
      scene_world, &scene, 1));
  CHECK(ActRaiserActionBg_CompareRoomSceneLayer(
      &scene, 1, scene_world, &comparison));
  CHECK(comparison.compared == 64u * 64u);
  CHECK(comparison.mismatches == 0);
  ActionBgWorld_Destroy(scene_world);

  bg->map[0] = 1;
  CHECK(ActRaiserActionBg_CompareRoomSceneLayer(
      &scene, 1, world, &comparison));
  CHECK(comparison.mismatches == 4);
  CHECK(comparison.first_tile_x == 0 && comparison.first_tile_y == 0);
  CHECK(comparison.first_immutable != comparison.first_live);

  bg->pages_wide = 1;
  CHECK(!ActRaiserActionBg_CompareRoomSceneLayer(
      &scene, 1, world, &comparison));
  CHECK(comparison.compared == 0 && comparison.mismatches == 0);

  ActionBgWorld_Destroy(world);
  free(wram);
}

static void TestImmutableRoomSceneFrameComparison(void) {
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(ppu != NULL);
  if (!ppu) return;

  ActionRoomSceneFrameState state;
  memset(&state, 0, sizeof(state));
  const unsigned row = 37;
  state.bg_hscroll[0][row] = ppu->hScroll[0] = 0x123;
  state.bg_vscroll[0][row] = ppu->vScroll[0] = 0x234;
  state.bg_hscroll[1][row] = ppu->hScroll[1] = 0x345;
  state.bg_vscroll[1][row] = ppu->vScroll[1] = 0x056;
  state.mosaic[row] = ppu->mosaic = 0x43;

  ActRaiserActionRoomSceneFrameCompareResult comparison;
  CHECK(ActRaiserActionBg_CompareRoomSceneFrameLine(
      &state, ppu, row, &comparison));
  CHECK(comparison.compared == 5);
  CHECK(comparison.mismatches == 0);
  CHECK(comparison.first_field ==
        kActRaiserActionRoomSceneFrameField_Count);

  ppu->hScroll[1]++;
  CHECK(ActRaiserActionBg_CompareRoomSceneFrameLine(
      &state, ppu, row, &comparison));
  CHECK(comparison.mismatches == 1);
  CHECK(comparison.mismatches_by_field[
      kActRaiserActionRoomSceneFrameField_Bg2HScroll] == 1);
  CHECK(comparison.first_field ==
        kActRaiserActionRoomSceneFrameField_Bg2HScroll);
  CHECK(comparison.first_immutable == 0x345);
  CHECK(comparison.first_live == 0x346);

  memset(ppu, 0, sizeof(*ppu));
  state.screen_enabled[0] = ppu->screenEnabled[0] = 0x13;
  state.screen_enabled[1] = ppu->screenEnabled[1] = 0x02;
  state.screen_windowed[0] = ppu->screenWindowed[0] = 0x13;
  state.screen_windowed[1] = ppu->screenWindowed[1] = 0x02;
  state.cgwsel = ppu->cgwsel = 0x02;
  state.cgadsub = ppu->cgadsub = 0x63;
  state.bgmode = ppu->bgmode = 1;
  state.bgsc[0] = ppu->bgXsc[0] = 0x63;
  state.bgsc[1] = ppu->bgXsc[1] = 0x73;
  CHECK(ActRaiserActionBg_CompareRoomSceneFrameLine(
      &state, ppu, 0, &comparison));
  CHECK(comparison.compared == 14);
  CHECK(comparison.mismatches == 0);

  ppu->cgadsub ^= 0x20;
  CHECK(ActRaiserActionBg_CompareRoomSceneFrameLine(
      &state, ppu, 0, &comparison));
  CHECK(comparison.mismatches == 1);
  CHECK(comparison.mismatches_by_field[
      kActRaiserActionRoomSceneFrameField_Cgadsub] == 1);
  CHECK(comparison.first_field ==
        kActRaiserActionRoomSceneFrameField_Cgadsub);
  free(ppu);
}

static void TestFramePlanCapture(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(ppu != NULL);
  if (!wram || !ppu) {
    free(ppu);
    free(wram);
    return;
  }
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Bloodpool;
  wram[kActRaiserWram_CurrentMap] = 1;
  Write16(wram, kActRaiserWram_Bg2Width, 256);
  ppu->bgXsc[0] = 0x63;
  ppu->bgXsc[1] = 0x70;

  ActionBgPlan plan;
  ActionBgPresentationPolicy policy;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.valid);
  CHECK(plan.layer[0].source == kActionBgSource_WorldMap);
  CHECK(plan.layer[1].source == kActionBgSource_AuthenticViewport);
  CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[1].horizontal_extent.left == 76 &&
        plan.layer[1].horizontal_extent.right == 100);
  CHECK(policy.mirror_layers == kActRaiserBgLayerMask_Bg2);
  CHECK(policy.band_count == 1);
  CHECK(policy.bands[0].layer == kActRaiserPpuLayer_Bg2 &&
        policy.bands[0].y0 == 136 && policy.bands[0].y1 == 224 &&
        policy.bands[0].edge == kActionBgEdge_Repeat);

  wram[kActRaiserWram_CurrentMap] = 2;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[1].horizontal_extent.left == 68 &&
        plan.layer[1].horizontal_extent.right == 68);
  CHECK(plan.layer[1].bands[0].horizontal_extent.mode ==
        kActionBgExtent_Inherit);

  wram[kActRaiserWram_CurrentMap] = 6;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[1].source == kActionBgSource_AuthenticViewport);
  CHECK(plan.layer[1].default_edge == kActionBgEdge_Mirror);
  CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[1].horizontal_extent.left == 68 &&
        plan.layer[1].horizontal_extent.right == 68);
  CHECK(plan.layer[1].band_count == 0);

  wram[kActRaiserWram_CurrentMap] = 7;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[1].source == kActionBgSource_AuthenticViewport);
  CHECK(plan.layer[1].default_edge == kActionBgEdge_Mirror);
  CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[1].horizontal_extent.left == 92 &&
        plan.layer[1].horizontal_extent.right == 92);
  CHECK(plan.layer[1].band_count == 0);

  wram[kActRaiserWram_CurrentMap] = 8;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[0].source == kActionBgSource_WorldMap);
  CHECK(plan.layer[0].default_edge == kActionBgEdge_Mirror);
  CHECK(plan.layer[0].default_motion == kActionBgMotion_FillRelative);
  CHECK(plan.layer[0].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[0].horizontal_extent.left == 16 &&
        plan.layer[0].horizontal_extent.right == 16);
  CHECK(plan.layer[0].vertical_extent.mode == kActionBgExtent_Available);
  CHECK(plan.layer[0].band_count == 0);
  CHECK(plan.layer[1].source == kActionBgSource_AuthenticViewport);
  CHECK(plan.layer[1].default_edge == kActionBgEdge_Mirror);
  CHECK(plan.layer[1].default_motion == kActionBgMotion_FillRelative);
  CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[1].horizontal_extent.left == 0 &&
        plan.layer[1].horizontal_extent.right == 0);
  CHECK(plan.layer[1].vertical_extent.mode == kActionBgExtent_Available);
  CHECK(plan.layer[1].band_count == 0);
  CHECK(policy.mirror_layers ==
        (kActRaiserBgLayerMask_Bg1 | kActRaiserBgLayerMask_Bg2));
  CHECK(policy.normal_scroll_layers == 0 && policy.band_count == 0);

  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  wram[kActRaiserWram_CurrentMap] = 1;
  Write16(wram, kActRaiserWram_Bg2Width, 2304);
  ppu->bgXsc[1] = 0x73;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[1].source == kActionBgSource_WorldMap);
  CHECK(plan.layer[1].default_edge == kActionBgEdge_LiveWorld);
  CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[1].horizontal_extent.left == 128 &&
        plan.layer[1].horizontal_extent.right == 128);

  static const struct {
    uint8_t map;
    uint16_t camera_y;
    uint8_t dune_y;
  } kasandora_cases[] = {
    { 1, 173, 82 },
    { 2, 162, 93 },
  };
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Kasandora;
  Write16(wram, kActRaiserWram_Bg2Width, 512);
  for (size_t i = 0;
       i < sizeof(kasandora_cases) / sizeof(kasandora_cases[0]); i++) {
    wram[kActRaiserWram_CurrentMap] = kasandora_cases[i].map;
    Write16(wram, kActRaiserWram_Bg2CameraY, kasandora_cases[i].camera_y);
    CHECK(ActRaiserActionBg_BuildPlan(
        wram, kActRaiserWramSize, ppu, true, &plan, &policy));
    CHECK(plan.layer[0].source == kActionBgSource_WorldMap);
    CHECK(plan.layer[1].source == kActionBgSource_AuthenticViewport);
    CHECK(plan.layer[1].default_edge == kActionBgEdge_LiveWorld);
    CHECK(plan.layer[1].default_motion == kActionBgMotion_FillRelative);
    CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
    CHECK(plan.layer[1].horizontal_extent.left == 128 &&
          plan.layer[1].horizontal_extent.right == 128);
    CHECK(plan.layer[1].vertical_extent.mode == kActionBgExtent_Available);
    CHECK(plan.layer[1].band_count == 1);
    CHECK(plan.layer[1].bands[0].y0 == 256 &&
          plan.layer[1].bands[0].y1 == 512 &&
          plan.layer[1].bands[0].anchor == kActionBgBandAnchor_World &&
          plan.layer[1].bands[0].edge == kActionBgEdge_Repeat);
    CHECK(policy.mirror_layers == 0);
    CHECK(policy.band_count == 1);
    CHECK(policy.bands[0].layer == kActRaiserPpuLayer_Bg2 &&
          policy.bands[0].y0 == kasandora_cases[i].dune_y &&
          policy.bands[0].y1 == 224 &&
          policy.bands[0].edge == kActionBgEdge_Repeat);
    CHECK(plan.layer[1].bands[0].horizontal_extent.mode ==
          kActionBgExtent_Available);
  }

  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Marahna;
  wram[kActRaiserWram_CurrentMap] = 5;
  Write16(wram, kActRaiserWram_Bg1Width, 2048);
  Write16(wram, kActRaiserWram_Bg1CameraX, 543);
  Write16(wram, kActRaiserWram_Bg2Width, 512);
  Write16(wram, kActRaiserWram_Bg2CameraX, 543);
  ppu->bgXsc[0] = 0x63;
  ppu->bgXsc[1] = 0x73;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[0].source == kActionBgSource_WorldMap);
  CHECK(plan.layer[0].horizontal_extent.mode == kActionBgExtent_Available);
  CHECK(plan.layer[1].source == kActionBgSource_WorldMap);
  CHECK(plan.layer[1].wrap_world_x);
  CHECK(plan.layer[1].default_edge == kActionBgEdge_RawWrap);
  CHECK(plan.layer[1].default_motion == kActionBgMotion_FillRelative);
  CHECK(plan.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
  CHECK(plan.layer[1].horizontal_extent.left == 128 &&
        plan.layer[1].horizontal_extent.right == 128);
  CHECK(plan.layer[1].vertical_extent.mode == kActionBgExtent_Available);
  CHECK(plan.layer[1].band_count == 0);
  CHECK(policy.repeat_layers == 0);
  CHECK(policy.normal_scroll_layers == 0);

  wram[kActRaiserWram_CurrentMap] = 9;
  memset(&plan, 0xA5, sizeof(plan));
  CHECK(!ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(!plan.valid && !policy.band_count);
  free(ppu);
  free(wram);
}

static void TestPlanExtentProjection(void) {
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(ppu != NULL);
  if (!ppu) return;
  ResetExtentStub(ppu);

  ActionBgPlan plan;
  ActionBgPlan_InitNative(&plan);
  ActionBgLayerPlan *bg2 = &plan.layer[kActRaiserPpuLayer_Bg2];
  bg2->default_edge = kActionBgEdge_Mirror;
  bg2->horizontal_extent = (ActionBgHorizontalExtent) {
    .mode = kActionBgExtent_Fixed,
    .left = 48,
    .right = 64,
  };
  bg2->vertical_extent = (ActionBgVerticalExtent) {
    .mode = kActionBgExtent_Fixed,
    .top = 12,
    .bottom = 7,
  };
  bg2->bands[0] = (ActionBgBand) {
    .y0 = 136,
    .y1 = 224,
    .edge = kActionBgEdge_Repeat,
    .horizontal_extent = {
      .mode = kActionBgExtent_Available,
    },
  };
  bg2->band_count = 1;
  CHECK(ActionBgPlan_Validate(&plan));

  CHECK(ActRaiserActionBg_ApplyPlanExtents(&plan, ppu));
  CHECK(ppu->wsLayerExtentLeftDefault[kActRaiserPpuLayer_Bg1] ==
        kPpuWidescreenExtentAvailable);
  CHECK(ppu->wsLayerExtentLeftDefault[kActRaiserPpuLayer_Bg2] == 48);
  CHECK(ppu->wsLayerExtentRightDefault[kActRaiserPpuLayer_Bg2] == 64);
  CHECK(ppu->wsLayerExtentTop[kActRaiserPpuLayer_Bg2] == 12);
  CHECK(ppu->wsLayerExtentBottom[kActRaiserPpuLayer_Bg2] == 7);
  CHECK(ppu->wsLayerExtentLeft[kActRaiserPpuLayer_Bg2][100] == 48);
  CHECK(ppu->wsLayerExtentRight[kActRaiserPpuLayer_Bg2][100] == 64);
  CHECK(ppu->wsLayerExtentLeft[kActRaiserPpuLayer_Bg2][136] ==
        kPpuWidescreenExtentAvailable);
  CHECK(ppu->wsLayerExtentRight[kActRaiserPpuLayer_Bg2][223] ==
        kPpuWidescreenExtentAvailable);

  /* The per-frame reset restores available everywhere, and rejection is
   * atomic: an invalid plan cannot partially restage caps. */
  ResetExtentStub(ppu);
  CHECK(ppu->wsLayerExtentLeft[kActRaiserPpuLayer_Bg2][100] ==
        kPpuWidescreenExtentAvailable);
  ActionBgPlan invalid = plan;
  invalid.layer[1].bands[0].y1 = 225;
  CHECK(!ActRaiserActionBg_ApplyPlanExtents(&invalid, ppu));
  CHECK(ppu->wsLayerExtentLeft[kActRaiserPpuLayer_Bg2][100] ==
        kPpuWidescreenExtentAvailable);
  CHECK(!ActRaiserActionBg_ApplyPlanExtents(&plan, NULL));

  free(ppu);
}

static void TestFramePlanBinding(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(ppu != NULL);
  if (!wram || !ppu) {
    free(ppu);
    free(wram);
    return;
  }
  /* BH7 production default: an absent variable must exercise the provider. */
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  /* This fixture exercises the staged-WRAM decoder. The production default
   * room source is covered by the stock-ROM matrix instead. */
  CHECK(Test_SetEnv("AR_ACTION_ROOM_SCENE_HLE", "0", 1) == 0);
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  wram[kActRaiserWram_CurrentMap] = 1;
  Write16(wram, kActRaiserWram_GameFrame, 100);
  /* Narrow BG2 is presentation-owned, so only finite BG1 may bind. */
  Write16(wram, kActRaiserWram_Bg2Width, 256);
  ppu->bgmode = 1;
  /* Marahna's ownership split must be a valid provider manifest: BG1 is a
   * subscreen-only world layer while BG2 is main-screen presentation art. */
  ppu->screenEnabled[0] = kActRaiserBgLayerMask_Bg2;
  ppu->screenEnabled[1] = kActRaiserBgLayerMask_Bg1;
  ppu->bgXsc[0] = 0x63;
  ppu->bgXsc[1] = 0x73;
  ppu->hScroll[0] = 0x40D;
  ppu->vScroll[0] = 0x807;

  ActionBgPlan plan;
  ActionBgPresentationPolicy policy;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[0].source == kActionBgSource_WorldMap);
  CHECK(plan.layer[1].source == kActionBgSource_AuthenticViewport);

  ActionBgWorld *reference = ActionBgWorld_Create();
  ActRaiserActionBgLayerSnapshot snapshot;
  CHECK(reference != NULL);
  CHECK(ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 0, ppu->bgXsc[0], &snapshot));
  CHECK(ActionBgWorld_Update(reference, &snapshot.decode));
  PopulateNativeRing(reference, &snapshot, ppu->vram);
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[0];
  CHECK(binding->lookup != NULL && binding->lookup_span != NULL &&
        binding->context != NULL);
  CHECK(binding->camera_x == 13 && binding->camera_y == 7);
  CHECK(binding->hscroll_anchor == 13);
  CHECK(binding->vscroll_anchor == 7);
  CHECK(binding->flags == kPpuVirtualTilemapFlag_IncludeAuthentic);
  CHECK(ppu->virtualTilemap[1].lookup == NULL);

  uint16_t expected = 0, actual = 0;
  CHECK(ActionBgWorld_Lookup(reference, 0, 0, &expected) ==
        kActionBgLookup_Tile);
  CHECK(binding->lookup(binding->context, 0, 0, &actual));
  CHECK(actual == expected);
  CHECK(!binding->lookup(binding->context, 64, 0, &actual));
  const uint16_t *span = NULL;
  ptrdiff_t span_step = 0;
  CHECK(binding->lookup_span(
      binding->context, 0, 0, 1, 4, &span, &span_step) == 4);
  CHECK(span != NULL && span_step == 1);
  for (int i = 0; i < 4; i++) {
    CHECK(ActionBgWorld_Lookup(reference, i, 0, &expected) ==
          kActionBgLookup_Tile);
    CHECK(span[(ptrdiff_t)i * span_step] == expected);
  }

  const ActRaiserActionBgDiagnostics *diagnostics =
      ActRaiserActionBg_GetDiagnostics();
  CHECK(diagnostics->layer_activations == 1);

  /* Source and edge are independent: a finite world may own the authentic
   * tile words while its synthetic margin deliberately mirrors that centre. */
  plan.layer[0].default_edge = kActionBgEdge_Mirror;
  plan.layer[0].horizontal_extent = (ActionBgHorizontalExtent) {
    .mode = kActionBgExtent_Fixed,
    .left = 4,
    .right = 4,
  };
  CHECK(ActionBgPlan_Validate(&plan));
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  CHECK(ppu->virtualTilemap[0].lookup != NULL);
  CHECK(ppu->virtualTilemap[0].flags ==
        kPpuVirtualTilemapFlag_IncludeAuthentic);
  plan.layer[0].default_edge = kActionBgEdge_LiveWorld;
  plan.layer[0].horizontal_extent = (ActionBgHorizontalExtent) {
    .mode = kActionBgExtent_Available,
  };

  /* A paused redraw owns the same logical game frame. Rebinding must remain
   * valid without rebuilding the immutable world; a geometry/resize callback
   * may clear the frame-scoped PPU seam first, so pin that sequence too. */
  PpuClearVirtualTilemaps(ppu);
  CHECK(ppu->virtualTilemap[0].lookup == NULL);
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  CHECK(ppu->virtualTilemap[0].lookup != NULL);
  CHECK(diagnostics->layer_activations == 1);

  /* Savestate/restart invalidation discards provider-owned caches. The next
   * render may still carry the same game-frame value and must rebuild cleanly
   * rather than mistaking it for a stale paused redraw. */
  PpuClearVirtualTilemaps(ppu);
  ActRaiserActionBg_Reset();
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  CHECK(ppu->virtualTilemap[0].lookup != NULL);
  CHECK(diagnostics->layer_activations == 2);

  CHECK(diagnostics->provider_preflight_layers == 4);
  CHECK(diagnostics->provider_preflight_tiles == 4u * 33u * 28u);
  CHECK(diagnostics->provider_preflight_mismatches == 0);
  CHECK(diagnostics->provider_preflight_outside_world == 0);
  CHECK(diagnostics->provider_eligible_layers == 4);

  /* A stale native publication edge or a legitimate runtime patch may
   * contradict the immutable room map. Keep that authentic word, but retain
   * the finite provider for synthetic margins instead of dropping the layer. */
  const int changed_x = snapshot.camera_x >> 3;
  const int changed_y = (snapshot.camera_y + 1) >> 3;
  size_t changed_address = 0;
  CHECK(ActRaiserActionBg_RingAddress(snapshot.tilemap_base,
                                      changed_x, changed_y,
                                      kVramWords, &changed_address));
  ppu->vram[changed_address] ^= 1;
  Write16(wram, kActRaiserWram_GameFrame, 101);
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  CHECK(ppu->virtualTilemap[0].lookup != NULL);
  CHECK(ppu->virtualTilemap[0].flags == 0);
  CHECK(diagnostics->provider_preflight_mismatches == 1);
  CHECK(diagnostics->provider_eligible_layers == 5);
  CHECK(diagnostics->provider_layers == 5);
  CHECK(diagnostics->fallbacks[
      kActRaiserActionBgFallback_CompareFailure] == 0);
  ppu->vram[changed_address] ^= 1;

  /* A genuinely finite decoder may report a valid outside-world coordinate,
   * but the full authentic handoff requires every displayed cell to exist. */
  Write16(wram, kActRaiserWram_Bg1CameraX, 500);
  ppu->hScroll[0] = 500;
  Write16(wram, kActRaiserWram_GameFrame, 102);
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) == 0);
  CHECK(diagnostics->provider_preflight_outside_world == 31u * 28u);
  CHECK(diagnostics->provider_eligible_layers == 5);
  CHECK(diagnostics->provider_layers == 5);
  CHECK(diagnostics->fallbacks[kActRaiserActionBgFallback_AuthenticEdge] == 1);

  /* Camera/PPU phase disagreement means the comparison would address a
   * different native cell than scanout, so it fails before preflight. */
  Write16(wram, kActRaiserWram_Bg1CameraX, 13);
  ppu->hScroll[0] = 14;
  Write16(wram, kActRaiserWram_GameFrame, 103);
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) == 0);
  CHECK(diagnostics->fallbacks[kActRaiserActionBgFallback_ScrollPhase] == 1);
  ppu->hScroll[0] = 13;
  ActionBgWorld_Destroy(reference);

  /* Every rejected frame clears the previous binding rather than mixing a
   * stale HLE layer with a new native plan. */
  plan.layer[0].source = kActionBgSource_NativeTilemap;
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) == 0);
  CHECK(ppu->virtualTilemap[0].lookup == NULL);
  plan.layer[0].source = kActionBgSource_WorldMap;
  ppu->bgmode = 7;
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) == 0);
  CHECK(ppu->virtualTilemap[0].lookup == NULL);

  ActRaiserActionBg_Shutdown();

  /* The native A/B remains exact and frame-scoped: after resetting the cached
   * environment decision, explicit 0 must clear/decline every binding. */
  CHECK(Test_SetEnv("AR_ACTION_BG_HLE", "0", 1) == 0);
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = kActRaiserBgLayerMask_Bg1 |
                          kActRaiserBgLayerMask_Bg2;
  plan.layer[0].source = kActionBgSource_WorldMap;
  Write16(wram, kActRaiserWram_Bg1CameraX, 13);
  ppu->hScroll[0] = 13;
  Write16(wram, kActRaiserWram_GameFrame, 104);
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) == 0);
  CHECK(ppu->virtualTilemap[0].lookup == NULL);
  CHECK(ActRaiserActionBg_GetDiagnostics()->provider_frames == 0);
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  CHECK(Test_UnsetEnv("AR_ACTION_ROOM_SCENE_HLE") == 0);
  free(ppu);
  free(wram);
}

static void TestObserverDoesNotRepublishProviderWorld(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(wram != NULL && ppu != NULL);
  if (!wram || !ppu) {
    free(ppu);
    free(wram);
    return;
  }

  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  CHECK(Test_SetEnv("AR_ACTION_BG_HLE_COMPARE", "1", 1) == 0);
  CHECK(Test_SetEnv("AR_ACTION_ROOM_SCENE_HLE", "0", 1) == 0);
  CHECK(Test_UnsetEnv("AR_ACTION_ROOM_SCENE_COMPARE") == 0);
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  wram[kActRaiserWram_CurrentMap] = 1;
  Write16(wram, kActRaiserWram_GameFrame, 300);
  Write16(wram, kActRaiserWram_Bg2Width, 256);
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = kActRaiserBgLayerMask_Bg1;
  ppu->bgXsc[0] = 0x63;
  ppu->hScroll[0] = 13;
  ppu->vScroll[0] = 7;

  ActionBgPlan plan;
  ActionBgPresentationPolicy policy;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  ActRaiserActionBgLayerSnapshot snapshot;
  CHECK(ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 0, ppu->bgXsc[0], &snapshot));
  ActionBgWorld *live = ActionBgWorld_Create();
  CHECK(live != NULL);
  if (!live) {
    ActRaiserActionBg_Shutdown();
    CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE_COMPARE") == 0);
    CHECK(Test_UnsetEnv("AR_ACTION_ROOM_SCENE_HLE") == 0);
    free(ppu);
    free(wram);
    return;
  }
  CHECK(ActionBgWorld_Update(live, &snapshot.decode));
  PopulateNativeRing(live, &snapshot, ppu->vram);

  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[0];
  uint16_t provider_before = 0, provider_after = 0, live_after = 0;
  CHECK(binding->lookup(binding->context, 0, 0, &provider_before));
  CHECK(ActRaiserActionBg_GetDiagnostics()->layer_activations == 1);

  /* Model the real combined-gate ordering: provider binding happens first,
   * then the live shadow observes a newer/different publication before PPU
   * scanout consumes the retained binding. The shadow must not change what
   * that binding returns. */
  wram[kTableStart] ^= 1;
  CHECK(ActionBgWorld_Update(live, &snapshot.decode));
  CHECK(ActionBgWorld_Lookup(live, 0, 0, &live_after) ==
        kActionBgLookup_Tile);
  CHECK(live_after != provider_before);
  PopulateNativeRing(live, &snapshot, ppu->vram);
  ActRaiserActionBg_ObserveFrame(wram, kActRaiserWramSize, ppu);
  CHECK(binding->lookup(binding->context, 0, 0, &provider_after));
  CHECK(provider_after == provider_before);
  CHECK(ActRaiserActionBg_GetDiagnostics()->layer_activations == 2);

  /* A stable redraw does not republish either cache. The next provider bind
   * adopts the changed source once, after which the observer remains stable
   * instead of toggling that provider back and forth. */
  ActRaiserActionBg_ObserveFrame(wram, kActRaiserWramSize, ppu);
  CHECK(ActRaiserActionBg_GetDiagnostics()->layer_activations == 2);
  Write16(wram, kActRaiserWram_GameFrame, 301);
  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  binding = &ppu->virtualTilemap[0];
  CHECK(binding->lookup(binding->context, 0, 0, &provider_after));
  CHECK(provider_after == live_after);
  CHECK(ActRaiserActionBg_GetDiagnostics()->layer_activations == 3);
  ActRaiserActionBg_ObserveFrame(wram, kActRaiserWramSize, ppu);
  CHECK(ActRaiserActionBg_GetDiagnostics()->layer_activations == 3);

  ActionBgWorld_Destroy(live);
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE_COMPARE") == 0);
  CHECK(Test_UnsetEnv("AR_ACTION_ROOM_SCENE_HLE") == 0);
  free(ppu);
  free(wram);
}

static void TestVirtualLayerClassificationBinding(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(wram != NULL && ppu != NULL);
  if (!wram || !ppu) {
    free(ppu);
    free(wram);
    return;
  }
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  CHECK(Test_SetEnv("AR_ACTION_ROOM_SCENE_HLE", "0", 1) == 0);
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  wram[kActRaiserWram_CurrentMap] = 1;
  Write16(wram, kActRaiserWram_GameFrame, 200);
  Write16(wram, kActRaiserWram_Bg2Width, 256);
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = kActRaiserBgLayerMask_Bg1;
  ppu->bgXsc[0] = 0x63;
  ppu->hScroll[0] = 13;
  ppu->vScroll[0] = 7;

  ActionBgPlan plan;
  ActionBgPresentationPolicy policy;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  ActRaiserActionBgLayerSnapshot snapshot;
  CHECK(ActRaiserActionBg_CaptureLayer(
      wram, kActRaiserWramSize, 0, ppu->bgXsc[0], &snapshot));
  ActionBgWorld *reference = ActionBgWorld_Create();
  CHECK(reference != NULL);
  CHECK(ActionBgWorld_Update(reference, &snapshot.decode));
  PopulateNativeRing(reference, &snapshot, ppu->vram);

  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  room.used = true;
  DioramaVirtualLayerOverride *virtual_bg = &room.virtual_layers[0];
  uint8_t metatile = 0;
  CHECK(ActionBgWorld_LookupMetatile(reference, 0, 0, &metatile));
  virtual_bg->metatile_set[metatile >> 3] |=
      (uint8_t)(1u << (metatile & 7));
  virtual_bg->metatile_bands[metatile] = 0;
  virtual_bg->cell_spans[0] = (DioramaVirtualCellSpan) {
    .x0 = 1, .y0 = 0, .x1 = 2, .y1 = 0, .band = 2,
  };
  virtual_bg->cell_spans[1] = (DioramaVirtualCellSpan) {
    .x0 = 1, .y0 = 0, .x1 = 1, .y1 = 0, .band = 0,
  };
  virtual_bg->cell_span_count = 2;

  room.pixel_layers[0].count = 1;
  room.pixel_layers[0].edits[0] = (DioramaPixelEdit){.by_cell=true,.x=2,.y=0};
  room.pixel_layers[0].edits[0].black[5] = 1u << 12;
  room.pixel_layers[0].edits[0].transparent[5] = 1u << 11;

  CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(
      wram, kActRaiserWramSize, &plan, &room, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[0];
  CHECK(binding->lookup != NULL);
  CHECK(binding->band_lookup != NULL);
  uint16_t entry = 0;
  uint8_t band = 0xff;
  CHECK(binding->lookup(binding->context, 0, 0, &entry));
  CHECK(binding->band_lookup(
      binding->context, 0, 0, entry, &band) && band == 0);
  CHECK(binding->lookup(binding->context, 2, 0, &entry));
  CHECK(binding->band_lookup(
      binding->context, 2, 0, entry, &band) && band == 0);
  CHECK(binding->lookup(binding->context, 4, 0, &entry));
  CHECK(binding->band_lookup(
      binding->context, 4, 0, entry, &band) && band == 2);
  CHECK(binding->lookup(binding->context, 6, 0, &entry));
  CHECK(binding->band_lookup(
      binding->context, 6, 0, entry, &band) &&
      band == ((entry & 0x2000) ? 2 : 1));

  CHECK(ActRaiserActionBg_PixelEditsActive());
  const int source_x = 35 - snapshot.camera_x;
  const int sample_y = 5 - snapshot.camera_y;
  CHECK(ActRaiserActionBg_PixelBlackAt(0, source_x, sample_y, 13, 7, &band));
  CHECK(band == 2); /* explicit virtual band wins even on a transparent pixel */
  CHECK(!ActRaiserActionBg_PixelBlackAt(0, source_x + 1, sample_y, 13, 7, &band));
  CHECK(ActRaiserActionBg_PixelTransparentAt(0, source_x + 1, sample_y, 13, 7, &band));
  CHECK(!ActRaiserActionBg_PixelTransparentAt(0, source_x, sample_y, 13, 7, &band));
  CHECK(ActRaiserActionBg_PixelTransparentAt(0, source_x, sample_y, 14, 7, &band));
  CHECK(!ActRaiserActionBg_PixelBlackAt(0, source_x, sample_y + 1, 13, 7, &band));
  CHECK(ActRaiserActionBg_PixelBlackAt(0, source_x - 1, sample_y, 14, 7, &band));
  CHECK(ActRaiserActionBg_PixelBlackAt(0, source_x, sample_y, 1037, 1031, &band));
  CHECK(!ActRaiserActionBg_PixelBlackAt(1, source_x, sample_y, 13, 7, &band));
  CHECK(!ActRaiserActionBg_PixelBlackAt(0, -1 - snapshot.camera_x, sample_y, 13, 7, &band));

  room.stamp_layers[0].cells = calloc(2, sizeof(*room.stamp_layers[0].cells));
  CHECK(room.stamp_layers[0].cells != NULL);
  if (!room.stamp_layers[0].cells) return;
  room.stamp_layers[0].capacity = room.stamp_layers[0].count = 2;
  room.stamp_layers[0].cells[0] = (DioramaTileStamp){
      .x = -1, .y = -1, .words = {0x10, 0x4011, 0x8012, 0xe013},
      .bands = (0 | (1 << 2) | (2 << 4) | (1 << 6)), .metatile = metatile};
  room.stamp_layers[0].cells[1] = room.stamp_layers[0].cells[0];
  room.stamp_layers[0].cells[1].x = 70;
  room.pixel_layers[0].edits[1] = (DioramaPixelEdit){.by_cell = true, .x = -1, .y = -1};
  room.pixel_layers[0].edits[1].black[15] = 1;
  room.pixel_layers[0].count = 2;
  CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(
      wram, kActRaiserWramSize, &plan, &room, ppu) == kActRaiserBgLayerMask_Bg1);
  uint8_t local_x, local_y;
  bool black, blank;
  CHECK(ActRaiserActionBg_BindCaptureTiles(true, 1));
  const SrPpuCaptureTileBinding *capture = &ppu->captureTiles[0];
  CHECK(capture->lookup && capture->apron == SR_PPU_OBJ_APRON);
  SrPpuCaptureTile capture_tile;
  CHECK(capture->lookup(capture->user_data, -1, -1, &capture_tile));
  CHECK(capture_tile.entry == 0xe013 && capture_tile.band == 1 &&
      capture_tile.flags == SR_PPU_CAPTURE_TILE_REPLACE &&
      capture_tile.black_rows[7] == 1);
  CHECK(capture->lookup(capture->user_data, -2, -2, &capture_tile));
  CHECK(capture_tile.entry == 0x10 && capture_tile.band == 0);
  CHECK(capture->lookup(capture->user_data, 4, 0, &capture_tile));
  CHECK(capture_tile.flags == 0 && capture_tile.band == 2 &&
      capture_tile.black_rows[5] == 0x10 && capture_tile.transparent_rows[5] == 0x08);
  CHECK(!capture->lookup(capture->user_data, -3, -2, &capture_tile));
  CHECK(ActRaiserActionBg_StampAt(0, -1 - snapshot.camera_x,
      -1 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(entry == 0xe013 && band == 1 && local_x == 15 && local_y == 15 && black);
  CHECK(ActRaiserActionBg_StampAt(0, -16 - snapshot.camera_x,
      -16 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(entry == 0x10 && band == 0 && !local_x && !local_y && !black);
  CHECK(ActRaiserActionBg_StampAt(0, 70 * 16 - snapshot.camera_x - 1,
      -16 - snapshot.camera_y, 14, 7, &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(entry == 0x10 && band == 0 && !local_x); /* unwrapped camera + live HDMA */
  CHECK(!ActRaiserActionBg_StampAt(1, -1, -1, 13, 7,
      &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(!ActRaiserActionBg_StampAt(0, -17 - snapshot.camera_x,
      -16 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(!blank);
  room.pixel_layers[0].edits[1].transparent[15] = 2u;
  CHECK(ActRaiserActionBg_StampAt(0, -2 - snapshot.camera_x,
      -1 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(blank && !black && local_x == 14);
  CHECK(capture->lookup(capture->user_data, -1, -1, &capture_tile));
  CHECK(capture_tile.transparent_rows[7] == 2u);
  room.stamp_layers[0].cells[0].blank = true;
  CHECK(ActRaiserActionBg_StampAt(0, -1 - snapshot.camera_x,
      -1 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(blank && black); /* Painted black pixel on transparent source art. */
  CHECK(ActRaiserActionBg_StampAt(0, -16 - snapshot.camera_x,
      -16 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(blank && !black);
  CHECK(ActRaiserActionBg_NativeSceneryAt(0, 35 - snapshot.camera_x,
      5 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black));
  CHECK(local_x == 3 && local_y == 5 && band == 2 && black);
  CHECK(!ActRaiserActionBg_NativeSceneryAt(0, -1 - snapshot.camera_x,
      5 - snapshot.camera_y, 13, 7, &entry, &band, &local_x, &local_y, &black));
  room.stamp_layers[0].cells[0].blank = false;

  const ActRaiserActionBgDiagnostics *diagnostics =
      ActRaiserActionBg_GetDiagnostics();
  CHECK(diagnostics->provider_tile_band_cache_builds == 1);
  CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(
      wram, kActRaiserWramSize, &plan, &room, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  CHECK(diagnostics->provider_tile_band_cache_hits == 2);

  /* Live editor changes can reuse the same room address. The classification
   * hash must rebuild the cache even when the finite world serial is stable. */
  virtual_bg->metatile_bands[metatile] = 2;
  CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(
      wram, kActRaiserWramSize, &plan, &room, ppu) ==
      kActRaiserBgLayerMask_Bg1);
  binding = &ppu->virtualTilemap[0];
  CHECK(binding->lookup(binding->context, 0, 0, &entry));
  CHECK(binding->band_lookup(
      binding->context, 0, 0, entry, &band) && band == 2);
  CHECK(diagnostics->provider_tile_band_cache_builds == 2);

  CHECK(ActRaiserActionBg_BindPlan(wram, kActRaiserWramSize, &plan, ppu));
  CHECK(!ActRaiserActionBg_PixelEditsActive());

  /* Ordinary, unedited terrain must also supply the 16:9 guard columns.
   * Compare against the decoded world, including live raster-scroll deltas. */
  CHECK(ActRaiserActionBg_WorldApronAvailable(0));
  CHECK(!ActRaiserActionBg_WorldApronAvailable(1));
  CHECK(!ActRaiserActionBg_WorldApronAvailable(2));
  int source_x0 = -1, source_x1 = -1;
  CHECK(ActRaiserActionBg_HorizontalSourceBounds(0, 13, &source_x0, &source_x1));
  CHECK(source_x0 == -snapshot.camera_x && source_x1 == 512 - snapshot.camera_x);
  CHECK(ActRaiserActionBg_HorizontalSourceBounds(0, 14, &source_x0, &source_x1));
  CHECK(source_x0 == -snapshot.camera_x - 1 && source_x1 == 511 - snapshot.camera_x);
  CHECK(ActRaiserActionBg_HorizontalSourceBounds(0, 12 + 1024, &source_x0, &source_x1));
  CHECK(source_x0 == 1 - snapshot.camera_x && source_x1 == 513 - snapshot.camera_x);
  CHECK(!ActRaiserActionBg_HorizontalSourceBounds(1, 13, &source_x0, &source_x1));
  CHECK(source_x0 == 0 && source_x1 == 0);
  for (int x = 256 + 120; x < 256 + 120 + 64; x++) {
    uint16_t expected;
    const int world_x = snapshot.camera_x + x + 1;
    const int world_y = snapshot.camera_y + 9;
    CHECK(ActionBgWorld_Lookup(reference, world_x / 8, world_y / 8,
                              &expected) == kActionBgLookup_Tile);
    CHECK(ActRaiserActionBg_NativeSceneryAt(0, x, 8, 14, 8,
        &entry, &band, &local_x, &local_y, &black));
    CHECK(entry == expected && local_x == (world_x & 7) &&
          local_y == (world_y & 7) && !black);
    CHECK(band == ((entry & 0x2000u) ? 2 : 1));
  }
  for (int x = -120 - 64; x < -120; x++) {
    uint16_t expected;
    const int world_x = snapshot.camera_x + x + 200;
    CHECK(ActionBgWorld_Lookup(reference, world_x / 8, 2, &expected) ==
          kActionBgLookup_Tile);
    CHECK(ActRaiserActionBg_NativeSceneryAt(0, x, 9, 213 + 1024, 7,
        &entry, &band, &local_x, &local_y, &black));
    CHECK(entry == expected && local_x == (world_x & 7) && !local_y);
  }
  CHECK(!ActRaiserActionBg_NativeSceneryAt(0, -snapshot.camera_x - 1,
      8, 13, 7, &entry, &band, &local_x, &local_y, &black));
  CHECK(!ActRaiserActionBg_NativeSceneryAt(0, 512 - snapshot.camera_x,
      8, 13, 7, &entry, &band, &local_x, &local_y, &black));

  /* A streaming update may leave the authentic ring one column behind. The
   * world-backed guard must remain live through that margins-only binding. */
  memset(ppu->vram, 0, sizeof(ppu->vram));
  CHECK(ActRaiserActionBg_BindPlan(wram, kActRaiserWramSize, &plan, ppu));
  CHECK(!(ppu->virtualTilemap[0].flags & kPpuVirtualTilemapFlag_IncludeAuthentic));
  CHECK(ActRaiserActionBg_WorldApronAvailable(0));
  PopulateNativeRing(reference, &snapshot, ppu->vram);

  /* Explicit room caps and synthetic edges are not permission to read
   * farther into the world, even if the decoder has tiles there. */
  const ActionBgLayerPlan original_layer = plan.layer[0];
  room.stamp_layers[0].count = 2;
  room.stamp_layers[0].cells[0] = (DioramaTileStamp){.x = -2, .y = 0};
  room.stamp_layers[0].cells[1] = (DioramaTileStamp){.x = 33, .y = 0};
  CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(
      wram, kActRaiserWramSize, &plan, &room, ppu));
  CHECK(ActRaiserActionBg_HorizontalSourceBounds(0, 13, &source_x0, &source_x1));
  CHECK(source_x0 == -32 - snapshot.camera_x && source_x1 == 544 - snapshot.camera_x);
  plan.layer[0].wrap_world_x = true;
  CHECK(ActRaiserActionBg_BindPlan(wram, kActRaiserWramSize, &plan, ppu));
  CHECK(!ActRaiserActionBg_HorizontalSourceBounds(0, 13, &source_x0, &source_x1));
  plan.layer[0] = original_layer;
  plan.layer[0].horizontal_extent = (ActionBgHorizontalExtent){
      .mode = kActionBgExtent_Fixed, .left = 120, .right = 120};
  CHECK(ActRaiserActionBg_BindPlan(wram, kActRaiserWramSize, &plan, ppu));
  CHECK(!ActRaiserActionBg_WorldApronAvailable(0));
  CHECK(!ActRaiserActionBg_NativeSceneryAt(0, 376, 8, 13, 7,
      &entry, &band, &local_x, &local_y, &black));
  plan.layer[0] = original_layer;
  plan.layer[0].default_edge = kActionBgEdge_Mirror;
  CHECK(ActRaiserActionBg_BindPlan(wram, kActRaiserWramSize, &plan, ppu));
  CHECK(!ActRaiserActionBg_WorldApronAvailable(0));
  plan.layer[0] = original_layer;
  CHECK(ActRaiserActionBg_BindPlan(wram, kActRaiserWramSize, &plan, ppu));
  CHECK(ActRaiserActionBg_WorldApronAvailable(0));
  /* A rejected next frame must not expose the previous room's cached map. */
  CHECK(!ActRaiserActionBg_BindPlan(NULL, 0, &plan, ppu));
  CHECK(!ActRaiserActionBg_HorizontalSourceBounds(0, 13, &source_x0, &source_x1));
  CHECK(source_x0 == 0 && source_x1 == 0);
  CHECK(!ActRaiserActionBg_WorldApronAvailable(0));
  CHECK(!ActRaiserActionBg_NativeSceneryAt(0, 376, 8, 13, 7,
      &entry, &band, &local_x, &local_y, &black));

  /* The old provider table had only 1024 slots. Sample a larger parsed patch
   * through the real capture lookup, including a collision and a miss. */
  const char *error = NULL;
  char stamp[160];
  for (int i = 0; i < 2048; i++) {
    snprintf(stamp, sizeof(stamp), "bg1-stamp = cell:%d,%d metatile:23 "
        "words:0010,4011,8012,E013 bands:0,1,2,1", i % 64, i / 64);
    CHECK(DioramaLayerOrder_ParseLine(&room, stamp, &error));
  }
  CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(
      wram, kActRaiserWramSize, &plan, &room, ppu));
  CHECK(ActRaiserActionBg_StampAt(0, 63 * 16 + 15 - snapshot.camera_x,
      31 * 16 + 15 - snapshot.camera_y, 13, 7,
      &entry, &band, &local_x, &local_y, &black, &blank));
  CHECK(entry == 0xe013 && band == 1 && local_x == 15 && local_y == 15);
  CHECK(!ActRaiserActionBg_StampAt(0, 64 * 16 - snapshot.camera_x,
      31 * 16 - snapshot.camera_y, 13, 7,
      &entry, &band, &local_x, &local_y, &black, &blank));

  ActionBgWorld_Destroy(reference);
  ActRaiserActionBg_Shutdown();
  DioramaLayerOrder_ClearRoom(&room);
  CHECK(Test_UnsetEnv("AR_ACTION_ROOM_SCENE_HLE") == 0);
  free(ppu);
  free(wram);
}

static void TestMarahnaCyclicBackdropBinding(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(wram != NULL && ppu != NULL);
  if (!wram || !ppu) {
    free(ppu);
    free(wram);
    return;
  }

  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  CHECK(Test_SetEnv("AR_ACTION_ROOM_SCENE_HLE", "0", 1) == 0);
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Marahna;
  wram[kActRaiserWram_CurrentMap] = 2;
  Write16(wram, kActRaiserWram_GameFrame, 9728);
  /* Reproduce snap_00_gf9728's topology: a wider BG1 and 512px BG2 share
   * camera X=503, while the native BG2 ring contains X modulo 64. */
  Write16(wram, kActRaiserWram_Bg1CameraX, 503);
  Write16(wram, kActRaiserWram_Bg1Width, 768);
  Write16(wram, kActRaiserWram_Bg2CameraX, 503);
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = kActRaiserBgLayerMask_Bg2;
  ppu->screenEnabled[1] = kActRaiserBgLayerMask_Bg1;
  ppu->bgXsc[0] = 0x63;
  ppu->bgXsc[1] = 0x73;
  ppu->hScroll[0] = 503;
  ppu->vScroll[0] = 7;
  ppu->hScroll[1] = 503;
  ppu->vScroll[1] = 23;

  ActionBgPlan plan;
  ActionBgPresentationPolicy policy;
  CHECK(ActRaiserActionBg_BuildPlan(
      wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[0].source == kActionBgSource_WorldMap);
  CHECK(!plan.layer[0].wrap_world_x);
  CHECK(plan.layer[1].source == kActionBgSource_WorldMap);
  CHECK(plan.layer[1].wrap_world_x);

  ActionBgWorld *reference[2] = {
    ActionBgWorld_Create(), ActionBgWorld_Create(),
  };
  ActRaiserActionBgLayerSnapshot snapshot[2];
  for (unsigned layer = 0; layer < 2; layer++) {
    CHECK(reference[layer] != NULL);
    CHECK(ActRaiserActionBg_CaptureLayer(
        wram, kActRaiserWramSize, layer, ppu->bgXsc[layer],
        &snapshot[layer]));
    CHECK(ActionBgWorld_Update(reference[layer], &snapshot[layer].decode));
    PopulateNativeRing(reference[layer], &snapshot[layer], ppu->vram);
  }

  CHECK(ActRaiserActionBg_BindPlan(
      wram, kActRaiserWramSize, &plan, ppu) ==
      (kActRaiserBgLayerMask_Bg1 | kActRaiserBgLayerMask_Bg2));
  const PpuVirtualTilemapBinding *bg2 = &ppu->virtualTilemap[1];
  CHECK(bg2->lookup != NULL && bg2->context != NULL);
  CHECK(bg2->camera_x == 503 && bg2->hscroll_anchor == 503);
  CHECK(bg2->flags == kPpuVirtualTilemapFlag_IncludeAuthentic);

  uint16_t expected = 0, actual = 0;
  CHECK(ActionBgWorld_Lookup(reference[1], 3, 3, &expected) ==
        kActionBgLookup_Tile);
  CHECK(bg2->lookup(bg2->context, 67, 3, &actual));
  CHECK(actual == expected);
  CHECK(ActionBgWorld_Lookup(reference[1], 63, 3, &expected) ==
        kActionBgLookup_Tile);
  CHECK(bg2->lookup(bg2->context, -1, 3, &actual));
  CHECK(actual == expected);

  const ActRaiserActionBgDiagnostics *diagnostics =
      ActRaiserActionBg_GetDiagnostics();
  CHECK(diagnostics->provider_preflight_layers == 2);
  CHECK(diagnostics->provider_preflight_tiles == 2u * 33u * 28u);
  CHECK(diagnostics->provider_preflight_mismatches == 0);
  CHECK(diagnostics->provider_preflight_outside_world == 0);
  CHECK(diagnostics->provider_eligible_layers == 2);
  CHECK(diagnostics->provider_layers == 2);

  for (unsigned layer = 0; layer < 2; layer++)
    ActionBgWorld_Destroy(reference[layer]);
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_ROOM_SCENE_HLE") == 0);
  free(ppu);
  free(wram);
}

static void TestDeathHeimNativeCaptureEdits(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(wram && ppu);
  if (!wram || !ppu) { free(wram); free(ppu); return; }
  ActRaiserActionBg_Shutdown();
  CHECK(Test_SetEnv("AR_ACTION_BG_HLE", "0", 1) == 0);
  wram[kActRaiserWram_MapGroup] = 7;
  wram[kActRaiserWram_CurrentMap] = 1;
  wram[kActRaiserWram_DeathHeimProgress] = 7;
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = 3;
  for (unsigned bg = 0; bg < 2; bg++) {
    unsigned offset = bg * kActRaiserBgLayerStateStride;
    Write16(wram, kActRaiserWram_Bg1Height + offset, 256);
    Write16(wram, kActRaiserWram_Bg1CameraX + offset, 0);
    Write16(wram, kActRaiserWram_Bg1CameraY + offset, 0);
  }
  for (unsigned phase = 0; phase < 2; phase++) {
    DioramaRoomOverride room = {.used = true, .map_group = 7, .map_number = 1,
        .section = phase ? kDioramaLayerSection_DeathHeimCompletion : kDioramaLayerSection_Room};
    ppu->bgXsc[0] = phase ? 0x64 : 0x60;
    ppu->bgXsc[1] = phase ? 0x74 : 0x70;
    CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-virtual = cells:0,0-0,0 band:0", NULL));
    CHECK(DioramaLayerOrder_ParseLine(&room,
        "bg2-stamp = cell:-1,0 metatile:00 words:0001,0002,0003,0004 bands:1,1,1,1", NULL));
    ActionBgPlan plan;
    ActionBgPresentationPolicy policy;
    CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));
    CHECK(!ActRaiserActionBg_BindPlanWithVirtualLayers(
        wram, kActRaiserWramSize, &plan, &room, ppu));
    CHECK(ppu->virtualTilemap[0].lookup);
    CHECK(!(ppu->virtualTilemap[0].flags & kPpuVirtualTilemapFlag_IncludeAuthentic));
    CHECK(ActRaiserActionBg_PixelLayerHasEdits(0));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 3));
    CHECK(ActRaiserActionBg_CaptureTilesBound(0));
    SrPpuCaptureTile tile;
    CHECK(ppu->captureTiles[0].lookup(ppu->captureTiles[0].user_data, 0, 0, &tile));
    CHECK(tile.band == 0 && (tile.flags & SR_PPU_CAPTURE_TILE_REPLACE));
    CHECK(tile.entry == phase * 37 * 4); /* B uses the second resident page */
    CHECK(ppu->captureTiles[1].lookup(ppu->captureTiles[1].user_data, -2, 0, &tile));
    CHECK(tile.entry == 1 && (tile.flags & SR_PPU_CAPTURE_TILE_REPLACE));
    CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(
        wram, kActRaiserWramSize, &plan, NULL, ppu) == 0);
    CHECK(!ActRaiserActionBg_PixelEditsActive());
    CHECK(!ActRaiserActionBg_CaptureTilesBound(0));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 0));
    CHECK(!ppu->captureTiles[0].lookup && !ppu->captureTiles[1].lookup);
    DioramaLayerOrder_ClearRoom(&room);
  }
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  free(ppu);
  free(wram);
}

/* Exercise both native edit consumers at the same displayed source texel.
 * The capture callback is in 8px tiles; StampAt is in native pixels. */
static void CheckNativeExtensionStamp(Ppu *ppu, unsigned bg, int tx, int ty,
                                     bool present, uint16_t expected,
                                     uint8_t expected_band, bool expected_blank) {
  const SrPpuCaptureTileBinding *binding = &ppu->captureTiles[bg];
  CHECK(binding->lookup);
  SrPpuCaptureTile tile = {0};
  if (binding->lookup) {
    const bool found = binding->lookup(binding->user_data, tx, ty, &tile) != 0;
    CHECK(found == present);
    if (found && present) {
      CHECK(tile.entry == expected && tile.band == expected_band);
      CHECK(tile.flags == (SR_PPU_CAPTURE_TILE_REPLACE |
          (expected_blank ? SR_PPU_CAPTURE_TILE_BLANK : 0u)));
    }
  }
  uint16_t entry = 0;
  uint8_t band = 0, local_x = 0, local_y = 0;
  bool black = false, blank = false;
  const bool found = ActRaiserActionBg_StampAt(bg, tx * 8 + 3, ty * 8 + 5,
      0, 0, &entry, &band, &local_x, &local_y, &black, &blank);
  CHECK(found == present);
  if (found && present) {
    CHECK(entry == expected && band == expected_band && blank == expected_blank && !black);
    CHECK(local_x == ((tx & 1) * 8 + 3) && local_y == ((ty & 1) * 8 + 5));
  }
}

static void TestDeathHeimExtensionRowPolicy(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(wram && ppu);
  if (!wram || !ppu) { free(wram); free(ppu); return; }
  ActRaiserActionBg_Shutdown();
  CHECK(Test_SetEnv("AR_ACTION_BG_HLE", "0", 1) == 0);
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_DeathHeim;
  wram[kActRaiserWram_CurrentMap] = kActRaiserDeathHeimMap_Hub;
  wram[kActRaiserWram_DeathHeimProgress] = kActRaiserDeathHeimProgress_FinalBossBeaten;
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = 3;
  ppu->bgXsc[0] = 0x60;
  ppu->bgXsc[1] = 0x70;
  for (unsigned bg = 0; bg < 2; ++bg) {
    const unsigned offset = bg * kActRaiserBgLayerStateStride;
    /* The native hub stores A/B as two resident 256px pages. */
    Write16(wram, kActRaiserWram_Bg1Width + offset, 512);
    Write16(wram, kActRaiserWram_Bg1Height + offset, 256);
    Write16(wram, kActRaiserWram_Bg1CameraX + offset, 0);
    Write16(wram, kActRaiserWram_Bg1CameraY + offset, 0);
  }
  DioramaRoomOverride room = {.used = true, .map_group = 7, .map_number = 1};
  /* The hub's authored skull-deck extension is only x6..9/y16..17.
   * Unique words make an unintended ±256px duplicate unambiguous. */
  for (int y = 16; y <= 17; ++y) for (int x = 6; x <= 9; ++x) {
    char line[128];
    snprintf(line, sizeof(line), "bg1-stamp = cell:%d,%d metatile:C3 "
        "words:18A0,18BD,18C8,18C9 bands:1,1,1,1", x, y);
    CHECK(DioramaLayerOrder_ParseLine(&room, line, NULL));
  }
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-stamp = cell:4,16 metatile:18 words:0011,0012,0013,0014 bands:1,1,1,1", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-stamp = cell:4,-1 metatile:18 words:0011,0012,0013,0014 bands:1,1,1,1", NULL));
  ActionBgPlan plan;
  ActionBgPresentationPolicy policy;
  CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[0].default_edge == kActionBgEdge_Clamp);
  CHECK(plan.layer[1].default_edge == kActionBgEdge_Clamp && plan.layer[1].band_count == 1);
  ActionBgRowPolicy row;
  CHECK(ActionBgLayerPlan_ResolveRow(&plan.layer[1], 255, &row));
  CHECK(row.edge == kActionBgEdge_Repeat);
  CHECK(!ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
  CHECK(ActRaiserActionBg_BindCaptureTiles(3, 3));
  for (int y = 16; y <= 17; ++y) for (int x = 6; x <= 9; ++x) {
    const uint16_t words[] = {0x18a0, 0x18bd, 0x18c8, 0x18c9};
    for (unsigned q = 0; q < 4; ++q) {
      const int tx = x * 2 + (q & 1), ty = y * 2 + (q >> 1);
      CheckNativeExtensionStamp(ppu, 0, tx, ty, true, words[q], 1, false);
      CheckNativeExtensionStamp(ppu, 0, tx - 32, ty, false, 0, 0, false);
      CheckNativeExtensionStamp(ppu, 0, tx + 32, ty, false, 0, 0, false);
    }
  }
  /* The lower BG2 band owns the adjacent synthetic rows; the upper margin
   * remains Clamp. Repeat must survive while the skull deck stops cycling. */
  CheckNativeExtensionStamp(ppu, 1, 8, 32, true, 0x11, 1, false);
  CheckNativeExtensionStamp(ppu, 1, -24, 32, true, 0x11, 1, false);
  CheckNativeExtensionStamp(ppu, 1, 40, 32, true, 0x11, 1, false);
  CheckNativeExtensionStamp(ppu, 1, 8, -2, true, 0x11, 1, false);
  CheckNativeExtensionStamp(ppu, 1, -24, -2, false, 0, 0, false);
  CheckNativeExtensionStamp(ppu, 1, 40, -2, false, 0, 0, false);

  /* Source row256 resolves to authentic144 at camera111, but authentic143
   * at camera112. Both consumers must apply the same native scanline-one
   * convention before selecting the hub's lower Repeat band. */
  for (unsigned camera_y = 111; camera_y <= 112; ++camera_y) {
    Write16(wram, kActRaiserWram_Bg2CameraY, (uint16_t)camera_y);
    CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));
    CHECK(plan.layer[1].camera_y == camera_y);
    CHECK(
        !ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 3));
    const bool cycles = camera_y == 111;
    const SrPpuCaptureTileBinding *binding = &ppu->captureTiles[1];
    SrPpuCaptureTile tile = {0};
    CHECK(binding->lookup);
    if (binding->lookup) {
      const bool found = binding->lookup(binding->user_data, 40, 32, &tile) != 0;
      CHECK(found == cycles);
      if (found) CHECK(tile.entry == 0x11 && tile.flags == SR_PPU_CAPTURE_TILE_REPLACE);
    }
    uint16_t entry = 0;
    uint8_t band = 0, local_x = 0, local_y = 0;
    bool black = false, blank = false;
    const bool found = ActRaiserActionBg_StampAt(1, 323, 256, 0, 0,
        &entry, &band, &local_x, &local_y, &black, &blank);
    CHECK(found == cycles);
    if (found) CHECK(entry == 0x11 && band == 1 && local_x == 3 && !local_y && !black && !blank);
  }
  Write16(wram, kActRaiserWram_Bg2CameraY, 0);
  CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));

  /* Rebinding the same room must replace the captured row policy. */
  const ActionBgEdgeMode edges[] = {kActionBgEdge_Clamp, kActionBgEdge_Mirror,
      kActionBgEdge_Transparent, kActionBgEdge_RawWrap};
  for (unsigned i = 0; i < sizeof(edges) / sizeof(*edges); ++i) {
    plan.layer[1].default_edge = edges[i];
    plan.layer[1].band_count = 0;
    CHECK(
        !ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 3));
    const bool cycles = edges[i] == kActionBgEdge_RawWrap;
    CheckNativeExtensionStamp(ppu, 1, 8, 32, true, 0x11, 1, false);
    CheckNativeExtensionStamp(ppu, 1, -24, 32, cycles, 0x11, 1, false);
    CheckNativeExtensionStamp(ppu, 1, 40, 32, cycles, 0x11, 1, false);
  }
  /* Explicit cells and explicit blanks override a cycling source, even
   * outside its native width. The blank must not reveal the wrapped stamp. */
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-stamp = cell:20,16 metatile:18 words:0021,0022,0023,0024 bands:2,2,2,2", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-stamp = cell:-12,16 metatile:18 words:blank bands:2,2,2,2", NULL));
  CHECK(!ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
  CHECK(ActRaiserActionBg_BindCaptureTiles(3, 3));
  CheckNativeExtensionStamp(ppu, 1, 40, 32, true, 0x21, 2, false);
  CheckNativeExtensionStamp(ppu, 1, -24, 32, true, 0, 2, true);

  /* Completion is a distinct native page: BG1 Clamp and BG2 Mirror neither
   * repeat missing extension cells, while exact authored cells still win. */
  ppu->bgXsc[0] = 0x64;
  ppu->bgXsc[1] = 0x74;
  room.section = kDioramaLayerSection_DeathHeimCompletion;
  CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(plan.layer[0].default_edge == kActionBgEdge_Clamp);
  CHECK(plan.layer[1].default_edge == kActionBgEdge_Mirror && !plan.layer[1].band_count);
  CHECK(!ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
  CHECK(ActRaiserActionBg_BindCaptureTiles(3, 3));
  CheckNativeExtensionStamp(ppu, 0, 12, 32, true, 0x18a0, 1, false);
  CheckNativeExtensionStamp(ppu, 0, -20, 32, false, 0, 0, false);
  CheckNativeExtensionStamp(ppu, 0, 44, 32, false, 0, 0, false);
  CheckNativeExtensionStamp(ppu, 1, -56, 32, false, 0, 0, false);
  CheckNativeExtensionStamp(ppu, 1, 72, 32, false, 0, 0, false);
  CheckNativeExtensionStamp(ppu, 1, 40, 32, true, 0x21, 2, false);
  CheckNativeExtensionStamp(ppu, 1, -24, 32, true, 0, 2, true);
  DioramaLayerOrder_ClearRoom(&room);
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  free(ppu);
  free(wram);
}

static void TestDeathHeimRematchCaptureEdits(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(wram && ppu);
  if (!wram || !ppu) { free(wram); free(ppu); return; }
  ActRaiserActionBg_Shutdown();
  CHECK(Test_SetEnv("AR_ACTION_BG_HLE", "0", 1) == 0);
  wram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_DeathHeim;
  Write16(wram, kActRaiserWram_Bg2Width, 256);
  Write16(wram, kActRaiserWram_Bg2Height, 256);
  Write16(wram, kActRaiserWram_Bg2CameraX, 0);
  Write16(wram, kActRaiserWram_Bg2CameraY, 0);
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = 3;
  ppu->bgXsc[0] = 0x63;
  ppu->bgXsc[1] = 0x70;
  for (unsigned map = 2; map <= 8; ++map) {
    wram[kActRaiserWram_CurrentMap] = (uint8_t)map;
    DioramaRoomOverride room = {.used = true, .map_group = 7, .map_number = (uint8_t)map};
    CHECK(DioramaLayerOrder_ParseLine(
        &room,
        "bg2-pixels = cell:4,5 "
        "black:8000000000000000000000000000000000000000000000000000000000000000 "
        "transparent:4000000000000000000000000000000000000000000000000000000000000000",
        NULL));
    CHECK(DioramaLayerOrder_ParseLine(&room,
        "bg2-stamp = cell:-1,0 metatile:00 words:0DAF,0DAF,0DAF,0DAF bands:1,1,1,1", NULL));
    ActionBgPlan plan;
    ActionBgPresentationPolicy policy;
    CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));
    CHECK(plan.layer[1].source == (map == 8 ? kActionBgSource_NativeTilemap
                                         : kActionBgSource_AuthenticViewport));
    CHECK(
        !ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
    CHECK(ActRaiserActionBg_PixelLayerHasEdits(1));
    CHECK(ppu->virtualTilemap[1].lookup);
    CHECK(!(ppu->virtualTilemap[1].flags & kPpuVirtualTilemapFlag_IncludeAuthentic));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 2));
    CHECK(ActRaiserActionBg_CaptureTilesBound(1));
    SrPpuCaptureTile tile;
    const SrPpuCaptureTileBinding *edits = &ppu->captureTiles[1];
    if (!edits->lookup) {
      DioramaLayerOrder_ClearRoom(&room);
      continue;
    }
    CHECK(edits->lookup(edits->user_data, 8, 10, &tile));
    CHECK(tile.black_rows[0] == 0x80 && tile.transparent_rows[0] == 0x40);
    CHECK(edits->lookup(edits->user_data, -2, 0, &tile));
    CHECK(tile.entry == 0x0DAF && tile.band == 1 && (tile.flags & SR_PPU_CAPTURE_TILE_REPLACE));
    CHECK(DioramaLayerOrder_ParseLine(&room, "bg2-virtual = cells:0,0-0,0 band:0", NULL));
    CHECK(
        !ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 2));
    CHECK(edits->lookup(edits->user_data, 0, 0, &tile));
    CHECK(tile.band == 0);
    CHECK(!ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, NULL, ppu));
    CHECK(!ActRaiserActionBg_PixelLayerHasEdits(1));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 0));
    CHECK(!ppu->captureTiles[1].lookup);
    DioramaLayerOrder_ClearRoom(&room);
  }
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  free(ppu);
  free(wram);
}

static void TestNativePixelEditScrollAndPolicy(void) {
  uint8_t *wram = BuildWram();
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(wram && ppu);
  if (!wram || !ppu) { free(wram); free(ppu); return; }
  ActRaiserActionBg_Shutdown();
  CHECK(Test_SetEnv("AR_ACTION_BG_HLE", "0", 1) == 0);
  wram[kActRaiserWram_MapGroup] = 2;
  wram[kActRaiserWram_CurrentMap] = 1;
  Write16(wram, kActRaiserWram_Bg2Width, 256);
  Write16(wram, kActRaiserWram_Bg2Height, 256);
  Write16(wram, kActRaiserWram_Bg2CameraX, 0);
  Write16(wram, kActRaiserWram_Bg2CameraY, 0);
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = 3;
  ppu->bgXsc[0] = 0x63;
  ppu->bgXsc[1] = 0x70;
  DioramaRoomOverride room = {.used = true, .map_group = 2, .map_number = 1};
  CHECK(DioramaLayerOrder_ParseLine(
      &room,
      "bg2-pixels = cell:4,5 "
      "black:8000000000000000000000000000000000000000000000000000000000000000",
      NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-stamp = cell:-1,0 metatile:00 words:0001,0002,0003,0004 bands:1,1,1,1", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-stamp = cell:4,16 metatile:18 words:0011,0012,0013,0014 bands:1,1,1,1", NULL));
  CHECK(DioramaLayerOrder_ParseLine(
      &room,
      "bg2-pixels = cell:4,16 "
      "black:8000000000000000000000000000000000000000000000000000000000000000",
      NULL));
  const unsigned scrolls[] = {0, 131, 387, 1023};
  for (unsigned i = 0; i < sizeof(scrolls)/sizeof(*scrolls); ++i) {
    ppu->hScroll[1] = (uint16_t)scrolls[i];
    ppu->vScroll[1] = (uint16_t)scrolls[i];
    ActionBgPlan plan;
    ActionBgPresentationPolicy policy;
    CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));
    CHECK(
        !ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
    CHECK(ActRaiserActionBg_BindCaptureTiles(3, 0));
    const PpuVirtualTilemapBinding *binding = &ppu->virtualTilemap[1];
    /* A native page is addressed by live scroll, not by the WRAM camera's
     * displacement from whichever raster row happened to end last frame. */
    CHECK(((binding->camera_x + ppu->hScroll[1] - binding->hscroll_anchor) & 255) ==
          (int)(scrolls[i] & 255));
    CHECK(((binding->camera_y + ppu->vScroll[1] - binding->vscroll_anchor) & 255) ==
          (int)(scrolls[i] & 255));
    const SrPpuCaptureTileBinding *edits = &ppu->captureTiles[1];
    CHECK(edits->lookup);
    if (!edits->lookup) continue;
    SrPpuCaptureTile tile;
    CHECK(edits->lookup(edits->user_data, 8, 10, &tile));
    CHECK(tile.flags == 0 && tile.black_rows[0] == 0x80); /* mask, not scenery */
    CHECK(edits->lookup(edits->user_data, 40, 42, &tile));
    CHECK(tile.flags == 0 && tile.black_rows[0] == 0x80); /* native page wraps both axes */
    CHECK(edits->lookup(edits->user_data, -2, 0, &tile));
    CHECK(tile.flags == SR_PPU_CAPTURE_TILE_REPLACE && tile.entry == 1);
    CHECK(edits->lookup(edits->user_data, 72, 32, &tile));
    CHECK(tile.flags == SR_PPU_CAPTURE_TILE_REPLACE && tile.entry == 0x11 &&
          tile.black_rows[0] == 0x80);
    CHECK(edits->lookup(edits->user_data, -24, 32, &tile));
    CHECK(tile.entry == 0x11 && tile.black_rows[0] == 0x80);
    CHECK(edits->lookup(edits->user_data, 73, 33, &tile));
    CHECK(tile.entry == 0x14 && !tile.black_rows[0]);
  }
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2-virtual = cells:4,5-4,5 band:0", NULL));
  ActionBgPlan plan;
  ActionBgPresentationPolicy policy;
  CHECK(ActRaiserActionBg_BuildPlan(wram, kActRaiserWramSize, ppu, true, &plan, &policy));
  CHECK(!ActRaiserActionBg_BindPlanWithVirtualLayers(wram, kActRaiserWramSize, &plan, &room, ppu));
  CHECK(ActRaiserActionBg_BindCaptureTiles(3, 0));
  SrPpuCaptureTile tile;
  const SrPpuCaptureTileBinding *edits = &ppu->captureTiles[1];
  CHECK(edits->lookup(edits->user_data, 40, 42, &tile));
  CHECK(tile.band == 0 &&
        tile.flags == (SR_PPU_CAPTURE_TILE_REPLACE | SR_PPU_CAPTURE_TILE_FOLLOW_POLICY));
  DioramaLayerOrder_ClearRoom(&room);
  ActRaiserActionBg_Shutdown();
  CHECK(Test_UnsetEnv("AR_ACTION_BG_HLE") == 0);
  free(ppu);
  free(wram);
}

static uint64_t PrepareVoxelWithoutChangingNativeArt(
    Ppu *ppu, uint8_t group, uint8_t room, const DioramaRoomOverride *terrain) {
  uint16_t *vram = malloc(sizeof(ppu->vram));
  CHECK(vram);
  uint16_t palette[sizeof(ppu->cgram)/sizeof(ppu->cgram[0])];
  if(vram)memcpy(vram,ppu->vram,sizeof(ppu->vram));
  memcpy(palette,ppu->cgram,sizeof(palette));
  ActRaiserActionBg_PrepareVoxel(true,terrain);
  if(vram)CHECK(!memcmp(vram,ppu->vram,sizeof(ppu->vram)));
  CHECK(!memcmp(palette,ppu->cgram,sizeof(palette)));
  free(vram);
  const ActionVoxelGeometry *geometry=ActRaiserActionBg_VoxelGeometry(group,room);
  CHECK(geometry);
  return ActionVoxel_Revision(geometry);
}

static void SameCastlePhase(const ActionVoxelGeometry *a,const ActionVoxelGeometry *b) {
  CHECK(a && b);
  if (!a || !b) return;
  CHECK(a->width == b->width && a->height == b->height && a->origin_x == b->origin_x &&
        a->origin_y == b->origin_y);
  if(a->width!=b->width || a->height!=b->height)return;
  const size_t area=(size_t)a->width*a->height;
#define SAME_BYTES(FIELD,N) do { CHECK(!!a->FIELD==!!b->FIELD); \
  if(a->FIELD&&b->FIELD)CHECK(!memcmp(a->FIELD,b->FIELD,(N))); } while(0)
  SAME_BYTES(front, area);
  SAME_BYTES(cutouts, area / 8);
  SAME_BYTES(branch_pixels, (area + 7) / 8);
  SAME_BYTES(front_recess, area / 64);
  SAME_BYTES(column_cells, area / 64);
  SAME_BYTES(trunk_cells, area / 64);
  SAME_BYTES(thin_trim_cells,area/64);
  SAME_BYTES(pixel_recess_cells, area / 64);
  SAME_BYTES(rear_relief, area / 256);
  SAME_BYTES(soft_surfaces, area / 256);
#undef SAME_BYTES
#define SAME_LIST(FIELD,COUNT) do { CHECK(a->COUNT==b->COUNT); \
  if(a->COUNT==b->COUNT)CHECK(!memcmp(a->FIELD,b->FIELD,a->COUNT*sizeof(*a->FIELD))); } while(0)
  SAME_LIST(edges, edge_count);
  SAME_LIST(gates, gate_count);
  SAME_LIST(patches, patch_count);
  SAME_LIST(rear_trims, rear_trim_count);
  SAME_LIST(column_curves, column_curve_count);
  SAME_LIST(trunk_curves, trunk_curve_count);
  SAME_LIST(water_surfaces, water_surface_count);
  SAME_LIST(waterfalls, waterfall_count);
  SAME_LIST(rear_fills, rear_fill_count);
#undef SAME_LIST
  CHECK(!memcmp(a->backing_color,b->backing_color,sizeof(a->backing_color)));
  CHECK(!memcmp(a->pass_counts,b->pass_counts,sizeof(a->pass_counts)));
  for(unsigned pass=0;pass<kVoxelPassLists;++pass)
    if(a->pass_counts[pass]==b->pass_counts[pass])
      CHECK(!memcmp(a->pass_edges[pass],b->pass_edges[pass],a->pass_counts[pass]*sizeof(uint16_t)));
}
/* Build an independent oracle from current native WRAM/VRAM and the public
 * room compiler. These fixtures keep the camera at zero; a real ring edit
 * below must appear in both the fresh build and every subsequently cached phase. */
static ActionVoxelGeometry *FreshCastlePhase(Ppu *ppu,const ActionRoomScene *scene,
                                           const DioramaRoomOverride *terrain) {
  ActionRoomScene *live = malloc(sizeof(*live));
  CHECK(live);
  if (!live) return NULL;
  *live = *scene;
  ActRaiserActionBgLayerSnapshot snapshot;
  CHECK(ActRaiserActionBg_CaptureLayer(g_ram,sizeof(g_ram),0,ppu->bgXsc[0],&snapshot));
  ActionBgMapView map;
  CHECK(ActionBgMapView_Init(&map, g_ram, sizeof(g_ram), snapshot.decode.world_width,
                             snapshot.decode.world_height, snapshot.decode.map_page));
  memcpy(live->bg[0].map,map.map,map.map_size);
  for(unsigned i=0;i<kActionRoomSceneMetatileBytes;++i)
    live->bg[0].metatiles[i]=g_ram[snapshot.decode.metatile_table+(i^1u)];
  for(unsigned i=0;i<256*32;++i)live->characters[i]=ppu->vram[i/2]>>((i&1)*8);
  for(unsigned i=0;i<256;++i)live->palette[i]=ppu->cgram[i/2]>>((i&1)*8);
  const unsigned width=ActionRoomScene_TileWidth(live,1),height=ActionRoomScene_TileHeight(live,1);
  uint16_t *tiles = malloc((size_t)width * height * sizeof(*tiles));
  CHECK(tiles);
  if(!tiles){free(live);return NULL;}
  for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x)
    CHECK(ActionRoomScene_LookupTile(live,1,x,y,&tiles[y*width+x],NULL));
  CHECK(!snapshot.camera_x && !snapshot.camera_y && !ppu->hScroll[0] && !ppu->vScroll[0]);
  for(unsigned y=0;y<=28 && y<height;++y)for(unsigned x=0;x<32 && x<width;++x) {
      size_t address;
      CHECK(ActRaiserActionBg_RingAddress(snapshot.tilemap_base, x, y, kVramWords, &address));
      tiles[y * width + x] = ppu->vram[address];
  }
  ActionVoxelGeometry *fresh = ActionVoxel_Create();
  CHECK(fresh);
  CHECK(ActionVoxel_BuildWithTiles(
      fresh, live, terrain, ActionVoxel_SettingsForRoom(scene->group, scene->map), tiles, width));
  free(tiles);
  free(live);
  return fresh;
}
static void TestLiveCastleAnimation(Ppu *ppu,const ActionRoomScene *scene,
                                   const ActionVoxelGeometry *initial) {
  const unsigned group=scene->group,room=scene->map;
  size_t offset = 0, bytes = 0;
  CHECK(ActionVoxel_AnimationMatches(scene, scene->characters, &offset, &bytes));
  CHECK(ActionRoomScene_CharacterAnimationPhaseCount(scene) == 4);
  if (!bytes) return;
  const ActionVoxelGeometry *phases[4]={0};ActionVoxelGeometry *fresh[4]={0};
  uint64_t revisions[4]={0};uint8_t characters[kActionRoomSceneCharacterBytes];
  const ActRaiserActionBgDiagnostics *diagnostics = ActRaiserActionBg_GetDiagnostics();
  const uint64_t warm_plans = diagnostics->voxel_character_plan_builds;
  for(unsigned cycle=0;cycle<2;++cycle)for(unsigned phase=0;phase<4;++phase) {
    CHECK(ActionRoomScene_BuildCharacters(scene,0,phase,characters,sizeof(characters)));
    for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
    const uint64_t revision=PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL);
    const ActionVoxelGeometry *geometry=ActRaiserActionBg_VoxelGeometry(group,room);
    if(!cycle) {
      phases[phase] = ActionVoxel_Retain(geometry);
      revisions[phase] = revision;
      fresh[phase]=FreshCastlePhase(ppu,scene,NULL);
    } else {CHECK(geometry==phases[phase]);CHECK(revision==revisions[phase]);}
    SameCastlePhase(geometry,fresh[phase]);
  }
  CHECK(diagnostics->voxel_character_plan_builds == warm_plans);
  CHECK(phases[0]==initial);
  CHECK(memcmp(phases[0]->front,phases[1]->front,(size_t)phases[0]->width*phases[0]->height));
  /* A live doorway/visible ring publication invalidates all four entries. */
  size_t address = 0;
  CHECK(ActRaiserActionBg_RingAddress((ppu->bgXsc[0] & 0xfcu) << 8, 0, 1, kVramWords, &address));
  ppu->vram[address]^=1;
  uint64_t revision=PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL);
  CHECK(revision!=revisions[3]);
  ActionVoxelGeometry *edited=FreshCastlePhase(ppu,scene,NULL);
  SameCastlePhase(ActRaiserActionBg_VoxelGeometry(group, room), edited);
  ActionVoxel_Release(edited);
  for(unsigned phase=0;phase<4;++phase) {
    CHECK(ActionRoomScene_BuildCharacters(scene,0,phase,characters,sizeof(characters)));
    for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
    CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)!=revisions[phase]);
    edited=FreshCastlePhase(ppu,scene,NULL);
    SameCastlePhase(ActRaiserActionBg_VoxelGeometry(group, room), edited);
    ActionVoxel_Release(edited);
  }
  ppu->vram[address] ^= 1;
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
#define INVALIDATE_AND_RESTORE(CHANGE)                                                             \
  do {                                                                                             \
    CHANGE;                                                                                        \
    uint64_t changed = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);               \
    CHECK(changed != revision);                                                                    \
    CHANGE;                                                                                        \
    revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);                       \
    CHECK(revision != changed);                                                                    \
  } while (0)
  INVALIDATE_AND_RESTORE(ppu->vram[offset/2]^=0xff); /* Unknown/partial animation. */
  INVALIDATE_AND_RESTORE(ppu->cgram[1]^=1);
  INVALIDATE_AND_RESTORE(ppu->vram[128*16]^=1); /* Used art outside the animation. */
  const uint64_t before_map_change = diagnostics->voxel_character_plan_builds;
  INVALIDATE_AND_RESTORE(g_ram[kActRaiserWram_Bg1Map]^=1);
  CHECK(diagnostics->voxel_character_plan_builds == before_map_change + 2);
  INVALIDATE_AND_RESTORE(g_ram[kActRaiserWram_Bg1MetatileDefinitions+1]^=2);
  CHECK(diagnostics->voxel_character_plan_builds == before_map_change + 4);
#undef INVALIDATE_AND_RESTORE
  DioramaRoomOverride terrain={.used=true,.map_group=group,.map_number=room};
  CHECK(DioramaLayerOrder_ParseLine(&terrain,
      "bg1-stamp = cell:1,1 metatile:00 words:2001,2001,2001,2001 bands:0,0,0,0",NULL));
  uint64_t changed = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(changed != revision);
  CHECK(DioramaLayerOrder_ParseLine(
      &terrain,
      "bg1-pixels = cell:1,1 "
      "transparent:8000000000000000000000000000000000000000000000000000000000000000",
      NULL));
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(revision != changed);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain)==revision);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)!=revision);
  CHECK(diagnostics->voxel_character_plan_builds == before_map_change + 7);
  DioramaLayerOrder_ClearRoom(&terrain);
  ppu->inidisp = 0x80;
  ActRaiserActionBg_PrepareVoxel(true, NULL);
  CHECK(!ActRaiserActionBg_VoxelGeometry(group, room));
  ppu->inidisp = 15;
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)!=revisions[3]);
  ActRaiserActionBg_PrepareVoxel(false, NULL);
  CHECK(!ActRaiserActionBg_VoxelGeometry(group, room));
  for(unsigned phase=0;phase<4;++phase) {
    CHECK(ActionVoxel_Active(phases[phase],group,room));
    CHECK(atomic_load(&phases[phase]->references)==(phase?1:2)); /* Caller retains initial too. */
    SameCastlePhase(phases[phase],fresh[phase]);
    ActionVoxel_Release(phases[phase]);
    ActionVoxel_Release(fresh[phase]);
  }
  fprintf(stderr,
          "[castle-phase-cache] %02x:%02x terrain=%u: two exact cycles, native edits, reset and "
          "retained refs passed\n",
          group, room, voxel_terrain);
}

static void TestLivePresentationAnimation(Ppu *ppu, const ActionRoomScene *scene,
                                    const ActionVoxelGeometry *initial) {
  const uint8_t group=scene->group,room=scene->map;
  size_t offset=0,bytes=0;
  const bool snow=ActionVoxel_Profile(initial)==kActionVoxelProfile_NorthwallSnow;
  CHECK(snow || ActionVoxel_Profile(initial)==kActionVoxelProfile_KassandoraDesert);
  CHECK(ActionVoxel_AnimationMatches(scene,scene->characters,&offset,&bytes));
  if(!bytes)return;
  ActionVoxelGeometry *retained_oracle=snow?FreshCastlePhase(ppu,scene,NULL):NULL;
  if(snow)SameCastlePhase(initial,retained_oracle);
  const uint64_t initial_revision=ActionVoxel_Revision(initial);
  uint8_t characters[kActionRoomSceneCharacterBytes];
  bool animated=false;
  /* Geometry can share these phases. Native VRAM and palette must retain
   * every phase, including all bytes outside the animation window. */
  for(unsigned cycle=0;cycle<2;++cycle)
    for(unsigned phase=0;phase<ActionRoomScene_CharacterAnimationPhaseCount(scene);++phase) {
      CHECK(ActionRoomScene_BuildCharacters(scene,0,phase,characters,sizeof(characters)));
      animated|=memcmp(characters+offset,scene->characters+offset,bytes)!=0;
      for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)==initial_revision);
      CHECK(ActRaiserActionBg_VoxelGeometry(group,room)==initial);
    }
  CHECK(animated);
  /* An unrecognized publication is not canonicalized. Restoring a reviewed
   * phase re-establishes the proof without mutating queued old geometry. */
  ppu->vram[offset/2]^=0xff;
  uint64_t revision=PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL);
  CHECK(revision!=initial_revision);
  CHECK(ActionVoxel_Revision(initial)==initial_revision);
  ppu->vram[offset/2]^=0xff;
  uint64_t restored=PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL);
  CHECK(restored!=revision);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)==restored);
  if(snow) {
    /* A DMA containing portions of two real phases is still an unknown
     * publication. Prove rejection and recovery without touching live art. */
    bool partial=false;
    for(size_t split=32;split<bytes && !partial;split+=32) {
      memcpy(characters,scene->characters,sizeof(characters));
      memcpy(characters+offset+split,scene->characters+offset+bytes+split,bytes-split);
      size_t at=0,length=0;
      partial=!ActionVoxel_AnimationMatches(scene,characters,&at,&length);
    }
    CHECK(partial);
    for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
    revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
    CHECK(revision != restored);
    CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)==revision);
    CHECK(ActionRoomScene_BuildCharacters(scene,0,0,characters,sizeof(characters)));
    for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
    restored = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
    CHECK(restored != revision);
    CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)==restored);
  }

  /* Palette, native map, collision definitions and displayed ring words are
   * independent geometry inputs; safe animation never suppresses them. */
  ppu->cgram[1]^=1;
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(revision != restored);
  ppu->cgram[1]^=1;
  restored = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(restored != revision);
  g_ram[kActRaiserWram_Bg1Map]^=1;
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(revision != restored);
  g_ram[kActRaiserWram_Bg1Map]^=1;
  restored = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(restored != revision);
  g_ram[kActRaiserWram_Bg1MetatileDefinitions+1]^=2;
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(revision != restored);
  g_ram[kActRaiserWram_Bg1MetatileDefinitions+1]^=2;
  restored = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(restored != revision);
  size_t ring_address=0;
  CHECK(ActRaiserActionBg_RingAddress((ppu->bgXsc[0]&0xfcu)<<8,0,1,kVramWords,&ring_address));
  ppu->vram[ring_address]^=1;
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(revision != restored);
  ppu->vram[ring_address]^=1;
  restored = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(restored != revision);

  DioramaRoomOverride terrain={.used=true,.map_group=group,.map_number=room};
  CHECK(DioramaLayerOrder_ParseLine(&terrain,
      "bg1-stamp = cell:1,1 metatile:00 words:2001,2001,2001,2001 bands:0,0,0,0",NULL));
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(revision != restored);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain)==revision);
  CHECK(DioramaLayerOrder_ParseLine(
      &terrain,
      "bg1-pixels = cell:1,1 "
      "transparent:8000000000000000000000000000000000000000000000000000000000000000",
      NULL));
  restored = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(restored != revision);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain)==restored);
  if(snow) {
    terrain.stamp_layers[0].set_bounds=true;
    terrain.stamp_layers[0].x0 = -1;
    terrain.stamp_layers[0].y0 = -1;
    terrain.stamp_layers[0].x1=ActionRoomScene_TileWidth(scene,1)/2;
    terrain.stamp_layers[0].y1=ActionRoomScene_TileHeight(scene,1)/2;
    revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
    CHECK(revision != restored);
    CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain)==revision);
    terrain.stamp_layers[0].set_bounds=false;
    restored = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
    CHECK(restored != revision);
  }
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(revision != restored);
  DioramaLayerOrder_ClearRoom(&terrain);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,NULL)==revision);
  ActRaiserActionBg_PrepareVoxel(false,NULL);
  CHECK(!ActRaiserActionBg_VoxelGeometry(group,room));
  CHECK(ActionVoxel_Active(initial,group,room));
  if(snow) {
    CHECK(ActionVoxel_Revision(initial)==initial_revision);
    SameCastlePhase(initial, retained_oracle);
    ActionVoxel_Release(retained_oracle);
    fprintf(stderr,
            "[snow-animation-cache] %02x:%02x terrain=%u: two exact cycles, partial/unknown DMA, "
            "input invalidation, native art and retained geometry passed\n",
            group, room, voxel_terrain);
  }
}


/* Authored records are immutable geometry inputs even when native map/ring
 * words stay unchanged. Donor artwork may live outside BG1's ordinary use. */
static void TestLiveVoxelAuthoringCache(Ppu *ppu, const ActionRoomScene *scene) {
  const uint8_t group = scene->group, room = scene->map;
  DioramaRoomOverride terrain = {.used=true, .map_group=group, .map_number=room};
  uint64_t revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL);
  CHECK(DioramaLayerOrder_ParseLine(&terrain,
      "voxel-object = source:1234 mode:flat", NULL));
  uint64_t next = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(next != revision);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == next);
  CHECK(DioramaLayerOrder_ParseLine(&terrain,
      "voxel-object = source:1234 mode:extruded thickness:.1", NULL));
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(revision != next);
  CHECK(DioramaLayerOrder_ParseLine(&terrain,
      "voxel-cell = cell:0,0 width:8 backing:fill top-art:1,01FF,01FF,01FF,01FF,0,0,16", NULL));
  next = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(next != revision);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == next);
  ppu->vram[0x1ff * 16] ^= 1;
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(revision != next);
  ppu->vram[0x1ff * 16] ^= 1;
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == next);
  CHECK(DioramaLayerOrder_ParseLine(&terrain,
      "voxel-cell = cell:0,0 width:8 backing:fill top-art:1,0200,0200,0200,0200,0,0,16", NULL));
  revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == revision);
  const ActRaiserActionBgDiagnostics *diagnostics = ActRaiserActionBg_GetDiagnostics();
  /* A rejected donor still consumes the published inputs. Only an actual
   * edit should trigger the next geometry build. */
  DioramaVoxelArt *donor = &terrain.voxel.cells[terrain.voxel.cell_count - 1].top_art;
  donor->size = 7;
  const uint64_t before_rejection = diagnostics->voxel_geometry_build_attempts;
  for (unsigned frame = 0; frame < 3; ++frame) {
    ActRaiserActionBg_PrepareVoxel(true, &terrain);
    CHECK(!ActRaiserActionBg_VoxelGeometry(group, room));
    CHECK(diagnostics->voxel_geometry_build_attempts == before_rejection + 1);
  }
  donor->size = 16;
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == revision);
  CHECK(diagnostics->voxel_geometry_build_attempts == before_rejection + 1);
  const uint64_t warm_plans = diagnostics->voxel_character_plan_builds;
  ppu->vram[0x3000] ^= 1;
  next = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(next != revision);
  ppu->vram[0x3000] ^= 1;
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == revision);
  CHECK(diagnostics->voxel_character_plan_builds == warm_plans);

  /* A group transform is persisted presentation state: each change must
   * publish new immutable geometry while queued frames retain their pivot. */
  CHECK(DioramaLayerOrder_ParseLine(&terrain,
      "voxel-cell = cell:0,0 width:8 top-art:1,0200,0200,0200,0200,0,0,16 "
      "transform:8,8,.3,4,-2,.1,.5,2,1.5",NULL));
  revision=PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain);
  CHECK(diagnostics->voxel_character_plan_builds == warm_plans + 1);
  const ActionVoxelGeometry *retained_transform =
      ActionVoxel_Retain(ActRaiserActionBg_VoxelGeometry(group, room));
  VoxelCellGeometry transformed;
  CHECK(ActionVoxel_CellGeometry(retained_transform,0,0,&transformed));
  CHECK(transformed.transform.px == 8 && transformed.transform.dx == 4 &&
        transformed.transform.sx == .5f);
  terrain.voxel.cells[terrain.voxel.cell_count-1].transform.dx=8;
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain)!=revision);
  CHECK(ActionVoxel_CellGeometry(retained_transform, 0, 0, &transformed) &&
        transformed.transform.dx == 4);
  CHECK(
      ActionVoxel_CellGeometry(ActRaiserActionBg_VoxelGeometry(group, room), 0, 0, &transformed) &&
      transformed.transform.dx == 8);
  ActionVoxel_Release(retained_transform);

  /* Every newly exposed face owns its donor dependency, including characters
   * outside the default BG1 bank. Changing a donor must invalidate without
   * mutating native VRAM/palette or reusing the old immutable geometry. */
  static const char *const faces[] = {"front-art", "left-art", "right-art", "bottom-art"};
  for (unsigned face = 0; face < sizeof(faces) / sizeof(*faces); ++face) {
    for (unsigned bank = 0; bank < 2; ++bank) {
      char line[160];
      const unsigned ch = bank ? 0x200 : 0x1ff, address = bank ? 0x3000 : ch * 16;
      snprintf(line, sizeof(line),
          "voxel-cell = cell:0,0 width:8 %s:1,%04X,%04X,%04X,%04X,0,0,16",
          faces[face], ch, ch, ch, ch);
      CHECK(DioramaLayerOrder_ParseLine(&terrain, line, NULL));
      revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == revision);
      ppu->vram[address] ^= 1;
      next = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
      CHECK(next != revision);
      ppu->vram[address] ^= 1;
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) != next);
    }
  }

  size_t offset = 0, bytes = 0;
  if (ActionVoxel_AnimationMatches(scene, scene->characters, &offset, &bytes) && bytes) {
    uint8_t characters[kActionRoomSceneCharacterBytes];
    CHECK(ActionRoomScene_BuildCharacters(scene, 0, 0, characters, sizeof(characters)));
    for (size_t i = offset; i < offset + bytes; i += 2)
      ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
    char line[160];
    const unsigned word = (unsigned)(offset / 32);
    snprintf(line, sizeof(line),
        "voxel-cell = cell:0,0 width:8 backing:fill top-art:0,%04X,%04X,%04X,%04X,0,0,16",
        word, word, word, word);
    CHECK(DioramaLayerOrder_ParseLine(&terrain, line, NULL));
    revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
    bool changed = false;
    for (unsigned phase = 1; phase < ActionRoomScene_CharacterAnimationPhaseCount(scene); ++phase) {
      CHECK(ActionRoomScene_BuildCharacters(scene, 0, phase, characters, sizeof(characters)));
      if (!memcmp(characters + offset, scene->characters + offset, bytes)) continue;
      for (size_t i = offset; i < offset + bytes; i += 2)
        ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
      next = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
      CHECK(next != revision);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == next);
      for (size_t i = offset; i < offset + bytes; i += 2)
        ppu->vram[i / 2] = scene->characters[i] | (scene->characters[i + 1] << 8);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == revision);
      for (size_t i = offset; i < offset + bytes; i += 2)
        ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == next);
      changed = true;
      break;
    }
    CHECK(changed); /* Owned face pixels must not borrow a canonical phase. */

    /* A later broad reset hides the earlier donor without deleting its undo
     * history. An out-of-room donor is also inactive. Neither may disable the
     * whole-room native-animation cache on subsequent ordinary frames. */
    CHECK(DioramaLayerOrder_ParseLine(&terrain,
        "voxel-cell = cell:0,0 size:2,2 auto:1", NULL));
    snprintf(line, sizeof(line),
        "voxel-cell = cell:511,511 front-art:0,%04X,%04X,%04X,%04X,0,0,16",
        word, word, word, word);
    CHECK(DioramaLayerOrder_ParseLine(&terrain, line, NULL));
    CHECK(terrain.voxel.cell_count == 3);
    revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
    for (unsigned phase = 0; phase < ActionRoomScene_CharacterAnimationPhaseCount(scene); ++phase) {
      CHECK(ActionRoomScene_BuildCharacters(scene, 0, phase, characters, sizeof(characters)));
      for (size_t i = offset; i < offset + bytes; i += 2)
        ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) == revision);
    }
    /* Moving the original single-cell edit after the reset makes its donor
     * active again; exact artwork invalidation must resume. */
    snprintf(line, sizeof(line),
        "voxel-cell = cell:0,0 width:8 top-art:0,%04X,%04X,%04X,%04X,0,0,16",
        word, word, word, word);
    CHECK(DioramaLayerOrder_ParseLine(&terrain, line, NULL));
    CHECK(ActionRoomScene_BuildCharacters(scene, 0, 0, characters, sizeof(characters)));
    for (size_t i = offset; i < offset + bytes; i += 2)
      ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
    revision = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
    changed = false;
    for (unsigned phase = 1; phase < ActionRoomScene_CharacterAnimationPhaseCount(scene); ++phase) {
      CHECK(ActionRoomScene_BuildCharacters(scene, 0, phase, characters, sizeof(characters)));
      if (!memcmp(characters + offset, scene->characters + offset, bytes)) continue;
      for (size_t i = offset; i < offset + bytes; i += 2)
        ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain) != revision);
      changed = true;
      break;
    }
    CHECK(changed);
    /* Show-all resets and a pure Front hide keep native live artwork. They
     * must mask earlier authored donors without treating the retained native
     * pixels as baked art, even when the selected cell itself is animated. */
    int animated_x=-1,animated_y=-1;
    const unsigned width = ActionRoomScene_TileWidth(scene, 1),
                   height = ActionRoomScene_TileHeight(scene, 1);
    for(unsigned y=0;y<height && animated_x<0;++y)for(unsigned x=0;x<width;++x) {
        uint16_t native;
        CHECK(ActionRoomScene_LookupTile(scene, 1, x, y, &native, NULL));
        const size_t at = (native & 1023u) * 32;
        if (at >= offset && at < offset + bytes) {
          animated_x = x / 2;
          animated_y = y / 2;
          break;
        }
    }
    CHECK(animated_x>=0);
    DioramaLayerOrder_ClearRoom(&terrain);
    terrain.used = true;
    terrain.map_group = group;
    terrain.map_number = room;
    snprintf(line,sizeof(line),
        "voxel-cell = cell:%d,%d size:2,2 top-art:0,%04X,%04X,%04X,%04X,0,0,16",
        animated_x,animated_y,word,word,word,word);
    CHECK(DioramaLayerOrder_ParseLine(&terrain,line,NULL));
    const char *visibility[]={"all","back+top+bottom+left+right"};
    for(unsigned kind=0;kind<2;++kind) {
      snprintf(line,sizeof(line),"voxel-cell = cell:%d,%d size:3,3 faces:%s",
          animated_x,animated_y,visibility[kind]);
      CHECK(DioramaLayerOrder_ParseLine(&terrain,line,NULL));
      CHECK(ActionVoxel_AnimationIsPresentationOnly(scene,scene,&terrain,NULL,0));
      revision=PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain);
      for(unsigned phase=0;phase<ActionRoomScene_CharacterAnimationPhaseCount(scene);++phase) {
        CHECK(ActionRoomScene_BuildCharacters(scene,0,phase,characters,sizeof(characters)));
        for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
        CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,room,&terrain)==revision);
      }
    }
    /* Adding backing ownership to the same Front-hidden record makes its
     * pixels authored again; do not overgeneralize the native-only shortcut. */
    terrain.voxel.cells[terrain.voxel.cell_count-1].fields|=kDioramaVoxelCell_Backing;
    terrain.voxel.cells[terrain.voxel.cell_count-1].backing=kDioramaVoxelBacking_Fill;
    CHECK(!ActionVoxel_AnimationIsPresentationOnly(scene,scene,&terrain,NULL,0));
  }
  next = PrepareVoxelWithoutChangingNativeArt(ppu, group, room, &terrain);
  CHECK(PrepareVoxelWithoutChangingNativeArt(ppu, group, room, NULL) != next);
  DioramaLayerOrder_ClearRoom(&terrain);
  ActRaiserActionBg_PrepareVoxel(false, NULL);
  fprintf(stderr,
          "[voxel-author-cache] %02x:%02x: edits, donor banks and animation invalidation passed\n",
          group, room);
}

/* Optional stock-ROM integration oracle. The normal CTest run stays ROM-free. */
#include "actraiser_jungle_water_cache.inc"
static void TestWarmVoxelAnimation(Ppu *ppu, const ActionRoomScene *scene) {
  ActionVoxelAnimation animation;
  CHECK(ActionVoxel_DescribeAnimation(scene, &animation));
  CHECK(animation.phases <= kActionVoxelCachedPhases);
  if (animation.phases > kActionVoxelCachedPhases) return;
  const ActionVoxelGeometry *cached[kActionVoxelCachedPhases] = {0};
  uint8_t characters[kActionRoomSceneCharacterBytes];
  const ActRaiserActionBgDiagnostics *diagnostics = ActRaiserActionBg_GetDiagnostics();
  const uint64_t plans = diagnostics->voxel_character_plan_builds;
  unsigned revisions = 0;
  for (unsigned cycle = 0; cycle < 2; ++cycle) {
    const uint64_t builds = diagnostics->voxel_geometry_build_attempts;
    for (unsigned phase = 0; phase < animation.phases; ++phase) {
      CHECK(ActionRoomScene_BuildCharacters(scene, 0, phase, characters, sizeof(characters)));
      for (size_t i = animation.offset; i < animation.offset + animation.bytes; i += 2)
        ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
      ActRaiserActionBg_PrepareVoxel(true, NULL);
      const ActionVoxelGeometry *actual = ActRaiserActionBg_VoxelGeometry(scene->group, scene->map);
      CHECK(actual);
      if (!cycle) {
        bool first = true;
        for (unsigned earlier = 0; earlier < phase; ++earlier) first &= cached[earlier] != actual;
        revisions += first;
        cached[phase] = ActionVoxel_Retain(actual);
      } else {
        CHECK(actual == cached[phase]);
      }
      for (size_t i = animation.offset; i < animation.offset + animation.bytes; i += 2)
        CHECK(ppu->vram[i / 2] == (characters[i] | (characters[i + 1] << 8)));
    }
    if (cycle) CHECK(diagnostics->voxel_geometry_build_attempts == builds);
  }
  CHECK(diagnostics->voxel_character_plan_builds == plans);
  for (unsigned phase = 0; phase < animation.phases; ++phase) ActionVoxel_Release(cached[phase]);
  fprintf(stderr, "[voxel-animation-audit] %02x:%02x terrain=%u phases=%u geometry=%u\n",
      scene->group, scene->map, voxel_terrain, animation.phases, revisions);
}

static bool room_worker_audit;

static bool CountRoomBuild(void *context) {
  ++*(unsigned *)context;
  return true;
}

static void TestChangingRoomWorkerInputs(Ppu *ppu, unsigned group, unsigned room) {
  unsigned jobs = 0;
  ActRaiserActionBg_SetVoxelPrebuildWake(CountRoomBuild, &jobs);
  const uint16_t color = ppu->cgram[1];
  for (unsigned frame = 0; frame < 8; ++frame) {
    ppu->cgram[1] = color ^ (frame & 1);
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    /* The worker produces the preceding palette. From frame two on, both
     * completed variants must be available to match the current palette. */
    CHECK(!!ActRaiserActionBg_VoxelGeometry(group, room) == (frame >= 2));
    ActRaiserActionBg_BuildVoxelPrebuild();
  }
  CHECK(jobs == 2);
  const ActRaiserActionBgDiagnostics *diagnostics = ActRaiserActionBg_GetDiagnostics();
  const uint64_t builds = diagnostics->voxel_geometry_build_attempts;
  for (unsigned frame = 0; frame < 8; ++frame) {
    ppu->cgram[1] = color ^ (32u + (frame & 1));
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    CHECK(ActRaiserActionBg_VoxelGeometry(group, room));
    CHECK(diagnostics->voxel_geometry_build_attempts == builds + (frame == 0 ? 1 : 2));
  }
  CHECK(jobs == 2);
  ActRaiserActionBg_PrepareVoxel(false, NULL);
  /* Unrepeatable live inputs must still publish eventually. */
  bool published = false;
  for (unsigned frame = 0; frame < 12 && !published; ++frame) {
    ppu->cgram[1] = color ^ (frame + 2);
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    published = ActRaiserActionBg_VoxelGeometry(group, room) != NULL;
    ActRaiserActionBg_BuildVoxelPrebuild();
  }
  CHECK(published);
  ActRaiserActionBg_SetVoxelPrebuildWake(NULL, NULL);
}

static void TestLiveVoxelPublication(const char *path, uint8_t group, uint8_t map_number) {
  if (animation_audit && !ActionVoxel_Room(group, map_number)) return;
  FILE *file = fopen(path, "rb");
  CHECK(file);
  if (!file) return;
  CHECK(!fseek(file, 0, SEEK_END));
  const long size = ftell(file);
  rewind(file);
  uint8_t *rom = size > 0 ? malloc((size_t)size) : NULL;
  CHECK(rom);
  if (!rom) {
    fclose(file);
    return;
  }
  CHECK(fread(rom, 1, (size_t)size, file) == (size_t)size);
  fclose(file);
  ActionRoomScene *scene = calloc(1, sizeof(*scene));
  Ppu *ppu = calloc(1, sizeof(*ppu));
  CHECK(scene && ppu);
  if (!scene || !ppu) {
    free(scene);
    free(ppu);
    free(rom);
    return;
  }
  const bool loaded = ActionRoomScene_Load(scene,rom,(size_t)size,group,map_number);
  if (animation_audit && (!loaded || !ActionRoomScene_HasCharacterAnimation(scene))) {
    free(ppu);
    free(scene);
    free(rom);
    return;
  }
  CHECK(loaded);
  fprintf(stderr,"[voxel-publication] %02x:%02x terrain=%u\n",group,map_number,voxel_terrain);
  CHECK(ActionRoomTerrain_Project(scene,voxel_terrain));
  ActionRoomSceneFrameState frame;
  const ActionRoomSceneFrameRequest request={.animation_phase=-1,.page_phase=-1};
  CHECK(ActionRoomScene_BuildFrameState(scene,&request,&frame));
  memset(g_ram, 0, sizeof(g_ram));
  g_ram[kActRaiserWram_MapGroup] = group;
  g_ram[kActRaiserWram_CurrentMap] = map_number;
  ppu->bgmode = 1;
  ppu->inidisp = 15;
  ppu->screenEnabled[0] = 3;
  for(unsigned layer=0;layer<2;++layer) {
    CHECK(ActRaiserActionBg_StageRoomSceneLayer(g_ram,sizeof(g_ram),scene,layer+1));
    const unsigned offset=layer*kActRaiserBgLayerStateStride;
    Write16(g_ram, kActRaiserWram_BgMapPage + offset,
            layer ? kActRaiserWram_Bg2Map : kActRaiserWram_Bg1Map);
    Write16(g_ram, kActRaiserWram_BgMetatileTable + offset,
            layer ? kActRaiserWram_Bg2MetatileDefinitions : kActRaiserWram_Bg1MetatileDefinitions);
    Write16(g_ram,kActRaiserWram_BgWordMask+offset,kActionRoomSceneTileWordMask);
    g_ram[kActRaiserWram_BgAttributes + offset] =
        (uint8_t)(ActionRoomScene_BgAttributes(scene, layer + 1) >> 8);
    ppu->bgXsc[layer]=frame.bgsc[layer];
    Write16(g_ram,kActRaiserWram_BgTilemapBase+offset,(frame.bgsc[layer]&0xfcu)<<8);
    ActionBgWorld *world = ActionBgWorld_Create();
    CHECK(world);
    ActRaiserActionBgLayerSnapshot snapshot;
    CHECK(ActRaiserActionBg_CaptureLayer(g_ram,sizeof(g_ram),layer,ppu->bgXsc[layer],&snapshot));
    CHECK(ActionBgWorld_Update(world, &snapshot.decode));
    PopulateNativeRing(world, &snapshot, ppu->vram);
    ActionBgWorld_Destroy(world);
  }
  for (unsigned i = 0; i < sizeof(scene->characters) / 2; ++i)
    ppu->vram[i] = scene->characters[i * 2] | (scene->characters[i * 2 + 1] << 8);
  for(unsigned i=0;i<128;++i)ppu->cgram[i]=scene->palette[i*2]|(scene->palette[i*2+1]<<8);
  CHECK(ActRaiserActionBg_InitRoomScenes(rom,(size_t)size));
  ActRaiserActionBg_BeginRoomVariants(voxel_terrain,0,(ArRegionalMediaBytes){0});
  BindFakePpu(ppu);
  if (room_worker_audit) {
    TestChangingRoomWorkerInputs(ppu, group, map_number);
    goto cleanup;
  }
  ActRaiserActionBg_PrepareVoxel(true,NULL);
  const ActionVoxelGeometry *closed =
      ActionVoxel_Retain(ActRaiserActionBg_VoxelGeometry(group, map_number));
  CHECK(closed);
  if (animation_audit) {
    if (closed) TestWarmVoxelAnimation(ppu, scene);
    ActionVoxel_Release(closed);
    goto cleanup;
  }
  if(closed && group==5 && map_number<=3) {
    TestJungleWaterColorCache(ppu,scene);
    ActionVoxel_Release(closed);
    closed=ActionVoxel_Retain(ActRaiserActionBg_VoxelGeometry(group,map_number));
  }
  if (closed && (group==6 || group==7)) {
    /* New level profiles use the same immutable live publication contract.
     * Completion reuses 07:01 but owns its presentation independently. */
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    CHECK(ActRaiserActionBg_VoxelGeometry(group,map_number)==closed);
    if(group==6 && map_number==5)TestLivePresentationAnimation(ppu,scene,closed);
    if (group==7 && map_number==1) {
      /* The hub's upper BG2 matte is authored away when its faces move to
       * the skybox. Voxel owns BG1 hardware priority, but must preserve that
       * independent BG2 scene split instead of exposing an opaque rectangle. */
      DioramaRoomOverride hub={.used=true,.map_group=7,.map_number=1};
      CHECK(DioramaLayerOrder_ParseLine(&hub,
          "bg1-stamp = cell:-1,0 metatile:00 words:2001,2001,2001,2001 bands:0,0,0,0",NULL));
      CHECK(DioramaLayerOrder_ParseLine(&hub,
          "bg2-stamp = cell:-1,0 metatile:00 words:0DAF,0DAF,0DAF,0DAF bands:0,0,0,0",NULL));
      ActionBgPlan plan;
      ActionBgPresentationPolicy policy;
      CHECK(ActRaiserActionBg_BuildPlan(g_ram,sizeof(g_ram),ppu,true,&plan,&policy));
      (void)ActRaiserActionBg_BindPlanWithVirtualLayers(g_ram,sizeof(g_ram),&plan,&hub,ppu);
      CHECK(ActRaiserActionBg_BindCaptureTiles(3,3));
      for(unsigned bg=0;bg<2;++bg) {
        const SrPpuCaptureTileBinding *binding=&ppu->captureTiles[bg];
        CHECK(binding->lookup);
        if(binding->lookup) {
          SrPpuCaptureTile tile={0};
          CHECK(binding->lookup(binding->user_data,-2,0,&tile));
          CHECK(tile.band==(bg?0:2));
        }
      }
      (void)ActRaiserActionBg_BindPlanWithVirtualLayers(g_ram,sizeof(g_ram),&plan,NULL,ppu);
      DioramaLayerOrder_ClearRoom(&hub);
      g_ram[kActRaiserWram_DeathHeimProgress]=kActRaiserDeathHeimProgress_FinalBossBeaten;
      ActRaiserActionBg_PrepareVoxel(true,NULL);
      CHECK(ActRaiserActionBg_VoxelGeometry(group,map_number)==closed);
      ppu->bgXsc[0] = 0x64;
      ppu->bgXsc[1] = 0x74;
      ActRaiserActionBg_PrepareVoxel(true,NULL);
      CHECK(!ActRaiserActionBg_VoxelGeometry(group,map_number));
      CHECK(ActionVoxel_Active(closed,group,map_number));
      ppu->bgXsc[0] = frame.bgsc[0];
      ppu->bgXsc[1] = frame.bgsc[1];
      g_ram[kActRaiserWram_DeathHeimProgress]=0;
      ActRaiserActionBg_PrepareVoxel(true,NULL);
      CHECK(ActRaiserActionBg_VoxelGeometry(group,map_number));
    }
    ActRaiserActionBg_PrepareVoxel(false,NULL);
    CHECK(!ActRaiserActionBg_VoxelGeometry(group,map_number));
    CHECK(ActionVoxel_Active(closed,group,map_number));
    ActionVoxel_Release(closed);
  }
  if(closed && group==4) {
    CHECK(ActionVoxel_Profile(closed)==kActionVoxelProfile_AitosCaverns);
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) == closed);
    if(map_number<7) {
      size_t offset, bytes;
      CHECK(ActionVoxel_AnimationMatches(scene, scene->characters, &offset, &bytes));
      uint8_t characters[kActionRoomSceneCharacterBytes];
      for(unsigned phase=0;phase<ActionRoomScene_CharacterAnimationPhaseCount(scene);++phase) {
        CHECK(ActionRoomScene_BuildCharacters(scene,0,phase,characters,sizeof(characters)));
        for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
        ActRaiserActionBg_PrepareVoxel(true,NULL);
        if(ActRaiserActionBg_VoxelGeometry(group,map_number)!=closed)
          fprintf(stderr,"Aitos native cache changed: room=%u phase=%u\n",map_number,phase);
        CHECK(ActRaiserActionBg_VoxelGeometry(group,map_number)==closed);
        for (size_t i = offset; i < offset + bytes; i += 2)
          CHECK(ppu->vram[i / 2] == (characters[i] | (characters[i + 1] << 8)));
      }
      ppu->vram[offset / 2] ^= 0xff;
      ActRaiserActionBg_PrepareVoxel(true, NULL);
      const ActionVoxelGeometry *edited =
          ActionVoxel_Retain(ActRaiserActionBg_VoxelGeometry(group, map_number));
      CHECK(edited && edited!=closed);
      ppu->vram[offset / 2] ^= 0xff;
      ActRaiserActionBg_PrepareVoxel(true, NULL);
      CHECK(ActRaiserActionBg_VoxelGeometry(group,map_number)!=edited);
      ActionVoxel_Release(edited);
    }
    ActRaiserActionBg_PrepareVoxel(false, NULL);
    CHECK(!ActRaiserActionBg_VoxelGeometry(group, map_number));
    ActionVoxel_Release(closed);
  }
  if(closed && group==3 && map_number<=2) {
    TestLivePresentationAnimation(ppu,scene,closed);
    ActionVoxel_Release(closed);
  }
  if(closed && ((group==3 && map_number>=3) || group==5)) {
    size_t offset,bytes;
    CHECK(ActionVoxel_AnimationMatches(scene,scene->characters,&offset,&bytes));
    uint8_t characters[kActionRoomSceneCharacterBytes];
    for(unsigned phase=0;phase<ActionRoomScene_CharacterAnimationPhaseCount(scene);++phase) {
      CHECK(ActionRoomScene_BuildCharacters(scene,0,phase,characters,sizeof(characters)));
      for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
      ActRaiserActionBg_PrepareVoxel(true,NULL);
      CHECK(ActRaiserActionBg_VoxelGeometry(group,map_number)==closed);
      for(size_t i=offset;i<offset+bytes;i+=2)
        CHECK(ppu->vram[i/2]==(characters[i]|(characters[i+1]<<8)));
    }
    /* Unrecognized bytes must invalidate, then a restored native frame must
     * re-establish the proof. Neither step changes the queued old geometry. */
    ppu->vram[offset/2]^=0xff;
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    const ActionVoxelGeometry *edited =
        ActionVoxel_Retain(ActRaiserActionBg_VoxelGeometry(group, map_number));
    CHECK(edited && edited!=closed);
    ppu->vram[offset/2]^=0xff;
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    const ActionVoxelGeometry *restored=ActRaiserActionBg_VoxelGeometry(group,map_number);
    CHECK(restored && restored!=edited);
    uint64_t revision=ActionVoxel_Revision(restored);
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    CHECK(ActionVoxel_Revision(ActRaiserActionBg_VoxelGeometry(group,map_number))==revision);
    ppu->cgram[1]^=1;
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    CHECK(ActionVoxel_Revision(ActRaiserActionBg_VoxelGeometry(group,map_number))!=revision);
    if(group==5 && map_number<=3) {
      /* Jungle waves live in BG2 CHR100+, outside the native BG1 word mask.
       * A real authored BG1 stamp can reference them; it must not reuse the
       * water-only phase proof or freeze that newly owned front source. */
      static DioramaRoomOverride animated;
      memset(&animated, 0, sizeof(animated));
      CHECK(DioramaLayerOrder_ParseLine(&animated,
          "bg1-stamp = cell:0,0 metatile:00 words:0100,0100,0100,0100 bands:1,1,1,1",NULL));
      revision=PrepareVoxelWithoutChangingNativeArt(ppu,group,map_number,&animated);
      CHECK(ActionRoomScene_BuildCharacters(scene,0,1,characters,sizeof(characters)));
      for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
      CHECK(PrepareVoxelWithoutChangingNativeArt(ppu,group,map_number,&animated)!=revision);
      DioramaLayerOrder_ClearRoom(&animated);
    } else {
    /* A native collision change on a flame definition makes it structural.
     * Every subsequent changed phase must rebuild until that input is fixed. */
    g_ram[kActRaiserWram_Bg1MetatileDefinitions]=offset/32;
    g_ram[kActRaiserWram_Bg1MetatileDefinitions+1]=2;
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    revision=ActionVoxel_Revision(ActRaiserActionBg_VoxelGeometry(group,map_number));
    CHECK(ActionRoomScene_BuildCharacters(scene,0,1,characters,sizeof(characters)));
    for(size_t i=offset;i<offset+bytes;i+=2)ppu->vram[i/2]=characters[i]|(characters[i+1]<<8);
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    CHECK(ActionVoxel_Revision(ActRaiserActionBg_VoxelGeometry(group,map_number))!=revision);
    }
    ActionVoxel_Release(edited);
    ActionVoxel_Release(closed);
  }
  if(closed && group==2 && (map_number==3 || map_number==5)) {
    TestLiveCastleAnimation(ppu, scene, closed);
    ActionVoxel_Release(closed);
  }
  if(closed && group==2 && map_number==8) {
    unsigned before;
    const VoxelGate *gates = ActionVoxel_Gates(closed, &before);
    CHECK(before == 1);
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) == closed);
    ppu->vram[0x1000]^=1; /* BG2 animation is not geometry input. */
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) == closed);
    unsigned blank=256;
    for (unsigned ch = 0; ch < 256; ++ch) {
      unsigned bits = 0;
      for (unsigned i = 0; i < 32; ++i)
        bits |= scene->characters[ch * 32 + i];
      if (!bits) {
        blank = ch;
        break;
      }
    }
    CHECK(blank<256);
    size_t gate_address=0;
    for(unsigned i=0;i<before;++i)for(int y=gates[i].y/8;y<(gates[i].y+gates[i].height)/8;++y) {
        size_t at;
        CHECK(ActRaiserActionBg_RingAddress((frame.bgsc[0] & 0xfcu) << 8, gates[i].x / 8, y,
                                            kVramWords, &at));
        ppu->vram[at] = (ppu->vram[at] & 0xfc00u) | blank;
        gate_address = at;
    }
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    const ActionVoxelGeometry *open = ActRaiserActionBg_VoxelGeometry(group, map_number);
    CHECK(open && open != closed);
    unsigned count;
    ActionVoxel_Gates(open, &count);
    CHECK(count == 0);
    ActionVoxel_Gates(closed, &count);
    CHECK(count == before); /* queued old frame stays closed */
    ActionBgPlan plan;
    ActionBgPresentationPolicy policy;
    CHECK(ActRaiserActionBg_BuildPlan(g_ram,sizeof(g_ram),ppu,true,&plan,&policy));
    CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(g_ram,sizeof(g_ram),&plan,NULL,ppu)&1);
    const PpuVirtualTilemapBinding *binding=&ppu->virtualTilemap[0];
    uint16_t word = 0;
    CHECK(binding->lookup);
    if (binding->lookup)
      CHECK(binding->lookup(binding->context, gates[0].x / 8,
                            (gates[0].y + gates[0].height) / 8 - 1, &word));
    CHECK(word==ppu->vram[gate_address]);
    const ActionVoxelGeometry *display=ActionVoxel_Retain(open);
    ActRaiserActionBg_PrepareVoxel(false, NULL);
    CHECK(!ActRaiserActionBg_VoxelGeometry(group, map_number));
    ActionVoxel_Gates(display, &count);
    CHECK(count == 0);
    ActionVoxel_Release(display);
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number));
    ppu->inidisp = 0x80;
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    CHECK(!ActRaiserActionBg_VoxelGeometry(group, map_number));
    ActionVoxel_Release(closed);
  }
  if(closed && group==1) {
    /* Automatic masks bind without any editor overrides and preserve native
     * priority. Disabling Voxel must clear the capture binding. */
    ActionBgPlan cutout_plan;
    ActionBgPresentationPolicy cutout_policy;
    CHECK(ActRaiserActionBg_BuildPlan(g_ram,sizeof(g_ram),ppu,true,&cutout_plan,&cutout_policy));
    CHECK(ActRaiserActionBg_BindPlanWithVirtualLayers(g_ram,sizeof(g_ram),&cutout_plan,NULL,ppu)&1);
    CHECK(ActRaiserActionBg_BindCaptureTiles(3,0));
    CHECK(ActRaiserActionBg_CaptureTilesBound(0));
    const SrPpuCaptureTileBinding *binding=&ppu->captureTiles[0];
    CHECK(binding->lookup);
    if(binding->lookup) {
      SrPpuCaptureTile tile={0};
      CHECK(binding->lookup(binding->user_data,40,47,&tile));
      CHECK(tile.transparent_rows[7]==0xff && !tile.black_rows[7]);
      CHECK(tile.band==1 && !tile.flags);
    }
    ActRaiserActionBg_PrepareVoxel(false,NULL);
    CHECK(ActRaiserActionBg_BindCaptureTiles(3,0));
    CHECK(!ActRaiserActionBg_CaptureTilesBound(0) && !ppu->captureTiles[0].lookup);
    uint8_t retained_rows[8]={0};
    CHECK(ActionVoxel_CutoutRows(closed,40,47,retained_rows) && retained_rows[7]==0xff);
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    ActionVoxel_Release(closed);
    closed = ActionVoxel_Retain(ActRaiserActionBg_VoxelGeometry(group, map_number));
    CHECK(closed);
    unsigned count;
    ActionVoxel_WaterSurfaces(closed, &count);
    CHECK(count == 3);
    ActRaiserActionBg_PrepareVoxel(true, NULL);
    CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) == closed);
    size_t offset = 0, bytes = 0;
    CHECK(ActionVoxel_AnimationMatches(scene, scene->characters, &offset, &bytes));
    CHECK(ActionRoomScene_CharacterAnimationPhaseCount(scene) == 4);
    uint8_t characters[kActionRoomSceneCharacterBytes];
    for (unsigned phase = 0; phase < 4 && bytes; ++phase) {
      CHECK(ActionRoomScene_BuildCharacters(scene, 0, phase, characters, sizeof(characters)));
      for (size_t i = offset; i < offset + bytes; i += 2)
        ppu->vram[i / 2] = characters[i] | (characters[i + 1] << 8);
      ActRaiserActionBg_PrepareVoxel(true, NULL);
      CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) == closed);
    }
    /* An edited upload outside the exact ROM phases still invalidates the
     * proof. Restoring a known phase must allow subsequent reuse again. */
    if (bytes) {
      ppu->vram[offset / 2] ^= 1;
      ActRaiserActionBg_PrepareVoxel(true, NULL);
      CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) != closed);
      ppu->vram[offset / 2] ^= 1;
      ActRaiserActionBg_PrepareVoxel(true, NULL);
      const ActionVoxelGeometry *restored = ActionVoxel_Retain(
          ActRaiserActionBg_VoxelGeometry(group, map_number));
      CHECK(restored);
      for (size_t i = offset; i < offset + bytes; i += 2)
        ppu->vram[i / 2] = scene->characters[i] | (scene->characters[i + 1] << 8);
      ActRaiserActionBg_PrepareVoxel(true, NULL);
      CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) == restored);
      ActionVoxel_Release(closed);
      closed = restored;
    }
    const unsigned cell=(19/16*scene->bg[1].pages_wide+70/16)*256+(19%16)*16+70%16;
    g_ram[kActRaiserWram_Bg2Map+cell]=0;
    ActRaiserActionBg_PrepareVoxel(true,NULL);
    const ActionVoxelGeometry *split =
        ActionVoxel_Retain(ActRaiserActionBg_VoxelGeometry(group, map_number));
    CHECK(split && split != closed);
    ActionVoxel_WaterSurfaces(split, &count);
    CHECK(count == 4);
    ActionVoxel_WaterSurfaces(closed, &count);
    CHECK(count == 3); /* Old queued frame retains all pools. */
    DioramaRoomOverride *room = calloc(1, sizeof(*room));
    CHECK(room);
    if(room) {
      room->pixel_layers[1].count=1;
      DioramaPixelEdit *edit=&room->pixel_layers[1].edits[0];
      *edit=(DioramaPixelEdit){.by_cell=true,.x=69,.y=19};
      for(unsigned i=0;i<16;++i)edit->transparent[i]=0xffff;
      ActRaiserActionBg_PrepareVoxel(true,room);
      const ActionVoxelGeometry *masked = ActRaiserActionBg_VoxelGeometry(group, map_number);
      CHECK(masked && masked != split);
      const VoxelWaterSurface *water = ActionVoxel_WaterSurfaces(masked, &count);
      unsigned width = 0;
      for(unsigned i=0;i<count;++i)width+=water[i].width;
      CHECK(width==1280); /* Native and authored edits each remove one 16px pool cell. */
      ActRaiserActionBg_PrepareVoxel(true, room);
      CHECK(ActRaiserActionBg_VoxelGeometry(group, map_number) == masked);
      free(room);
    }
    ActRaiserActionBg_PrepareVoxel(false, NULL);
    CHECK(!ActRaiserActionBg_VoxelGeometry(group, map_number));
    ActionVoxel_WaterSurfaces(split, &count);
    CHECK(count == 4);
    ActionVoxel_Release(split);
    ActionVoxel_Release(closed);
  }
  if (group == 3 && map_number == 1) TestLiveVoxelAuthoringCache(ppu, scene);
cleanup:
  ActRaiserActionBg_Shutdown();
  BindFakePpu(NULL);
  free(ppu);
  free(scene);
  free(rom);
}

int main(int argc, char **argv) {
  TestNativePixelEditScrollAndPolicy();
  TestDeathHeimNativeCaptureEdits();
  TestDeathHeimExtensionRowPolicy();
  TestDeathHeimRematchCaptureEdits();
  TestCapture();
  TestVerticalMargins();
  TestAuthoredVerticalCapture();
  TestAuthoredHorizontalExtent();
  TestRingAndComparison();
  TestImmutableRoomSceneComparison();
  TestImmutableRoomSceneFrameComparison();
  TestFramePlanCapture();
  TestPlanExtentProjection();
  TestFramePlanBinding();
  TestObserverDoesNotRepublishProviderWorld();
  TestVirtualLayerClassificationBinding();
  TestMarahnaCyclicBackdropBinding();
  if (argc == 2) {
    TestLiveVoxelPublication(argv[1],2,8);
    TestLiveVoxelPublication(argv[1],1,2);
    for(unsigned room=1;room<=6;++room)TestLiveVoxelPublication(argv[1],3,room);
    for(unsigned room=4;room<=7;++room)TestLiveVoxelPublication(argv[1],4,room);
    for(unsigned room=4;room<=8;++room)TestLiveVoxelPublication(argv[1],5,room);
  }
  if(argc==3 && !strcmp(argv[2],"--voxel-edits"))
    TestLiveVoxelPublication(argv[1],3,1);
  if(argc==3 && !strcmp(argv[2],"--desert-animation"))
    for(voxel_terrain=0;voxel_terrain<3;++voxel_terrain)
      for(unsigned room=1;room<=2;++room)TestLiveVoxelPublication(argv[1],3,room);
  if(argc==3 && !strcmp(argv[2],"--snow-animation"))
    for(voxel_terrain=0;voxel_terrain<3;++voxel_terrain)
      TestLiveVoxelPublication(argv[1],6,5);
  if(argc==3 && !strcmp(argv[2],"--jungle-water"))
    for(voxel_terrain=0;voxel_terrain<3;++voxel_terrain)
      for(unsigned room=1;room<=3;++room)TestLiveVoxelPublication(argv[1],5,room);
  if(argc==3 && !strcmp(argv[2],"--castle-animation"))
    for(voxel_terrain=0;voxel_terrain<3;++voxel_terrain) {
      TestLiveVoxelPublication(argv[1], 2, 3);
      TestLiveVoxelPublication(argv[1], 2, 5);
    }
  if (argc == 3 && !strcmp(argv[2], "--room-worker")) {
    room_worker_audit = true;
    TestLiveVoxelPublication(argv[1], 2, 8);
  }
  if (argc == 3 && !strcmp(argv[2], "--animation-cache")) {
    animation_audit = true;
    for (voxel_terrain = 0; voxel_terrain < kDioramaTerrainProfileCount; ++voxel_terrain)
      for (unsigned group = 1; group <= 7; ++group)
        for (unsigned room = 1; room <= 8; ++room) TestLiveVoxelPublication(argv[1], group, room);
  }
  /* Scene loading uses canonical US ROM offsets. Regional layouts follow
   * the same explicit terrain projection and publication setup as the game;
   * this synthetic PPU check is not a native gameplay traversal. */
  if (argc == 2 || (argc == 3 && !strcmp(argv[2],"--new-levels"))) {
    for(voxel_terrain=0;voxel_terrain<(argc==3?3:1);++voxel_terrain) {
    for(unsigned room=1;room<=8;++room)
      if (room!=6 && room!=7) TestLiveVoxelPublication(argv[1],6,room);
    for(unsigned room=1;room<=8;++room)TestLiveVoxelPublication(argv[1],7,room);
    }
  }
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("actraiser_action_bg: OK\n");
  return 0;
}
