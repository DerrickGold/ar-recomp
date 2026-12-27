#include "action/action_decoration_pass.h"
#include "app/runtime_log.h"
#include "action/action_environment_exposure.h"
/* Action-stage enhancement passes. Geometry recipes live in
 * action_effect_render*.c; this owner uploads masks, submits flat/Diorama
 * effects, brackets heat refraction and releases all its cached resources.
 * Only captured FrameSlot values may affect the scene. */
#include "action/present_action_effects.h"
#include "render/scenery_dimming.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/background_worker.h"

#include "action/action_effect_projection.h"
#include "action/action_effect_render.h"
#include "action/action_effect_source.h"
#include "action/action_effect_mask_texture.h"
#include "action/action_effect_receivers.h"
#include "actraiser/actraiser_room_profiles.h"
#include "app/session_fatal.h"
#include "diorama/diorama.h"
#include "present/present.h"
#include "present/presentation_upload_mirror.h"
#include "render/effect_batch.h"
#include "render/render_output.h"
#include "render/presentation_layout.h"

static ArRenderTexture s_action_bg1_mask_texture;
static ArRenderTexture s_action_effect_masks;
static EffectBatch SceneBatchView(ArRenderDevice *device,ActionSceneEffectRenderBatch *geometry);
static ArRenderTexture s_action_bg2_mask_texture;
static ArRenderTexture s_action_plane_effect_target;
static int s_action_plane_effect_w, s_action_plane_effect_h;
static bool s_action_plane_blend_supported = true;
static bool s_action_surface_light_supported = true;
static ArRenderTexture s_action_heat_target;
static int s_action_heat_w, s_action_heat_h;
static bool s_action_heat_supported = true;
static bool s_action_heat_engaged;

typedef struct ActionHeatPassState {
  ArRenderTargetState target_state;
  bool valid;
} ActionHeatPassState;

typedef struct ActionHeatMeshCache {
  ActionHeatRenderMesh mesh;
  ArRenderRectI viewport;
  int target_width, target_height, source_width;
  uint16_t game_frame;
  uint32_t field_hash;
  bool valid;
} ActionHeatMeshCache;

static ActionHeatPassState s_action_heat_saved_state;
static ActionHeatMeshCache s_action_heat_mesh_cache;

/* One reusable workspace per owner covers actors and depth-ordered decorations.
 * Keep these large arrays off the stack. The scene batch alone is roughly half
 * a MiB and can exhaust a default thread stack before a driver call. */
typedef struct ActionEffectRenderScratch {
  ActionEffectRenderBatch spell;
  ActionSceneEffectRenderBatch scene;
} ActionEffectRenderScratch;

static ActionEffectRenderScratch s_action_effect_render_scratch;

static PresentationUploadMirror s_action_bg1_mask_mirror;
static PresentationUploadMirror s_action_bg2_mask_mirror;
static bool s_action_bg1_mask_has_alpha;
static bool s_action_bg1_mask_ready;
static bool s_action_bg2_mask_has_alpha;
static bool s_action_bg2_mask_ready;
static uint32_t s_action_alpha_mask[kFrameSlotLayerTextureWidth * kFrameSlotLayerTextureHeight];

static float ActionEffectBrightness(const FrameSlot *slot) {
  return slot && !(slot->inidisp & 0x80)
      ? (float)(slot->inidisp & 0x0f) / 15.0f : 0.0f;
}

/* Tile captures already contain master brightness. Apply it once to the
 * host-built effect colours, retaining opacity for alpha and premultiplied
 * target passes as well as additive and surface-light draws. */
static void FadeEffectVertices(const FrameSlot *slot,
                               ArRenderVertex2D *vertices, int count) {
  const float brightness = ActionEffectBrightness(slot);
  if (brightness == 1.0f) return;
  for (int i = 0; i < count; i++) {
    vertices[i].color.r *= brightness;
    vertices[i].color.g *= brightness;
    vertices[i].color.b *= brightness;
  }
}

static bool FrameUsesBg2Alpha(const FrameSlot *slot) {
  if (!slot || !slot->action_environmental_effects) return false;
  const ActionSceneEffectFrame *frame = &slot->action_scene_effects;
  for (unsigned list = 0; list < 2; ++list) {
    const unsigned count = list ? frame->authored_count : frame->decoration_count;
    if (count > (list ? kActionAuthoredMaxInstances : kActionSceneDecorationMaxInstances) ||
        (!list && frame->decoration_overflow)) continue;
    const ActionEffectInstance *effects = list ? frame->authored : frame->decorations;
    for (unsigned i = 0; i < count; ++i)
      if ((effects[i].flags & kActionEffectFlag_Visible) &&
          (effects[i].render_layer == kActionEffectRenderLayer_Bg2Alpha ||
           effects[i].render_layer == kActionEffectRenderLayer_Bg2SourceAlpha ||
           effects[i].render_layer == kActionEffectRenderLayer_Bg2HighAlpha)) return true;
  }
  return false;
}

static bool FrameUsesAlphaBg2Mask(const FrameSlot *slot) {
  if (FrameUsesBg2Alpha(slot)) return true;
  if (!slot || !slot->action_environmental_effects ||
      slot->action_scene_effects.decoration_overflow ||
      slot->action_scene_effects.decoration_count > kActionSceneDecorationMaxInstances)
    return false;
  for (unsigned i = 0; i < slot->action_scene_effects.decoration_count; i++)
    if (slot->action_scene_effects.decorations[i].kind == kActionEffect_CaveWater ||
        slot->action_scene_effects.decorations[i].kind == kActionEffect_CastleSky)
      return true;
  return false;
}

float PresentActionEffects_Bg1Dimming(const FrameSlot *slot) {
  return slot && slot->action_environmental_effects ?
      ActionEnvironment_Bg1Dimming(&slot->action_scene_effects,
          slot->diorama_map_group,slot->diorama_map_number) : 0;
}
ArRenderRectF PresentActionEffects_Bg1DimmingRamp(const FrameSlot *slot) {
  return slot ? ActionEnvironment_Bg1DimmingRamp(&slot->action_scene_effects,
                                                 slot->diorama_map_group, slot->diorama_map_number)
              : (ArRenderRectF){0};
}

static bool FrameUsesAlphaBg1Mask(const FrameSlot *slot) {
  if (PresentActionEffects_Bg1Dimming(slot) > 0) return true;
  if (!slot || !slot->action_environmental_effects ||
      slot->action_scene_effects.decoration_overflow ||
      slot->action_scene_effects.decoration_count > kActionSceneDecorationMaxInstances)
    return false;
  for (unsigned i = 0; i < slot->action_scene_effects.decoration_count; i++)
    if (slot->action_scene_effects.decorations[i].kind == kActionEffect_CastleLight ||
        slot->action_scene_effects.decorations[i].kind == kActionEffect_CastleWater ||
        slot->action_scene_effects.decorations[i].kind == kActionEffect_CastleMist ||
        slot->action_scene_effects.decorations[i].kind == kActionEffect_CaveSheen ||
        slot->action_scene_effects.decorations[i].kind == kActionEffect_BloodpoolWater ||
        slot->action_scene_effects.decorations[i].kind == kActionEffect_BloodpoolTimber ||
        slot->action_scene_effects.decorations[i].kind == kActionEffect_TempleGroundMist)
      return true;
  if (slot->action_scene_effects.authored_count <= kActionAuthoredMaxInstances)
    for (unsigned i=0;i<slot->action_scene_effects.authored_count;++i) {
      const ActionEffectInstance *e=&slot->action_scene_effects.authored[i];
      if ((e->flags & kActionEffectFlag_Visible) &&
          (e->render_layer == kActionEffectRenderLayer_Bg1Mist ||
           (e->kind == kActionEffect_AuthoredCloud && e->field_style.ground_depth > 0 &&
            e->field_style.ground_width > 0)))
        return true;
    }
  return false;
}

uint64_t PresentActionEffects_UploadMask(
    ArRenderDevice *device, int plane, const FrameSlot *slot,
    const uint8_t *pixels, int pitch_bytes) {
  if (plane == SR_PPU_OVERLAY_BG1) s_action_bg1_mask_ready = false;
  if (plane == SR_PPU_OVERLAY_BG2) s_action_bg2_mask_ready = false;
  if (!pixels || !slot || pitch_bytes <= 0 ||
      (plane != SR_PPU_OVERLAY_BG1 && plane != SR_PPU_OVERLAY_BG2))
    return 0;
  ArRenderTexture *texture = plane == SR_PPU_OVERLAY_BG1
      ? &s_action_bg1_mask_texture : &s_action_bg2_mask_texture;
  PresentationUploadMirror *mirror = plane == SR_PPU_OVERLAY_BG1
      ? &s_action_bg1_mask_mirror : &s_action_bg2_mask_mirror;
  if (!ArRenderTexture_IsValid(*texture)) {
    const ArRenderTextureDesc desc = {
      .width = kFrameSlotLayerTextureWidth,
      .height = kFrameSlotLayerTextureHeight,
      .format = kArRenderPixelFormat_Argb8888,
      .usage = kArRenderTextureUsage_Streaming,
      .filter = kArRenderFilter_Nearest,
      .blend = kArRenderBlendMode_Multiply,
    };
    (void)ArRenderDevice_CreateTexture(
        device, &desc, texture);
  }
  if (ArRenderTexture_IsValid(*texture)) {
    const ArRenderRectI mask = {
      0, 0, slot->snes_width, FrameSlot_CaptureHeight(slot),
    };
    const bool alpha_mask = plane == SR_PPU_OVERLAY_BG2 ?
        FrameUsesAlphaBg2Mask(slot) : FrameUsesAlphaBg1Mask(slot);
    if (alpha_mask) {
      if (mask.w <= 0 || mask.w > kFrameSlotLayerTextureWidth || mask.h <= 0 ||
          mask.h > kFrameSlotLayerTextureHeight || pitch_bytes < mask.w * 4)
        return 0;
      /* Native winner masks use opaque black outside BG2. Direct masked
       * geometry needs zero alpha there, for light, water and leaf passes. */
      for (int y = 0; y < mask.h; y++) {
        for (int x = 0; x < mask.w; x++) {
          uint32_t pixel;
          memcpy(&pixel, pixels + (size_t)y * pitch_bytes + x * 4, sizeof(pixel));
          s_action_alpha_mask[y * mask.w + x] =
              (pixel & 0x00ffffffu) ? 0xffffffffu : 0;
        }
      }
      pixels = (const uint8_t *)s_action_alpha_mask;
      pitch_bytes = mask.w * 4;
    }
    PresentationUploadResult result;
    if (PresentationUploadMirror_UploadArgb8888(
            mirror, device, *texture, pixels, mask.w, mask.h,
            pitch_bytes, mask.x, mask.y, &result)) {
      if (plane == SR_PPU_OVERLAY_BG1) {
        s_action_bg1_mask_has_alpha = alpha_mask;
        s_action_bg1_mask_ready = true;
      }
      if (plane == SR_PPU_OVERLAY_BG2) {
        s_action_bg2_mask_has_alpha = alpha_mask;
        s_action_bg2_mask_ready = true;
      }
      return result.uploaded_bytes;
    }
  }
  return 0;
}

