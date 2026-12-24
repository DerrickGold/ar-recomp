#include "action/action_effect_capture.h"
#include "app/runtime_log.h"
#include "action/action_voxel.h"
#include "action/action_trunk.h"
#include "diorama/diorama_trunk_guard.h"
#include "diorama/diorama_camera_policy.h"
#include "diorama/diorama_layer_manifest.h"
/* ActRaiser diorama capture: prepares the diorama's captures each frame: HUD
 * and priority-band bindings, the OBJ apron, scene masks, and the town and
 * skybox views.
 * Phase: game (frame transaction). */
#include "actraiser/enhancements/actraiser_enhancements_internal.h"
#include "actraiser/actraiser_room_profiles.h"
#include "dev/host_dev_tools.h"
#include "dev/action_object_snapshot_capture.h"
#include "diorama/diorama.h"
#include "diorama/diorama_capture.h"
#include "diorama/diorama_capture_hdma.h"
#include "sim/sim3d/sim3d_textures.h"
#include "host/host_frame_surfaces.h"
#include "action/action_effect_manifest.h"
#include "actraiser/actraiser_sprite_ownership.h"

#include <math.h>

static uint8_t s_bg_apron_mask;
static const ActionReceiverLighting *s_receiver_lighting;
static bool s_projected_receivers;
bool ActRaiser_DioramaReceiverAttributes(void) { return s_projected_receivers; }
static ActRaiserSpriteOwnership s_prop_attribute_owners;
static bool s_authoring_object_attributes;
bool ActRaiser_DioramaPropAttributes(void) { return s_prop_attribute_owners.valid; }
static DioramaBgSourceBounds s_bg2_source_bounds;
static bool s_track_bg2_source_bounds;

static bool IndependentSubscreenHdmaSafe(void) {
  const SnesRunnerApi *api=ActRaiser_RunnerApi();
  SrRunnerHandle *runner=ActRaiser_Runner();
  SrDmaStateSnapshot state={.struct_size=sizeof(state)};
  if(!runner || !api || api->struct_size<SNES_RUNNER_API_DMA_STATE_SIZE ||
      !(api->capabilities&SR_RUNNER_CAP_DMA_STATE) || !api->query_dma_state ||
      api->query_dma_state(runner,&state)!=SR_RESULT_OK ||
      state.channel_count!=SR_DMA_CHANNEL_COUNT)return false;
  const SrPpuFrameTransactionContext *frame=ActRaiser_PpuFrame();
  if(!frame || state.lifetime_generation!=frame->lifetime_generation)return false;
  for(unsigned i=0;i<SR_DMA_CHANNEL_COUNT;++i) {
    const SrDmaChannelState *channel=&state.channels[i];
    if((channel->flags&SR_DMA_CHANNEL_HDMA_ACTIVE) &&
        !DioramaCaptureHdma_ChannelSafe(channel->b_address,channel->mode))return false;
  }
  return true;
}

static SrPpuObjColorTransform ReceiverTransform(const float multiply[3],const float add[3]) {
  SrPpuObjColorTransform result;
  for(unsigned c=0;c<3;++c) {
    result.multiply[c]=(uint16_t)(multiply[c]*256+.5f);
    result.add[c]=(uint16_t)(add[c]*255+.5f);
  }
  return result;
}

uint8_t ActRaiser_DioramaBgApronMask(void) {
  return s_bg_apron_mask;
}

bool ActRaiser_DioramaNeedsBgApron(const DioramaRoomOverride *room,
    unsigned bg, bool pixel_edits, bool world_available) {
  if(g_settings.diorama_mode==kAction3D_Voxel && world_available &&
      ActionVoxel_BackgroundApron(ActionVoxel_ProfileForRoom(g_ram[kActRaiserWram_MapGroup],
          g_ram[kActRaiserWram_CurrentMap]),bg))return true;
  return DioramaCameraPolicy_NeedsBgApron(room, bg, pixel_edits,
      world_available && g_ws_active, Settings_ExtendedAspectX(), Settings_ExtendedAspectY());
}

bool ActRaiser_DioramaBoundsTrackingActive(void) {
  return s_track_bg2_source_bounds;
}

bool ActRaiser_DioramaBg2SourceBounds(int *x0, int *x1) {
  if (x0) *x0 = s_bg2_source_bounds.x0;
  if (x1) *x1 = s_bg2_source_bounds.x1;
  return s_bg2_source_bounds.valid;
}

void ActRaiser_DioramaSampleBg2Bounds(const SrPpuStateSnapshot *ppu,
                                      int screen_y) {
  if (!ActRaiser_DioramaBoundsTrackingActive() || !ppu ||
      (ppu->flags & SR_PPU_STATE_FORCED_BLANK)) return;
  if (s_track_bg2_source_bounds) {
    const ActionBgLayerPlan *layer = &ActRaiser_PendingActionBgPlan()->layer[1];
    int x0, x1;
    if (ActRaiserActionBg_HorizontalSourceBounds(
            1, ppu->backgrounds[1].h_scroll, &x0, &x1)) {
      /* A skybox must have usable texels across every captured live-world row.
       * Intersect raster-shifted bounds; synthetic bands keep their own span. */
      const unsigned mosaic_size = (ppu->mosaic_control & 2u)
          ? (ppu->mosaic_control >> 4) + 1u : 1u;
      DioramaBgSourceBounds_AddRow(
          &s_bg2_source_bounds, layer, screen_y, x0, x1, mosaic_size);
    }
  }
}

ActionApronGeometry ActRaiser_ObjApronGeometry(void) {
  ActionApronGeometry g = { g_ws_extra, 0 };
  /* The same condition host_display.c uses to pin the margin budget to
   * the ActRaiser 120-pixel display cap. Read from settings + geometry rather
   * than from a per-frame
   * diorama flag on purpose: the emitter runs during game logic, BEFORE
   * ActRaiserDrawPpuFrame sets g_diorama_frame_active, so a per-frame flag
   * would be one frame stale exactly when it matters. */
  if (g_settings.diorama_mode && g_ws_active)
    g.apron = SR_PPU_OBJ_APRON;
  return g;
}

/* Draw the apron part channel into the captured OBJ planes.
 *
 * Runs AFTER scanout, so the planes already hold this frame's in-window
 * sprites, and writes ONLY the two apron column bands. Never the display
 * window: those columns are scanout's, and writing them would both double-draw
 * a straddling part (with no z-test against the sprites it lost to) and break
 * the byte-identity gate this phase is judged on. The clip is structural --
 * PpuRasterizeParts takes the band as its `bounds` and crops to it.
 *
 * Ordering and band routing follow the hardware: OAM order decides who owns an
 * overlapping pixel via ONE shared z-test, and only the survivor's priority
 * decides which plane it lands on (see PpuWriteOverlayRenderLine's
 * priority-split resolve). So parts are drawn one at a time in list order and a
 * pixel already opaque in ANY of the four OBJ planes is left alone -- which is
 * exactly first-writer-wins across bands, with the planes themselves as the
 * claimed-set. That works because PpuClearOverlayRenderLine clears the full
 * bound pitch, apron included, every frame. */