static void DisableActionPlaneEffect(ArRenderDevice *device, const char *operation) {
  if (!s_action_plane_blend_supported) return;
  s_action_plane_blend_supported = false;
  RuntimeLog_Printf("[action-fx] flat BG-local effect unavailable at %s (%s); "
          "disabled\n",
          operation ? operation : "unknown operation",
          ArRenderDevice_LastError(device));
}

/* An unavailable enhancement can be skipped. An unknown active target cannot:
 * stop the scene before later passes draw into the effect's private texture. */
static void FailActionPlaneTargetState(ArRenderDevice *device,
                                       const char *operation) {
  DisableActionPlaneEffect(device, operation);
  SessionFatal_Request(
      "The action plane-effect pass could not restore the active render "
      "target (%s). Restart the game; if this repeats, update your graphics "
      "driver or disable action effects.",
      ArRenderDevice_LastError(device));
}

static void DisableActionHeat(ArRenderDevice *device, const char *operation) {
  if (!s_action_heat_supported) return;
  s_action_heat_supported = false;
  RuntimeLog_Printf("[action-fx] lava heat refraction unavailable at %s (%s); "
          "disabled\n",
          operation ? operation : "unknown operation",
          ArRenderDevice_LastError(device));
}

static void FailActionHeatTargetState(ArRenderDevice *device, const char *operation) {
  DisableActionHeat(device, operation);
  SessionFatal_Request(
      "The action heat-refraction pass could not restore the active render "
      "target (%s). Restart the game; if this repeats, update your graphics "
      "driver or disable Environmental effects.",
      ArRenderDevice_LastError(device));
}

static const ActionSurfaceField *FrameHeatField(const FrameSlot *slot){
  return slot->action_scene_effects.surface_fields_valid & 2
             ? &slot->action_scene_effects.surface_fields[1]
             : ActionSurfaceField_Bundled(1);
}
static bool FrameUsesActionHeat(const FrameSlot *slot) {
  const ActionSurfaceField *field=FrameHeatField(slot);
  if(!field||!field->Heat[0])return false;
  if (ActionEffectBrightness(slot) == 0 || !slot->action_environmental_effects ||
      slot->diorama_active ||
      (!(slot->action_scene_effects.surface_fields_valid & 2) &&
       ActRaiserRoom_ProfileFor(slot->diorama_map_group, slot->diorama_map_number) !=
           kActRaiserRoomProfile_AitosAct2Lava) ||
      slot->action_scene_effects.decoration_overflow ||
      slot->action_scene_effects.decoration_count > kActionSceneDecorationMaxInstances)
    return false;
  const ActionEffectProjectionContext projection = {
    .bg1_camera_x = slot->bg1_camera_x,
    .bg1_camera_y = slot->bg1_camera_y,
    .bg2_camera_x = slot->bg2_camera_x,
    .bg2_camera_y = slot->bg2_camera_y,
    .ws_extra = slot->ws_extra,
    .visible_x0 = slot->visible_x0,
    .visible_width = slot->visible_width,
    .snes_height = FrameSlot_VisibleHeight(slot),
    .visible_top = slot->visible_top,
    .ws_extra_top = slot->ws_extra_top,
    .capture_height = FrameSlot_CaptureHeight(slot),
  };
  for (uint8_t i = 0;
       i < slot->action_scene_effects.decoration_count; i++) {
    const ActionEffectInstance *effect =
        &slot->action_scene_effects.decorations[i];
    if (effect->kind == kActionEffect_AitosLavaReservoir &&
        effect->phase == kActionEffectPhase_AitosLavaReservoir &&
        ActionEffectProjection_IntersectsFlatViewport(
            &projection, effect))
      return true;
  }
  return false;
}

static ArRenderTexture EnsureActionHeatTarget(ArRenderDevice *device, int width, int height) {
  if (!s_action_heat_supported || width <= 0 || height <= 0)
    return ArRenderTexture_Invalid();
  if (ArRenderTexture_IsValid(s_action_heat_target) &&
      s_action_heat_w == width &&
      s_action_heat_h == height)
    return s_action_heat_target;
  ArRenderDevice_DestroyTexture(device, s_action_heat_target);
  s_action_heat_target = ArRenderTexture_Invalid();
  s_action_heat_w = width;
  s_action_heat_h = height;
  const ArRenderTextureDesc desc = {
    .width = width,
    .height = height,
    .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Target,
    .filter = kArRenderFilter_Linear,
    .blend = kArRenderBlendMode_Opaque,
  };
  if (!ArRenderDevice_CreateTexture(
          device, &desc, &s_action_heat_target)) {
    s_action_heat_w = s_action_heat_h = 0;
    DisableActionHeat(device, "target creation");
  }
  return s_action_heat_target;
}

static void ClearActionHeatSavedState(void) {
  s_action_heat_saved_state = (ActionHeatPassState){0};
}

static bool ActionHeatMeshMatches(
    const ActionHeatMeshCache *cache, uint16_t game_frame,
    ArRenderRectI viewport, int target_width, int target_height,
    int source_width) {
  return cache && cache->valid && cache->game_frame == game_frame &&
      cache->viewport.x == viewport.x && cache->viewport.y == viewport.y &&
      cache->viewport.w == viewport.w && cache->viewport.h == viewport.h &&
      cache->target_width == target_width &&
      cache->target_height == target_height &&
      cache->source_width == source_width;
}

static const ActionHeatRenderMesh *ActionHeatMeshFor(
    const ActionSurfaceField *field,uint16_t game_frame, ArRenderRectI viewport,
    int target_width, int target_height, int source_width) {
  if (field->hash==s_action_heat_mesh_cache.field_hash&&ActionHeatMeshMatches(
          &s_action_heat_mesh_cache, game_frame, viewport,
          target_width, target_height, source_width))
    return &s_action_heat_mesh_cache.mesh;
  s_action_heat_mesh_cache.valid = false;
  if (!ActionHeatRender_BuildWithField(
          field,game_frame,
          viewport,
          target_width, target_height,
          source_width, &s_action_heat_mesh_cache.mesh))
    return NULL;
  s_action_heat_mesh_cache.field_hash=field->hash;
  s_action_heat_mesh_cache.viewport = viewport;
  s_action_heat_mesh_cache.target_width = target_width;
  s_action_heat_mesh_cache.target_height = target_height;
  s_action_heat_mesh_cache.source_width = source_width;
  s_action_heat_mesh_cache.game_frame = game_frame;
  s_action_heat_mesh_cache.valid = true;
  return &s_action_heat_mesh_cache.mesh;
}

/* Route the world composite into a viewport-sized texture. Letterbox pixels
 * never enter this target, which avoids reserving and clearing memory that the
 * heat pass cannot display. The matching end pass clears the real output once
 * and resolves this texture with one subtly UV-warped mesh; HUD and host
 * overlays are intentionally drawn afterward. */
bool PresentActionHeat_Begin(
    ArRenderDevice *device, const FrameSlot *slot, ArRenderRectI viewport) {
  if (s_action_heat_engaged || !FrameUsesActionHeat(slot) ||
      !EffectRenderer_Available() || !s_action_heat_supported)
    return false;
  if (viewport.w <= 0 || viewport.h <= 0) {
    DisableActionHeat(device, "invalid viewport");
    return false;
  }
  const ArRenderTexture target = EnsureActionHeatTarget(
      device, viewport.w, viewport.h);
  if (!ArRenderTexture_IsValid(target)) return false;
  ActionHeatPassState saved = {0};
  const ArRenderTargetBeginResult begin = ArRenderDevice_BeginTarget(
      device, target, &saved.target_state);
  if (begin != kArRenderTargetBegin_Ready) {
    if (begin == kArRenderTargetBegin_StateLost)
      FailActionHeatTargetState(device, "failed-begin state restore");
    else
      DisableActionHeat(device, "target bind");
    return false;
  }
  saved.valid = true;
  s_action_heat_saved_state = saved;
  s_action_heat_engaged = true;
  return true;
}

ArRenderRectI PresentActionHeat_SceneViewport(ArRenderRectI output_viewport) {
  if (!s_action_heat_engaged) return output_viewport;
  return (ArRenderRectI){0, 0, output_viewport.w, output_viewport.h};
}

void PresentActionHeat_Cancel(ArRenderDevice *device) {
  if (!s_action_heat_engaged) return;
  const ActionHeatPassState saved = s_action_heat_saved_state;
  const bool target_restored =
      saved.valid && ArRenderDevice_EndTarget(
          device, &saved.target_state);
  ClearActionHeatSavedState();
  s_action_heat_engaged = false;
  if (!target_restored)
    FailActionHeatTargetState(device, "cancel state restore");
}