void ActRaiser_DioramaApronFinish(const ActionApronGeometry *geom) {
  if (!geom || geom->apron <= 0 || !ActRaiser_PpuFrame() ||
      !ActionApron_Count())
    return;

  /* AR_APRONLOG=1: the channel's sizing verdict. peak/overflow answer "is
   * kActionApronMaxParts right?" without guessing, which is what the plan asks
   * for instead of assuming a capacity. */
  if (ActRaiser_DeveloperFlagEnabled(kActRaiserDeveloperFlag_ApronLog))
    RuntimeLog_Printf("[apron] gf=%u parts=%d peak=%d overflow=%d\n",
            ActRaiser_ReadWram16(kActRaiserWram_GameFrame),
            ActionApron_Count(), ActionApron_PeakCount(),
            ActionApron_Overflow());

  const int surface_width = ActionApron_SurfaceWidth(geom);
  if (surface_width > (int)SR_PPU_SURFACE_MAX_WIDTH)
    return;
  const SrPpuObjPart *parts = ActionApron_Parts();
  const ActionApronReceiver *receivers=ActionApron_Receivers();
  const int count = ActionApron_Count();
  const int rows = kActRaiserAuthenticHeight +
      g_ws_extra_top + g_ws_extra_bottom;

  /* Big enough for the largest SNES sprite (64x64). */
  static uint32_t scratch[64 * 64];

  int spans[2][2];
  ActionApron_LeftSpan(geom, &spans[0][0], &spans[0][1]);
  ActionApron_RightSpan(geom, &spans[1][0], &spans[1][1]);

  /* Resolved once, not per pixel: the claimed-set test below reads all four,
   * and re-deriving them inside the innermost loop made the plane mapping the
   * hottest thing in the pass. */
  uint32_t *planes[4];
  for (int p = 0; p < 4; p++)
    planes[p] = (uint32_t *)g_diorama_layer_pixels[
        DioramaPlaneForObjectPriority(p)];

  for (int i = 0; i < count; i++) {
    const SrPpuObjPart *part = &parts[i];
    const int priority = (part->tile_attr >> 12) & 3;
    uint32_t *plane = planes[priority];
    if (!plane)
      continue;
    const SrPpuOverlayCaptureState *obj_capture =
        ActRaiser_PpuCapture(SR_PPU_OVERLAY_OBJ);
    const bool color_math =
        obj_capture &&
        (obj_capture->flags & SR_PPU_OVERLAY_MARK_OBJ_COLOR_MATH) != 0u &&
        ActionApron_PartUsesColorMath(part->tile_attr);

    float multiply[3]={1,1,1},add[3]={0};
    const unsigned receiver=receivers[i].role==kActRaiserSprite_Player?kActionReceiver_Player:
        receivers[i].role==kActRaiserSprite_Enemy?kActionReceiver_Enemies:0;
    const bool tinted=receiver&&s_receiver_lighting&&!s_projected_receivers;
    if (tinted)
      ActionEffectReceivers_Sample(s_receiver_lighting, receiver, receivers[i].x, receivers[i].y,
                                   multiply, add);
    uint32_t attribute=ActionEffectReceivers_Attribute(s_receiver_lighting,
        receiver,receivers[i].x,receivers[i].y);
    unsigned owner_tag=s_authoring_object_attributes?
        ActRaiserSpriteOwnership_VisualTag(&s_prop_attribute_owners,receivers[i].owner):0;
    if (!owner_tag)
      owner_tag = ActRaiserSpriteOwnership_PropTag(&s_prop_attribute_owners, receivers[i].owner);
    if(owner_tag)attribute=(attribute&0xffffffu)|(owner_tag<<24);
    uint32_t *attributes=s_projected_receivers ? (uint32_t *)g_diorama_layer_pixels[
        kDioramaPlane_ObjAttributes0+priority] : NULL;
    const SrPpuObjColorTransform transform=ReceiverTransform(multiply,add);
    const unsigned brightness=255u*(ActRaiser_PpuFrame()->state.display_control&15u)/15u;

    for (int band = 0; band < 2; band++) {
      /* Intersect the part with this apron band; skip when it does not reach. */
      const int win_x0 =
          part->x > spans[band][0] ? part->x : spans[band][0];
      const int win_x1 = part->x + part->size < spans[band][1]
          ? part->x + part->size : spans[band][1];
      if (win_x1 <= win_x0)
        continue;
      const int win_y0 = part->y;
      const int win_y1 = part->y + part->size;
      const int w = win_x1 - win_x0, h = win_y1 - win_y0;
      if (w <= 0 || h <= 0 || w > 64 || h > 64)
        continue;
      if (!ActRaiser_RasterizePpuObjParts(
              part, 1u, win_x0, win_y0, win_x1, win_y1,
              scratch, (size_t)w * sizeof(uint32_t), sizeof(scratch)))
        continue;

      /* The destination columns are a contiguous run, so resolve the base once
       * per part instead of mapping and bounds-checking every pixel. The run is
       * inside the surface by construction: `win` was clipped to an apron band,
       * and a band's columns are always within [0, surface_width). */
      const int base_col = ActionApron_SurfaceColumn(geom, win_x0);
      if (base_col < 0 || base_col + w > surface_width)
        continue;

      for (int y = 0; y < h; y++) {
        /* Plane rows are capture space: row 0 is screen y = -g_ws_extra_top. */
        const int row = win_y0 + y + g_ws_extra_top;
        if (row < 0 || row >= rows)
          continue;
        const size_t row_base = (size_t)row * surface_width + base_col;
        for (int x = 0; x < w; x++) {
          uint32_t pixel = scratch[(size_t)y * w + x];
          if (!pixel)continue;
          if(tinted) {
            const uint32_t original = pixel;
            pixel &= 0xff000000u;
            for(unsigned c=0;c<3;++c) {
              const unsigned shift = 16 - 8 * c;
              unsigned value = ((original >> shift) & 255u) * transform.multiply[c] / 256u +
                               transform.add[c] * brightness / 255u;
              if (value > 255) value = 255;
              pixel |= value << shift;
            }
          }
          const size_t index = row_base + x;
          bool claimed = false;
          for (int p = 0; p < 4 && !claimed; p++)
            if (planes[p] && planes[p][index])
              claimed = true;
          if (claimed)
            continue;
          if (color_math)
            pixel = (pixel & 0x00ffffffu) | 0x80000000u;
          plane[index] = pixel;
          if(attributes)attributes[index]=attribute;
        }
      }
    }
  }
}
static uint32_t s_diorama_skybox_pixels[
    SR_PPU_SURFACE_MAX_WIDTH * SR_PPU_SURFACE_MAX_HEIGHT];
static uint32_t *s_diorama_trunk_guard_pixels;
static uint64_t s_diorama_trunk_guard_generation;

unsigned ActRaiser_PrepareTrunkGuard(const SnesRunnerApi *api,
    bool scanout_ready, bool profile_diorama,
    SrPpuBackgroundGuardRequest guards[2], DioramaTrunkGuardSource *source) {
  if (!guards || !source) return 0;
  memset(guards, 0, 2 * sizeof(*guards));
  memset(source, 0, sizeof(*source));
  const unsigned group = g_ram[kActRaiserWram_MapGroup],
                 room_number = g_ram[kActRaiserWram_CurrentMap];
  const DioramaRoomOverride *room = ActRaiser_CurrentVirtualLayerRoom();
  const ActionBgLayerPlan *layer = &ActRaiser_PendingActionBgPlan()->layer[0];
  if (!scanout_ready || !profile_diorama || !api ||
      !(api->capabilities & SR_RUNNER_CAP_PPU_BACKGROUND_GUARDS) ||
      !DioramaTrunk_ResolveForMode(g_settings.diorama_mode, group, room_number, room).enabled ||
      !DioramaCameraPolicy_WorldApron(layer) ||
      !ActRaiserActionBg_TrunkAssets(group, room_number, room)) return 0;
  const int camera_x = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraX);
  const int camera_y = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraY);
  DioramaTrunkGuardBounds bounds;
  DioramaScenery_AxisExtent(room, 0, layer->world_width, false, &bounds.x, &bounds.width);
  DioramaScenery_AxisExtent(room, 0, layer->world_height, true, &bounds.y, &bounds.height);
  const int width = 256 + 2 * g_ws_extra + 2 * SR_PPU_OBJ_APRON;
  if (!DioramaTrunkGuard_Resolve(camera_x - g_ws_extra - SR_PPU_OBJ_APRON,
      camera_y - g_ws_extra_top + 1, width,
      224 + g_ws_extra_top + g_ws_extra_bottom, bounds, &source->layout)) return 0;
  if (!s_diorama_trunk_guard_pixels)
    s_diorama_trunk_guard_pixels = calloc(kDioramaTrunkGuardPixels, sizeof(uint32_t));
  if (!s_diorama_trunk_guard_pixels) return 0;
  if (!++s_diorama_trunk_guard_generation) ++s_diorama_trunk_guard_generation;
  source->pixels = s_diorama_trunk_guard_pixels;
  source->pitch_pixels = kDioramaTrunkGuardWidth;
  source->pixel_count = kDioramaTrunkGuardPixels;
  source->capture_generation = s_diorama_trunk_guard_generation;
  for (unsigned i = 0; i < 2; ++i) {
    const DioramaTrunkGuardStrip *strip = &source->layout.strips[i];
    guards[i] = (SrPpuBackgroundGuardRequest){
      .struct_size = sizeof(*guards), .layer = SR_PPU_OVERLAY_BG1,
      .screen_x0 = strip->world_x - camera_x,
      .screen_y0 = strip->world_y - camera_y - 1,
      .width = (unsigned)strip->width, .height = kDioramaTrunkGuardRows,
      .source_x0 = bounds.x, .source_y0 = bounds.y,
      .source_width = (unsigned)bounds.width, .source_height = (unsigned)bounds.height,
      .pixels = s_diorama_trunk_guard_pixels + strip->atlas_y * kDioramaTrunkGuardWidth,
      .pitch_bytes = kDioramaTrunkGuardWidth * sizeof(uint32_t),
      .pixel_byte_size = kDioramaTrunkGuardWidth * kDioramaTrunkGuardRows * sizeof(uint32_t),
    };
  }
  return 2;
}

/* Generic Voxel capture keeps native priority lanes independent. Only the
 * reviewed waterfall source family currently requests the lower continuation;
 * this is visual source headroom and never changes native camera travel. */
static uint32_t *s_diorama_voxel_guard_pixels;
static uint64_t s_diorama_voxel_guard_generation;
unsigned ActRaiser_PrepareVoxelGuard(const SnesRunnerApi *api,
    bool scanout_ready, bool profile_diorama, SrPpuBackgroundGuardRequest *guard,
    SrPpuBackgroundGuardBands *bands, DioramaVoxelGuardSource *source) {
  if (!guard || !bands || !source) return 0;
  *guard = (SrPpuBackgroundGuardRequest){0};
  *bands = (SrPpuBackgroundGuardBands){0};
  *source = (DioramaVoxelGuardSource){0};
  const unsigned group = g_ram[kActRaiserWram_MapGroup], map = g_ram[kActRaiserWram_CurrentMap];
  const DioramaRoomOverride *room = ActRaiser_CurrentVirtualLayerRoom();
  const ActionBgLayerPlan *layer = &ActRaiser_PendingActionBgPlan()->layer[0];
  if (!scanout_ready || !profile_diorama || g_settings.diorama_mode != kAction3D_Voxel ||
      !api || !(api->capabilities & SR_RUNNER_CAP_PPU_BACKGROUND_GUARD_BANDS) ||
      ActRaiserRoom_ProfileFor(group, map) != kActRaiserRoomProfile_AitosWaterfall ||
      !ActRaiserActionBg_VoxelGeometry(group, map) ||
      DioramaTrunk_ResolveForMode(g_settings.diorama_mode, group, map, room).enabled ||
      !DioramaCameraPolicy_WorldApron(layer) || layer->wrap_world_x ||
      !ActRaiserActionBg_WorldApronAvailable(0)) return 0;
  const int camera_x = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraX);
  const int camera_y = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraY);
  DioramaTrunkGuardBounds bounds;
  DioramaScenery_AxisExtent(room, 0, layer->world_width, false, &bounds.x, &bounds.width);
  DioramaScenery_AxisExtent(room, 0, layer->world_height, true, &bounds.y, &bounds.height);
  if (!DioramaVoxelGuard_Resolve(camera_x - g_ws_extra - SR_PPU_OBJ_APRON,
      camera_y - g_ws_extra_top + 1, 256 + 2 * g_ws_extra + 2 * SR_PPU_OBJ_APRON,
      224 + g_ws_extra_top + g_ws_extra_bottom, bounds, &source->layout)) return 0;
  if (!source->layout.lower.valid.width || !source->layout.lower.valid.height) return 0;
  if (!s_diorama_voxel_guard_pixels)
    s_diorama_voxel_guard_pixels = calloc(3 * kDioramaVoxelGuardPixels, sizeof(uint32_t));
  if (!s_diorama_voxel_guard_pixels) return 0;
  if (!++s_diorama_voxel_guard_generation) ++s_diorama_voxel_guard_generation;
  source->pitch_pixels = kDioramaVoxelGuardWidth;
  source->pixel_count = kDioramaVoxelGuardPixels;
  source->capture_generation = s_diorama_voxel_guard_generation;
  bands->struct_size = sizeof(*bands);
  bands->flags = SR_PPU_BACKGROUND_GUARD_BANDS_REQUIRE_ANCHOR_SCROLL;
  for (unsigned i = 0; i < 3; ++i) {
    uint32_t *pixels = s_diorama_voxel_guard_pixels + i * kDioramaVoxelGuardPixels;
    source->pixels[i] = pixels;
    bands->bands[i] = (SrPpuBackgroundGuardBandOutput){.pixels = pixels,
      .pitch_bytes = kDioramaVoxelGuardWidth * sizeof(uint32_t),
      .pixel_byte_size = kDioramaVoxelGuardPixels * sizeof(uint32_t)};
  }
  const DioramaTrunkGuardStrip *lower = &source->layout.lower;
  *guard = (SrPpuBackgroundGuardRequest){.struct_size = sizeof(*guard),
    .layer = SR_PPU_OVERLAY_BG1, .screen_x0 = lower->world_x - camera_x,
    .screen_y0 = lower->world_y - camera_y - 1,
    .width = (unsigned)lower->width, .height = kDioramaVoxelGuardRows,
    .source_x0 = bounds.x, .source_y0 = bounds.y,
    .source_width = (unsigned)bounds.width, .source_height = (unsigned)bounds.height};
  return 1;
}