void PresentActionHeat_End(
    ArRenderDevice *device, const FrameSlot *slot, ArRenderRectI viewport) {
  if (!s_action_heat_engaged) return;
  const ActionHeatPassState saved = s_action_heat_saved_state;
  ClearActionHeatSavedState();
  s_action_heat_engaged = false;
  if (!saved.valid || !ArRenderDevice_EndTarget(
          device, &saved.target_state)) {
    FailActionHeatTargetState(device, "target restore");
    return;
  }

  const ArRenderColorF black = {0.0f, 0.0f, 0.0f, 1.0f};
  ArRenderOutputFrame output_frame;
  if (!ArRenderOutputFrame_Begin(
          device,
          viewport,
          black, black, &output_frame)) {
    DisableActionHeat(device, "scene resolve scope");
    return;
  }
  const ArRenderRectI local_viewport = {0, 0, viewport.w, viewport.h};
  const ActionHeatRenderMesh *mesh = ActionHeatMeshFor(
      FrameHeatField(slot),slot->action_scene_effects.game_frame, local_viewport,
      s_action_heat_w, s_action_heat_h, slot->visible_width);
  const bool warped = mesh && ArRenderDevice_DrawGeometry(
      device, s_action_heat_target,
      mesh->vertices, mesh->vertex_count,
      mesh->indices, mesh->index_count);
  bool fallback = false;
  if (!warped) {
    /* A runtime geometry rejection must drop only the enhancement, not the
     * already-rendered world. Resolve the captured scene without refraction
     * for this frame, then disable future heat attempts. */
    const ArRenderRectF destination = {
      0.0f, 0.0f, (float)viewport.w, (float)viewport.h,
    };
    fallback = ArRenderDevice_DrawTexture(
        device, s_action_heat_target, NULL, &destination);
  }
  if (!ArRenderOutputFrame_Finish(&output_frame)) {
    DisableActionHeat(device, "output-state restore");
    SessionFatal_Request(
        "The action heat-refraction pass could not restore the output "
        "viewport and clip state (%s). Restart the game; if this repeats, "
        "update your graphics driver or disable Environmental effects.",
        ArRenderDevice_LastError(device));
  } else if (!warped)
    DisableActionHeat(device, fallback ? "refraction mesh" : "fallback resolve");
}

/* ── Action-stage presentation effects ────────────────────────────────── */

static void SubmitSurfaceLight(ArRenderDevice *device, const EffectBatch *batch) {
  if (batch->overflow) return;
  const ArRenderDrawState state = {
    .flags = kArRenderDrawState_Blend,
    .blend = kArRenderBlendMode_Light,
  };
  /* Custom blending is optional (notably on software renderers). A rejection
   * must not trip the shared capability latch for ordinary spell/actor effects. */
  if (ArRenderDevice_DrawGeometryWithState(device, batch->texture,
          batch->vertices, batch->vertex_count, batch->indices, batch->index_count, &state))
    return;
  s_action_surface_light_supported = false;
  RuntimeLog_Printf("[action-fx] surface lighting unavailable (%s); disabled\n",
          ArRenderDevice_LastError(device));
}

_Static_assert(kActionEffectObjPriorityCount ==
                   kDioramaObjectPriorityCount,
               "action effects and diorama must agree on OBJ bands");

/* Retained bounded staging; only the presenter uses this workspace. */
typedef struct ActionSourceWorkspace {
  ActionEffectSourcePrimitive primitives[kActionSourceMaximumPrimitives];
  ActionEffectSourceLightJob lights[kActionSourceMaxLightJobs];
} ActionSourceWorkspace;
static ActionSourceWorkspace s_source_workspace;

/* Source geometry normally depends only on the immutable capture, not the
 * current interpolation phase or skybox band. Keep one bounded packet per pass
 * and rebuild on capture upload. Light jobs borrow occluders from that same
 * retained FrameSlot; invalidation must precede release/reuse of the capture. */
typedef struct ActionSourcePacketCache {
  ActionEffectSourcePrimitive *primitives;
  ActionEffectSourceLightJob *lights;
  unsigned count, capacity, light_count, light_capacity;
  uint64_t revision;
  bool valid, failed, requested, lighting, particles, scenery_exposure_in_mesh,
      scenery_lighting_in_material, atmosphere_unlit, weather_only;
  bool voxel_scenery;
  uint8_t voxel_fog_claims;
  uint64_t ground_cover_claims[2];
  unsigned particle_count;
  uint8_t particle_indices[kActionAuthoredMaxInstances];
  ActionEffectLocalRect particle_bounds[kActionAuthoredMaxInstances];
} ActionSourcePacketCache;

_Static_assert(kActionAuthoredMaxInstances <= UINT8_MAX, "source particle index capacity");

static ActionSourcePacketCache s_source_packets[kActionSourcePacketSlots];
static const FrameSlot *s_source_slot;
static uint64_t s_source_timestamp, s_source_revision;
static unsigned s_source_group, s_source_room;

void PresentActionEffects_InvalidateSourcePackets(void) {
  for (unsigned i = 0; i < sizeof(s_source_packets) / sizeof(s_source_packets[0]); ++i)
    s_source_packets[i].valid = false;
  s_source_slot = NULL;
}

static bool RetainSourcePacket(ActionSourcePacketCache *cache,
                               const ActionEffectSourceBatch *source) {
  if (source->failed) return false;
  if (source->count > cache->capacity) {
    void *allocation = realloc(cache->primitives, source->count * sizeof(*cache->primitives));
    if (!allocation) return false;
    cache->primitives = allocation;
    cache->capacity = source->count;
  }
  if (source->light_count > cache->light_capacity) {
    void *allocation = realloc(cache->lights, source->light_count * sizeof(*cache->lights));
    if (!allocation) return false;
    cache->lights = allocation;
    cache->light_capacity = source->light_count;
  }
  if (source->count)
    memcpy(cache->primitives, source->primitives, source->count * sizeof(*cache->primitives));
  if (source->light_count)
    memcpy(cache->lights, source->lights, source->light_count * sizeof(*cache->lights));
  cache->count = source->count;
  cache->weather_only = source->weather_only;
  cache->light_count = source->light_count;
  return true;
}

/* Only source visibility changes require new particle cells or cloud patches. Camera matrices,
 * output size and the active skybox band are GPU projection inputs and must
 * not rebuild/upload identical source geometry on every repaint. */
static bool UpdateSourceParticleBounds(ActionSourcePacketCache *cache,
    const ActionSceneEffectFrame *frame, const ActionEffectProjectionContext *projection) {
  bool changed = false;
  for (unsigned p = 0; p < cache->particle_count; ++p) {
    const unsigned i = cache->particle_indices[p];
    ActionEffectLocalRect bounds;
    if (!ActionEffectSource_ParticleViewBounds(projection, &frame->authored[i], &bounds))
      bounds = (ActionEffectLocalRect){0};
    const ActionEffectLocalRect *old = &cache->particle_bounds[i];
    changed |= old->x0 != bounds.x0 || old->y0 != bounds.y0 ||
        old->x1 != bounds.x1 || old->y1 != bounds.y1;
    cache->particle_bounds[i] = bounds;
  }
  return changed;
}

static void BuildSourcePacket(ActionSourcePacketCache *cache, const FrameSlot *slot,
    const ActionEffectProjectionContext *projection, unsigned pass, bool lighting, bool particles,
    ActionSourceWorkspace *workspace, ActionEffectRenderScratch *scratch) {
  const bool voxel_scenery=projection->diorama_projection
      ?projection->diorama_projection->voxel_scenery:projection->staged_voxel_scenery;
  const unsigned fog_pass = pass == kActionEffectRenderLayer_Bg1Mist ? kDioramaFog_Floor :
      pass == kActionEffectRenderLayer_Bg2HighAlpha ? kDioramaFog_Marsh : 0;
  const uint8_t voxel_fog_claims = fog_pass &
      (projection->diorama_projection?projection->diorama_projection->voxel_fog_claims:
       projection->staged_voxel_fog_claims);
  const uint64_t *published_claims = projection->diorama_projection
                                         ? projection->diorama_projection->voxel_ground_cover_claims
                                         : projection->staged_ground_cover_claims;
  const bool ground_cover_pass=pass==kActionEffectRenderLayer_Bg1Mist ||
      pass==kActionEffectRenderLayer_WorldDust;
  const uint64_t ground_cover_claims[2]={
      ground_cover_pass?published_claims[0]:0,
      ground_cover_pass?published_claims[1]:0};
  if (!cache->valid) {
    cache->particle_count = 0;
    if (pass < kActionEffectRenderLayer_Count)
      for (unsigned i = 0;
           i < slot->action_scene_effects.authored_count && i < kActionAuthoredMaxInstances; ++i) {
        const ActionEffectInstance *effect = &slot->action_scene_effects.authored[i];
        if (ActionEffectSource_UsesViewBounds(effect) &&
            (effect->render_layer == pass ||
             (ActionEffectReceivers_IsLight(effect->kind) &&
              (ActionEffectReceivers_Layer(effect) == pass ||
               ActionEffectReceivers_SurfaceLayer(effect) == pass))))
          cache->particle_indices[cache->particle_count++] = (uint8_t)i;
      }
  }
  if (cache->particle_count &&
      UpdateSourceParticleBounds(cache, &slot->action_scene_effects, projection))
    cache->valid = false;
  if (!cache->valid || cache->lighting != lighting || cache->particles != particles ||
      cache->voxel_scenery != voxel_scenery || cache->voxel_fog_claims != voxel_fog_claims ||
      memcmp(cache->ground_cover_claims,ground_cover_claims,sizeof(ground_cover_claims)) ||
      cache->atmosphere_unlit != projection->atmosphere_unlit ||
      cache->scenery_exposure_in_mesh != projection->scenery_exposure_in_mesh ||
      cache->scenery_lighting_in_material != projection->scenery_lighting_in_material) {
    ActionEffectSourceBatch source = {.context = *projection,
        .primitives = workspace->primitives, .capacity = kActionSourceMaximumPrimitives,
        .lights = workspace->lights, .light_capacity = kActionSourceMaxLightJobs};
    bool built;
    if (pass < kActionEffectRenderLayer_Count)
      built = ActionSceneDecorationRender_Build(&slot->action_scene_effects, pass,
          lighting, particles, ActionEffectSource_ProjectPoint, ActionEffectSource_ClipBounds,
          &source, &scratch->scene);
    else if (pass == kActionEffectRenderLayer_Count)
      built = ActionSceneEffectRender_Build(&slot->action_scene_effects, lighting, particles,
          ActionEffectSource_ProjectPoint, &source, &scratch->scene);
    else
      built = ActionEffectRender_Build(&slot->action_effects, lighting, particles,
          ActionEffectSource_ProjectPoint, &source, &scratch->spell);
    cache->failed = !built || !RetainSourcePacket(cache, &source);
    cache->scenery_exposure_in_mesh=projection->scenery_exposure_in_mesh;
    cache->scenery_lighting_in_material=projection->scenery_lighting_in_material;
    cache->atmosphere_unlit=projection->atmosphere_unlit;
    cache->voxel_scenery=voxel_scenery;
    cache->voxel_fog_claims=voxel_fog_claims;
    memcpy(cache->ground_cover_claims,ground_cover_claims,sizeof(ground_cover_claims));
    cache->lighting = lighting;
    cache->particles = particles;
    cache->valid = true;
    cache->revision = 0;
  }
}