static void ActRaiser_BindDioramaHudCapture(int width, size_t pitch,
                                            int capture_height,
                                            uint8_t capture_screens,
                                            uint8_t full_add_sub_sources) {
  /* Rebind BG3 in both directions on every frame. Omitting it would retain
   * the previous destination across flat/tilted HUD toggles. The flat HUD uses
   * the narrow framebuffer pitch; tilted planes include the apron. */
  if (g_settings.diorama_hud_flat) {
    /* The NARROW pitch, deliberately -- not the apron-wide `pitch` the
     * diorama planes bind at. This surface is not a diorama plane: it feeds
     * the anchored flat HUD overlay, which present.c uploads at
     * snes_width*4 (PresentUpload's hud rect). Binding it apron-wide made
     * the PPU write rows 2*kPpuObjApron columns apart while the upload read
     * them snes_width apart, shearing the HUD across the top of the screen.
     * The apron is resolve headroom for content that slides in past a
     * tilted plane's edge; a screen-anchored HUD has no such edge. */
    ActRaiser_BindPpuOutput(SR_PPU_OUTPUT_OVERLAY, SR_PPU_OVERLAY_BG3, 0u,
                            g_hud_bg_pixels, (size_t)width * 4,
                            kHostDisplayFramebufferHeight);
    /* Capture extent is already final in
     * ArBg3Composite_CaptureHeight. Keeping this block to a pure rebind
     * makes ownership independent of renderer setup order and preserves
     * the same policy through flat/tilted/flat toggle sequences. */
  } else {
    ActRaiser_BindPpuOutput(SR_PPU_OUTPUT_OVERLAY, SR_PPU_OVERLAY_BG3, 0u,
                            HostFrameSurfaces_DioramaPlane(SR_PPU_OVERLAY_BG3),
                            pitch, kHostDisplayFramebufferHeight);
    if (capture_screens & (1 << SR_PPU_OVERLAY_BG3))
      ActRaiser_SetPpuOverlayCapture(
          SR_PPU_OVERLAY_BG3, -g_ws_extra, -g_ws_extra_top, width,
          capture_height,
          SR_PPU_OVERLAY_REMOVE_FROM_GAME |
              ((full_add_sub_sources & (1 << SR_PPU_OVERLAY_BG3))
                   ? SR_PPU_OVERLAY_MARK_FULL_ADD_SUBSCREEN
                   : 0u));
  }
}

static void ActRaiser_BindDioramaPriorityBands(size_t pitch) {
  /* Priority-band splits: scanout routes each captured pixel to the
   * surface matching its hardware priority (Mode-1 tile priority bit for
   * BGs, the 2-bit OAM priority for sprites), so the diorama can draw
   * the true Mode-1 interleave — foreground tiles over sprites, low
   * priority sprites behind the playfield. Bound after their primaries
   * because a primary rebind drops the band family. */
  size_t band_count;
  const DioramaPriorityBand *bands = DioramaPlanes_PriorityBands(&band_count);
  for (size_t i = 0; i < band_count; i++) {
    if (bands[i].plane == kDioramaPlane_Bg1Far ||
        bands[i].plane == kDioramaPlane_Bg2Far) {
      const DioramaRoomOverride *virtual_room =
          ActRaiser_CurrentVirtualLayerRoom();
      const int virtual_bg =
          bands[i].plane == kDioramaPlane_Bg1Far ? 0 : 1;
      const SrPpuFrameTransactionContext *frame = ActRaiser_PpuFrame();
      const bool face_skybox = virtual_bg == 1 && frame &&
          g_settings.diorama_skybox != kDioramaSky_Off &&
          g_ram[kActRaiserWram_MapGroup] == kActRaiserMapGroup_DeathHeim &&
          g_ram[kActRaiserWram_CurrentMap] == kActRaiserDeathHeimMap_Hub &&
          !ActRaiser_IsDeathHeimCompletionScene(
              g_ram[kActRaiserWram_MapGroup], g_ram[kActRaiserWram_CurrentMap],
              g_ram[kActRaiserWram_DeathHeimProgress],
              frame->state.background_tilemap_control[0],
              frame->state.background_tilemap_control[1]);
      const bool trunk =
          DioramaTrunk_ResolveForMode(g_settings.diorama_mode, g_ram[kActRaiserWram_MapGroup],
                                      g_ram[kActRaiserWram_CurrentMap], virtual_room)
              .enabled;
      const bool castle = g_settings.diorama_mode == kAction3D_Voxel &&
                          ActRaiserActionBg_VoxelGeometry(g_ram[kActRaiserWram_MapGroup],
                                                          g_ram[kActRaiserWram_CurrentMap]);
      if (!trunk && !castle && !face_skybox &&
          (!virtual_room ||
           (!DioramaLayerOrder_VirtualLayerIsAuthored(&virtual_room->virtual_layers[virtual_bg]) &&
            !virtual_room->stamp_layers[virtual_bg].count)))
        continue;
    }
    ActRaiser_BindPpuOutput(SR_PPU_OUTPUT_OVERLAY_PRIORITY, bands[i].source,
                            (uint32_t)bands[i].band,
                            HostFrameSurfaces_DioramaPlane(bands[i].plane),
                            pitch, kHostDisplayFramebufferHeight);
  }
}