static void AssignSourceRevision(ActionSourcePacketCache *cache) {
  if (++s_source_revision == 0) ++s_source_revision;
  cache->revision = s_source_revision;
}

static ActionSourcePacketCache *PrepareSourcePacket(const FrameSlot *slot,
    const ActionEffectProjectionContext *projection, unsigned pass,
    bool lighting, bool particles) {
  if (s_source_slot != slot || s_source_timestamp != slot->timestamp_ns) {
    PresentActionEffects_InvalidateSourcePackets();
    s_source_slot = slot;
    s_source_timestamp = slot->timestamp_ns;
    if (s_source_group != slot->diorama_map_group || s_source_room != slot->diorama_map_number) {
      for (unsigned i = 0; i < kActionSourcePacketSlots; ++i) s_source_packets[i].requested = false;
      s_source_group = slot->diorama_map_group;
      s_source_room = slot->diorama_map_number;
    }
  }
  const unsigned category = projection->light_receiver == kActionReceiver_Player    ? 2
                            : projection->light_receiver == kActionReceiver_Enemies ? 3
                            : projection->scenery_lighting_only                     ? 1
                                                                                    : 0;
  const unsigned packet_slot = pass + category * kActionSourceCompositePacketSlots;
  ActionSourcePacketCache *cache = &s_source_packets[packet_slot];
  BuildSourcePacket(cache, slot, projection, pass, lighting, particles,
      &s_source_workspace, &s_action_effect_render_scratch);
  if (!cache->revision) AssignSourceRevision(cache);
  return cache;
}

static bool DrawSourcePacket(ArRenderDevice *device, const FrameSlot *slot,
    const ActionEffectProjectionContext *projection, unsigned pass,
    bool lighting, bool particles, ArRenderBlendMode blend, PresentActionSourceDraw submit) {
  ActionSourcePacketCache *cache = PrepareSourcePacket(slot, projection, pass, lighting, particles);
  cache->requested = true;
  const unsigned packet_slot = (unsigned)(cache - s_source_packets);
  /* Never retain the stack-owned projection. Every repaint supplies its current
   * transform, brightness and motion; packet construction failures still request
   * the owner's full-frame reference recovery. */
  ActionEffectSourceBatch source = {.context = *projection,
      .primitives = cache->primitives, .count = cache->count, .capacity = cache->capacity,
      .lights = cache->lights, .light_count = cache->light_count,
      .light_capacity = cache->light_capacity, .failed = cache->failed,
      .weather_only = cache->weather_only,
      .revision = cache->revision, .packet_slot = packet_slot};
  if (!submit(device, &source, projection->diorama_projection, &slot->action_scene_effects.scenery,
              blend,
              projection->scenery_lighting_only ? 1.f / kActionReceiverMaxIllumination
                                                : ActionEffectBrightness(slot)))
    return false;
  return source.count != 0;
}

static bool DrawSourceDecoration(ArRenderDevice *device, const FrameSlot *slot,
    const ActionEffectProjectionContext *projection, unsigned layer,
    bool lighting, bool particles, ArRenderBlendMode blend, PresentActionSourceDraw submit) {
  return DrawSourcePacket(device, slot, projection, layer, lighting, particles, blend, submit);
}

static bool DrawSourceActors(ArRenderDevice *device, const FrameSlot *slot,
    const ActionEffectProjectionContext *projection, bool spells, PresentActionSourceDraw submit) {
  return DrawSourcePacket(device, slot, projection, kActionEffectRenderLayer_Count + spells,
      slot->action_effect_lighting, slot->action_effect_particles, kArRenderBlendMode_Add, submit);
}

void PresentActionEffects_Draw(ArRenderDevice *device, const FrameSlot *slot,
    ArRenderRectI viewport, const DioramaProjection *diorama_projection) {
  PresentActionEffects_DrawWithSource(device, slot, viewport, diorama_projection, NULL);
}