void ActRaiser_PrepareDioramaCapture(const SrPpuStateSnapshot *ppu) {
  DioramaCapture_SetIndependentSubscreenSources(0);
  ActRaiserActionBg_ConfigureLavaBubbles(
      g_diorama_frame_active && g_settings.action_environmental_effects
          ? ActionEffectManifest_NativeBubbleField(g_ram[kActRaiserWram_MapGroup],
                                                   g_ram[kActRaiserWram_CurrentMap])
          : NULL,
      ActionEffectCapture_VisualClock());
  /* Diorama per-layer capture: when active (D toggle) or armed for a one-shot
   * dump (Shift+D), override all existing capture policies with full-frame
   * RemoveFromGame captures for BG1/2/3/OBJ. Bind dedicated diorama buffers
   * so we don't collide with the HUD/HD overlay surfaces. The captures
   * overwrite whatever the widescreen HUD split and HD replacements set
   * above — mutual exclusion for this frame. */
  bool active = Diorama_IsActiveThisFrame();
  bool want_capture =
      active || (HostDevTools_DioramaDumpArmed() &&
                 ActRaiser_IsActionMapGroup(g_ram[kActRaiserWram_MapGroup]));
  s_bg_apron_mask = 0;
  s_bg2_source_bounds = (DioramaBgSourceBounds){0};
  int source_x0, source_x1;
  s_track_bg2_source_bounds =
      want_capture && ppu && g_settings.diorama_margin_fix &&
      (g_settings.diorama_skybox != kDioramaSky_Off ||
       DioramaTrunk_ResolveForMode(g_settings.diorama_mode, g_ram[kActRaiserWram_MapGroup],
                                   g_ram[kActRaiserWram_CurrentMap],
                                   ActRaiser_CurrentVirtualLayerRoom())
           .enabled) &&
      ActRaiserActionBg_HorizontalSourceBounds(1, ppu->backgrounds[1].h_scroll, &source_x0,
                                               &source_x1);
  const bool pixel_edits_active = want_capture &&
      ActRaiserActionBg_PixelEditsActive();
  const DioramaRoomOverride *room = ActRaiser_CurrentVirtualLayerRoom();
  /* Cached publication only; visual guards must not change the camera helper
   * used by ActionCamera_DioramaMargins before geometry is available. */
  const bool voxel_ready=active && g_settings.diorama_mode==kAction3D_Voxel &&
      (ActRaiserActionBg_VoxelGeometry(g_ram[kActRaiserWram_MapGroup],
          g_ram[kActRaiserWram_CurrentMap])!=NULL ||
       (DioramaTrunk_ResolveForMode(g_settings.diorama_mode,g_ram[kActRaiserWram_MapGroup],
          g_ram[kActRaiserWram_CurrentMap],room).enabled &&
        ActRaiserActionBg_TrunkAssets(g_ram[kActRaiserWram_MapGroup],
          g_ram[kActRaiserWram_CurrentMap],room)!=NULL));
  for (unsigned bg = 0; bg < 2; bg++)
    if (ActRaiser_DioramaNeedsBgApron(room, bg,
            pixel_edits_active && ActRaiserActionBg_PixelLayerHasEdits(bg),
            active && ActRaiserActionBg_WorldApronAvailable(bg)) ||
        DioramaCameraPolicy_VoxelCaptureApron(voxel_ready,bg,
            ActRaiserActionBg_WorldApronAvailable(bg)))
      s_bg_apron_mask |= (uint8_t)(1u << bg);
  g_diorama_frame_active = active;
  if (want_capture) {
    int width = kActRaiserAuthenticWidth + 2 * g_ws_extra;
    /* The wider allocation lets native BG capture stream guard tiles without
     * widening the gameplay scanline or changing the authentic camera. */
    size_t pitch = ActionApron_SurfacePitch(width, SR_PPU_OBJ_APRON);
    /* Capture rectangles are expressed in AUTHENTIC screen space, so
     * the vertical band starts at a negative y exactly as the side
     * margins start at -g_ws_extra. The PPU maps that onto row 0 of the
     * destination surface (PpuOutputRow), so a plane's texture row 0 is
     * screen y = -g_ws_extra_top -- the transpose of column 0 meaning
     * screen x = -g_ws_extra. */
    int capture_height =
        kActRaiserAuthenticHeight + g_ws_extra_top + g_ws_extra_bottom;
    /* BG3 has a separate binding below: a flat HUD retains its anchored
     * capture policy; a tilted HUD is captured as another scene plane. */
    static const uint32_t kCaptureLayersCommon[] = {
        SR_PPU_OVERLAY_BG1,
        SR_PPU_OVERLAY_BG2,
        SR_PPU_OVERLAY_OBJ,
    };
    /* Diorama owns visual sources, not just the SNES main screen. Marahna
     * keeps BG1 and OBJ exclusively on TS ($11) and full-adds them to
     * main-screen BG2 ($06); gating on TM alone produced an empty BG1 plane
     * and no sprites even though the native composite was healthy. The PPU
     * overlay exporter prefers TM and falls back to TS for a subscreen-only
     * BG, so the union is the frontend's correct eligibility test. */
    const uint8_t capture_screens =
        (uint8_t)(ppu->main_screen | ppu->sub_screen);
    const uint8_t full_add_sub_sources =
        DioramaCaptureBlend_FullAddSubscreenSources(
            ppu->color_math_control, ppu->color_math_designation,
            ppu->main_screen, ppu->sub_screen);
    /* This is a cached readiness query, not a geometry build. Off, ordinary
     * Diorama, one-shot inactive captures and unsupported math keep their
     * existing winner-filtered input. Native OBJ's first-writer/OAM handling
     * and HUD range handoff are independent of this colour-math crop flag. */
    uint8_t independent_sub_sources=DioramaCaptureBlend_IndependentSubscreenSources(
        voxel_ready,ppu->color_math_control,ppu->color_math_designation,
        ppu->main_screen,ppu->sub_screen);
    if(independent_sub_sources && !IndependentSubscreenHdmaSafe())independent_sub_sources=0;
    DioramaCapture_SetIndependentSubscreenSources(independent_sub_sources);
    if(independent_sub_sources) {
      static bool reported_independent;
      if(!reported_independent) {
        reported_independent=true;
        RuntimeLog_Printf("[diorama-blend] gf=%u Voxel full-add independent TS sources=$%02x "
                          "preserved before 3D separation\n",
                          ActRaiser_ReadWram16(kActRaiserWram_GameFrame), independent_sub_sources);
      }
    }
    uint8_t layer_group = 0, layer_map = 0;
    uint8_t layer_section = kDioramaLayerSection_Room;
    const bool layer_room_live =
        Diorama_LiveRoom(&layer_group, &layer_map, &layer_section);
    /* Captures represent half-add with alpha and disjoint full-add with
     * subscreen-source ownership. Subtract and overlapping full-add fail
     * closed. The hardware policy is tested in diorama_capture_blend.c. */
    for (int i = 0; i < (int)(sizeof(kCaptureLayersCommon) /
                              sizeof(kCaptureLayersCommon[0]));
         i++) {
      uint32_t src = kCaptureLayersCommon[i];
      ActRaiser_BindPpuOutput(SR_PPU_OUTPUT_OVERLAY, src, 0u,
                              HostFrameSurfaces_DioramaPlane((int)src), pitch,
                              kHostDisplayFramebufferHeight);
      if (capture_screens & (1 << src)) {
        uint32_t flags = SR_PPU_OVERLAY_REMOVE_FROM_GAME;
        if ((full_add_sub_sources & (1 << src)) && !(independent_sub_sources & (1 << src)))
          flags |= SR_PPU_OVERLAY_MARK_FULL_ADD_SUBSCREEN;
        /* OBJ keeps its own per-palette-group flag; this one is BG-only. */
        if (src != SR_PPU_OVERLAY_OBJ &&
            DioramaCaptureBlend_LayerIsHalfAdded(
                ppu->color_math_control, ppu->color_math_designation,
                ppu->sub_screen, (uint8_t)(1 << src))) {
          flags |= SR_PPU_OVERLAY_MARK_BG_HALF_ADD;
          /* Once per source: this is a fidelity change to the captured image,
           * so it should be visible in a log rather than inferred from
           * pixels. Silent on every stage that does not use this math.
           * AR_DIORAMA_BLEND_LOG=1 makes it per-frame instead, which is how
           * to tell a stage that never qualifies from one that qualifies only
           * on some frames (CGWSEL/CGADSUB are HDMA-writable per scanline, so
           * the value at capture-setup time is not necessarily the value
           * during scanout). */
          static bool reported[SR_PPU_OVERLAY_SOURCE_COUNT];
          static int verbose = -1;
          if (verbose < 0)
            verbose = getenv("AR_DIORAMA_BLEND_LOG") ? 1 : 0;
          if (!reported[src] || verbose) {
            reported[src] = true;
            RuntimeLog_Printf("[diorama-blend] gf=%u BG%d half-added with subscreen "
                    "(cgwsel=$%02x cgadsub=$%02x main=$%02x sub=$%02x) "
                    "-> captured at 50%% alpha\n",
                    ActRaiser_ReadWram16(kActRaiserWram_GameFrame), src + 1,
                    ppu->color_math_control, ppu->color_math_designation,
                    ppu->main_screen, ppu->sub_screen);
          }
        }
        /* Bloodpool 0204 dims BG1 with full fixed-colour subtraction
         * (cgwsel=$00 cgadsub=$81). Alpha cannot express subtraction, so ask
         * the PPU capture to bake it into this isolated plane in native
         * 5-bit colour space. */
        if (src != SR_PPU_OVERLAY_OBJ &&
            DioramaCaptureBlend_LayerUsesFixedColorSubtract(
                ppu->color_math_control, ppu->color_math_designation,
                ppu->fixed_color, (uint8_t)(1 << src))) {
          flags |= SR_PPU_OVERLAY_APPLY_BG_FIXED_COLOR_SUBTRACT;
        }
        ActRaiser_SetPpuOverlayCapture(src, -g_ws_extra, -g_ws_extra_top, width,
                                       capture_height, flags);
        if (flags & SR_PPU_OVERLAY_MARK_FULL_ADD_SUBSCREEN) {
          static bool reported_full_add;
          static int verbose_full_add = -1;
          if (verbose_full_add < 0)
            verbose_full_add = getenv("AR_DIORAMA_BLEND_LOG") ? 1 : 0;
          if (!reported_full_add || verbose_full_add) {
            reported_full_add = true;
            RuntimeLog_Printf("[diorama-blend] gf=%u full subscreen add "
                    "(cgwsel=$%02x cgadsub=$%02x main=$%02x sub=$%02x) "
                    "-> resolved TS sources=$%02x use additive planes\n",
                    ActRaiser_ReadWram16(kActRaiserWram_GameFrame),
                    ppu->color_math_control, ppu->color_math_designation,
                    ppu->main_screen, ppu->sub_screen, full_add_sub_sources);
          }
        }
      }
      /* Backing is presentation policy even when this particular live BG is
       * disabled: a named ROM skybox can source BG1/BG2 independently of the
       * current room's screen-enable bits. Geometry and fill setup are
       * deliberately order-independent within this per-frame policy. */
      if (layer_room_live &&
          !(g_settings.diorama_mode == kAction3D_Voxel &&
            ActRaiserActionBg_VoxelGeometry(layer_group, layer_map)) &&
          !DioramaTrunk_ResolveForMode(g_settings.diorama_mode, layer_group, layer_map, room)
               .enabled &&
          (src == SR_PPU_OVERLAY_BG1 || src == SR_PPU_OVERLAY_BG2)) {
        DioramaTransparentFill fill = kDioramaTransparentFill_None;
        uint8_t fill_cgram = 0;
        if (DioramaLayerOrder_ResolveTransparentFill(
                DioramaLayerManifest_Table(), layer_group, layer_map, layer_section,
                src, &fill, &fill_cgram)) {
          SrPpuTransparentFillMode mode = SR_PPU_TRANSPARENT_FILL_NONE;
          if (fill == kDioramaTransparentFill_Black)
            mode = SR_PPU_TRANSPARENT_FILL_BLACK;
          else if (fill == kDioramaTransparentFill_Cgram)
            mode = SR_PPU_TRANSPARENT_FILL_CGRAM;
          /* Unknown/corrupt values fail transparent rather than silently
           * becoming black and hiding a platform-specific capture fault.
           * Setting None is still significant: it carries authored Off into
           * the immutable frame snapshot used by ROM backdrop composition. */
          ActRaiser_SetPpuOverlayFill(src, mode, fill_cgram);
        }
      }
    }
    ActRaiser_BindDioramaHudCapture(width, pitch, capture_height,
                                    capture_screens, full_add_sub_sources);
    if (capture_screens & (1 << SR_PPU_OVERLAY_OBJ))
      ActRaiser_SetPpuOverlayOamRange(0, 128);
    ActRaiser_BindDioramaPriorityBands(pitch);
    s_bg_apron_mask &= capture_screens;
    if (!ActRaiserActionBg_BindCaptureTiles(capture_screens & 3u, s_bg_apron_mask)) {
      static bool reported;
      if (!reported) RuntimeLog_Printf("ERROR: native diorama tile capture unavailable\n");
      reported = true;
    }
  }
}