void PresentActionEffects_DrawWithSource(
    ArRenderDevice *device, const FrameSlot *slot, ArRenderRectI viewport,
    const DioramaProjection *diorama_projection, PresentActionSourceDraw source_draw) {
  if (ActionEffectBrightness(slot) == 0 || (!slot->action_effects.visible_count &&
                !slot->action_scene_effects.visible_count &&
                !slot->action_scene_effects.fireball_smoke.count &&
                !slot->action_scene_effects.decoration_visible_count &&
                !slot->action_scene_effects.authored_count) ||
      (!slot->action_effect_lighting && !slot->action_effect_particles &&
       !slot->action_environmental_effects) ||
      !EffectRenderer_Available())
    return;

  ActionEffectProjectionContext projection = {
    .bg1_camera_x = slot->bg1_camera_x,
    .bg1_camera_y = slot->bg1_camera_y,
    .bg2_camera_x = slot->bg2_camera_x,
    .bg2_camera_y = slot->bg2_camera_y,
    .ws_extra = slot->ws_extra,
    .ws_extra_top = slot->ws_extra_top,
    .visible_x0 = slot->visible_x0,
    .visible_width = slot->visible_width,
    .snes_height = FrameSlot_VisibleHeight(slot),
    .visible_top = slot->visible_top,
    .capture_height = FrameSlot_CaptureHeight(slot),
    .diorama_projection = diorama_projection,
    .atmosphere_unlit = !slot->action_effect_lighting,
    .viewport = {viewport.x, viewport.y, viewport.w, viewport.h},
  };
  ActionEffectRenderBatch *geometry = &s_action_effect_render_scratch.spell;
  ActionSceneEffectRenderBatch *scene_geometry =
      &s_action_effect_render_scratch.scene;
  geometry->vertex_count = geometry->index_count = 0;
  scene_geometry->vertex_count = scene_geometry->index_count = 0;
  if (!source_draw && ((slot->action_effects.visible_count &&
       !ActionEffectRender_Build(
           &slot->action_effects, slot->action_effect_lighting,
           slot->action_effect_particles,
           ActionEffectProjection_ProjectPoint, &projection, geometry)) ||
      (slot->action_scene_effects.visible_count &&
       !ActionSceneEffectRender_Build(
           &slot->action_scene_effects, slot->action_effect_lighting,
           slot->action_effect_particles,
           ActionEffectProjection_ProjectPoint, &projection,
           scene_geometry))))
    return;
  const int actor_vertex_count = scene_geometry->vertex_count;
  const int actor_index_count = scene_geometry->index_count;
  FadeEffectVertices(slot, geometry->vertices, geometry->vertex_count);
  FadeEffectVertices(slot, scene_geometry->vertices, scene_geometry->vertex_count);

  EffectBatch spell_batch = {
    .vertices = geometry->vertices,
    .indices = geometry->indices,
    .vertex_count = geometry->vertex_count,
    .index_count = geometry->index_count,
    .vertex_capacity = kActionEffectRenderMaxVertices,
    .index_capacity = kActionEffectRenderMaxIndices,
  };
  EffectBatch scene_batch = {
    .vertices = scene_geometry->vertices,
    .indices = scene_geometry->indices,
    .vertex_count = scene_geometry->vertex_count,
    .index_count = scene_geometry->index_count,
    .vertex_capacity = kActionSceneEffectRenderMaxVertices,
    .index_capacity = kActionSceneEffectRenderMaxIndices,
  };
  bool spell_submitted =
      !source_draw || DrawSourceActors(device, slot, &projection, true, source_draw);
  bool scene_submitted =
      !source_draw || DrawSourceActors(device, slot, &projection, false, source_draw);
  if (spell_batch.index_count || scene_batch.index_count) {
    spell_submitted = EffectRenderer_Submit(
        device, &spell_batch, kArRenderBlendMode_Add);
    scene_submitted = EffectRenderer_Submit(
        device, &scene_batch, kArRenderBlendMode_Add);
  }

  /* Map-derived world decorations own a separate captured list and reuse the
   * same scratch batch after actor submission. This preserves the actor
   * budget without allocating another workspace. BG2 decorations and bottom
   * atmosphere are submitted by their dedicated depth-ordered passes. */
  bool decoration_submitted = false;
  /* Combat smoke outlives its source actor and follows Particles, independently
   * of the environmental-effects switch. It is matter, never additive light. */
  if (slot->action_effect_particles && slot->action_scene_effects.fireball_smoke.count) {
    if (source_draw) {
      decoration_submitted |= DrawSourceDecoration(device, slot, &projection,
          kActionEffectRenderLayer_WorldSmoke, false, true, kArRenderBlendMode_Alpha, source_draw);
    } else if (ActionSceneDecorationRender_Build(&slot->action_scene_effects,
          kActionEffectRenderLayer_WorldSmoke, false, true,
          ActionEffectProjection_ProjectPoint, ActionEffectProjection_ClipBounds,
          &projection, scene_geometry) && scene_geometry->index_count) {
      scene_batch = SceneBatchView(device,scene_geometry);
      FadeEffectVertices(slot, scene_geometry->vertices, scene_geometry->vertex_count);
      decoration_submitted |= EffectRenderer_Submit(device, &scene_batch, kArRenderBlendMode_Alpha);
    }
  }
  if (source_draw && slot->action_environmental_effects) {
    decoration_submitted |= DrawSourceDecoration(device, slot, &projection,
        kActionEffectRenderLayer_WorldOverlay, true, true, kArRenderBlendMode_Add, source_draw);
    decoration_submitted |= DrawSourceDecoration(device, slot, &projection,
        kActionEffectRenderLayer_WorldDust, false, true, kArRenderBlendMode_Alpha, source_draw);
    if (s_action_surface_light_supported)
      decoration_submitted |=
          DrawSourceDecoration(device, slot, &projection, kActionEffectRenderLayer_ForegroundLight,
                               true, false, kArRenderBlendMode_Light, source_draw);
  }
  if (!source_draw && slot->action_environmental_effects &&
      (slot->action_scene_effects.decoration_visible_count ||
       slot->action_scene_effects.authored_count) &&
      ActionSceneDecorationRender_Build(
          &slot->action_scene_effects, kActionEffectRenderLayer_WorldOverlay, true, true,
          ActionEffectProjection_ProjectPoint, ActionEffectProjection_ClipBounds, &projection,
          scene_geometry) &&
      scene_geometry->index_count) {
    scene_batch = SceneBatchView(device,scene_geometry);
    FadeEffectVertices(slot, scene_geometry->vertices, scene_geometry->vertex_count);
    decoration_submitted = EffectRenderer_Submit(
        device, &scene_batch, kArRenderBlendMode_Add);
  }
  /* Contact clouds are translucent matter, so share the bounded scratch but
   * submit with source alpha after the additive airborne specks. */
  if (!source_draw && slot->action_environmental_effects &&
      (slot->action_scene_effects.decoration_visible_count ||
       slot->action_scene_effects.authored_count) &&
      ActionSceneDecorationRender_Build(
          &slot->action_scene_effects, kActionEffectRenderLayer_WorldDust, false, true,
          ActionEffectProjection_ProjectPoint, ActionEffectProjection_ClipBounds, &projection,
          scene_geometry) &&
      scene_geometry->index_count) {
    scene_batch = SceneBatchView(device,scene_geometry);
    FadeEffectVertices(slot, scene_geometry->vertices, scene_geometry->vertex_count);
    decoration_submitted |= EffectRenderer_Submit(
        device, &scene_batch, kArRenderBlendMode_Alpha);
  }
  if (!source_draw && slot->action_environmental_effects && s_action_surface_light_supported &&
      (slot->action_scene_effects.decoration_visible_count ||
       slot->action_scene_effects.authored_count) &&
      ActionSceneDecorationRender_Build(
          &slot->action_scene_effects, kActionEffectRenderLayer_ForegroundLight, true, false,
          ActionEffectProjection_ProjectPoint, ActionEffectProjection_ClipBounds, &projection,
          scene_geometry) &&
      scene_geometry->index_count) {
    scene_batch = SceneBatchView(device,scene_geometry);
    FadeEffectVertices(slot, scene_geometry->vertices, scene_geometry->vertex_count);
    SubmitSurfaceLight(device, &scene_batch);
  }
  /* One line, once per process: the whole path (WRAM identity -> capture ->
   * projection -> geometry submit) either produced pixels or it did not, and
   * a run's console.log should say which without anyone re-deriving it. The
   * silent version of this is what let a 16-bit read of the animation-bank
   * BYTE reject every spell with no visible symptom but "nothing happens". */
  static bool announced;
  if (!announced && geometry->index_count && spell_submitted) {
    announced = true;
    RuntimeLog_Printf("[action-fx] first spell geometry submitted: %u effect(s), "
            "%d vertices / %d indices (lighting=%d particles=%d)\n",
            slot->action_effects.visible_count, geometry->vertex_count,
            geometry->index_count, slot->action_effect_lighting,
            slot->action_effect_particles);
  }
  static bool announced_scene;
  if (!announced_scene && actor_index_count && scene_submitted) {
    announced_scene = true;
    RuntimeLog_Printf("[action-fx] first scene accent geometry submitted: %u effect(s), "
            "%d vertices / %d indices (lighting=%d particles=%d)\n",
            slot->action_scene_effects.visible_count,
            actor_vertex_count, actor_index_count,
            slot->action_effect_lighting, slot->action_effect_particles);
  }
  static bool announced_decorations;
  if (!announced_decorations && decoration_submitted) {
    announced_decorations = true;
    RuntimeLog_Printf("[action-fx] first map decoration geometry submitted\n");
  }
}

static ActionEffectProjectionContext DecorationProjection(
    const FrameSlot *slot, ArRenderRectI viewport, const DioramaProjection *diorama) {
  return (ActionEffectProjectionContext){
    .bg1_camera_x = slot->bg1_camera_x, .bg1_camera_y = slot->bg1_camera_y,
    .bg2_camera_x = slot->bg2_camera_x, .bg2_camera_y = slot->bg2_camera_y,
    .ws_extra = slot->ws_extra, .ws_extra_top = slot->ws_extra_top,
    .visible_x0 = slot->visible_x0, .visible_width = slot->visible_width,
    .snes_height = FrameSlot_VisibleHeight(slot), .visible_top = slot->visible_top,
    .capture_height = FrameSlot_CaptureHeight(slot), .diorama_projection = diorama,
    .scenery_exposure_in_mesh = diorama != NULL,
    .atmosphere_unlit = !slot->action_effect_lighting,
    /* Flat geometry is target-local; its submission restores viewport offset. */
    .viewport = {diorama ? viewport.x : 0, diorama ? viewport.y : 0,
                 viewport.w, viewport.h},
  };
}

typedef struct ActionSourceRecipe {
  bool requested, lighting, particles, voxel_scenery;
  uint8_t voxel_fog_claims;
  bool scenery_exposure_in_mesh, scenery_lighting_in_material;
  uint64_t ground_cover_claims[2];
} ActionSourceRecipe;

typedef struct ActionSourceWorker {
  HostBackgroundWorker *platform;
  bool stop, busy, ready;
  unsigned group, room;
  unsigned queued, built, accepted;
  const FrameSlot *queued_slot;
  FrameSlot input;
  ActionSourceRecipe recipes[kActionSourcePacketSlots], job[kActionSourcePacketSlots];
  ActionSourcePacketCache packets[kActionSourcePacketSlots];
  ActionSourceWorkspace workspace;
  ActionEffectRenderScratch scratch;
} ActionSourceWorker;

static ActionSourceWorker *s_source_worker;

static ActionSourceRecipe SourceRecipe(const ActionSourcePacketCache *cache) {
  return (ActionSourceRecipe){
    .requested = cache->requested, .lighting = cache->lighting, .particles = cache->particles,
    .voxel_scenery = cache->voxel_scenery,
    .voxel_fog_claims = cache->voxel_fog_claims,
    .scenery_exposure_in_mesh = cache->scenery_exposure_in_mesh,
    .scenery_lighting_in_material = cache->scenery_lighting_in_material,
    .ground_cover_claims = {cache->ground_cover_claims[0], cache->ground_cover_claims[1]},
  };
}

static bool SourceNeedsView(const FrameSlot *slot, unsigned pass, ActionSourceRecipe recipe) {
  if (!recipe.particles) return false;
  for (unsigned j = 0;
       j < slot->action_scene_effects.authored_count && j < kActionAuthoredMaxInstances; ++j) {
    const ActionEffectInstance *e = &slot->action_scene_effects.authored[j];
    if (e->kind == kActionEffect_AuthoredParticleArea && e->render_layer == pass) return true;
  }
  return false;
}

static ActionEffectProjectionContext StagedSourceProjection(
    const FrameSlot *slot, unsigned category, ActionSourceRecipe recipe) {
  ActionEffectProjectionContext context = DecorationProjection(slot, (ArRenderRectI){0}, NULL);
  memcpy(context.staged_ground_cover_claims, recipe.ground_cover_claims,
         sizeof(recipe.ground_cover_claims));
  context.staged_voxel_scenery = recipe.voxel_scenery;
  context.staged_voxel_fog_claims = recipe.voxel_fog_claims;
  context.scenery_exposure_in_mesh = recipe.scenery_exposure_in_mesh;
  context.scenery_lighting_in_material = recipe.scenery_lighting_in_material;
  context.scenery_lighting_only = category != 0;
  context.light_receiver = category == 2   ? kActionReceiver_Player
                           : category == 3 ? kActionReceiver_Enemies
                                           : 0;
  return context;
}

static bool PrepareSourceWorker(HostBackgroundWorker *platform, void *context) {
  ActionSourceWorker *worker = context;
  HostBackgroundWorker_Lock(platform);
  const bool stop = worker->stop;
  HostBackgroundWorker_Unlock(platform);
  if (stop) return false;
  unsigned built = 0;
  for (unsigned i = 0; i < kActionSourcePacketSlots; ++i) {
    const ActionSourceRecipe recipe = worker->job[i];
    ActionSourcePacketCache *cache = &worker->packets[i];
    cache->valid = false;
    const unsigned pass = i % kActionSourceCompositePacketSlots;
    if (!recipe.requested || SourceNeedsView(&worker->input, pass, recipe)) continue;
    const ActionEffectProjectionContext projection = StagedSourceProjection(
        &worker->input, i / kActionSourceCompositePacketSlots, recipe);
    BuildSourcePacket(cache, &worker->input, &projection, pass, recipe.lighting,
        recipe.particles, &worker->workspace, &worker->scratch);
    if (!cache->failed) ++built;
  }
  HostBackgroundWorker_Lock(platform);
  worker->built += built;
  worker->busy = false;
  worker->ready = true;
  HostBackgroundWorker_Unlock(platform);
  return true;
}

void PresentActionEffects_StartSourceWorker(void) {
  if (s_source_worker) return;
  const char *enabled = getenv("AR_CPU_EFFECT_PREP_WORKER");
  if (enabled && strcmp(enabled, "1")) return;
  ActionSourceWorker *worker = calloc(1, sizeof(*worker));
  if (!worker) return;
  worker->platform = HostBackgroundWorker_Start("action-source", PrepareSourceWorker, worker);
  if (worker->platform) {
    s_source_worker = worker;
  } else {
    free(worker);
  }
}

void PresentActionEffects_StopSourceWorker(void) {
  ActionSourceWorker *worker = s_source_worker;
  if (!worker) return;
  HostBackgroundWorker_Lock(worker->platform);
  worker->stop = true;
  HostBackgroundWorker_Unlock(worker->platform);
  HostBackgroundWorker_Wake(worker->platform);
  const uint64_t work_ns = HostBackgroundWorker_Join(worker->platform);
  RuntimeLog_Printf("[effect-worker] queued=%u built=%u accepted=%u work-ms=%.3f\n",
      worker->queued, worker->built, worker->accepted, work_ns / 1e6);
  for (unsigned i = 0; i < kActionSourcePacketSlots; ++i) {
    free(worker->packets[i].primitives);
    free(worker->packets[i].lights);
  }
  free(worker);
  s_source_worker = NULL;
}

void PresentActionEffects_QueueSourcePreparation(const FrameSlot *slot) {
  ActionSourceWorker *worker = s_source_worker;
  /* A single Voxel job never increases the frame queue depth or blocks the
   * frame producer. Ordinary Diorama and flat captures use the inline path. */
  if (!worker || !slot->diorama_voxel_mode || !slot->diorama_active ||
      !HostBackgroundWorker_TryLock(worker->platform)) return;
  bool queued = false;
  if (!worker->busy && !worker->ready && worker->group == slot->diorama_map_group &&
      worker->room == slot->diorama_map_number) {
    for (unsigned i = 0; i < kActionSourcePacketSlots; ++i) queued |= worker->recipes[i].requested;
    if (queued) {
      worker->busy = true;
      worker->queued_slot = slot;
      worker->input = *slot;
      memcpy(worker->job, worker->recipes, sizeof(worker->job));
      ++worker->queued;
    }
  }
  HostBackgroundWorker_Unlock(worker->platform);
  if (queued) HostBackgroundWorker_Wake(worker->platform);
}

/* Light jobs must refer to the retained capture once the worker reuses its own copy. */
static bool RebindSourceLights(ActionSourcePacketCache *cache,
    const FrameSlot *input, const FrameSlot *retained) {
  for (unsigned i = 0; i < cache->light_count; ++i) {
    const ActionMoonlightOcclusion **occlusion = &cache->lights[i].occlusion;
    if (*occlusion == &input->action_scene_effects.scenery)
      *occlusion = &retained->action_scene_effects.scenery;
    else if (*occlusion == &input->action_scene_effects.moonlight)
      *occlusion = &retained->action_scene_effects.moonlight;
    else if (*occlusion)
      return false;
  }
  return true;
}

static void AdoptPreparedPackets(const FrameSlot *owned, const FrameSlot *retained) {
  ActionSourceWorker *worker = s_source_worker;
  /* A late job is optional. The caller still builds any missing packets
   * inline, and later draws can rebuild if the live projection differs. */
  if (!worker || !retained->diorama_voxel_mode ||
      !HostBackgroundWorker_TryLock(worker->platform)) return;
  worker->group = retained->diorama_map_group;
  worker->room = retained->diorama_map_number;
  for (unsigned i = 0; i < kActionSourcePacketSlots; ++i)
    worker->recipes[i] = SourceRecipe(&s_source_packets[i]);
  if (worker->ready && worker->input.timestamp_ns <= owned->timestamp_ns) {
    worker->ready = false;
    if (worker->queued_slot == owned && worker->input.timestamp_ns == owned->timestamp_ns &&
        worker->input.diorama_map_group == retained->diorama_map_group &&
        worker->input.diorama_map_number == retained->diorama_map_number) {
      for (unsigned i = 0; i < kActionSourcePacketSlots; ++i) {
        ActionSourcePacketCache *result = &worker->packets[i];
        ActionSourcePacketCache *cache = &s_source_packets[i];
        const ActionSourceRecipe latest = worker->recipes[i];
        const ActionSourceRecipe prepared = worker->job[i];
        if (!latest.requested || !result->valid || result->failed ||
            latest.lighting != prepared.lighting || latest.particles != prepared.particles ||
            latest.voxel_scenery != prepared.voxel_scenery ||
            latest.voxel_fog_claims != prepared.voxel_fog_claims ||
            latest.scenery_exposure_in_mesh != prepared.scenery_exposure_in_mesh ||
            latest.scenery_lighting_in_material != prepared.scenery_lighting_in_material ||
            memcmp(latest.ground_cover_claims, prepared.ground_cover_claims,
                   sizeof(latest.ground_cover_claims)) ||
            !RebindSourceLights(result, &worker->input, retained))
          continue;
        ActionSourcePacketCache previous = *cache;
        *cache = worker->packets[i];
        worker->packets[i] = previous;
        cache->requested = true;
        AssignSourceRevision(cache);
        ++worker->accepted;
      }
    }
  }
  HostBackgroundWorker_Unlock(worker->platform);
}

void PresentActionEffects_PrepareSourcePackets(const FrameSlot *slot, const FrameSlot *owned) {
  if (!slot || !slot->diorama_active) return;
  /* Prepare only passes consumed by the previous presentation of this room.
   * Particle birth cells still use the current full projection. */
  if (s_source_group != slot->diorama_map_group || s_source_room != slot->diorama_map_number)
    return;
  if(s_source_slot!=slot || s_source_timestamp!=slot->timestamp_ns)
    PresentActionEffects_InvalidateSourcePackets();
  s_source_slot = slot;
  s_source_timestamp = slot->timestamp_ns;
  AdoptPreparedPackets(owned, slot);
  for (unsigned i = 0; i < kActionSourcePacketSlots; ++i) {
    ActionSourcePacketCache *cache = &s_source_packets[i];
    if (!cache->requested) continue;
    const unsigned pass = i % kActionSourceCompositePacketSlots;
    const ActionSourceRecipe recipe = SourceRecipe(cache);
    if (!cache->valid && !SourceNeedsView(slot, pass, recipe)) {
      const ActionEffectProjectionContext projection = StagedSourceProjection(
          slot, i / kActionSourceCompositePacketSlots, recipe);
      (void)PrepareSourcePacket(slot, &projection, pass, recipe.lighting, recipe.particles);
    }
    cache->requested = false;
  }
}

static EffectBatch SceneBatchView(ArRenderDevice *device,ActionSceneEffectRenderBatch *geometry) {
  const bool textured=ActionEffectMasks_UsesTexture(geometry->vertices,geometry->vertex_count);
  const bool ready=!textured||ActionEffectMasks_EnsureTexture(device,&s_action_effect_masks);
  return (EffectBatch){
    .vertices = geometry->vertices, .indices = geometry->indices,
    .vertex_count = geometry->vertex_count, .index_count = geometry->index_count,
    .vertex_capacity = kActionSceneEffectRenderMaxVertices,
    .index_capacity = kActionSceneEffectRenderMaxIndices,
    .texture=textured?s_action_effect_masks:ArRenderTexture_Invalid(),.overflow=!ready,
  };
}

static bool DecorationAttachmentVisible(int plane, const DioramaProjection *projection) {
  switch (plane) {
    case kDioramaPlane_Bg1Far: return projection->voxel_scenery && projection->bg1_plane.valid;
    case SR_PPU_OVERLAY_BG1: return projection->bg1_plane.valid;
    case SR_PPU_OVERLAY_BG2:
      return projection->bg2_plane.valid || projection->bg2_skybox.count;
    case kDioramaPlane_Bg1Hi: return projection->bg1_high_plane.valid;
    case kDioramaPlane_Bg2Hi: return projection->bg2_high_plane.valid;
    default: return false;
  }
}