void ActRaiser_PrepareSceneMasks(uint8_t map_group, uint8_t map_number) {
  ActionEffectCapture_BeginFrame();
  const SrPpuFrameTransactionContext *frame = ActRaiser_PpuFrame();
  const SrPpuStateSnapshot *ppu = frame ? &frame->state : NULL;
  s_receiver_lighting=NULL;
  s_projected_receivers=false;
  s_prop_attribute_owners=(ActRaiserSpriteOwnership){0};
  s_authoring_object_attributes=false;
  const bool voxel=g_diorama_frame_active && g_settings.diorama_mode==kAction3D_Voxel &&
      ActionVoxel_ProfileForRoom(map_group,map_number)!=kActionVoxelProfile_None;
  const bool authoring=voxel && (ActionObjectSnapshotCapture_Enabled() ||
      ActionVoxel_HasObjectEdits(ActRaiserActionBg_VoxelGeometry(map_group,map_number)));
  if(g_settings.action_environmental_effects || voxel) {
    const ActRaiserSpriteOwnership ownership =
        ActRaiserSpriteOwnership_Presented(map_group, map_number);
    const ActionReceiverLighting *lighting =
        ownership.valid && g_settings.action_environmental_effects
            ? ActionEffectManifest_PrepareReceivers(map_group, map_number, g_ram,
                                                    kActRaiserWramSize, g_diorama_frame_active)
            : NULL;
    s_receiver_lighting=lighting;
    bool prop_attributes=false;
    if(voxel && ownership.valid)
      {
        for(unsigned i=0;i<128;++i)prop_attributes |= ownership.prop_owner[i]!=0;
        if(authoring)for(unsigned i=0;i<128;++i)prop_attributes |= ownership.visual_owner[i]!=0;
        for(unsigned i=0;i<ownership.wall_torch_part_count;++i)
          prop_attributes |= ownership.wall_torch_parts[i].owner_tag!=0;
      }
    if((lighting || prop_attributes) && g_diorama_frame_active) {
      SrPpuObjAttributeCapture attributes={0};
      bool ready=true;
      for(unsigned band=0;band<4;++band) {
        attributes.pixels[band]=HostFrameSurfaces_DioramaPlane(kDioramaPlane_ObjAttributes0+band);
        attributes.pixel_byte_size[band]=kHostFrameSurfaceBytes;
        ready &= attributes.pixels[band]!=NULL;
      }
      for(unsigned slot=0;slot<128;++slot) {
        const unsigned receiver =
            ownership.slots[slot] == kActRaiserSprite_Player  ? kActionReceiver_Player
            : ownership.slots[slot] == kActRaiserSprite_Enemy ? kActionReceiver_Enemies
                                                              : 0;
        /* Multipart actors repeat the same exposure sample for each OAM
         * piece. Reuse adjacent owners just as the flat tint path does. */
        if(slot && ownership.slots[slot]==ownership.slots[slot-1] &&
            (!receiver || (ownership.world_x[slot]==ownership.world_x[slot-1] &&
                          ownership.world_y[slot]==ownership.world_y[slot-1])))
          attributes.values[slot]=attributes.values[slot-1]|0xff000000u;
        else
          attributes.values[slot]=ActionEffectReceivers_Attribute(lighting,receiver,
              ownership.world_x[slot],ownership.world_y[slot]);
        unsigned owner_tag=prop_attributes && authoring?
            ActRaiserSpriteOwnership_VisualTag(&ownership,ownership.visual_owner[slot]):0;
        if(!owner_tag && prop_attributes)
          owner_tag=ActRaiserSpriteOwnership_PropTag(&ownership,ownership.prop_owner[slot]);
        if(owner_tag)attributes.values[slot]=(attributes.values[slot]&0xffffffu)|(owner_tag<<24);
      }
      const SrPpuObjCaptureRequest request={.struct_size=sizeof(request),
          .flags=SR_PPU_OBJ_CAPTURE_ATTRIBUTES,.lifetime_generation=frame->lifetime_generation,
          .attributes=&attributes};
      s_projected_receivers=ready && ActRaiser_ConfigurePpuObjCapture(&request);
      if(s_projected_receivers && prop_attributes) {
        s_prop_attribute_owners = ownership;
        s_authoring_object_attributes = authoring;
      }
    }
    if(lighting && !s_projected_receivers) {
      if(g_diorama_frame_active) {
        lighting = ActionEffectManifest_PrepareReceivers(map_group, map_number, g_ram,
                                                         kActRaiserWramSize, false);
        s_receiver_lighting=lighting;
      }
      SrPpuObjColorTransform transforms[128];
      unsigned last_receiver = 0;
      int last_x = 0, last_y = 0;
      float cached_multiply[3] = {1, 1, 1}, cached_add[3] = {0};
      for(unsigned slot=0;slot<128;++slot) {
        const unsigned receiver =
            ownership.slots[slot] == kActRaiserSprite_Player  ? kActionReceiver_Player
            : ownership.slots[slot] == kActRaiserSprite_Enemy ? kActionReceiver_Enemies
                                                              : 0;
        float multiply[3]={1,1,1},add[3]={0};
        if(receiver) {
          if (last_receiver != receiver || last_x != ownership.world_x[slot] ||
              last_y != ownership.world_y[slot]) {
            ActionEffectReceivers_Sample(lighting, receiver, ownership.world_x[slot],
                                         ownership.world_y[slot], cached_multiply, cached_add);
            last_receiver = receiver;
            last_x = ownership.world_x[slot];
            last_y = ownership.world_y[slot];
          }
          memcpy(multiply, cached_multiply, sizeof(multiply));
          memcpy(add, cached_add, sizeof(add));
        }
        transforms[slot]=ReceiverTransform(multiply,add);
      }
      const SrPpuObjCaptureRequest request = {.struct_size = sizeof(request),
                                              .flags = SR_PPU_OBJ_CAPTURE_COLOR_TRANSFORMS,
                                              .lifetime_generation =
                                                  ActRaiser_PpuFrame()->lifetime_generation,
                                              .color_transforms = transforms,
                                              .color_transform_count = 128};
      if(!ActRaiser_ConfigurePpuObjCapture(&request)) {
        s_receiver_lighting=NULL;
        static bool reported;
        if (!reported) {
          RuntimeLog_Printf("[action-effects] runner rejected object receiver transforms\n");
          reported = true;
        }
      }
    }
  }

  /* Flat presentation has one already-composited framebuffer, so BG-local
   * enhancements need the PPU's real priority winners as occlusion masks.
   * Diorama owns isolated planes and inserts effects directly after BG1/BG2;
   * a one-shot dump likewise owns these capture slots. HD replacements get
   * first refusal above—never overwrite another source policy. */
  const bool environmental_effects_enabled =
      g_settings.action_environmental_effects;
  if (environmental_effects_enabled && !g_diorama_frame_active &&
      !HostDevTools_DioramaDumpArmed() &&
      (ActionSceneEffects_RoomUsesBg1Decorations(g_ram, kActRaiserWramSize) ||
       ActionEffectManifest_NeedsBg1Mask(map_group, map_number))) {
    const SrPpuOverlayCaptureState *bg1 =
        ActRaiser_PpuCapture(SR_PPU_OVERLAY_BG1);
    if (bg1->x1 <= bg1->x0 || bg1->y1 <= bg1->y0) {
      const int width = kActRaiserAuthenticWidth + 2 * g_ws_extra;
      if (ActRaiser_BindPpuOutput(SR_PPU_OUTPUT_OVERLAY, SR_PPU_OVERLAY_BG1, 0u,
                                  g_action_bg1_mask_pixels, (size_t)width * 4,
                                  kHostDisplayFramebufferHeight)) {
        ActRaiser_SetPpuOverlayCapture(
            SR_PPU_OVERLAY_BG1, -g_ws_extra, -g_ws_extra_top, width,
            kActRaiserAuthenticHeight + g_ws_extra_top + g_ws_extra_bottom,
            /* Light the remaining scene after HUD extraction. Testing the
             * actual owning screen also covers Auto's newly exposed HUD area. */
            (ppu && (ppu->main_screen & (1u << SR_PPU_OVERLAY_BG1)))
                ? SR_PPU_OVERLAY_MARK_VISIBLE_MAIN_WINNER
                : SR_PPU_OVERLAY_MARK_OWNING_SCREEN_WINNER);
      }
    }
  }
  if (environmental_effects_enabled && !g_diorama_frame_active &&
      !HostDevTools_DioramaDumpArmed() &&
      (ActionSceneEffects_RoomUsesBg2Decorations(g_ram, kActRaiserWramSize) ||
       ActionEffectManifest_NeedsBg2Mask(map_group, map_number))) {
    const SrPpuOverlayCaptureState *bg2 =
        ActRaiser_PpuCapture(SR_PPU_OVERLAY_BG2);
    if (bg2->x1 <= bg2->x0 || bg2->y1 <= bg2->y0) {
      const int width = kActRaiserAuthenticWidth + 2 * g_ws_extra;
      if (ActRaiser_BindPpuOutput(SR_PPU_OUTPUT_OVERLAY, SR_PPU_OVERLAY_BG2, 0u,
                                  g_action_bg2_mask_pixels, (size_t)width * 4,
                                  kHostDisplayFramebufferHeight)) {
        ActRaiser_SetPpuOverlayCapture(SR_PPU_OVERLAY_BG2, -g_ws_extra, -g_ws_extra_top,
                                       width, kActRaiserAuthenticHeight +
                                           g_ws_extra_top + g_ws_extra_bottom,
                                       SR_PPU_OVERLAY_MARK_VISIBLE_MAIN_WINNER);
      }
    }
  }

  /* Palace replaces only actual BG1 main-screen winners. The public mask
   * leaves native scanout/HUD untouched and never takes an existing HD/dump
   * claim. Binding/capture policy is owned here, before the normal scanout. */
  if (g_settings.sim3d_world_navigation && g_settings.sim3d_sky_palace &&
      !g_diorama_frame_active && !HostDevTools_DioramaDumpArmed() &&
      map_group == kActRaiserMapGroup_NonAction &&
      map_number == kActRaiserNonActionMap_SkyPalace) {
    const SrPpuOverlayCaptureState *bg1 =
        ActRaiser_PpuCapture(SR_PPU_OVERLAY_BG1);
    const int width = kActRaiserAuthenticWidth + 2 * g_ws_extra;
    if (bg1 && (bg1->x1 <= bg1->x0 || bg1->y1 <= bg1->y0) &&
        width <= kSimWorldNavigationPalaceMaxWidth &&
        ActRaiser_BindPpuOutput(SR_PPU_OUTPUT_OVERLAY, SR_PPU_OVERLAY_BG1, 0u,
                                (uint8_t *)g_sim_sky_palace_mask_pixels,
                                (size_t)width * sizeof(uint32_t),
                                kSimWorldNavigationPalaceMaxHeight)) {
      ActRaiser_SetPpuOverlayCapture(SR_PPU_OVERLAY_BG1, -g_ws_extra, 0, width,
                                     kActRaiserAuthenticHeight,
                                     SR_PPU_OVERLAY_MARK_MAIN_SCREEN_WINNER);
    }
  }
}