static bool DrawMaterialLight(PresentActionPlaneEffectContext *context,
    const DioramaProjection *diorama, unsigned receiver) {
  if (!context->slot->action_effect_lighting) return true;
  ActionEffectProjectionContext projection =
      DecorationProjection(context->slot, context->viewport, diorama);
  projection.scenery_lighting_only = true;
  projection.light_receiver = receiver;
  ActionSceneEffectRenderBatch *geometry = &s_action_effect_render_scratch.scene;
  for (unsigned layer = 0; layer < kActionEffectRenderLayer_Count; ++layer) {
    /* Scenery contributions are attached to BG1 materials. Actor receivers
     * also sample lights whose authored volume lives at another depth. */
    if (!receiver && layer != kActionEffectRenderLayer_Bg1Light &&
        layer != kActionEffectRenderLayer_Bg1Plane &&
        layer != kActionEffectRenderLayer_Bg1HighPlane)
      continue;
    if (context->source_draw) {
      /* An empty retained packet is successful; the frame-generation owner
       * separately records any GPU failure and performs full-frame recovery. */
      (void)DrawSourceDecoration(context->device, context->slot, &projection,
          layer, true, false, kArRenderBlendMode_Add, context->source_draw);
    } else {
      if (!ActionSceneDecorationRender_Build(&context->slot->action_scene_effects, layer,
          true, false, ActionEffectProjection_ProjectPoint, ActionEffectProjection_ClipBounds,
          &projection, geometry)) return false;
      for (int v = 0; v < geometry->vertex_count; ++v) {
        geometry->vertices[v].color.r /= kActionReceiverMaxIllumination;
        geometry->vertices[v].color.g /= kActionReceiverMaxIllumination;
        geometry->vertices[v].color.b /= kActionReceiverMaxIllumination;
      }
      EffectBatch batch = SceneBatchView(context->device,geometry);
      if (!EffectRenderer_Submit(context->device, &batch, kArRenderBlendMode_Add)) return false;
    }
  }
  return true;
}

bool PresentActionEffects_DrawSceneryLight(void *userdata, const DioramaProjection *diorama) {
  PresentActionPlaneEffectContext *context = userdata;
  if (!DrawMaterialLight(context, diorama, 0)) return false;
  context->scenery_lighting_in_material = true;
  return true;
}

bool PresentActionEffects_DrawActorLight(void *userdata, const DioramaProjection *diorama,
                                         unsigned receiver) {
  return DrawMaterialLight(userdata, diorama, receiver);
}

static bool DrawBackgroundSourceLayer(PresentActionPlaneEffectContext *context,
    const DioramaProjection *diorama, const ActionDecorationPass *pass, bool submit) {
  const FrameSlot *slot=context->slot;
  ActionEffectProjectionContext projection=DecorationProjection(slot,context->viewport,diorama);
  const unsigned layer=pass->layer;
  const bool lighting=pass->diorama_lighting && slot->action_effect_lighting;
  const bool particles=slot->action_effect_particles;
  if (context->source_draw) {
    ActionSourcePacketCache *cache=PrepareSourcePacket(slot,&projection,layer,lighting,particles);
    if (cache->failed) return false;
    if (!submit) return cache->count>0;
    if (!cache->count) return true;
    return DrawSourceDecoration(context->device,slot,&projection,layer,lighting,particles,
        pass->blend,context->source_draw);
  }
  ActionSceneEffectRenderBatch *geometry=&s_action_effect_render_scratch.scene;
  if (!ActionSceneDecorationRender_Build(&slot->action_scene_effects, layer, lighting, particles,
                                         ActionEffectProjection_ProjectPoint,
                                         ActionEffectProjection_ClipBounds, &projection, geometry))
    return false;
  if (!submit)return geometry->index_count>0;
  if (!geometry->index_count)return true;
  FadeEffectVertices(slot,geometry->vertices,geometry->vertex_count);
  EffectBatch batch=SceneBatchView(context->device,geometry);
  return EffectRenderer_Submit(context->device,&batch,pass->blend);
}

bool PresentActionEffects_DrawSkyWeather(void *userdata, const DioramaProjection *diorama,
                                         bool submit) {
  bool visible=false;
  for (unsigned i=0;i<sizeof(kDecorationPasses)/sizeof(kDecorationPasses[0]);++i) {
    const ActionDecorationPass *pass=&kDecorationPasses[i];
    if (!ActionDecorationPass_InBackgroundSource(pass->layer)) continue;
    const bool result=DrawBackgroundSourceLayer(userdata,diorama,pass,submit);
    if (submit && !result) return false;
    visible|=result;
  }
  return submit || visible;
}

void PresentActionEffects_DrawDioramaPlane(
    void *userdata, int plane, const DioramaProjection *diorama_projection) {
  PresentActionPlaneEffectContext *context = userdata;
  if (!context || ActionEffectBrightness(context->slot) == 0 ||
      !context->slot->action_environmental_effects ||
      (!context->slot->action_scene_effects.decoration_visible_count &&
       !context->slot->action_scene_effects.authored_count &&
       !context->slot->action_scene_effects.visible_count) ||
      !diorama_projection || !EffectRenderer_Available() ||
      !DecorationAttachmentVisible(plane, diorama_projection))
    return;
  const FrameSlot *slot = context->slot;
  ActionEffectProjectionContext projection =
      DecorationProjection(slot, context->viewport, diorama_projection);
  projection.scenery_lighting_in_material = context->scenery_lighting_in_material;
  ActionSceneEffectRenderBatch *geometry = &s_action_effect_render_scratch.scene;
  static bool announced[kActionEffectRenderLayer_Count];
  for (unsigned i = 0; i < sizeof(kDecorationPasses)/sizeof(kDecorationPasses[0]); i++) {
    const ActionDecorationPass *pass = &kDecorationPasses[i];
    if (ActionDecorationPass_InBackgroundSource(pass->layer) &&
        diorama_projection->bg2_skybox.weather_composited)
      continue;
    if (pass->attachment != plane ||
        (pass->finite_plane_only && diorama_projection->bg2_skybox.count)) continue;
    if (pass->layer == kActionEffectRenderLayer_Bg2Alpha && !FrameUsesBg2Alpha(slot))
      continue;
    if (context->source_draw) {
      DrawSourceDecoration(context->device, slot, &projection, pass->layer,
          pass->diorama_lighting, true, pass->blend, context->source_draw);
      continue;
    }
    if (!ActionSceneDecorationRender_Build(&slot->action_scene_effects, pass->layer,
            pass->diorama_lighting, true, ActionEffectProjection_ProjectPoint,
            ActionEffectProjection_ClipBounds, &projection, geometry)) {
      /* A malformed primary batch suppresses its attached atmosphere too. */
      if (pass->blend == kArRenderBlendMode_Add) return;
      continue;
    }
    if (!geometry->index_count) continue;
    FadeEffectVertices(slot, geometry->vertices, geometry->vertex_count);
    EffectBatch batch = SceneBatchView(context->device,geometry);
    if (EffectRenderer_Submit(context->device, &batch, pass->blend) &&
        !announced[pass->layer]) {
      announced[pass->layer] = true;
      RuntimeLog_Printf("[action-fx] first %s geometry submitted (Diorama)\n", pass->label);
    }
  }
}

static ArRenderTexture EnsureActionPlaneEffectTarget(ArRenderDevice *device, int w, int h) {
  if (!ArRenderDevice_IsReady(device) || w <= 0 || h <= 0)
    return ArRenderTexture_Invalid();
  if (ArRenderTexture_IsValid(s_action_plane_effect_target) &&
      s_action_plane_effect_w == w &&
      s_action_plane_effect_h == h)
    return s_action_plane_effect_target;
  ArRenderDevice_DestroyTexture(
      device, s_action_plane_effect_target);
  s_action_plane_effect_target = ArRenderTexture_Invalid();
  s_action_plane_effect_w = w;
  s_action_plane_effect_h = h;
  const ArRenderTextureDesc desc = {
    .width = w,
    .height = h,
    .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Target,
    .filter = kArRenderFilter_Nearest,
    .blend = kArRenderBlendMode_AddPremultiplied,
  };
  if (!ArRenderDevice_CreateTexture(
          device, &desc, &s_action_plane_effect_target)) {
    DisableActionPlaneEffect(device, "premultiplied target creation");
  }
  return s_action_plane_effect_target;
}

static bool DrawAlphaMaskedGeometry(
    ArRenderDevice *device, const FrameSlot *slot, ArRenderRectI viewport,
    ArRenderTexture mask, ArRenderBlendMode blend, ActionSceneEffectRenderBatch *geometry) {
  /* The binary winner mask has white/opaque winning pixels and transparent
   * black elsewhere. Sample it in native screen coordinates: geometry color
   * and alpha are masked together, with no intermediate target or resolves.
   * The caller's scene viewport clips particles at the output edges. */
  for (int i = 0; i < geometry->vertex_count; i++) {
    ArRenderVertex2D *v = &geometry->vertices[i];
    v->tex_coord.x = (slot->visible_x0 + v->position.x * slot->visible_width / viewport.w) /
        kFrameSlotLayerTextureWidth;
    v->tex_coord.y = (v->position.y * FrameSlot_VisibleHeight(slot) / viewport.h -
        slot->visible_top + slot->ws_extra_top) /
        kFrameSlotLayerTextureHeight;
    v->position.x += viewport.x;
    v->position.y += viewport.y;
  }
  const ArRenderDrawState state = {
    .flags = kArRenderDrawState_Blend,
    .blend = blend,
  };
  return ArRenderDevice_DrawGeometryWithState(device, mask, geometry->vertices,
      geometry->vertex_count, geometry->indices, geometry->index_count, &state);
}