void ActRaiser_PrepareTownCapture(void) {
  /* D2: claim observational full-frame Mode-1 captures only after every
   * pre-existing HUD/HD/diorama policy has had a chance to declare a
   * conflict. The original PPU framebuffer remains intact as same-frame A0. */
  uint8_t map_group = g_ram[kActRaiserWram_MapGroup];
  uint8_t map_number = g_ram[kActRaiserWram_CurrentMap];
  bool town = ActRaiser_IsSimulationTown(map_group, map_number);
  /* Build D1b before choosing D2's physical planes. This is the same live
   * OAM/VRAM/CGRAM state the scanline renderer is about to consume, but now
   * an atlas or metadata failure can retain raw OBJ before scanout instead
   * of being discovered after those fallback pixels were omitted. */
  bool billboard_atlas_ready =
      town && SimRenderAtlas_Build(
                  ActRaiser_Runner(), ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraX),
                  ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraY));
  /* The compact menu needs independent town layers even with 3D disabled.
   * Menu sprites are not one OAM prefix: inventory icons and map brackets
   * can follow the hourglass. Recompose the flat scene from the same captured
   * planes/objects as enhanced mode, leaving the authentic scanout untouched. */
  const bool flat_menu = town && ActRaiserSimMenu_OwnsPresentation() &&
      !g_settings.sim3d_mode;
  Sim3DCaptureRequest request = {
      .town = town,
      .master_enabled = g_settings.sim3d_mode || flat_menu,
      /* The picker flag is in $7F WRAM; its 17-bit mirror address must not
       * pass through the 16-bit low-WRAM helper. */
      .picker_active = town && ActRaiser_SimMapPickerActiveForState(
                                   map_group, map_number,
                                   ActRaiser_ReadWramMirror16(
                                       kActRaiserWram_SimMapPickerFlag)),
      .renderer_ready = Sim3DTextures_Ready(),
      .billboard_atlas_ready = billboard_atlas_ready,
      .billboard_renderer_ready = Sim3DTextures_BillboardsReady(),
      .diorama_active = g_diorama_frame_active,
      /* The inspector panel is the only on-screen reader of the capture's
       * diagnostic hash; with it off, that pass is skipped. */
      .inspector_active = g_settings.scene_inspector,
      .requested_features = flat_menu ? kSimFeature_SeparatedComposite
          : Settings_Sim3DRequestedFeatures(),
      .diagnostic_layer_mask = g_settings.sim3d_diagnostic_layers,
      .width = kActRaiserAuthenticWidth + 2 * g_ws_extra,
      .height = kActRaiserAuthenticHeight,
  };
  Sim3D_PrepareCapture(ActRaiser_Runner(), &request);
  ActRaiser_ReportSim3DCaptureContractFailure();
}