static bool DrawActionPlaneEffectFlat(ArRenderDevice *device,
    const FrameSlot *slot, ArRenderRectI viewport, const ActionDecorationPass *pass) {
  const uint8_t render_layer = pass->layer;
  const bool bg1 = pass->mask_plane == SR_PPU_OVERLAY_BG1;
  const bool alpha = pass->blend == kArRenderBlendMode_Alpha;
  const bool mask_ready = bg1 ? s_action_bg1_mask_ready : s_action_bg2_mask_ready;
  const bool mask_has_alpha = bg1 ? s_action_bg1_mask_has_alpha : s_action_bg2_mask_has_alpha;
  const bool mask_valid = bg1 ? slot->action_bg1_mask_valid : slot->action_bg2_mask_valid;
  const ArRenderTexture mask_texture = bg1 ? s_action_bg1_mask_texture : s_action_bg2_mask_texture;
  /* Never reuse stale occlusion after an upload failure. Alpha passes require
   * an alpha mask; opaque legacy masks retain their intermediate-target path. */
  if ((!bg1 || alpha || mask_has_alpha) && !mask_ready) return true;
  if (alpha && !mask_has_alpha) return true;
  if (pass->blend == kArRenderBlendMode_Light &&
      (!mask_has_alpha || !s_action_surface_light_supported))
    return true;
  if (!slot->action_environmental_effects || !mask_valid ||
      (!slot->action_scene_effects.decoration_visible_count &&
       !slot->action_scene_effects.authored_count && !slot->action_scene_effects.visible_count) ||
      !ArRenderTexture_IsValid(mask_texture) || !s_action_plane_blend_supported ||
      !EffectRenderer_Available())
    return true;
  ActionEffectProjectionContext projection = DecorationProjection(slot, viewport, NULL);
  ActionSceneEffectRenderBatch *geometry =
      &s_action_effect_render_scratch.scene;
  if (!ActionSceneDecorationRender_Build(
          &slot->action_scene_effects, render_layer,
          true, true,
          ActionEffectProjection_ProjectPoint,
          ActionEffectProjection_ClipBounds, &projection, geometry) ||
      !geometry->index_count)
    return true;
  FadeEffectVertices(slot, geometry->vertices, geometry->vertex_count);
  const bool textured=ActionEffectMasks_UsesTexture(geometry->vertices,geometry->vertex_count);
  if (mask_has_alpha && !textured) {
    if (!DrawAlphaMaskedGeometry(device, slot, viewport, mask_texture, pass->blend, geometry))
      DisableActionPlaneEffect(device, "masked geometry submit");
    return true;
  }
  const ArRenderTexture target =
      EnsureActionPlaneEffectTarget(device, viewport.w, viewport.h);
  if (!ArRenderTexture_IsValid(target)) return true;

  ArRenderTargetState target_state = {0};
  const ArRenderTargetBeginResult begin = ArRenderDevice_BeginTarget(
      device, target, &target_state);
  if (begin != kArRenderTargetBegin_Ready) {
    if (begin == kArRenderTargetBegin_StateLost) {
      FailActionPlaneTargetState(device, "failed-begin state restore");
      return false;
    }
    DisableActionPlaneEffect(device, "effect-target bind");
    return true;
  }
  const bool target_ready = ArRenderDevice_Clear(
      device, (ArRenderColorF){0.0f, 0.0f, 0.0f, 0.0f});
  if (!target_ready)
    DisableActionPlaneEffect(device, "effect-target clear");
  EffectBatch batch = SceneBatchView(device,geometry);
  bool submitted = false;
  bool masked = false;
  if (target_ready)
    submitted = EffectRenderer_Submit(
        device, &batch, textured && alpha ? kArRenderBlendMode_Alpha : kArRenderBlendMode_Add);
  if (submitted && s_action_plane_blend_supported) {
    const ArRenderRectF src = {
      (float)slot->visible_x0, 0.0f,
      (float)slot->visible_width, (float)FrameSlot_CaptureHeight(slot),
    };
    const ArRenderRectF dst = ArPresentationLayout_CaptureDestination(
        (ArRenderRectI){0, 0, viewport.w, viewport.h},
        FrameSlot_VisibleHeight(slot), slot->visible_top,
        FrameSlot_CaptureHeight(slot), slot->ws_extra_top);
    const ArRenderDrawState mask_state = {
      .flags = kArRenderDrawState_Blend,
      .blend = mask_has_alpha ? kArRenderBlendMode_Modulate : kArRenderBlendMode_Multiply,
    };
    masked = ArRenderDevice_DrawTextureWithState(
        device, mask_texture, &src, &dst, &mask_state);
    /* Textured flat effects need both their density and the winner mask.
     * Multiply premultiplied RGB, and alpha too for fog. Diorama keeps its
     * single batched atlas draw and relies on ordinary plane occlusion. */
    if(masked && textured && alpha) {
      const ArRenderDrawState alpha_mask = {.flags = kArRenderDrawState_Blend,
                                            .blend = kArRenderBlendMode_DestinationAlphaMask};
      masked=ArRenderDevice_DrawTextureWithState(device,mask_texture,&src,&dst,&alpha_mask);
    }
    if (!masked) DisableActionPlaneEffect(device, "winner-mask draw");
  }
  if (!ArRenderDevice_EndTarget(device, &target_state)) {
    FailActionPlaneTargetState(device, "render-state restore");
    return false;
  }
  bool composited = false;
  if (masked && s_action_plane_blend_supported) {
    const ArRenderRectF dst = {
      (float)viewport.x, (float)viewport.y,
      (float)viewport.w, (float)viewport.h,
    };
    const ArRenderDrawState composite={.flags=kArRenderDrawState_Blend,
      .blend=alpha?kArRenderBlendMode_AlphaPremultiplied:kArRenderBlendMode_AddPremultiplied};
    composited = textured
                     ? ArRenderDevice_DrawTextureWithState(device, target, NULL, &dst, &composite)
                     : ArRenderDevice_DrawTexture(device, target, NULL, &dst);
    if (!composited) DisableActionPlaneEffect(device, "masked-target composite");
  }
  static bool announced[kActionEffectRenderLayer_Count];
  if (render_layer < kActionEffectRenderLayer_Count &&
      !announced[render_layer] && composited) {
    announced[render_layer] = true;
    RuntimeLog_Printf("[action-fx] first %s geometry submitted "
            "(flat, winner-masked)\n",
            pass->label);
  }
  return true;
}

bool PresentActionEffects_DrawFlatPlanes(
    ArRenderDevice *device, const FrameSlot *slot, ArRenderRectI viewport) {
  if (ActionEffectBrightness(slot) == 0) return true;
  const float dimming = PresentActionEffects_Bg1Dimming(slot);
  if (dimming > 0 && viewport.w > 0 && viewport.h > 0 && slot->action_bg1_mask_valid &&
      s_action_plane_blend_supported && s_action_bg1_mask_ready && s_action_bg1_mask_has_alpha &&
      ArRenderTexture_IsValid(s_action_bg1_mask_texture)) {
    /* Darken winning BG1 pixels before mist/light. The zero-alpha holes in
     * this mask preserve actors, HUD and other backgrounds. No scene resolve. */
    ActionSceneEffectRenderBatch *geometry = &s_action_effect_render_scratch.scene;
    const ArRenderRectF ramp = PresentActionEffects_Bg1DimmingRamp(slot);
    /* One masked submission; a small grid follows the world-space ramp.
     * Sprite/HUD holes still come from the existing winner mask. */
    const int steps = ramp.w > 0 ? 8 : 1;
    geometry->vertex_count = geometry->index_count = 0;
    for (int row = 0; row <= steps; row++) for (int col = 0; col <= steps; col++) {
      const float u = (float)col/steps, v = (float)row/steps;
      const float x = slot->bg1_camera_x + slot->visible_x0 - slot->ws_extra +
          u*slot->visible_width;
      const float y = slot->bg1_camera_y + v*slot->snes_height;
      const float alpha = SceneryDimming_Amount(dimming,ramp,x,y);
      geometry->vertices[geometry->vertex_count++] =
          (ArRenderVertex2D){{u*viewport.w,v*viewport.h},{0,0,0,alpha},{0,0}};
      if (row == steps || col == steps) continue;
      const int a = row*(steps+1)+col, b = a+steps+1;
      const int32_t indices[] = {a,a+1,b,a+1,b+1,b};
      memcpy(geometry->indices+geometry->index_count,indices,sizeof(indices));
      geometry->index_count += 6;
    }
    if (!DrawAlphaMaskedGeometry(device, slot, viewport, s_action_bg1_mask_texture,
                                 kArRenderBlendMode_Alpha, geometry))
      DisableActionPlaneEffect(device,"temple scenery dimming");
  }
  for (unsigned i = 0; i < sizeof(kDecorationPasses)/sizeof(kDecorationPasses[0]); i++) {
    const ActionDecorationPass *pass = &kDecorationPasses[i];
    if (pass->mask_plane < 0) continue;
    if (!DrawActionPlaneEffectFlat(device, slot, viewport, pass)) return false;
  }
  return true;
}

void PresentActionEffects_Reset(ArRenderDevice *device) {
  ArRenderDevice_DestroyTexture(device,s_action_effect_masks);
  s_action_effect_masks=ArRenderTexture_Invalid();
  PresentActionEffects_InvalidateSourcePackets();
  for (unsigned i = 0; i < sizeof(s_source_packets) / sizeof(s_source_packets[0]); ++i) {
    free(s_source_packets[i].primitives);
    free(s_source_packets[i].lights);
    s_source_packets[i] = (ActionSourcePacketCache){0};
  }
  ArRenderDevice_DestroyTexture(device, s_action_bg1_mask_texture);
  ArRenderDevice_DestroyTexture(device, s_action_bg2_mask_texture);
  ArRenderDevice_DestroyTexture(
      device, s_action_plane_effect_target);
  ArRenderDevice_DestroyTexture(device, s_action_heat_target);
  s_action_bg1_mask_texture = ArRenderTexture_Invalid();
  s_action_bg2_mask_texture = ArRenderTexture_Invalid();
  s_action_plane_effect_target = ArRenderTexture_Invalid();
  s_action_plane_effect_w = s_action_plane_effect_h = 0;
  s_action_plane_blend_supported = true;
  s_action_surface_light_supported = true;
  s_action_heat_target = ArRenderTexture_Invalid();
  ClearActionHeatSavedState();
  s_action_heat_mesh_cache = (ActionHeatMeshCache){0};
  s_action_heat_w = s_action_heat_h = 0;
  s_action_heat_supported = true;
  s_action_heat_engaged = false;
  PresentationUploadMirror_Reset(&s_action_bg1_mask_mirror);
  PresentationUploadMirror_Reset(&s_action_bg2_mask_mirror);
  s_action_bg1_mask_has_alpha = s_action_bg1_mask_ready = false;
  s_action_bg2_mask_has_alpha = false;
  s_action_bg2_mask_ready = false;
}