SrPpuBackgroundViewRequest
ActRaiser_PrepareSkyboxView(const SrPpuFrameTransactionContext *context,
                            const SnesRunnerApi *scanout_api,
                            bool scanout_ready, bool profile_diorama,
                            float *world_x_fraction) {
  if (world_x_fraction) *world_x_fraction = 0.0f;
  /* A finite scrolling background needs its own fixed-size view at world
   * edges. The normal BG capture remains registered to the gameplay camera.
   * Named ROM, repeated, mirrored and row-banded skies retain their policies.
   */
  SrPpuBackgroundViewRequest skybox_view = {0};
  const ActionBgLayerPlan *sky_layer = &ActRaiser_PendingActionBgPlan()->layer[1];
  const DioramaRoomOverride *sky_room = ActRaiser_CurrentVirtualLayerRoom();
  const bool trunk =
      DioramaTrunk_ResolveForMode(g_settings.diorama_mode, g_ram[kActRaiserWram_MapGroup],
                                  g_ram[kActRaiserWram_CurrentMap], sky_room)
          .enabled;
  const DioramaPlaneOverride *backdrop_override =
      sky_room&&!trunk ? &sky_room->planes[kDioramaPlane_Backdrop] : NULL;
  const bool skybox_capable =
      scanout_ready &&
      scanout_api->struct_size >= SNES_RUNNER_API_PPU_BACKGROUND_VIEW_SIZE &&
      (scanout_api->capabilities & SR_RUNNER_CAP_PPU_BACKGROUND_VIEW) != 0u &&
      scanout_api->run_ppu_scanout_with_background_view;
  /* Both Aitos Act 1 waterfall rooms use repeating native pages. Keep
   * a complete animated period so presentation can follow the playfield's
   * scale without stretching or sampling beyond the captured viewport. */
  if (skybox_capable && profile_diorama &&
      g_settings.diorama_skybox == kDioramaSky_Only &&
      (scanout_api->capabilities & SR_RUNNER_CAP_PPU_NATIVE_BACKGROUND_VIEW) &&
      ActRaiserRoom_ProfileFor(g_ram[kActRaiserWram_MapGroup],
          g_ram[kActRaiserWram_CurrentMap]) == kActRaiserRoomProfile_AitosWaterfall &&
      sky_layer->valid &&
      sky_layer->source == kActionBgSource_NativeTilemap &&
      (!backdrop_override || !backdrop_override->set_source ||
       backdrop_override->source == kDioramaLayerSource_Captured)) {
    return (SrPpuBackgroundViewRequest){
      .struct_size = sizeof(skybox_view), .layer = SR_PPU_OVERLAY_BG2,
      .world_width = 256, .world_height = 256, .width = 256, .height = 256,
      .pixels = s_diorama_skybox_pixels, .pitch_bytes = 256 * sizeof(uint32_t),
      .pixel_byte_size = sizeof(s_diorama_skybox_pixels),
      .flags = SR_PPU_BACKGROUND_VIEW_NATIVE_PAGE,
    };
  }
  if (skybox_capable && profile_diorama && g_settings.diorama_margin_fix &&
      (trunk || g_settings.diorama_skybox != kDioramaSky_Off) && sky_layer->valid &&
      sky_layer->source == kActionBgSource_WorldMap &&
      !sky_layer->wrap_world_x && sky_layer->band_count == 0 &&
      sky_layer->default_edge == kActionBgEdge_LiveWorld &&
      (!backdrop_override || !backdrop_override->set_source ||
       backdrop_override->source == kDioramaLayerSource_Captured) &&
      (!sky_room || !DioramaLayerOrder_VirtualLayerHasClassification(
                        &sky_room->virtual_layers[1]))) {
    unsigned left = context->frame.margin_budget;
    unsigned right = left;
    if (sky_layer->horizontal_extent.mode == kActionBgExtent_Fixed) {
      if (left > sky_layer->horizontal_extent.left)
        left = sky_layer->horizontal_extent.left;
      if (right > sky_layer->horizontal_extent.right)
        right = sky_layer->horizontal_extent.right;
    }
    unsigned width = kActRaiserAuthenticWidth + left + right;
    if (width > sky_layer->world_width)
      width = sky_layer->world_width;
    skybox_view = (SrPpuBackgroundViewRequest){
        .struct_size = sizeof(skybox_view),
        .layer = SR_PPU_OVERLAY_BG2,
        .world_width = sky_layer->world_width,
        .world_height = sky_layer->world_height,
        .screen_x0 = -(int)left,
        .screen_y0 = -(int)context->state.margin_top,
        .width = width,
        .height = SR_PPU_NATIVE_HEIGHT + context->state.margin_top +
                  context->state.margin_bottom,
        .pixels = s_diorama_skybox_pixels,
        .pitch_bytes = width * sizeof(uint32_t),
        .pixel_byte_size = sizeof(s_diorama_skybox_pixels),
    };
    /* Place the view from the playfield camera, not BG2's scroll, so the sky
     * moves exactly when the playfield does. The whole-pixel origin goes to
     * the scanout; the fraction is applied as a sub-texel shift when the
     * skybox is drawn. */
    uint16_t travel_min, travel_max;
    float left_world = 0.0f;
    DioramaSkyboxScrollInput scroll = {
        .camera_x = ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraX),
        .world_width = sky_layer->world_width,
        .view_width = (int)width,
    };
    if (ActRaiser_ActionCameraTravel(&travel_min, &travel_max)) {
      scroll.camera_min = travel_min;
      scroll.camera_max = travel_max;
      if (DioramaSkyboxScroll_Place(&scroll, &left_world)) {
        const int whole = (int)floorf(left_world);
        skybox_view.screen_x0 =
            whole - (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg2CameraX);
        if (world_x_fraction) *world_x_fraction = left_world - (float)whole;
      }
    }
  }

  return skybox_view;
}
