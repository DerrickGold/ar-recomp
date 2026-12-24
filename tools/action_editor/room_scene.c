#include "action/action_voxel.h"
#include "action/action_trunk_life.h"
#include "action/action_woodland.h"
/* Whole-room adapter. Pixel sampling, priority splitting, edit application and
 * margin scanout run through the native PPU, never a browser approximation. */
#include "room_scene.h"
#include "action/action_ground_cover_light.h"
#include "action/action_bg_world.h"
#include "action/action_effect_members.h"
#include "action/action_lava_bubbles.h"
#include "actraiser/actraiser_room_profiles.h"
#include "actraiser_game.h"
#include "diorama/diorama_capture_blend.h"
#include "diorama/diorama_camera_policy.h"
#include "diorama/diorama_object_snapshot.h"
#include "deterministic_hash.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct RoomLayer {
  ActionBgWorld *world;
  const DioramaRoomOverride *edits;
  ActionBgLayerPlan plan;
  unsigned bg, page;
  bool page_cycle, native_priority;
  uint8_t *bands;
  ActionLavaBubbles bubbles;
  const ActionVoxelGeometry *cutouts;
} RoomLayer;
struct EditorRoomScene {
  ActionSceneSnapshot assets;
  SrSceneRenderer *renderer;
  RoomLayer layers[2];
  DioramaLayerOrderTable *table;
  DioramaRoomOverride terrain;
  char scenery_error[192];
  ActionRoomSceneFrameState frame;
  ActionEnvironmentScene environment;
  ActionSceneryCaptureCache scenery_cache;
  ActionSceneEffectFrame effects;
  EditorRoomEffectSource default_sources[1024];
  unsigned default_source_count;
  ArRenderRectF timber_guides[1024];
  unsigned timber_guide_count;
  bool default_sources_ready;
  ActionEffectRecipes recipes;
  ActionEffectRecipeError recipe_error;
  uint32_t actor_preview_source;
  int16_t actor_preview_x,actor_preview_y;
  uint16_t actor_preview_start;
  bool actor_preview_enabled;
  ActionEffectActor receiver_actors[2];
  const DioramaObjectSnapshotView *native_capture;
  uint16_t receiver_clock;
  ActionEffectPreviewEvent event;
  SrSceneSurfaces surfaces;
  SrSceneRowPolicy policies[2][224];
  uint16_t vram[32768], palette[256];
  DioramaCapture capture;
  DioramaScene scene;
  DioramaRenderOptions options;
  DioramaBgValidSpanPlan spans;
  DioramaSkyboxView skybox;
  float raster_sensitivity[224], raster_subtexel[224];
  const uint8_t *pixels[kDioramaPlane_Count];
  bool fill_configured[2];
  uint32_t fill_argb[2];
  /* Retain scanout when only the environmental-effects clock
   * advances. Assets are immutable, and successful map edits invalidate it. */
  ActionRoomSceneFrameState raster_frame;
  EditorRoomCamera raster_camera;
  int raster_extra, raster_budget;
  uint8_t raster_section;
  bool raster_reuse, raster_valid;
  bool environmental_effects_enabled;
  unsigned raster_count;
  ActionTrunkAssets *trunk;
  ActionTrunkObserver trunk_observer;
  ActionWoodlandObserver woodland_observer;
  uint32_t *trunk_pixels[3];
  uint32_t *trunk_guard_pixels;
  DioramaTrunkGuardSource trunk_guard;
  uint32_t *voxel_guard_pixels[3];
  DioramaVoxelGuardSource voxel_guard;
  uint64_t guard_generation;
  Action3DMode mode;
  ActionVoxelGeometry *voxel_geometry;
  ActionVoxelAuthoredLayout *voxel_authored_layout;
  ActionVoxelAnimation voxel_animation;
  ActionVoxelAnimationCache voxel_animation_cache;
  unsigned voxel_geometry_phase;
  size_t voxel_pixel_capacity;
};
/* The ending reuses $0701 after a native BG-page handoff. Its separate
 * completion vista owns those pages; the boss-hub island must not claim it. */
static bool RoomVoxelAllowed(const EditorRoomScene *r) {
  return !ActRaiser_IsDeathHeimCompletionScene(r->assets.scene.group,
      r->assets.scene.map, 7, r->frame.bgsc[0], r->frame.bgsc[1]);
}
void EditorRoomScene_TrimVoxelAnimationCache(EditorRoomScene *r) {
  if (r) ActionVoxelAnimationCache_Trim(&r->voxel_animation_cache, r->voxel_geometry);
}

static void ResetVoxelAnimation(EditorRoomScene *r) {
  const ActionRoomScene *scene = &r->assets.scene;
  ActionVoxelAnimationCache_Clear(&r->voxel_animation_cache);
  r->voxel_geometry_phase = 0;
  if (!ActionVoxel_DescribeAnimation(scene, &r->voxel_animation)) return;
  const ActionVoxelBuildSource build_source = {.scene = scene, .terrain = &r->terrain,
    .authored = &r->voxel_authored_layout};
  ActionVoxelCharacterSources sources;
  if (!ActionVoxel_Active(r->voxel_geometry, scene->group, scene->map) ||
      (ActionVoxel_CollectCharacterSources(&build_source, &sources) &&
       !ActionVoxel_UsesAnimatedCharacters(&sources, &r->voxel_animation))) {
    r->voxel_animation = (ActionVoxelAnimation){0};
    return;
  }
  const int slot = ActionVoxelAnimationCache_Select(&r->voxel_animation_cache, 0,
      &build_source, scene);
  ActionVoxelAnimationCache_Store(&r->voxel_animation_cache, slot, r->voxel_geometry);
}

static bool PrepareVoxelAnimation(EditorRoomScene *r) {
  const unsigned phase = r->frame.animation_phase;
  const ActionVoxelAnimation *animation = &r->voxel_animation;
  if (r->mode != kAction3D_Voxel || !RoomVoxelAllowed(r) ||
      phase >= animation->phases || phase == r->voxel_geometry_phase) return true;
  const ActionRoomScene *scene = &r->assets.scene;
  ActionVoxelBuildSource build_source = {.scene = scene, .terrain = &r->terrain,
    .authored = &r->voxel_authored_layout};
  const int matched = ActionVoxel_MatchAnimationPhase(scene, animation,
      scene->characters + animation->offset + phase * animation->bytes);
  const int slot = ActionVoxelAnimationCache_Select(&r->voxel_animation_cache, matched,
      &build_source, scene);
  const ActionVoxelGeometry *next =
      ActionVoxelAnimationCache_Acquire(&r->voxel_animation_cache, slot);
  if (!next || next != r->voxel_geometry) {
    if (!next) {
      ActionRoomScene *source = malloc(sizeof(*source));
      ActionVoxelGeometry *built = ActionVoxel_Create();
      bool ok = source && built;
      if (ok) {
        *source = *scene;
        build_source.scene = source;
        ok = ActionRoomScene_BuildCharacters(scene, r->frame.game_frame, phase,
            source->characters, sizeof(source->characters)) &&
            ActionVoxel_BuildFromSource(built, &build_source,
                ActionVoxel_SettingsForRoom(scene->group, scene->map));
      }
      free(source);
      if (!ok) { ActionVoxel_Release(built); return false; }
      next = built;
      ActionVoxelAnimationCache_Store(&r->voxel_animation_cache, slot, next);
    }
    ActionVoxel_Release(r->voxel_geometry);
    r->voxel_geometry = (ActionVoxelGeometry *)next;
    r->scene.voxel_geometry = ActionVoxel_Active(next, scene->group, scene->map) ? next : NULL;
    r->raster_valid = false;
  } else ActionVoxel_Release(next);
  r->voxel_geometry_phase = phase;
  return true;
}
const ActionSurfaceField *EditorRoomScene_SurfaceField(const EditorRoomScene *r,unsigned index){
  if(!r||index>=kActionSurfaceFieldKinds)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i){const ActionEffectRecipe *e=&r->recipes.records[i];
    if (e->surface_field && ActionSurfaceField_Index(e->kind) == (int)index &&
        e->group == r->assets.scene.group && e->room == r->assets.scene.map &&
        e->terrain == r->assets.terrain_profile)
      return &r->recipes.surface_fields[e->surface_field-1];}
  return ActionSurfaceField_Bundled((unsigned)index);
}
const ActionProjectileField *EditorRoomScene_ProjectileField(const EditorRoomScene *r,
                                                             unsigned index) {
  if(!r||index>=kActionProjectileFieldKinds)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i){const ActionEffectRecipe *e=&r->recipes.records[i];
    if (e->projectile_field && ActionProjectileField_Index(e->kind) == (int)index &&
        e->group == r->assets.scene.group && e->room == r->assets.scene.map &&
        e->terrain == r->assets.terrain_profile)
      return &r->recipes.projectile_fields[e->projectile_field-1];}
  return ActionProjectileField_Bundled((unsigned)index);
}
const ActionArcField *EditorRoomScene_ArcField(const EditorRoomScene *r,unsigned index){
  if(!r||index>=kActionArcFieldKinds)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i){const ActionEffectRecipe *e=&r->recipes.records[i];
    if (e->arc_field && ActionArcField_Index(e->kind) == (int)index &&
        e->group == r->assets.scene.group && e->room == r->assets.scene.map &&
        e->terrain == r->assets.terrain_profile)
      return &r->recipes.arc_fields[e->arc_field-1];}
  return ActionArcField_Bundled((unsigned)index);
}
const ActionGlowField *EditorRoomScene_GlowField(const EditorRoomScene *r) {
  if(!r)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if(e->glow_field&&e->group==r->assets.scene.group&&e->room==r->assets.scene.map&&
       e->terrain==r->assets.terrain_profile)return &r->recipes.glow_fields[e->glow_field-1];
  }
  const ActionGlowField *field=ActionGlowField_Bundled(r->assets.scene.group,r->assets.scene.map);
  return field?field:ActionGlowField_Bundled(2,3);
}
const ActionCastleField *EditorRoomScene_CastleField(const EditorRoomScene *r) {
  if(!r)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if(e->castle_field&&e->group==r->assets.scene.group&&e->room==r->assets.scene.map&&
       e->terrain==r->assets.terrain_profile)return &r->recipes.castle_fields[e->castle_field-1];
  }
  return ActionCastleField_Bundled(
      r->assets.scene.group == 2 && r->assets.scene.map >= 2 ? r->assets.scene.map : 3);
}
const ActionMarshField *EditorRoomScene_MarshField(const EditorRoomScene *r) {
  if(!r)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if(e->marsh_field&&e->group==r->assets.scene.group&&e->room==r->assets.scene.map&&
       e->terrain==r->assets.terrain_profile)return &r->recipes.marsh_fields[e->marsh_field-1];
  }
  return ActionMarshField_Bundled();
}
const ActionMoonField *EditorRoomScene_MoonField(const EditorRoomScene *r) {
  if(!r)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if(e->moon_field&&e->group==r->assets.scene.group&&e->room==r->assets.scene.map&&
       e->terrain==r->assets.terrain_profile)return &r->recipes.moon_fields[e->moon_field-1];
  }
  return ActionMoonField_Bundled();
}
const ActionWaterField *EditorRoomScene_WaterField(const EditorRoomScene *r) {
  if(!r)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if(e->water_field&&e->group==r->assets.scene.group&&e->room==r->assets.scene.map&&
       e->terrain==r->assets.terrain_profile)return &r->recipes.water_fields[e->water_field-1];
  }
  return ActionWaterField_Bundled();
}
const ActionAtmosphereField *EditorRoomScene_AtmosphereField(const EditorRoomScene *r) {
  if(!r)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if (e->atmosphere_field && e->group == r->assets.scene.group &&
        e->room == r->assets.scene.map && e->terrain == r->assets.terrain_profile)
      return &r->recipes.atmosphere_fields[e->atmosphere_field - 1];
  }
  return ActionAtmosphereField_Bundled(r && r->assets.scene.group == 1 &&
                                               r->assets.scene.map >= 2 && r->assets.scene.map <= 4
                                           ? r->assets.scene.map
                                           : 2);
}
double EditorRoomScene_WaterFieldMapScale(const EditorRoomScene *r,unsigned axis) {
  if(!r||axis>1)return 1;
  ActionRoomSceneFrameRequest probe = r->assets.frame;
  probe.camera_x = probe.camera_y = 256;
  ActionRoomSceneFrameState frame;
  if(!ActionRoomScene_BuildFrameState(&r->assets.scene,&probe,&frame))return 1;
  const int32_t *camera=axis?frame.layer_camera_y:frame.layer_camera_x;
  return camera[1]>0?256.0/camera[1]:1;
}
const ActionRayField *EditorRoomScene_RayField(const EditorRoomScene *r) {
  if(!r)return NULL;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if(e->field&&e->group==r->assets.scene.group&&e->room==r->assets.scene.map&&
       e->terrain==r->assets.terrain_profile)return &r->recipes.fields[e->field-1];
  }
  return ActionRayField_Bundled();
}
double EditorRoomScene_RayFieldMapScale(const EditorRoomScene *r, unsigned axis) {
  if (!r || axis > 1) return 1;
  ActionRoomSceneFrameRequest probe = r->assets.frame;
  probe.camera_x = probe.camera_y = 256;
  ActionRoomSceneFrameState frame;
  if (!ActionRoomScene_BuildFrameState(&r->assets.scene, &probe, &frame)) return 1;
  const int32_t *camera = axis ? frame.layer_camera_y : frame.layer_camera_x;
  const float position = (camera[0] + camera[1]) * .5f;
  return position > 0 ? 256 / position : 1;
}

static int CompareTimberGuides(const void *a, const void *b) {
  const ArRenderRectF *left = a, *right = b;
  if (left->y != right->y) return left->y < right->y ? -1 : 1;
  return (left->x > right->x) - (left->x < right->x);
}

/* Refresh bounded region sources on recipe edits, without rescanning the room
 * or touching the live render frame. Disabled fields keep editable guides. */
static bool RegionSource(unsigned kind) {
  return kind == kActionEffect_TempleGroundMist || kind == kActionEffect_TempleDust ||
         kind == kActionEffect_CaveAmbientLight || kind == kActionEffect_TempleGrit ||
         kind == kActionEffect_TowerWindowLight || kind == kActionEffect_CastleLight ||
         kind == kActionEffect_CastleMist || kind == kActionEffect_CastleSky ||
         kind == kActionEffect_CastleWater || ActionEffectMembers_WaterLimit(kind) != 0;
}
static void RefreshRegionSources(EditorRoomScene *r) {
  const unsigned group=r->assets.scene.group, room=r->assets.scene.map;
  const ActionAtmosphereField *atmosphere=group==1?ActionAtmosphereField_Bundled(room):NULL;
  const ActionCastleField *castle=group==2?ActionCastleField_Bundled(room):NULL;
  const ActionWaterField *water=group==1&&room==2?ActionWaterField_Bundled():NULL;
  uint32_t atmosphere_id=0xc2000000u|(room<<8),castle_id=0xca000000u|room,water_id=0xc2000200u;
  for(unsigned i=0;i<r->recipes.count;++i) {
    const ActionEffectRecipe *e=&r->recipes.records[i];
    if(e->group!=group||e->room!=room||e->terrain!=r->assets.terrain_profile)continue;
    if (e->atmosphere_field) {
      atmosphere = &r->recipes.atmosphere_fields[e->atmosphere_field - 1];
      atmosphere_id = e->source;
    }
    if(e->castle_field){castle=&r->recipes.castle_fields[e->castle_field-1];castle_id=e->source;}
    if(e->water_field){water=&r->recipes.water_fields[e->water_field-1];water_id=e->source;}
  }
  unsigned count=0;
  for(unsigned i=0;i<r->default_source_count;++i)
    if (!RegionSource(r->default_sources[i].effect.kind))
      r->default_sources[count++] = r->default_sources[i];
  r->default_source_count=count;
  if(!atmosphere&&!castle&&!water)return;
  ActionRoomSceneFrameRequest request=r->assets.frame;
  request.camera_x=request.camera_y=request.game_frame=0;
  ActionRoomSceneFrameState frame;
  ActionEnvironmentScene scene;
  if(!ActionRoomScene_BuildFrameState(&r->assets.scene,&request,&frame)||
      !ActionEnvironmentScene_FromRoom(&scene,&r->assets.scene,&frame))return;
  ActionSceneEffectFrame sample={0};
  if(atmosphere)ActionAtmosphereField_Capture(&scene,&sample,atmosphere,atmosphere_id);
  if(castle)ActionCastleField_Capture(&scene,&sample,castle,castle_id);
  if(water)ActionWaterField_Capture(&scene,&sample,water,water_id);
  for(unsigned i=0;i<sample.decoration_count&&r->default_source_count<1024;++i) {
    const bool bg2=sample.decorations[i].projection_plane==kActionEffectProjectionPlane_Bg2High;
    r->default_sources[r->default_source_count++]=(EditorRoomEffectSource){
        .effect=sample.decorations[i],.map_scale_x=bg2?EditorRoomScene_WaterFieldMapScale(r,0):1,
        .map_scale_y=bg2?EditorRoomScene_WaterFieldMapScale(r,1):1};
  }
}

unsigned EditorRoomScene_DefaultSourceCount(EditorRoomScene *r) {
  if (!r) return 0;
  if (r->default_sources_ready) return r->default_source_count;
  r->default_sources_ready = true;
  const unsigned width = r->assets.scene.bg[0].pages_wide * 256u;
  const unsigned height = r->assets.scene.bg[0].pages_high * 256u;
  float map_scale[2][2] = {{1, 1}, {1, 1}};
  ActionRoomSceneFrameRequest probe = r->assets.frame;
  probe.camera_x = probe.camera_y = 256;
  ActionRoomSceneFrameState p;
  if (ActionRoomScene_BuildFrameState(&r->assets.scene, &probe, &p))
    for (unsigned axis = 0; axis < 2; ++axis) {
      const int32_t *camera = axis ? p.layer_camera_y : p.layer_camera_x;
      const float positions[2] = {camera[1], (camera[0] + camera[1]) * .5f};
      for (unsigned plane = 0; plane < 2; ++plane)
        if (positions[plane] > 0) map_scale[plane][axis] = 256 / positions[plane];
    }
  ActionSceneEffectFrame sample = {0};
  const ActionSurfaceField *surfaces[kActionSurfaceFieldKinds];
  ActionEffectRecipes_SurfaceFields(&r->recipes, r->assets.scene.group, r->assets.scene.map,
                                    r->assets.terrain_profile, surfaces);
  for (unsigned y = 0; y < height; y += 224)
    for (unsigned x = 0; x < width; x += 256) {
      ActionRoomSceneFrameRequest request = r->assets.frame;
      request.camera_x = x;
      request.camera_y = y;
      request.game_frame = 0;
      ActionRoomSceneFrameState frame;
      ActionEnvironmentScene scene;
      if (!ActionRoomScene_BuildFrameState(&r->assets.scene, &request, &frame) ||
          !ActionEnvironmentScene_FromRoom(&scene, &r->assets.scene, &frame))
        continue;
      memset(&sample, 0, sizeof(sample));
      memcpy(scene.surface_fields,surfaces,sizeof(surfaces));
      ActionMapEnvironmentScene_Capture(&scene, &sample, NULL);
      ActionEnvironmentScene_Capture(&scene, &sample);
      /* Capture only once while inventorying the room. These silhouettes are
       * derived from terrain, so expose the actual timber rather than the
       * camera-local origin of its aggregate render record. */
      for (unsigned i = 0; i < sample.bloodpool.timber_count; ++i) {
        const ActionBloodpoolTimber *t = &sample.bloodpool.timber[i];
        const ArRenderRectF guide = {t->x0, t->y, t->x1 - t->x0, 2};
        bool found = false;
        for (unsigned j = 0; j < r->timber_guide_count; ++j)
          if (!memcmp(&guide, &r->timber_guides[j], sizeof(guide))) { found = true; break; }
        if (!found && r->timber_guide_count < 1024)
          r->timber_guides[r->timber_guide_count++] = guide;
      }
      for (unsigned i = 0; i < sample.decoration_count; ++i) {
        const ActionEffectInstance *e = &sample.decorations[i];
        bool found = false;
        for (unsigned j = 0; j < r->default_source_count; ++j)
          if (r->default_sources[j].effect.kind == e->kind &&
              r->default_sources[j].effect.generation == e->generation)
            found = true;
        if (found) continue;
        if (r->default_source_count == 1024) return r->default_source_count;
        EditorRoomEffectSource *source = &r->default_sources[r->default_source_count++];
        source->effect = *e;
        /* Catalogue guides use the light layer's native coordinates. Map
         * handles invert its scroll ratio to operate in BG1 map pixels. */
        source->map_scale_x = source->map_scale_y = 1;
        if (e->projection_plane == kActionEffectProjectionPlane_BetweenBackgrounds ||
            e->projection_plane == kActionEffectProjectionPlane_Bg2) {
          const unsigned plane =
              e->projection_plane == kActionEffectProjectionPlane_BetweenBackgrounds ? 1 : 0;
          source->map_scale_x = map_scale[plane][0];
          source->map_scale_y = map_scale[plane][1];
        }
      }
    }
  /* A log can span several metatiles. One guide per continuous exposed edge
   * is enough to reach its shared controls and avoids a row of stacked icons. */
  qsort(r->timber_guides, r->timber_guide_count, sizeof(r->timber_guides[0]), CompareTimberGuides);
  unsigned count = 0;
  for (unsigned i = 0; i < r->timber_guide_count; ++i) {
    const ArRenderRectF next = r->timber_guides[i];
    ArRenderRectF *last = count ? &r->timber_guides[count-1] : NULL;
    if (last && last->y == next.y && next.x <= last->x + last->w)
      last->w = fmaxf(last->x + last->w, next.x + next.w) - last->x;
    else r->timber_guides[count++] = next;
  }
  r->timber_guide_count = count;
  RefreshRegionSources(r);
  return r->default_source_count;
}
const EditorRoomEffectSource *EditorRoomScene_DefaultSource(EditorRoomScene *r, unsigned index) {
  return index < EditorRoomScene_DefaultSourceCount(r) ? &r->default_sources[index] : NULL;
}

unsigned EditorRoomScene_DefaultGuideCount(EditorRoomScene *r, unsigned index) {
  const EditorRoomEffectSource *s = EditorRoomScene_DefaultSource(r, index);
  if (!s) return 0;
  switch (s->effect.kind) {
  case kActionEffect_BloodpoolWater: case kActionEffect_BloodpoolMist:
    return (unsigned)EditorRoomScene_MarshField(r)->SpanCount[0];
  case kActionEffect_BloodpoolAir:
    return (unsigned)EditorRoomScene_MarshField(r)->SpanCount[0] * 2;
  case kActionEffect_BloodpoolTimber: return r->timber_guide_count;
  case kActionEffect_BloodpoolMoonlight: case kActionEffect_BloodpoolMoonReflection:
  case kActionEffect_BloodpoolCloud: return 1;
  case kActionEffect_TempleGroundMist: return 1;
  case kActionEffect_ForestLeaves: return 1;
  case kActionEffect_TempleDust: return (unsigned)EditorRoomScene_AtmosphereField(r)->Counts[1];
  case kActionEffect_CaveAmbientLight:
    return (unsigned)EditorRoomScene_AtmosphereField(r)->Counts[0];
  case kActionEffect_TempleGrit: return (unsigned)EditorRoomScene_AtmosphereField(r)->Counts[2];
  case kActionEffect_TowerWindowLight:
    return (unsigned)EditorRoomScene_AtmosphereField(r)->Counts[3];
  case kActionEffect_CastleMist: case kActionEffect_CastleSky: return 1;
  case kActionEffect_CastleWater: return (unsigned)EditorRoomScene_CastleField(r)->WaterSurface[3];
  case kActionEffect_AitosLavaPit: case kActionEffect_AitosLavaReservoir: return 1;
  default: return 0;
  }
}
bool EditorRoomScene_DefaultGuide(EditorRoomScene *r, unsigned index, unsigned guide,
                                  ArRenderRectF *bounds) {
  if (!bounds || guide >= EditorRoomScene_DefaultGuideCount(r, index)) return false;
  const unsigned kind = r->default_sources[index].effect.kind;
  if (kind == kActionEffect_TempleGroundMist || kind == kActionEffect_AitosLavaPit ||
      kind == kActionEffect_AitosLavaReservoir) {
    const ActionEffectInstance *e = &r->default_sources[index].effect;
    const ActionEffectLocalRect *rect = &e->geometry.data.rect;
    *bounds = (ArRenderRectF){e->world_x + rect->x0, e->world_y + rect->y0,
        rect->x1 - rect->x0, rect->y1 - rect->y0};
    if(kind==kActionEffect_AitosLavaReservoir) {
      const ActionSurfaceField *f=EditorRoomScene_SurfaceField(r,1);
      if(f&&f->UpLight[0]>0) {
        bounds->x -= f->UpLight[2];
        bounds->w += 2 * f->UpLight[2];
        bounds->y = e->world_y - f->UpLight[1];
        bounds->h = f->UpLight[1] + 16;
      }
    }
    return true;
  }
  if (kind == kActionEffect_ForestLeaves) {
    const ActionRayField *f = EditorRoomScene_RayField(r);
    const float top =
        fmaxf(f->bounds[1], f->values[kActionRay_OriginY] + f->values[kActionRay_LeafOriginY]);
    const float bottom =
        fminf(f->bounds[3], f->values[kActionRay_OriginY] + f->values[kActionRay_LeafOriginY] +
                                f->values[kActionRay_LeafTravelY]);
    *bounds = (ArRenderRectF){f->bounds[0], top, f->bounds[2]-f->bounds[0], fmaxf(0,bottom-top)};
    return bounds->w > 0 && bounds->h > 0;
  }
  if (kind == kActionEffect_TempleDust || kind == kActionEffect_CaveAmbientLight ||
      kind == kActionEffect_TempleGrit || kind == kActionEffect_TowerWindowLight) {
    const ActionAtmosphereField *f = EditorRoomScene_AtmosphereField(r);
    if (kind == kActionEffect_TempleDust) {
      const float *a = ActionAtmosphereField_Area(f,guide);
      const float left=fmaxf(0,a[0]), top=fmaxf(0,a[1]);
      *bounds=(ArRenderRectF){left,top,fmaxf(0,fminf(EditorRoomScene_Width(r),a[2])-left),
          fmaxf(0,fminf(EditorRoomScene_Height(r),a[3])-top)};
    } else if (kind == kActionEffect_CaveAmbientLight) {
      const float *a = ActionAtmosphereField_Ambient(f,guide);
      const float radius=a[2]+fabsf(a[4])*a[3];
      *bounds=(ArRenderRectF){a[0]-radius,a[1]-a[3],radius*2,a[3]*2};
    } else if (kind == kActionEffect_TempleGrit) {
      const float *a = ActionAtmosphereField_Grit(f,guide);
      *bounds=(ArRenderRectF){a[0]-4,a[1],8,fmaxf(1,a[2]-a[1])};
    } else {
      const float *a = ActionAtmosphereField_Tower(f,guide);
      float left=INFINITY,right=-INFINITY,top=INFINITY,bottom=-INFINITY;
      for(unsigned row=0;row<5;++row) {
        const float y=f->TowerRows[row],x=a[0]+(y-a[1])*a[2],radius=f->TowerWidths[row];
        left = fminf(left, x - radius);
        right = fmaxf(right, x + radius);
        top = fminf(top, y);
        bottom = fmaxf(bottom, y);
      }
      *bounds=(ArRenderRectF){left,top,right-left,bottom-top};
    }
    return bounds->w > 0 && bounds->h > 0;
  }
  if (kind == kActionEffect_CastleMist || kind == kActionEffect_CastleWater ||
      kind == kActionEffect_CastleSky) {
    const ActionCastleField *f=EditorRoomScene_CastleField(r);
    if(kind==kActionEffect_CastleMist)
      *bounds=(ArRenderRectF){f->Floor[0],f->Floor[2]-(2*(f->MistShape[0]+f->MistShape[1])+2),
          f->Floor[1]-f->Floor[0],2*(f->MistShape[0]+f->MistShape[1])+2};
    else if(kind==kActionEffect_CastleSky)
      *bounds = (ArRenderRectF){f->SkyAnchor[0] - f->SkyShape[0], f->SkyAnchor[1] - f->SkyShape[1],
                                f->SkyShape[0] * 2, f->SkyShape[1] * 2};
    else {
      if(!(r->default_sources[index].effect.source_mask & (1u<<guide)))return false;
      *bounds = (ArRenderRectF){f->WaterSurface[0] + guide * f->WaterSurface[2], f->WaterSurface[1],
                                f->WaterSurface[2], 16};
    }
    return bounds->w > 0 && bounds->h > 0;
  }
  const ActionMarshField *m = EditorRoomScene_MarshField(r);
  const ActionMoonField *f = EditorRoomScene_MoonField(r);
  if (kind == kActionEffect_BloodpoolTimber) *bounds = r->timber_guides[guide];
  else if (kind == kActionEffect_BloodpoolAir) {
    const float bank = guide & 1 ? m->spans[guide/2][1] - m->InsectRegion[0] :
                                  m->spans[guide/2][0] + m->InsectRegion[0];
    const float rx = m->InsectMotion[2] + m->InsectMotion[4], ry = m->InsectMotion[6];
    *bounds = (ArRenderRectF){bank-rx, m->InsectRegion[1]-ry, rx*2, m->InsectRegion[2]+ry*2};
  } else if (kind == kActionEffect_BloodpoolWater || kind == kActionEffect_BloodpoolMist) {
    const float top =
        kind == kActionEffect_BloodpoolMist ? m->Surface[0] + m->MistWindow[0] : m->Surface[1];
    const float bottom =
        kind == kActionEffect_BloodpoolMist ? m->Surface[0] + m->MistWindow[1] : m->Surface[2];
    *bounds = (ArRenderRectF){m->spans[guide][0], top, m->spans[guide][1] - m->spans[guide][0],
                              bottom - top};
  } else if (kind == kActionEffect_BloodpoolMoonlight) {
    *bounds = (ArRenderRectF){f->Anchor[0]-8, f->Anchor[1]-8, 16, 16};
  } else if (kind == kActionEffect_BloodpoolCloud) {
    *bounds = (ArRenderRectF){f->Anchor[0]+f->CloudMotion[2]-f->CloudShape[0],
        f->Anchor[1]+f->CloudMotion[5]-f->CloudShape[1], f->CloudShape[0]*2, f->CloudShape[1]*2};
  } else {
    *bounds = (ArRenderRectF){f->Anchor[0] + f->ReflectionGlow[0] - f->ReflectionGlow[2],
                              f->Anchor[1] + f->ReflectionGlow[1] - f->ReflectionGlow[3],
                              f->ReflectionGlow[2] * 2, f->ReflectionGlow[3] * 2};
  }
  return true;
}

static int Wrap(int x, unsigned size) {
  int v = x % (int)size;
  return v < 0 ? v + (int)size : v;
}
static void Coordinates(const RoomLayer *l, int *x, int *y) {
  if (l->page_cycle) {
    *x = Wrap(*x, 32) + (l->page & 1) * 32;
    *y = Wrap(*y, 32) + (l->page >> 1) * 32;
  } else if (l->plan.source != kActionBgSource_WorldMap) {
    *x = Wrap(*x, ActionBgWorld_TileWidth(l->world));
    *y = Wrap(*y, ActionBgWorld_TileHeight(l->world));
  } else if (l->plan.wrap_world_x) {
    *x = Wrap(*x, ActionBgWorld_TileWidth(l->world));
  }
}
static uint32_t Lookup(void *context, int32_t x, int32_t y, uint16_t *entry) {
  RoomLayer *l = context;
  Coordinates(l, &x, &y);
  return ActionBgWorld_Lookup(l->world, x, y, entry) == kActionBgLookup_Tile;
}
static uint32_t Span(void *context, int32_t x, int32_t y, int32_t step,
                      uint32_t capacity, const uint16_t **entries, int64_t *stride) {
  RoomLayer *l = context;
  Coordinates(l, &x, &y);
  unsigned width = l->page_cycle ? 32 : ActionBgWorld_TileWidth(l->world);
  if (l->page_cycle || l->plan.source != kActionBgSource_WorldMap || l->plan.wrap_world_x) {
    unsigned n = step > 0 ? width - (unsigned)x % width : (unsigned)x % width + 1;
    if (capacity > n) capacity = n;
  }
  ptrdiff_t words = 0;
  size_t count = ActionBgWorld_LookupSpan(l->world, x, y, step, capacity, entries, &words);
  *stride = words;
  return (uint32_t)count;
}
static uint32_t Band(void *context, int32_t x, int32_t y, uint16_t entry, uint8_t *band) {
  RoomLayer *l = context;
  Coordinates(l, &x, &y);
  const unsigned w = ActionBgWorld_TileWidth(l->world), h = ActionBgWorld_TileHeight(l->world);
  if (x < 0 || y < 0 || (unsigned)x >= w || (unsigned)y >= h) return 0;
  *band = l->bands ? l->bands[(size_t)y * w + x] : (entry & 0x2000) ? 2 : 1;
  return 1;
}
static uint32_t Edit(void *context, int32_t x, int32_t y, SrPpuCaptureTile *tile) {
  RoomLayer *l = context;
  const DioramaRoomOverride *r = l->edits;
  int cx = x >= 0 ? x / 2 : (x - 1) / 2, cy = y >= 0 ? y / 2 : (y - 1) / 2;
  const bool native_page = l->plan.source != kActionBgSource_WorldMap && !l->page_cycle &&
      ActionBgWorld_TileWidth(l->world) == 32 && ActionBgWorld_TileHeight(l->world) == 32;
  ActionBgRowPolicy row = {.edge = kActionBgEdge_Clamp};
  if (native_page && r->stamp_layers[l->bg].count)
    (void)ActionBgLayerPlan_ResolveRow(&l->plan, y * 8 - (int)l->plan.camera_y - 1, &row);
  const DioramaTileStamp *stamp = DioramaLayerOrder_ExtendedRowStampAt(
      &r->stamp_layers[l->bg], cx, cy, native_page ? 16 : 0, native_page ? 16 : 0, row.edge);
  int metatile = -1;
  *tile = (SrPpuCaptureTile){0};
  if (stamp) {
    cx = stamp->x;
    cy = stamp->y;
    unsigned q = (y & 1) * 2 + (x & 1);
    tile->entry = stamp->words[q];
    tile->band =
        l->native_priority ? ((tile->entry & 0x2000) ? 2 : 1) : (stamp->bands >> (q * 2)) & 3;
    tile->flags = SR_PPU_CAPTURE_TILE_REPLACE | (stamp->blank ? SR_PPU_CAPTURE_TILE_BLANK : 0);
    if (!stamp->blank) metatile = stamp->metatile;
  } else {
    uint8_t id;
    Coordinates(l, &x, &y);
    if ((!r->pixel_layers[l->bg].count && !l->bubbles.characters && !l->cutouts) ||
        ActionBgWorld_Lookup(l->world, x, y, &tile->entry) != kActionBgLookup_Tile ||
        !ActionBgWorld_LookupMetatile(l->world, x, y, &id)) return 0;
    cx = x / 2;
    cy = y / 2;
    metatile = id;
    tile->band = (tile->entry & 0x2000) ? 2 : 1;
    if (!l->native_priority) Band(l, x, y, tile->entry, &tile->band);
  }
  const bool bubble=!stamp && ActionLavaBubbles_Character(&l->bubbles,
      (unsigned)metatile,tile->entry,x,y,tile->character);
  if (bubble)
    tile->flags |= SR_PPU_CAPTURE_TILE_REPLACE | SR_PPU_CAPTURE_TILE_FOLLOW_POLICY |
                   SR_PPU_CAPTURE_TILE_CHARACTER;
  const DioramaPixelEdit *edit = DioramaLayerOrder_PixelEditAt(r, l->bg, cx, cy, metatile);
  if (edit) for (unsigned row = 0; row < 8; ++row) {
    unsigned at = (y & 1) * 8 + row, shift = (x & 1) ? 0 : 8;
    tile->black_rows[row] = (uint8_t)(edit->black[at] >> shift);
    tile->transparent_rows[row] = (uint8_t)(edit->transparent[at] >> shift);
  }
  const bool cutout = ActionVoxel_CutoutRows(l->cutouts, x, y, tile->transparent_rows);
  return tile->band < 3 && (stamp || edit || bubble || cutout);
}
static bool EnvironmentTileEdit(void *context, unsigned bg, int x, int y,
                                ActionEnvironmentTileEdit *out) {
  EditorRoomScene *r = context;
  if (bg >= 2) return false;
  RoomLayer *l = &r->layers[bg];
  SrPpuCaptureTile tile;
  if (!Edit(l, x, y, &tile)) {
    uint16_t word;
    if (!Lookup(l, x, y, &word)) return false;
    tile = (SrPpuCaptureTile){.entry = word, .band = (word & 0x2000) ? 2 : 1};
    if (!l->native_priority) (void)Band(l, x, y, word, &tile.band);
  }
  *out = (ActionEnvironmentTileEdit){.entry = tile.entry,
                                     .band = tile.band,
                                     /* Both paths above resolve the actual world word. */
                                     .replace = 1,
                                     .blank = (tile.flags & SR_PPU_CAPTURE_TILE_BLANK) != 0};
  memcpy(out->black, tile.black_rows, 8);
  memcpy(out->transparent, tile.transparent_rows, 8);
  out->custom_character=(tile.flags&SR_PPU_CAPTURE_TILE_CHARACTER)!=0;
  if(out->custom_character)memcpy(out->character,tile.character,32);
  return true;
}
EditorRoomScene *EditorRoomScene_CreateConfigured(const ActionSceneSnapshot *assets,
    const char *scenery,Action3DMode mode,char *error,size_t error_size) {
  if (!assets) return NULL;
  EditorRoomScene *r = calloc(1, sizeof(*r));
  if (!r) return NULL;
  r->assets = *assets;
  r->raster_reuse = true;
  r->environmental_effects_enabled = true;
#ifndef __EMSCRIPTEN__
  /* Native oracle switch; the offline WASM module has no process environment. */
  const char *reuse = getenv("AR_EDITOR_RASTER_CACHE");
  if (reuse && strcmp(reuse, "0") == 0) r->raster_reuse = false;
#endif
  r->renderer = sr_scene_renderer_create();
  if (!r->renderer) { EditorRoomScene_Destroy(r); return NULL; }
  for (unsigned bg = 0; bg < 2; ++bg) {
    const ActionRoomSceneBg *b = &assets->scene.bg[bg];
    r->layers[bg] = (RoomLayer){.world = ActionBgWorld_Create(), .bg = bg, .edits = &r->terrain};
    const ActionBgImmutableInput input = {
      .map = b->map, .map_size = b->map_size, .metatiles = b->metatiles,
      .metatile_size = sizeof(b->metatiles), .world_width = b->pages_wide * 256,
      .world_height = b->pages_high * 256, .word_mask = kActionRoomSceneTileWordMask,
      .attributes = (uint8_t)(ActionRoomScene_BgAttributes(&assets->scene, bg + 1) >> 8),
      .metatile_words_big_endian = true,
    };
    if (!r->layers[bg].world || !ActionBgWorld_UpdateImmutable(r->layers[bg].world, &input)) {
      EditorRoomScene_Destroy(r);
      return NULL;
    }
  }
  r->options = (DioramaRenderOptions){.visible_planes = UINT32_MAX,
    .skybox = kDioramaSky_Only, .margin_fix = true, .depth_shade = 0.25f,
    .edge_aa = true, .depth_of_field = true, .rim_light = true,
    .stack_grouping = true, .skybox_prefilter = true, .priority_surface = true};
  r->scene = (DioramaScene){.render = &r->options, .voxel_mode = true,
    .map_group = assets->scene.group, .map_number = assets->scene.map};
  const ActionRoomSceneFrameRequest request=assets->frame;
  if (!ActionRoomScene_BuildFrameState(&r->assets.scene,&request,&r->frame) ||
      !ActionEnvironmentScene_FromRoom(&r->environment,&r->assets.scene,&r->frame)) {
    EditorRoomScene_Destroy(r);
    return NULL;
  }
  r->mode=mode;
  r->scene.voxel_mode=mode==kAction3D_Voxel;
  if(scenery) {
    if(EditorRoomScene_Configure(r,scenery))return r;
    if(error&&error_size)snprintf(error,error_size,"%s",r->scenery_error);
    EditorRoomScene_Destroy(r);
    return NULL;
  }
  r->voxel_geometry=ActionVoxel_Create();
  if (!r->voxel_geometry ||
      (RoomVoxelAllowed(r) &&
       !ActionVoxel_Build(r->voxel_geometry, &assets->scene, NULL,
                          ActionVoxel_SettingsForRoom(assets->scene.group, assets->scene.map)))) {
    EditorRoomScene_Destroy(r);
    return NULL;
  }
  r->scene.voxel_geometry =
      RoomVoxelAllowed(r) &&
              ActionVoxel_Active(r->voxel_geometry, assets->scene.group, assets->scene.map)
          ? r->voxel_geometry
          : NULL;
  ResetVoxelAnimation(r);
  r->scene.trunk_settings=DioramaTrunk_Resolve(assets->scene.group,assets->scene.map,NULL);
  if(r->scene.trunk_settings.enabled) {
    r->trunk=malloc(sizeof(*r->trunk));
    if (!r->trunk || !ActionTrunk_Build(r->trunk, &r->assets.scene, NULL)) {
      EditorRoomScene_Destroy(r);
      return NULL;
    }
    r->scene.trunk=r->trunk;
  }
  return r;
}
EditorRoomScene *EditorRoomScene_Create(const ActionSceneSnapshot *assets) {
  return EditorRoomScene_CreateConfigured(assets,NULL,kAction3D_Voxel,NULL,0);
}
Action3DMode EditorRoomScene_3DMode(const EditorRoomScene *r) {
  return r ? r->mode : kAction3D_Off;
}
void EditorRoomScene_Set3DMode(EditorRoomScene *r, Action3DMode mode) {
  if (!r || mode < kAction3D_Off || mode > kAction3D_Voxel || r->mode == mode) return;
  r->mode = mode;
  r->scene.voxel_mode = mode == kAction3D_Voxel;
  r->scene.voxel_geometry =
      mode == kAction3D_Voxel && RoomVoxelAllowed(r) &&
              ActionVoxel_Active(r->voxel_geometry, r->assets.scene.group, r->assets.scene.map)
          ? r->voxel_geometry
          : NULL;
  r->scene.trunk_settings =
      DioramaTrunk_ResolveForMode(mode, r->assets.scene.group, r->assets.scene.map, &r->terrain);
  r->raster_valid = false;
  r->trunk_guard = (DioramaTrunkGuardSource){0};
  r->voxel_guard = (DioramaVoxelGuardSource){0};
}
void EditorRoomScene_Destroy(EditorRoomScene *r) {
  if (!r) return;
  ActionVoxelAuthoredLayout_Clear(&r->voxel_authored_layout);
  ActionVoxelAnimationCache_Clear(&r->voxel_animation_cache);
  ActionVoxel_Release(r->voxel_geometry);
  for (unsigned bg = 0; bg < 2; ++bg) {
    ActionBgWorld_Destroy(r->layers[bg].world);
    free(r->layers[bg].bands);
  }
  for(unsigned i=0;i<3;++i) {
    free(r->trunk_pixels[i]);
    free(r->voxel_guard_pixels[i]);
  }
  free(r->trunk_guard_pixels);
  free(r->trunk);
  sr_scene_renderer_destroy(r->renderer);
  if (r->table) { DioramaLayerOrder_ClearTable(r->table); free(r->table); }
  DioramaLayerOrder_ClearRoom(&r->terrain);
  free(r);
}
static bool BuildBgPlan(const EditorRoomScene *r,
                        const ActionRoomSceneFrameState *f, ActionBgPlan *out) {
  const ActionRoomScene *s = &r->assets.scene;
  ActionBgFrameState state = {.map_group = s->group, .map_number = s->map,
      .death_heim_progress = kActRaiserDeathHeimProgress_FinalBossBeaten,
      .decorative_padding_enabled = true};
  for (unsigned bg = 0; bg < 2; bg++)
    state.layer[bg] = (ActionBgLayerState){
      .camera_x = (uint16_t)f->layer_camera_x[bg],
      .camera_y = (uint16_t)f->layer_camera_y[bg],
      .world_width = s->bg[bg].pages_wide * 256,
      .world_height = s->bg[bg].pages_high * 256,
      .bgsc = f->bgsc[bg], .tilemap_base = (f->bgsc[bg] & 0xfc) << 8};
  return ActionBgPlan_Build(&state, out);
}

bool EditorRoomScene_BgPolicy(const EditorRoomScene *r, int x, int y,
                              uint32_t clock, bool defaults, ActionBgPlan *out, int camera_x[2]) {
  if (!r || !out || x < 0 || y < 0 || x > 65535 || y > 65535) return false;
  ActionRoomSceneFrameRequest request = r->assets.frame;
  request.camera_x = x;
  request.camera_y = y;
  request.game_frame = clock;
  ActionRoomSceneFrameState frame;
  if (!ActionRoomScene_BuildFrameState(&r->assets.scene, &request, &frame) ||
      !BuildBgPlan(r, &frame, out)) return false;
  if (camera_x)
    for (unsigned bg = 0; bg < 2; bg++) camera_x[bg] = frame.layer_camera_x[bg];
  return defaults || r->scene.voxel_geometry ||
         DioramaTrunk_ApplyBgPolicyForMode(r->mode, r->assets.scene.group, r->assets.scene.map,
                                           &r->terrain, out);
}

bool EditorRoomScene_Configure(EditorRoomScene *r, const char *text) {
  if (!r || !text) return false;
  r->scenery_error[0] = 0;
  DioramaLayerOrderTable *table = calloc(1, sizeof(*table));
  DioramaRoomOverride *terrain = calloc(1, sizeof(*terrain));
  if (!table || !terrain) {
    snprintf(r->scenery_error, sizeof(r->scenery_error),
             "Not enough memory to preview these scenery edits. Previous scene retained.");
    free(table);
    free(terrain);
    return false;
  }
  DioramaRoomOverride *current = NULL;
  bool ok = true;
  unsigned line_number = 0;
  for (const char *at = text; *at && ok;) {
    char line[2048];
    ++line_number;
    size_t n = strcspn(at, "\n");
    if (n >= sizeof(line)) { ok = false; break; }
    memcpy(line, at, n);
    line[n] = 0;
    at += n;
    if (*at) ++at;
    line[strcspn(line, ";#")] = 0;
    char *s = line;
    while (*s == ' ' || *s == '\t' || *s == '\r')
      ++s;
    if (!*s) continue;
    if (*s == '[') {
      char *end = strchr(s, ']');
      if (!end) { ok = false; break; }
      *end = 0;
      uint8_t g, m, section;
      current = NULL;
      if (DioramaLayerOrder_ParseScopedSection(s + 1, &g, &m, &section) &&
          g == r->assets.scene.group && m == r->assets.scene.map) {
        current = DioramaLayerOrder_FindOrAddSection(table, g, m, section);
        if (!current) ok = false;
      }
    } else if (current && !DioramaLayerOrder_ParseLine(current, s, NULL)) ok = false;
  }
  if(!ok)snprintf(r->scenery_error,sizeof(r->scenery_error),
      "Invalid or oversized scenery record at line %u. Previous scene retained.",line_number);
  const uint8_t section = ActRaiser_IsDeathHeimCompletionScene(
      r->assets.scene.group, r->assets.scene.map, 7,
      r->assets.frame.bgsc_override[0], r->assets.frame.bgsc_override[1]) &&
      r->assets.frame.bgsc_override_mask == 3
      ? kDioramaLayerSection_DeathHeimCompletion : kDioramaLayerSection_Room;
  const DioramaRoomOverride *base = DioramaLayerOrder_FindSection(table,
      r->scene.map_group, r->scene.map_number, section);
  if (ok && base) {
    ok = DioramaLayerOrder_ForTerrain(base, r->assets.terrain_profile, terrain);
    if (!ok)
      snprintf(r->scenery_error, sizeof(r->scenery_error),
               "Scenery edits exceed this terrain's record capacity. Previous scene retained.");
  }
  ActionBgPlan policy;
  if (ok) {
    const bool generic_voxel =
        r->scene.voxel_geometry ||
        (!r->voxel_geometry && r->mode == kAction3D_Voxel && RoomVoxelAllowed(r) &&
         ActionVoxel_Room(r->assets.scene.group, r->assets.scene.map));
    ok =
        EditorRoomScene_BgPolicy(r, 0, 0, 0, true, &policy, NULL) &&
        (generic_voxel || DioramaTrunk_ApplyBgPolicyForMode(r->mode, r->assets.scene.group,
                                                            r->assets.scene.map, terrain, &policy));
    if (!ok)
      snprintf(r->scenery_error, sizeof(r->scenery_error),
               "Row bands must stay ordered and separate throughout camera travel, within screen "
               "or background height. Previous scene retained.");
  }
  uint8_t *bands[2] = {0};
  for (unsigned bg = 0; ok && bg < 2; ++bg) {
    if (!DioramaLayerOrder_VirtualLayerHasClassification(&terrain->virtual_layers[bg])) continue;
    const ActionBgWorld *world = r->layers[bg].world;
    const unsigned w = ActionBgWorld_TileWidth(world), h = ActionBgWorld_TileHeight(world);
    bands[bg] = malloc((size_t)w * h);
    if (!bands[bg]) { ok = false; break; }
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        uint16_t word = 0;
        uint8_t id = 0;
        ActionBgWorld_Lookup(world, x, y, &word);
        ActionBgWorld_LookupMetatile(world, x, y, &id);
        bands[bg][(size_t)y * w + x] =
            (uint8_t)DioramaLayerOrder_VirtualBand(terrain, bg, x / 2, y / 2, id, word);
    }
  }
  ActionTrunkAssets *trunk=NULL;
  const DioramaTrunkSettings settings =
      DioramaTrunk_Resolve(r->assets.scene.group, r->assets.scene.map, terrain);
  if(ok&&settings.enabled) {
    trunk = malloc(sizeof(*trunk));
    ok = trunk && ActionTrunk_Build(trunk, &r->assets.scene, terrain);
  }
  /* Keep the current frame and its cached phases valid until the edit builds. */
  const ActionRoomScene *scene = &r->assets.scene;
  const ActionVoxelProfile profile = ActionVoxel_ProfileForRoom(scene->group, scene->map);
  const bool rebuild_voxel = ok && RoomVoxelAllowed(r) && (!r->voxel_geometry ||
      (ActionVoxel_Room(scene->group, scene->map) &&
        !ActionVoxel_Active(r->voxel_geometry, scene->group, scene->map)) ||
      !DioramaLayerOrder_VoxelGeometryInputsEqual(&r->terrain, terrain,
          ActionVoxel_UsesBg2Characters(profile, scene->map)));
  ActionVoxelGeometry *new_geometry=NULL;
  ActionVoxelAuthoredLayout *authored_layout = NULL;
  if(rebuild_voxel) {
    ActionVoxelGeometry *target=r->voxel_geometry;
    if(!target||r->voxel_animation.phases)target=new_geometry=ActionVoxel_Create();
    const ActionVoxelBuildSource build_source = {.scene = scene, .terrain = terrain,
      .authored = &authored_layout};
    ok=target && ActionVoxel_BuildFromSource(target,&build_source,
        ActionVoxel_SettingsForRoom(r->assets.scene.group,r->assets.scene.map));
    if(!ok) {
      const char *reason=target?ActionVoxel_BuildError(target):NULL;
      snprintf(r->scenery_error,sizeof(r->scenery_error),"%s",reason&&*reason?reason:
          "Unable to build the edited Voxel surfaces. Previous scene retained.");
    }
  }
  if (ok) {
    if(new_geometry) {
      ActionVoxel_Release(r->voxel_geometry);
      r->voxel_geometry=new_geometry;
    }
    free(r->trunk);
    r->trunk = trunk;
    r->scene.trunk = trunk;
    r->scene.trunk_settings = settings;
    memset(&r->trunk_observer,0,sizeof(r->trunk_observer));
    memset(&r->woodland_observer,0,sizeof(r->woodland_observer));
    for (unsigned bg = 0; bg < 2; ++bg) {
      free(r->layers[bg].bands);
      r->layers[bg].bands = bands[bg];
    }
    if (r->table) { DioramaLayerOrder_ClearTable(r->table); free(r->table); }
    DioramaLayerOrder_ClearRoom(&r->terrain);
    r->table = table;
    r->terrain = *terrain;
    r->options.layers = table;
    if (rebuild_voxel) {
      ActionVoxelAuthoredLayout_Clear(&r->voxel_authored_layout);
      r->voxel_authored_layout = authored_layout;
      ResetVoxelAnimation(r);
    }
    r->scene.voxel_geometry =
        r->mode == kAction3D_Voxel && RoomVoxelAllowed(r) &&
                ActionVoxel_Active(r->voxel_geometry, r->assets.scene.group, r->assets.scene.map)
            ? r->voxel_geometry
            : NULL;
    r->scene.trunk_settings.enabled &= r->mode == kAction3D_Voxel;
    r->raster_valid = false;
    r->trunk_guard = (DioramaTrunkGuardSource){0};
    r->voxel_guard = (DioramaVoxelGuardSource){0};
  } else {
    if(!r->scenery_error[0])snprintf(r->scenery_error,sizeof(r->scenery_error),
        "Unable to prepare these scenery edits. Previous scene retained.");
    ActionVoxelAuthoredLayout_Clear(&authored_layout);
    ActionVoxel_Release(new_geometry);
    free(trunk);
    free(bands[0]);
    free(bands[1]);
    DioramaLayerOrder_ClearTable(table);
    free(table);
    DioramaLayerOrder_ClearRoom(terrain);
  }
  free(terrain);
  return ok;
}
const char *EditorRoomScene_SceneryError(const EditorRoomScene *r) {
  return r?r->scenery_error:"No room is loaded.";
}
bool EditorRoomScene_PreviewBinding(EditorRoomScene *r, bool enabled, uint32_t source, int x, int y,
                                    unsigned start) {
  if(!r||x<-2048||x>16384||y<-2048||y>16384||start>65535)return false;
  r->actor_preview_enabled = enabled;
  r->actor_preview_source = source;
  r->actor_preview_x = x;
  r->actor_preview_y = y;
  r->actor_preview_start = start;
  return true;
}
unsigned EditorRoomScene_TerrainProfile(const EditorRoomScene *r) {
  return r?r->assets.terrain_profile:0;
}
bool EditorRoomScene_NativeSection(const EditorRoomScene *r, int x, int y, uint32_t frame,
                                   unsigned *section) {
  if(!r || !section || x<0 || y<0 || x>65535 || y>65535)return false;
  ActionRoomSceneFrameRequest request=r->assets.frame;
  request.camera_x = x;
  request.camera_y = y;
  request.game_frame = frame;
  ActionRoomSceneFrameState state;
  ActionEnvironmentScene environment;
  if(!ActionRoomScene_BuildFrameState(&r->assets.scene,&request,&state) ||
      !ActionEnvironmentScene_FromRoom(&environment,&r->assets.scene,&state))return false;
  if(ActRaiser_IsDeathHeimCompletionScene(r->assets.scene.group,r->assets.scene.map,
      7,state.bgsc[0],state.bgsc[1])) {
    *section=kDioramaLayerSection_DeathHeimCompletion;return true;
  }
  ActionSceneEffectFrame *effects=calloc(1,sizeof(*effects));
  if(!effects)return false;
  environment.suppress_default_glow_field=ActionEffectRecipes_ReplacesGlowField(&r->recipes,
      environment.group,environment.room,r->assets.terrain_profile);
  ActionEffectRecipes_SurfaceFields(&r->recipes,environment.group,environment.room,
      r->assets.terrain_profile,environment.surface_fields);
  ActionMapEnvironmentScene_Capture(&environment,effects,NULL);
  *section=kDioramaLayerSection_Room;
  if(!effects->decoration_overflow)for(unsigned i=0;i<effects->decoration_count;++i)
    if(effects->decorations[i].kind==kActionEffect_AitosWaterfall) {
      *section=kDioramaLayerSection_AitosWaterfall;break;
    }
  free(effects);
  return true;
}
void EditorRoomScene_SetNativeCapture(EditorRoomScene *r,const DioramaObjectSnapshotView *capture) {
  r->native_capture=capture;
  memset(&r->trunk_observer,0,sizeof(r->trunk_observer));
  memset(&r->woodland_observer,0,sizeof(r->woodland_observer));
}

static void ApplyNativeAccents(ActionSceneEffectFrame *effects,
                               const DioramaActorAccentSnapshot *accents) {
  effects->effect_count=accents->effect_count;
  memcpy(effects->effects,accents->effects,accents->effect_count*sizeof(*effects->effects));
  for(unsigned i=0;i<effects->effect_count;++i)
    if(effects->effects[i].flags&kActionEffectFlag_Visible)++effects->visible_count;
  effects->fireball_smoke=accents->smoke;
  for (unsigned i = 0;
       i < accents->dust_count && effects->decoration_count < kActionSceneDecorationMaxInstances;
       ++i) {
    effects->decorations[effects->decoration_count++]=accents->dust[i];
    if(accents->dust[i].flags&kActionEffectFlag_Visible)++effects->decoration_visible_count;
  }
}
void EditorRoomScene_AdvanceReceivers(EditorRoomScene *r, unsigned mask, const int x[2],
                                      const int feet_y[2], uint32_t clock) {
  if(!r)return;
  const unsigned ticks=(uint16_t)(clock-r->receiver_clock);
  for(unsigned i=0;i<2;++i) {
    ActionEffectActor actor={.generation=i+1,.x=x[i],.y=feet_y[i]-24,.feet_y=feet_y[i],
      .body_radius=8,.visible=(mask>>i)&1,.player=i==0,.priority=2};
    actor.vy=ticks&&ticks<=4?(int16_t)((actor.y-r->receiver_actors[i].y)/(int)ticks):0;
    ActionEffectActor_UpdateWake(
        &actor, r->receiver_actors[i].visible ? &r->receiver_actors[i] : NULL, ticks);
    r->receiver_actors[i]=actor;
  }
  r->receiver_clock=(uint16_t)clock;
}
static void CaptureBindingPreview(EditorRoomScene *r) {
  if(!r->actor_preview_enabled)return;
  for(unsigned i=0;i<r->recipes.count;++i){const ActionEffectRecipe *e=&r->recipes.records[i];
    if (!e->emitter || !e->actor.target || e->source != r->actor_preview_source ||
        e->group != r->environment.group || e->room != r->environment.room ||
        e->terrain != r->assets.terrain_profile)
      continue;
    const ActionEffectActorSelector *a=&e->actor;
    const uint16_t age=(uint16_t)(r->environment.clock-r->actor_preview_start);
    r->effects.actors[0] = (ActionEffectActor){.generation = 1,
                                               .source = a->source,
                                               .parent_source = a->parent,
                                               .animation = a->animation,
                                               .state = a->state_first,
                                               .visual = a->visual_first,
                                               .handler = a->handler,
                                               .resume = a->resume,
                                               .age = age,
                                               .phase_ticks = age,
                                               .x = r->actor_preview_x,
                                               .y = r->actor_preview_y,
                                               .bank = 0x7e,
                                               .priority = 2,
                                               .visible = 1,
                                               .player = a->target == 2};
    r->effects.actor_count = 1;
    return;
  }
}
void EditorRoomScene_SetEvent(EditorRoomScene *r, const ActionEffectPreviewEvent *event) {
  if (r) r->event = event ? *event : (ActionEffectPreviewEvent){0};
}
static int Min(int a, int b) { return a < b ? a : b; }
static int Max(int a, int b) { return a > b ? a : b; }
static uint16_t Extent(ActionBgExtentMode mode, uint16_t value) {
  return mode == kActionBgExtent_Fixed ? value : UINT16_MAX;
}
bool EditorRoomScene_ResolveCamera(const EditorRoomScene *r, int x, int y,
    uint32_t frame, int extra_x, int budget, const DioramaView *view,
    DioramaSkyMode skybox, EditorRoomCamera *out) {
  if (!r || !out || x < 0 || y < 0 || x > 65535 || y > 65535 || extra_x < 0 ||
      extra_x > 128 || budget < 0 || budget > 64) return false;
  const int native_max_x = Max(0, (int)EditorRoomScene_Width(r) - 256);
  const int native_max_y = Max(0, (int)EditorRoomScene_Height(r) - 224);
  int maximum_y = Max(0, native_max_y - 1);
  if (r->native_capture)
    maximum_y = Max(maximum_y, Min(r->native_capture->camera_y, native_max_y));
  x = Min(x, native_max_x);
  y = Min(y, maximum_y);
  ActionBgPlan plan;
  if (!EditorRoomScene_BgPolicy(r, x, y, frame, false, &plan, NULL)) return false;
  *out = (EditorRoomCamera){.x = x, .y = y, .maximum_y = maximum_y};
  const bool voxel_mode = r->mode == kAction3D_Voxel;
  const bool voxel_ready = voxel_mode && (r->scene.voxel_geometry ||
      (r->trunk && r->scene.trunk_settings.enabled));
  const ActionVoxelProfile profile =
      ActionVoxel_ProfileForRoom(r->assets.scene.group, r->assets.scene.map);
  for (unsigned bg = 0; bg < 2; ++bg) {
    const bool edits = DioramaCameraPolicy_HasEdits(&r->terrain, bg);
    const bool world_apron = DioramaCameraPolicy_WorldApron(&plan.layer[bg]);
    if ((voxel_mode && ActionVoxel_BackgroundApron(profile, bg) && world_apron) ||
        DioramaCameraPolicy_NeedsBgApron(&r->terrain, bg, edits, world_apron,
            view ? view->viewport.w : 16, view ? view->viewport.h : 10) ||
        DioramaCameraPolicy_VoxelCaptureApron(voxel_ready, bg, world_apron))
      out->bg_apron_mask |= 1u << bg;
  }
  /* The camera solver must see the same available columns as projection.
   * Ordinary travel margins still come from the room's native BG plan. */
  int before, after;
  DioramaCameraPolicy_HorizontalMargins(&plan, &r->terrain, extra_x, &before, &after);
  const DioramaCapture capture = DioramaCameraPolicy_Capture(&plan, &r->terrain,
      x, y, extra_x, budget, out->bg_apron_mask);
  DioramaRenderOptions options = r->options;
  options.skybox = r->scene.trunk_settings.enabled ? kDioramaSky_Only : skybox;
  DioramaScene scene = r->scene;
  scene.render = &options;
  int lo, hi;
  if (view && capture.horizontal_bounds.valid &&
      Diorama_ResolveCaptureCameraRange(&capture, view, &scene, x, &lo, &hi)) {
    before = Max(0, lo);
    after = Max(0, (int)EditorRoomScene_Width(r) - 256 - hi);
  }
  if (!ActionCameraAxisBounds_Resolve(EditorRoomScene_Width(r), 256, before, after, &out->travel))
    return false;
  out->minimum_x = out->travel.minimum;
  out->maximum_x = out->travel.maximum;
  if (r->native_capture) {
    /* The live camera can enter a margin that the editor normally avoids.
     * Keep the recorded origin reachable, while scenery parallax keeps the
     * usual travel interval and object coverage still checks the footprint. */
    const int recorded_x = Max(0, Min(r->native_capture->camera_x, native_max_x));
    out->minimum_x = Min(out->minimum_x, recorded_x);
    out->maximum_x = Max(out->maximum_x, recorded_x);
  }
  out->x = Max(out->minimum_x, Min(x, out->maximum_x));
  return true;
}
bool EditorRoomScene_MeasureView(const EditorRoomScene *r, uint32_t frame,
    int extra, int vertical, const DioramaView *view, DioramaSkyMode skybox,
    const EditorRoomCamera *camera, unsigned bg, ArRenderRectF *footprint, int *fill) {
  if (!r || !view || !camera || bg > 1 || !footprint || !fill) return false;
  ActionBgPlan plan;
  int camera_x[2];
  if(r->scene.trunk_settings.enabled)skybox=kDioramaSky_Only;
  if (!EditorRoomScene_BgPolicy(r, camera->x, camera->y, frame, false, &plan, camera_x))
    return false;
  const ActionBgLayerPlan *layer = &plan.layer[bg];
  *fill = bg == 1 && skybox == kDioramaSky_Only ? 2 :
      !DioramaCameraPolicy_FiniteLayer(layer) ? 1 : 0;
  if (*fill == 2) { *footprint = (ArRenderRectF){0}; return true; }
  DioramaCapture capture = DioramaCameraPolicy_Capture(&plan, &r->terrain,
      camera->x, camera->y, extra, vertical, camera->bg_apron_mask);
  capture.camera_y = camera->y;
  capture.bg2_camera_y = plan.layer[1].camera_y;
  capture.bg2_world_height = plan.layer[1].world_height;
  capture.bg2_vertical_ratio = r->assets.scene.video_profile[10];
  capture.bg2_scroll_valid = true;
  DioramaRenderOptions options = r->options;
  options.skybox = skybox;
  DioramaScene scene = r->scene;
  scene.render = &options;
  if (!Diorama_ResolveCaptureFootprint(&capture, view, &scene,
      bg ? SR_PPU_OVERLAY_BG2 : SR_PPU_OVERLAY_BG1, footprint)) return false;
  footprint->x += camera_x[bg] - extra;
  footprint->y += layer->camera_y + 1 - capture.authentic_y0;
  return true;
}
static bool RasterMatches(const EditorRoomScene *r, const ActionRoomSceneFrameState *frame,
    const EditorRoomCamera *camera, int extra, int budget) {
  /* BuildFrameState zero-initializes its whole output. Keep every scanline,
   * mosaic value, palette/color-math register and animation/page phase in the
   * key. Native bubble overrides also depend on the exact visual clock;
   * other rooms normalize game_frame and use only the explicit CHR phase.
   * The camera's travel bounds also affect finite skybox placement. */
  return r->raster_reuse && r->raster_valid &&
      r->raster_extra == extra && r->raster_budget == budget &&
      r->raster_section == r->scene.layer_section &&
      r->raster_camera.x == camera->x && r->raster_camera.y == camera->y &&
      r->raster_camera.travel.minimum == camera->travel.minimum &&
      r->raster_camera.travel.maximum == camera->travel.maximum &&
      r->raster_camera.bg_apron_mask == camera->bg_apron_mask &&
      memcmp(&r->raster_frame, frame, sizeof(*frame)) == 0;
}

unsigned EditorRoomScene_RasterCount(const EditorRoomScene *r) { return r ? r->raster_count : 0; }

static bool LoadFrameGraphics(EditorRoomScene *r) {
  const ActionRoomScene *s = &r->assets.scene;
  uint8_t chars[kActionRoomSceneCharacterBytes];
  if (!ActionRoomScene_BuildCharacters(s, r->frame.game_frame, r->frame.animation_phase,
                                      chars, sizeof(chars))) return false;
  for (unsigned i = 0; i < sizeof(chars) / 2; ++i)
    r->vram[i] = chars[i * 2] | ((uint16_t)chars[i * 2 + 1] << 8);
  for (unsigned i = 0; i < sizeof(s->extra_characters) / 2; ++i)
    r->vram[sizeof(chars) / 2 + i] =
        s->extra_characters[i * 2] | ((uint16_t)s->extra_characters[i * 2 + 1] << 8);
  for (unsigned i = 0; i < sizeof(s->palette) / 2; ++i)
    r->palette[i] = s->palette[i * 2] | ((uint16_t)s->palette[i * 2 + 1] << 8);
  return true;
}

/* Both presentations use the same world provider, HDMA rows and margin policy.
 * The projected path adds capture/paint metadata after this native binding. */
static SrSceneBackground RasterBackground(EditorRoomScene *r, unsigned bg,
                                           const ActionBgLayerPlan *plan) {
  RoomLayer *l = &r->layers[bg];
  const ActionRoomSceneFrameState *f = &r->frame;
  l->plan = *plan;
  l->page_cycle = bg == 1 && ActionRoomScene_HasBg2PageCycle(&r->assets.scene);
  l->page = f->bg2_page_index;
  for (unsigned row = 0; row < 224; ++row) {
    ActionBgRowPolicy policy;
    ActionBgLayerPlan_ResolveValidatedRow(plan, row, &policy);
    r->policies[bg][row] = (SrSceneRowPolicy){
        .fill = policy.edge + 1,
        .motion = policy.motion,
        .left = Extent(policy.horizontal_extent.mode, policy.horizontal_extent.left),
        .right = Extent(policy.horizontal_extent.mode, policy.horizontal_extent.right)};
  }
  return (SrSceneBackground){
    .tiles = {.lookup = Lookup, .lookup_span = Span, .user_data = l,
      .camera_x = f->layer_camera_x[bg], .camera_y = f->layer_camera_y[bg],
      .hscroll_anchor = f->layer_camera_x[bg] & 1023,
      .vscroll_anchor = f->layer_camera_y[bg] & 1023,
      .flags = SR_PPU_VIRTUAL_TILEMAP_INCLUDE_AUTHENTIC},
    .rows = r->policies[bg], .hscroll = f->bg_hscroll[bg], .vscroll = f->bg_vscroll[bg],
    .top = Extent(plan->vertical_extent.mode, plan->vertical_extent.top),
    .bottom = Extent(plan->vertical_extent.mode, plan->vertical_extent.bottom)};
}

bool EditorRoomScene_RenderFlat(EditorRoomScene *r, int x, int y, uint32_t clock,
                                int extra_x, EditorRoomCamera *out) {
  if (!r || x < 0 || y < 0 || x > 65535 || y > 65535 || extra_x < 0 || extra_x > 128)
    return false;
  r->trunk_guard = (DioramaTrunkGuardSource){0};
  r->voxel_guard = (DioramaVoxelGuardSource){0};
  const int width = (int)EditorRoomScene_Width(r), height = (int)EditorRoomScene_Height(r);
  EditorRoomCamera camera = {.x = Min(x, Max(0, width - 256)),
    .maximum_y = Max(0, height - 225)};
  camera.y = Min(y, camera.maximum_y);
  ActionRoomSceneFrameRequest request = r->assets.frame;
  request.camera_x = camera.x;
  request.camera_y = camera.y;
  request.game_frame = clock;
  ActionBgPlan plan;
  if (!ActionRoomScene_BuildFrameState(&r->assets.scene, &request, &r->frame) ||
      !BuildBgPlan(r, &r->frame, &plan)) return false;
  int before, after;
  DioramaCameraPolicy_HorizontalMargins(&plan, NULL, extra_x, &before, &after);
  if (!ActionCameraAxisBounds_Resolve(width, 256, before, after, &camera.travel)) return false;
  camera.minimum_x = camera.travel.minimum;
  camera.maximum_x = camera.travel.maximum;
  camera.x = ActionCameraAxisBounds_Clamp(&camera.travel, camera.x);
  request.camera_x = camera.x;
  if (!ActionRoomScene_BuildFrameState(&r->assets.scene, &request, &r->frame) ||
      !BuildBgPlan(r, &r->frame, &plan) || !LoadFrameGraphics(r)) return false;
  const ActionRoomSceneFrameState *f = &r->frame;
  SrSceneFrame input = {.struct_size = sizeof(input), .vram = r->vram, .cgram = r->palette,
    .mosaic = f->mosaic, .extra_x = extra_x,
    .main_screen = f->screen_enabled[0] & 3, .sub_screen = f->screen_enabled[1] & 3,
    .cgwsel = f->cgwsel, .cgadsub = f->cgadsub, .fixed_color = f->fixed_color};
  for (unsigned bg = 0; bg < 2; ++bg)
    input.backgrounds[bg] = RasterBackground(r, bg, &plan.layer[bg]);
  /* No REMOVE_FROM_GAME: the production PPU composes both BGs with native
   * priority and color math into the ordinary framebuffer. */
  r->raster_valid = false;
  memset(&r->effects, 0, sizeof(r->effects));
  if (!sr_scene_renderer_render(r->renderer, &input, &r->surfaces)) return false;
  ++r->raster_count;
  if (out) *out = camera;
  return true;
}

static bool TrunkSplit(EditorRoomScene *r,int ox,int oy,bool fresh) {
  if(r->scene.voxel_geometry){
    const int pitch=r->surfaces.pitch_pixels,height=r->surfaces.height;
    if(pitch<=0||height<=0||(size_t)pitch>SIZE_MAX/(size_t)height/sizeof(uint32_t))return false;
    const size_t capacity=(size_t)pitch*height;
    if(r->voxel_pixel_capacity<capacity){
      uint32_t *rear=malloc(capacity*sizeof(*rear)),*front=malloc(capacity*sizeof(*front));
      if(!rear||!front){free(rear);free(front);return false;}
      free(r->trunk_pixels[0]);
      free(r->trunk_pixels[1]);
      r->trunk_pixels[0] = rear;
      r->trunk_pixels[1] = front;
      r->voxel_pixel_capacity = capacity;
      fresh = true;
    }
    if(fresh)ActionVoxel_Split(r->voxel_geometry,ox,oy,pitch,height,pitch,&r->frame,
        r->surfaces.bands[0][0],pitch,r->trunk_pixels[0],r->trunk_pixels[1]);
    r->pixels[SR_PPU_OVERLAY_BG1]=(const uint8_t *)r->trunk_pixels[0];
    r->pixels[kDioramaPlane_Bg1Far]=(const uint8_t *)r->trunk_pixels[1];
    r->pixels[kDioramaPlane_Bg1Hi] =
        (r->surfaces.content[0] & 2) ? (const uint8_t *)r->surfaces.bands[0][1] : NULL;
    return true;
  }
  if(!r->trunk||!r->scene.trunk_settings.enabled)return true;
  for(unsigned i=0;i<3;++i)if(!r->trunk_pixels[i]) {
    r->trunk_pixels[i]=calloc(640*352,sizeof(uint32_t));
    if(!r->trunk_pixels[i])return false;
    fresh=true;
  }
  if(fresh) {
    const uint32_t *input[3]={0};
    for(unsigned i=0;i<3;++i)if(r->surfaces.content[0]&(1u<<i))input[i]=r->surfaces.bands[0][i];
    const size_t pitch[3] = {r->surfaces.pitch_pixels, r->surfaces.pitch_pixels,
                             r->surfaces.pitch_pixels};
    ActionTrunk_Split(r->trunk,ox,oy,r->surfaces.pitch_pixels,r->surfaces.height,
        r->surfaces.pitch_pixels,input,pitch,r->trunk_pixels,15);
  }
  r->pixels[SR_PPU_OVERLAY_BG1]=(const uint8_t *)r->trunk_pixels[0];
  r->pixels[kDioramaPlane_Bg1Hi]=(const uint8_t *)r->trunk_pixels[1];
  r->pixels[kDioramaPlane_Bg1Far]=(const uint8_t *)r->trunk_pixels[2];
  return true;
}

static bool PrepareTrunkGuard(EditorRoomScene *r, SrSceneFrame *input,
    const ActionBgLayerPlan *plan, SrPpuBackgroundGuardRequest guards[2]) {
  r->trunk_guard = (DioramaTrunkGuardSource){0};
  if (r->mode != kAction3D_Voxel || !r->trunk || !r->scene.trunk_settings.enabled ||
      !DioramaCameraPolicy_WorldApron(plan)) return true;
  DioramaTrunkGuardBounds bounds;
  DioramaScenery_AxisExtent(&r->terrain, 0, plan->world_width, false, &bounds.x, &bounds.width);
  DioramaScenery_AxisExtent(&r->terrain, 0, plan->world_height, true, &bounds.y, &bounds.height);
  const int x = r->frame.layer_camera_x[0], y = r->frame.layer_camera_y[0];
  if (!DioramaTrunkGuard_Resolve(x - input->extra_x - 64, y - input->top + 1,
      256 + input->extra_x * 2 + 128, 224 + input->top + input->bottom,
      bounds, &r->trunk_guard.layout)) return false;
  if (!r->trunk_guard_pixels)
    r->trunk_guard_pixels = calloc(kDioramaTrunkGuardPixels, sizeof(uint32_t));
  if (!r->trunk_guard_pixels) return false;
  r->trunk_guard.pixels = r->trunk_guard_pixels;
  r->trunk_guard.pitch_pixels = kDioramaTrunkGuardWidth;
  r->trunk_guard.pixel_count = kDioramaTrunkGuardPixels;
  for (unsigned i = 0; i < 2; ++i) {
    const DioramaTrunkGuardStrip *strip = &r->trunk_guard.layout.strips[i];
    guards[i] = (SrPpuBackgroundGuardRequest){.struct_size = sizeof(*guards),
      .layer = 0, .screen_x0 = strip->world_x - x, .screen_y0 = strip->world_y - y - 1,
      .width = (unsigned)strip->width, .height = kDioramaTrunkGuardRows,
      .source_x0 = bounds.x, .source_y0 = bounds.y,
      .source_width = (unsigned)bounds.width, .source_height = (unsigned)bounds.height,
      .pixels = r->trunk_guard_pixels + strip->atlas_y * kDioramaTrunkGuardWidth,
      .pitch_bytes = kDioramaTrunkGuardWidth * sizeof(uint32_t),
      .pixel_byte_size = kDioramaTrunkGuardWidth * kDioramaTrunkGuardRows * sizeof(uint32_t)};
  }
  input->background_guards = guards;
  input->background_guard_count = 2;
  return true;
}

static bool PrepareVoxelGuard(EditorRoomScene *r, SrSceneFrame *input,
    const ActionBgLayerPlan *plan, SrPpuBackgroundGuardRequest guards[2],
    SrPpuBackgroundGuardBands *bands) {
  r->voxel_guard = (DioramaVoxelGuardSource){0};
  if (r->mode != kAction3D_Voxel || !r->scene.voxel_geometry ||
      r->scene.trunk_settings.enabled || input->background_guard_count ||
      ActRaiserRoom_ProfileFor(r->assets.scene.group, r->assets.scene.map) !=
          kActRaiserRoomProfile_AitosWaterfall ||
      !DioramaCameraPolicy_WorldApron(plan) || plan->wrap_world_x) return true;
  DioramaTrunkGuardBounds bounds;
  DioramaScenery_AxisExtent(&r->terrain, 0, plan->world_width, false, &bounds.x, &bounds.width);
  DioramaScenery_AxisExtent(&r->terrain, 0, plan->world_height, true, &bounds.y, &bounds.height);
  const int x = r->frame.layer_camera_x[0], y = r->frame.layer_camera_y[0];
  if (!DioramaVoxelGuard_Resolve(x - input->extra_x - 64, y - input->top + 1,
      256 + input->extra_x * 2 + 128, 224 + input->top + input->bottom,
      bounds, &r->voxel_guard.layout)) return false;
  if (!r->voxel_guard.layout.lower.valid.width || !r->voxel_guard.layout.lower.valid.height) {
    r->voxel_guard = (DioramaVoxelGuardSource){0};
    return true;
  }
  *bands = (SrPpuBackgroundGuardBands){.struct_size = sizeof(*bands),
    .flags = SR_PPU_BACKGROUND_GUARD_BANDS_REQUIRE_ANCHOR_SCROLL};
  for (unsigned i = 0; i < 3; ++i) {
    if (!r->voxel_guard_pixels[i])
      r->voxel_guard_pixels[i] = calloc(kDioramaVoxelGuardPixels, sizeof(uint32_t));
    if (!r->voxel_guard_pixels[i]) return false;
    r->voxel_guard.pixels[i] = r->voxel_guard_pixels[i];
    bands->bands[i] = (SrPpuBackgroundGuardBandOutput){
      .pixels = r->voxel_guard_pixels[i],
      .pitch_bytes = kDioramaVoxelGuardWidth * sizeof(uint32_t),
      .pixel_byte_size = kDioramaVoxelGuardPixels * sizeof(uint32_t)};
  }
  r->voxel_guard.pitch_pixels = kDioramaVoxelGuardWidth;
  r->voxel_guard.pixel_count = kDioramaVoxelGuardPixels;
  const DioramaTrunkGuardStrip *strip = &r->voxel_guard.layout.lower;
  guards[0] = (SrPpuBackgroundGuardRequest){.struct_size = sizeof(*guards),
    .layer = 0, .screen_x0 = strip->world_x - x, .screen_y0 = strip->world_y - y - 1,
    .width = (unsigned)strip->width, .height = kDioramaVoxelGuardRows,
    .source_x0 = bounds.x, .source_y0 = bounds.y,
    .source_width = (unsigned)bounds.width, .source_height = (unsigned)bounds.height};
  input->background_guards = guards;
  input->background_guard_count = 1;
  input->background_guard_bands[0] = bands;
  return true;
}

bool EditorRoomScene_Render(EditorRoomScene *r, int x, int y, uint32_t frame,
                            int extra_x, int budget, const EditorRoomCamera *camera) {
  if (!r || x < 0 || y < 0 || x > 65535 || y > 65535 || extra_x < 0 ||
      extra_x > 128 || budget < 0 || budget > 64) return false;
  r->trunk_guard = (DioramaTrunkGuardSource){0};
  r->voxel_guard = (DioramaVoxelGuardSource){0};
  EditorRoomCamera fallback;
  if (!camera) {
    if (!EditorRoomScene_ResolveCamera(r, x, y, frame, extra_x, budget, NULL, r->options.skybox,
                                       &fallback))
      return false;
    camera = &fallback;
  } else {
    x = camera->x;
    y = camera->y;
  }
  ActionRoomSceneFrameRequest request = r->assets.frame;
  request.camera_x = x;
  request.camera_y = y;
  request.game_frame = frame;
  const ActionRoomScene *s = &r->assets.scene;
  ActionRoomSceneFrameState *f = &r->frame;
  if (!ActionRoomScene_BuildFrameState(s, &request, f)) return false;
  memset(&r->effects,0,sizeof(r->effects));
  if (!ActionEnvironmentScene_FromRoom(&r->environment,s,f)) return false;
  const DioramaObjectSnapshotView *native=r->native_capture;
  const DioramaActorAccentSnapshot *accents =
      native && native->accents.captured ? &native->accents : NULL;
  if(accents)r->environment.clock=accents->clock;
  if (!LoadFrameGraphics(r) || !PrepareVoxelAnimation(r)) return false;
  ActionLavaBubbles_Prepare(&r->layers[0].bubbles, s,
                            r->environmental_effects_enabled
                                ? ActionEffectRecipes_NativeBubbleField(
                                      &r->recipes, s->group, s->map, r->assets.terrain_profile)
                                : NULL,
                            r->environment.clock);
  r->environment.vram = r->vram;
  r->environment.tile_base[0] = 0;
  r->environment.tile_base[1] = 0;
  for (unsigned bg = 0; bg < 2; ++bg) {
    r->layers[bg].native_priority = ActionVoxel_OwnsBackgroundBands(
        ActionVoxel_Profile(r->scene.voxel_geometry),s->map,bg);
    r->layers[bg].cutouts = bg == 0 && ActionVoxel_HasCutouts(r->scene.voxel_geometry)
        ? r->scene.voxel_geometry : NULL;
  }
  r->environment.tile_edit = EnvironmentTileEdit;
  r->environment.tile_edit_context = r;
  r->effects.game_frame = r->environment.clock;
  r->environment.suppress_default_glow_field=ActionEffectRecipes_ReplacesGlowField(&r->recipes,
      r->environment.group,r->environment.room,r->assets.terrain_profile);
  ActionEffectRecipes_SurfaceFields(&r->recipes, r->environment.group, r->environment.room,
                                    r->assets.terrain_profile, r->environment.surface_fields);
  ActionMapEnvironmentScene_Capture(&r->environment,&r->effects,NULL);
  r->environment.suppress_default_castle_field=ActionEffectRecipes_ReplacesCastleField(&r->recipes,
      r->environment.group,r->environment.room,r->assets.terrain_profile);
  r->environment.suppress_default_marsh_field=ActionEffectRecipes_ReplacesMarshField(&r->recipes,
      r->environment.group,r->environment.room,r->assets.terrain_profile);
  r->environment.suppress_default_moon_field=ActionEffectRecipes_ReplacesMoonField(&r->recipes,
      r->environment.group,r->environment.room,r->assets.terrain_profile);
  r->environment.suppress_default_water_field=ActionEffectRecipes_ReplacesWaterField(&r->recipes,
      r->environment.group,r->environment.room,r->assets.terrain_profile);
  r->environment.suppress_default_atmosphere_field = ActionEffectRecipes_ReplacesAtmosphereField(
      &r->recipes, r->environment.group, r->environment.room, r->assets.terrain_profile);
  r->environment.suppress_default_ray_field=ActionEffectRecipes_ReplacesRayField(&r->recipes,
      r->environment.group,r->environment.room,r->assets.terrain_profile);
  ActionEnvironmentScene_Capture(&r->environment,&r->effects);
  r->scene.layer_section =
      ActRaiser_IsDeathHeimCompletionScene(s->group, s->map, 7, f->bgsc[0], f->bgsc[1])
          ? kDioramaLayerSection_DeathHeimCompletion
          : kDioramaLayerSection_Room;
  if (r->scene.layer_section == kDioramaLayerSection_Room && !r->effects.decoration_overflow)
    for (unsigned i = 0; i < r->effects.decoration_count; ++i)
      if (r->effects.decorations[i].kind == kActionEffect_AitosWaterfall)
        r->scene.layer_section = kDioramaLayerSection_AitosWaterfall;
  ActionEffectInstance event;
  if(accents) {
    ApplyNativeAccents(&r->effects,accents);
  } else if(ActionEffectPreview_Build(&r->event,r->environment.clock,&event)) {
    if (event.render_layer == kActionEffectRenderLayer_WorldDust &&
        r->effects.decoration_count < kActionSceneDecorationMaxInstances)
      r->effects.decorations[r->effects.decoration_count++]=event;
    else {r->effects.effects[0]=event;r->effects.effect_count=r->effects.visible_count=1;}
  }
  ActionBgPlan plan;
  if (!BuildBgPlan(r, f, &plan) ||
      (!r->scene.voxel_geometry &&
       !DioramaTrunk_ApplyBgPolicyForMode(r->mode, s->group, s->map, &r->terrain, &plan)))
    return false;
  const DioramaCapture geometry = DioramaCameraPolicy_Capture(&plan, &r->terrain,
      x, y, extra_x, budget, camera->bg_apron_mask);
  const int top = geometry.authentic_y0, bottom = geometry.height - 224 - top;
  SrSceneFrame input = {.struct_size = sizeof(input), .vram = r->vram,
    .cgram = r->palette, .mosaic = f->mosaic, .extra_x = extra_x, .top = top, .bottom = bottom,
    .main_screen = f->screen_enabled[0] & 3, .sub_screen = f->screen_enabled[1] & 3,
    .cgwsel = f->cgwsel, .cgadsub = f->cgadsub, .fixed_color = f->fixed_color};
  uint8_t additive = DioramaCaptureBlend_FullAddSubscreenSources(
      input.cgwsel, input.cgadsub, input.main_screen, input.sub_screen);
  const uint8_t independent=DioramaCaptureBlend_IndependentSubscreenSources(
      r->mode==kAction3D_Voxel && r->scene.voxel_geometry,
      f->cgwsel,f->cgadsub,f->screen_enabled[0],f->screen_enabled[1]);
  r->scene.additive_plane_mask = 0;
  for (unsigned bg = 0; bg < 2; ++bg) {
    SrSceneBackground *b = &input.backgrounds[bg];
    *b = RasterBackground(r, bg, &plan.layer[bg]);
    b->tiles.band_lookup =
        !r->layers[bg].native_priority && !r->scene.trunk_settings.enabled &&
                DioramaLayerOrder_VirtualLayerHasClassification(&r->terrain.virtual_layers[bg])
            ? Band
            : NULL;
    b->edits = (SrPpuCaptureTileBinding){
      .lookup = r->terrain.stamp_layers[bg].count || r->terrain.pixel_layers[bg].count ||
          r->layers[bg].bubbles.characters || r->layers[bg].cutouts ? Edit : NULL,
      .user_data = &r->layers[bg], .apron = (camera->bg_apron_mask & (1u << bg)) ? 64 : 0};
    b->edits_stable = r->layers[bg].bubbles.characters != NULL || r->layers[bg].cutouts != NULL;
    b->capture_flags = SR_PPU_OVERLAY_REMOVE_FROM_GAME;
    b->clip_vertical = top || bottom;
    b->clip_top = Min(Max(0, f->layer_camera_y[bg] + 1), Max(top, bottom));
    b->clip_bottom =
        Min(Max(0, plan.layer[bg].world_height - 225 - f->layer_camera_y[bg]), Max(top, bottom));
    if (DioramaCaptureBlend_LayerIsHalfAdded(f->cgwsel, f->cgadsub, input.sub_screen, 1u << bg))
      b->capture_flags |= SR_PPU_OVERLAY_MARK_BG_HALF_ADD;
    if (DioramaCaptureBlend_LayerUsesFixedColorSubtract(
            f->cgwsel, f->cgadsub, f->fixed_color, 1u << bg))
      b->capture_flags |= SR_PPU_OVERLAY_APPLY_BG_FIXED_COLOR_SUBTRACT;
    if (additive & (1u << bg)) {
      if(!(independent&(1u<<bg)))b->capture_flags |= SR_PPU_OVERLAY_MARK_FULL_ADD_SUBSCREEN;
      r->scene.additive_plane_mask |= (1u << bg) |
                                      (1u << (bg ? kDioramaPlane_Bg2Hi : kDioramaPlane_Bg1Hi)) |
                                      (1u << (bg ? kDioramaPlane_Bg2Far : kDioramaPlane_Bg1Far));
    }
    DioramaTransparentFill fill = kDioramaTransparentFill_None;
    b->fill_configured =
        !r->scene.voxel_geometry && !r->scene.trunk_settings.enabled &&
        DioramaLayerOrder_ResolveTransparentFill(r->table, s->group, s->map, r->scene.layer_section,
                                                 bg, &fill, &b->fill_cgram);
    b->fill_mode = (uint8_t)fill;
    r->fill_configured[bg] = b->fill_configured;
  }
  if(native) {
    r->effects.actor_count=native->actor_count;
    memcpy(r->effects.actors,native->actors,native->actor_count*sizeof(*r->effects.actors));
  } else {
    CaptureBindingPreview(r);
    for (unsigned i = 0; i < 2; ++i)
      if (r->receiver_actors[i].visible && r->effects.actor_count < kActionEffectActorMax)
        r->effects.actors[r->effects.actor_count++] = r->receiver_actors[i];
  }
  r->environment.scenery_cache = &r->scenery_cache;
  r->environment.voxel = r->scene.voxel_mode;
  ActionEffectRecipes_Apply(&r->recipes, s->group, s->map, r->assets.terrain_profile,
                            r->environment.clock, &r->environment, &r->effects);
  ActionWoodland_Capture(&r->woodland_observer,&r->effects,s->group,s->map,
      r->assets.terrain_profile,r->environment.clock,r->environmental_effects_enabled);
  DioramaTrunkSettings effects_settings=r->scene.trunk_settings;
  effects_settings.enabled &= r->environmental_effects_enabled;
  ActionTrunk_Capture(&r->trunk_observer, &r->effects, r->trunk, effects_settings,
                      r->environment.clock, true);
  r->scene.environment_effects=r->environmental_effects_enabled?&r->effects:NULL;
  r->scene.ground_cover_light=ActionGroundCover_LightSamples;
  r->scene.environment_lighting=r->scene.environment_particles=r->environmental_effects_enabled;
  r->scene.native_bloom_clock=(uint16_t)frame;
  if (ActRaiserRoom_ProfileFor(s->group, s->map) == kActRaiserRoomProfile_AitosWaterfall &&
      plan.layer[1].source == kActionBgSource_NativeTilemap)
    input.native_page_mask = 2;
  float skybox_fraction = 0;
  const ActionBgLayerPlan *sky = &plan.layer[1];
  const DioramaPlaneOverride *backdrop = &r->terrain.planes[kDioramaPlane_Backdrop];
  if (sky->source == kActionBgSource_WorldMap && !sky->wrap_world_x && !sky->band_count &&
      sky->default_edge == kActionBgEdge_LiveWorld && !input.backgrounds[1].tiles.band_lookup &&
      (!backdrop->set_source || backdrop->source == kDioramaLayerSource_Captured)) {
    const int left = sky->horizontal_extent.mode == kActionBgExtent_Fixed
        ? Min(extra_x, sky->horizontal_extent.left) : extra_x;
    const int right = sky->horizontal_extent.mode == kActionBgExtent_Fixed
        ? Min(extra_x, sky->horizontal_extent.right) : extra_x;
    input.background_view = (SrSceneBackgroundView){.layer = 1,
      .width = Min(256 + left + right, sky->world_width), .world_width = sky->world_width,
      .world_height = sky->world_height, .screen_x0 = -left};
    float world_left;
    const DioramaSkyboxScrollInput scroll = {.camera_x = x,
      .camera_min = camera->travel.minimum, .camera_max = camera->travel.maximum,
      .world_width = sky->world_width, .view_width = input.background_view.width};
    if (DioramaSkyboxScroll_Place(&scroll, &world_left)) {
      const int whole = (int)floorf(world_left);
      input.background_view.screen_x0 = whole - f->layer_camera_x[1];
      skybox_fraction = world_left - whole;
    }
  }
  ActionRoomSceneFrameState raster_frame;
  SrPpuBackgroundGuardRequest guards[2];
  SrPpuBackgroundGuardBands guard_bands;
  if (!PrepareTrunkGuard(r, &input, &plan.layer[0], guards) ||
      !PrepareVoxelGuard(r, &input, &plan.layer[0], guards, &guard_bands)) return false;
  memcpy(&raster_frame, f, sizeof(raster_frame));
  if (!r->layers[0].bubbles.characters || r->layers[0].bubbles.chance==0)
    raster_frame.game_frame = 0;
  const bool trunk_fresh=!RasterMatches(r,&raster_frame,camera,extra_x,budget);
  if (trunk_fresh) {
    r->raster_valid = false;
    if (!sr_scene_renderer_render(r->renderer, &input, &r->surfaces)) return false;
    memcpy(&r->raster_frame, &raster_frame, sizeof(raster_frame));
    r->raster_camera = *camera;
    r->raster_extra = extra_x;
    r->raster_budget = budget;
    r->raster_section = r->scene.layer_section;
    r->raster_valid = true;
    ++r->raster_count;
    if (!++r->guard_generation) ++r->guard_generation;
  }
  if (input.background_guard_count && r->surfaces.background_guards_ready) {
    if (r->trunk_guard.pixels) r->trunk_guard.capture_generation = r->guard_generation;
    if (r->voxel_guard.pixels[0]) r->voxel_guard.capture_generation = r->guard_generation;
  } else {
    r->trunk_guard = (DioramaTrunkGuardSource){0};
    r->voxel_guard = (DioramaVoxelGuardSource){0};
  }
  memset(r->pixels, 0, sizeof(r->pixels));
  r->pixels[kDioramaPlane_Backdrop] = (const uint8_t *)r->surfaces.backdrop;
  static const int planes[2][3] = {{SR_PPU_OVERLAY_BG1, kDioramaPlane_Bg1Hi, kDioramaPlane_Bg1Far},
      {SR_PPU_OVERLAY_BG2, kDioramaPlane_Bg2Hi, kDioramaPlane_Bg2Far}};
  for (unsigned bg = 0; bg < 2; ++bg) {
    r->fill_argb[bg] = r->surfaces.transparent_fill[bg];
    for (unsigned band = 0; band < 3; ++band)
      if (r->surfaces.content[bg] & (1u << band))
        r->pixels[planes[bg][band]] = (const uint8_t *)r->surfaces.bands[bg][band];
  }
  if(!TrunkSplit(r,x-extra_x-64,y-top+1,trunk_fresh))return false;
  const int width = r->surfaces.width, height = r->surfaces.height;
  DioramaBgSourceBounds bounds = {0};
  if (plan.layer[1].source == kActionBgSource_WorldMap && !plan.layer[1].wrap_world_x) {
    for (unsigned row = 0; row < 224; ++row) {
      int delta = ((int)f->bg_hscroll[1][row] - f->layer_camera_x[1]) & 1023;
      if (delta >= 512) delta -= 1024;
      int left = -f->layer_camera_x[1] - delta;
      DioramaBgSourceBounds_AddRow(&bounds, &plan.layer[1], row,
          left, left + plan.layer[1].world_width, 1);
    }
  }
  DioramaBgValidSpanPlan_Build(extra_x + 64, extra_x, extra_x, extra_x, true,
      &plan.layer[1], &bounds, top, height, 640, &r->spans);
  r->skybox = (DioramaSkyboxView){0};
  if (r->surfaces.background_view) {
    const SrPpuBackgroundViewRequest v = {.width = input.background_view.width,
                                          .world_width = input.background_view.world_width,
                                          .screen_x0 = input.background_view.screen_x0};
    r->skybox.width = r->surfaces.view_width;
    r->skybox.capture_offset.x = f->layer_camera_x[1] - extra_x -
        SrPpuBackgroundView_WorldLeft(&v, f->layer_camera_x[1]);
    r->skybox.subpixel_x = skybox_fraction;
  }
  const bool raster_follows_camera =
      ActionRoomScene_RasterCameraSensitivity(s, &request, r->raster_sensitivity) &&
      ActionRoomScene_RasterSubtexel(s, &request, r->raster_sensitivity, r->raster_subtexel);
  r->capture = (DioramaCapture){.skybox = &r->skybox,.voxel_frame = &r->frame,
    .width = width, .height = height, .authentic_y0 = top,
    .obj_apron = geometry.obj_apron, .bg_apron_mask = geometry.bg_apron_mask, .camera_y = y,
    .bg2_camera_x = f->layer_camera_x[1], .bg2_camera_y = f->layer_camera_y[1],
    .bg2_world_height = plan.layer[1].world_height, .bg2_vertical_ratio = s->video_profile[10],
    .bg2_scroll_valid = true, .pixels = r->pixels, .bg2_valid_spans = &r->spans,
    .bg2_raster_camera_sensitivity = raster_follows_camera ? r->raster_sensitivity : NULL,
    .bg2_raster_subtexel = raster_follows_camera ? r->raster_subtexel : NULL,
    .bg1_camera_x = x, .bg2_raster_camera_x = x,
    .bg_transparent_fill_configured = r->fill_configured, .bg_transparent_fill_argb = r->fill_argb,
    .vertical_bounds = geometry.vertical_bounds, .horizontal_bounds = geometry.horizontal_bounds,
    .framing_x = geometry.framing_x, .framing_y = geometry.framing_y};
  return true;
}
const DioramaCapture *EditorRoomScene_Capture(const EditorRoomScene *r) { return &r->capture; }
bool EditorRoomScene_VoxelTerrainSource(const EditorRoomScene *r,
    EditorRoomTerrainSource *out) {
  if (!r || !out || !r->raster_valid || !r->scene.voxel_geometry ||
      !DioramaCameraPolicy_FiniteLayer(&r->layers[0].plan) ||
      r->layers[0].bubbles.characters) return false;
  /* The terrain decoder reads the last raster row. For BG1 it requires
   * anchor scroll and no mosaic. With a uniform world policy its tile
   * lookups, including authored edits, then depend only on world coordinates. */
  const ActionRoomSceneFrameState *f = &r->raster_frame;
  const int last = kActionRoomSceneFrameHeight - 1;
  if (f->bg_hscroll[0][last] != (f->layer_camera_x[0] & 1023) ||
      f->bg_vscroll[0][last] != (f->layer_camera_y[0] & 1023) ||
      ((f->mosaic[last] & 1) && (f->mosaic[last] >> 4))) return false;
  *out = (EditorRoomTerrainSource){
    .geometry_revision = ActionVoxel_Revision(r->scene.voxel_geometry),
    .fixed_color = f->fixed_color, .animation_phase = f->animation_phase,
    .brightness = f->brightness, .cgwsel = f->cgwsel, .cgadsub = f->cgadsub,
    .main_screen = f->screen_enabled[0], .sub_screen = f->screen_enabled[1],
  };
  return true;
}

bool EditorRoomScene_CaptureVoxelTerrain(EditorRoomScene *r, ArRenderRectI bounds,
    uint32_t *bands[3], uint32_t *native_low) {
  if (!r || !r->raster_valid || !r->scene.voxel_geometry || !bands ||
      !bands[0] || !bands[1] || !bands[2] || !native_low ||
      bounds.w <= 0 || bounds.h <= 0) return false;
  uint32_t *native[] = {native_low, bands[1], bands[2]};
  return sr_scene_renderer_capture_terrain(r->renderer, 0, bounds.x, bounds.y,
      bounds.w, bounds.h, native) &&
      ActionVoxel_Split(r->scene.voxel_geometry, bounds.x, bounds.y, bounds.w, bounds.h,
          bounds.w, &r->frame, native_low, bounds.w, bands[0], bands[2]);
}
const DioramaScene *EditorRoomScene_Scene(const EditorRoomScene *r) { return &r->scene; }
const DioramaRoomOverride *EditorRoomScene_Terrain(const EditorRoomScene *r) {
  return r ? &r->terrain : NULL;
}
const SrSceneSurfaces *EditorRoomScene_Surfaces(const EditorRoomScene *r) { return &r->surfaces; }
const DioramaTrunkGuardSource *EditorRoomScene_TrunkGuard(const EditorRoomScene *r) {
  return r && r->trunk_guard.capture_generation ? &r->trunk_guard : NULL;
}
const DioramaVoxelGuardSource *EditorRoomScene_VoxelGuard(const EditorRoomScene *r) {
  return r && r->voxel_guard.capture_generation ? &r->voxel_guard : NULL;
}
bool EditorRoomScene_ConfigureEffects(EditorRoomScene *r, const char *text, size_t size,
                                      unsigned *line) {
  if (!r) return false;
  float bubble_before[6]={0};
  const ActionSurfaceField *bubble=ActionEffectRecipes_NativeBubbleField(&r->recipes,
      r->assets.scene.group,r->assets.scene.map,r->assets.terrain_profile);
  if(bubble)memcpy(bubble_before,bubble->NativeBubbles,sizeof(bubble_before));
  const ActionSurfaceField *surfaces[kActionSurfaceFieldKinds];
  uint32_t before[kActionSurfaceFieldKinds];
  ActionEffectRecipes_SurfaceFields(&r->recipes, r->assets.scene.group, r->assets.scene.map,
                                    r->assets.terrain_profile, surfaces);
  for(unsigned i=0;i<kActionSurfaceFieldKinds;++i)before[i]=surfaces[i]?surfaces[i]->hash:0;
  const bool valid=ActionEffectRecipes_ParseWithError(&r->recipes,text,size,&r->recipe_error);
  if(line)*line=r->recipe_error.line;
  if(!valid)return false;
  memset(&r->woodland_observer,0,sizeof(r->woodland_observer));
  float bubble_after[6]={0};
  bubble=ActionEffectRecipes_NativeBubbleField(&r->recipes,
      r->assets.scene.group,r->assets.scene.map,r->assets.terrain_profile);
  if(bubble)memcpy(bubble_after,bubble->NativeBubbles,sizeof(bubble_after));
  if(memcmp(bubble_before,bubble_after,sizeof(bubble_before)))r->raster_valid=false;
  ActionEffectRecipes_SurfaceFields(&r->recipes, r->assets.scene.group, r->assets.scene.map,
                                    r->assets.terrain_profile, surfaces);
  for(unsigned i=0;i<kActionSurfaceFieldKinds;++i)if(before[i]!=(surfaces[i]?surfaces[i]->hash:0)) {
      r->default_sources_ready = false;
      r->default_source_count = 0;
      r->timber_guide_count = 0;
      break;
  }
  if (r->default_sources_ready) RefreshRegionSources(r);
  return true;
}
const ActionSceneEffectFrame *EditorRoomScene_Effects(const EditorRoomScene *r) {
  return &r->effects;
}
void EditorRoomScene_EnableEffects(EditorRoomScene *r,bool enabled) {
  if(r && r->environmental_effects_enabled!=enabled) {
    r->environmental_effects_enabled=enabled;
    r->raster_valid=false;
  }
}
const char *EditorRoomScene_RecipeError(const EditorRoomScene *r) {
  return r ? r->recipe_error.message : "";
}
const ActionEnvironmentScene *EditorRoomScene_Environment(const EditorRoomScene *r) {
  return &r->environment;
}
unsigned EditorRoomScene_Width(const EditorRoomScene *r) {
  return r->assets.scene.bg[0].pages_wide * 256u;
}
unsigned EditorRoomScene_Height(const EditorRoomScene *r) {
  return r->assets.scene.bg[0].pages_high * 256u;
}

uint32_t EditorRoomScene_Hash(const EditorRoomScene *r) {
  if (!r || !r->capture.pixels) return 0;
  uint32_t hash = DETERMINISTIC_HASH_FNV1A32_OFFSET;
  hash = DeterministicHash_Fnv1a32Word(hash, r->surfaces.width);
  hash = DeterministicHash_Fnv1a32Word(hash, r->surfaces.height);
  for (int plane = 0; plane < kDioramaPlane_Count; ++plane) {
    const uint32_t *pixels = (const uint32_t *)r->pixels[plane];
    hash = DeterministicHash_Fnv1a32Word(hash, pixels != NULL);
    if (pixels) for (int i = 0; i < r->surfaces.height * r->surfaces.pitch_pixels; ++i)
      hash = DeterministicHash_Fnv1a32Word(hash, pixels[i]);
  }
  if (r->surfaces.background_view)
    for (int i = 0; i < r->surfaces.view_width * r->surfaces.height; ++i)
      hash = DeterministicHash_Fnv1a32Word(hash, r->surfaces.background_view[i]);
  for (unsigned bg = 0; bg < 2; ++bg) if (r->surfaces.native_pages[bg])
    for (unsigned i = 0; i < 256 * 256; ++i)
      hash = DeterministicHash_Fnv1a32Word(hash, r->surfaces.native_pages[bg][i]);
  return hash;
}

/* Canonical source digest deliberately excludes structure padding/pointers. */
uint32_t EditorRoomScene_EffectHash(const EditorRoomScene *r) {
  if (!r) return 0;
  const ActionSceneEffectFrame *frame = &r->effects;
  uint32_t h = DETERMINISTIC_HASH_FNV1A32_OFFSET;
  h=DeterministicHash_Fnv1a32Word(h,frame->native_bubble_count);
  for(unsigned i=0;i<frame->native_bubble_count;++i) {
    const ActionNativeBubbleEvent *b=&frame->native_bubbles[i];
    const uint32_t words[] = {b->owner, b->seed,   (uint32_t)(int32_t)b->x, (uint32_t)(int32_t)b->y,
                              b->age,   b->cadence};
    for(unsigned j=0;j<sizeof(words)/sizeof(*words);++j)h=DeterministicHash_Fnv1a32Word(h,words[j]);
  }
  for(unsigned i=0;i<kActionSurfaceFieldKinds;++i){
    const ActionSurfaceField *field = (frame->surface_fields_valid & (1u << i))
                                          ? &frame->surface_fields[i]
                                          : ActionSurfaceField_Bundled(i);
    h=DeterministicHash_Fnv1a32Word(h,field->hash);
    h=DeterministicHash_Fnv1a32Word(h,(unsigned)field->Components[0]);
  }
  for(unsigned i=0;i<kActionProjectileFieldKinds;++i){
    const ActionProjectileField *field = (frame->projectile_fields_valid & (1u << i))
                                             ? &frame->projectile_fields[i]
                                             : ActionProjectileField_Bundled(i);
    h=DeterministicHash_Fnv1a32Word(h,field->hash);
    h=DeterministicHash_Fnv1a32Word(h,(unsigned)field->Components[0]);
  }
  for(unsigned i=0;i<kActionArcFieldKinds;++i){
    const ActionArcField *field =
        (frame->arc_fields_valid & (1u << i)) ? &frame->arc_fields[i] : ActionArcField_Bundled(i);
    h=DeterministicHash_Fnv1a32Word(h,field->hash);
    h=DeterministicHash_Fnv1a32Word(h,(unsigned)field->Components[0]);
  }
  h=DeterministicHash_Fnv1a32Word(h,frame->glow_field_valid);
  if(frame->glow_field_valid) {
    char definition[16384];
    const size_t size=ActionGlowField_Write(&frame->glow_field,definition,sizeof(definition));
    for(size_t i=0;i<size;++i)h=(h^(unsigned char)definition[i])*16777619u;
  }
  h=DeterministicHash_Fnv1a32Word(h,frame->castle_field_valid);
  if(frame->castle_field_valid) {
    char definition[16384];
    const size_t size=ActionCastleField_Write(&frame->castle_field,definition,sizeof(definition));
    for(size_t i=0;i<size;++i)h=(h^(unsigned char)definition[i])*16777619u;
  }
  h=DeterministicHash_Fnv1a32Word(h,frame->bloodpool.field_valid);
  if(frame->bloodpool.field_valid) {
    char definition[16384];
    const size_t size=ActionMarshField_Write(&frame->bloodpool.field,definition,sizeof(definition));
    for(size_t i=0;i<size;++i)h=(h^(unsigned char)definition[i])*16777619u;
  }
  h=DeterministicHash_Fnv1a32Word(h,frame->moon_field_valid);
  if(frame->moon_field_valid) {
    char definition[16384];
    const size_t size=ActionMoonField_Write(&frame->moon_field,definition,sizeof(definition));
    for(size_t i=0;i<size;++i)h=(h^(unsigned char)definition[i])*16777619u;
  }
  h=DeterministicHash_Fnv1a32Word(h,frame->water_field_valid);
  if(frame->water_field_valid) {
    char definition[16384];
    const size_t size=ActionWaterField_Write(&frame->water_field,definition,sizeof(definition));
    for(size_t i=0;i<size;++i)h=(h^(unsigned char)definition[i])*16777619u;
  }
  h=DeterministicHash_Fnv1a32Word(h,frame->atmosphere_field_valid);
  if(frame->atmosphere_field_valid) {
    char definition[16384];
    const size_t size =
        ActionAtmosphereField_Write(&frame->atmosphere_field, definition, sizeof(definition));
    for(size_t i=0;i<size;++i)h=(h^(unsigned char)definition[i])*16777619u;
  }
  h = DeterministicHash_Fnv1a32Word(h, frame->ray_field_valid);
  if (frame->ray_field_valid) {
    /* The codec omits padding and uses round-trip decimal values. This debug
     * digest is outside capture/rendering; it must include complete recipes. */
    char definition[16384];
    const size_t size = ActionRayField_Write(&frame->ray_field, definition, sizeof(definition));
    for (size_t i = 0; i < size; ++i) {
      h ^= (unsigned char)definition[i];
      h *= UINT32_C(16777619);
    }
  }
  for (unsigned list=0;list<3;++list) {
    const unsigned count = list == 2 ? frame->effect_count
                           : list    ? frame->authored_count
                                     : frame->decoration_count;
    const ActionEffectInstance *instances = list == 2 ? frame->effects
                                            : list    ? frame->authored
                                                      : frame->decorations;
    h=DeterministicHash_Fnv1a32Word(h,count);
    for (unsigned i=0;i<count;++i) {
      const ActionEffectInstance *e=&instances[i];
      const uint32_t words[] = {e->generation,
                                e->pulse_generation,
                                (uint32_t)(int32_t)e->world_x,
                                (uint32_t)(int32_t)e->world_y,
                                e->kind,
                                e->phase,
                                e->flags,
                                e->render_layer,
                                e->projection_plane,
                                e->age_ticks,
                                e->phase_ticks,
                                e->pulse_ticks,
                                e->source_mask,
                                e->tuning.active,
                                e->tuning.color,
                                e->tuning.light_receivers,
                                e->tuning.dim_receivers,
                                e->tuning.light_receivers_set,
                                e->tuning.dim_receivers_set,
                                e->particle_count,
                                e->particle_lifetime,
                                e->particle_style.active,
                                e->particle_style.seed,
                                e->particle_style.color_end,
                                e->field_style.strands,
                                e->field_style.pattern,
                                e->field_style.placement,
                                e->field_style.point_count,
                                e->field_style.plume,
                                e->field_style.debris,
                                e->field_style.landing};
      for (unsigned j = 0; j < sizeof(words) / sizeof(words[0]); ++j)
        h = DeterministicHash_Fnv1a32Word(h, words[j]);
      for(unsigned j=0;j<e->field_style.point_count && j<kActionContourMaxPoints;++j) {
        uint32_t bits;
        memcpy(&bits, &e->field_style.points[j].x, 4);
        h = DeterministicHash_Fnv1a32Word(h, bits);
        memcpy(&bits, &e->field_style.points[j].y, 4);
        h = DeterministicHash_Fnv1a32Word(h, bits);
      }
      const float values[] = {
          e->geometry.data.rect.x0,
          e->geometry.data.rect.y0,
          e->geometry.data.rect.x1,
          e->geometry.data.rect.y1,
          e->tuning.source_width_scale,
          e->tuning.source_height_scale,
          e->clip_rect.x0,
          e->clip_rect.y0,
          e->clip_rect.x1,
          e->clip_rect.y1,
          e->tuning.intensity,
          e->tuning.reach,
          e->particle_style.size_min,
          e->particle_style.size_max,
          e->particle_style.travel_x,
          e->particle_style.travel_y,
          e->particle_style.wander,
          e->particle_style.spread,
          e->field_style.angle,
          e->field_style.fan,
          e->field_style.softness,
          e->field_style.drift,
          e->field_style.amplitude,
          e->field_style.fade_in,
          e->field_style.twinkle,
          e->field_style.activity,
          e->field_style.ground_depth,
          e->field_style.ground_width,
#define CLOUD_PROPERTY(member,key,value,low,high) e->field_style.cloud.member,
#include "action/action_cloud_light_properties.inc"
#undef CLOUD_PROPERTY
      };
      for (unsigned j=0;j<sizeof(values)/sizeof(values[0]);++j) {
        uint32_t bits;
        memcpy(&bits, &values[j], sizeof(bits));
        h = DeterministicHash_Fnv1a32Word(h, bits);
      }
    }
  }
  for (unsigned i=0;i<frame->authored_count;++i) {
    const ActionEffectFloorField *floor=&frame->authored_floor[i];
    h=DeterministicHash_Fnv1a32Word(h,floor->count);
    for (unsigned j=0;j<floor->count;++j) {
      const ActionEffectFloorSpan *s=&floor->spans[j];
      const float values[]={s->x0,s->x1,s->y,s->height};
      for (unsigned k=0;k<4;++k) {
        uint32_t bits;
        memcpy(&bits, &values[k], sizeof(bits));
        h = DeterministicHash_Fnv1a32Word(h, bits);
      }
    }
  }
  h = DeterministicHash_Fnv1a32Word(h, frame->members.count);
  for (unsigned i = 0; i < frame->members.count; ++i) {
    const ActionNativeMember *m = &frame->members.records[i];
    h = DeterministicHash_Fnv1a32Word(h, m->kind | ((uint32_t)m->index << 8) |
                                             ((uint32_t)m->enabled << 16));
    h = DeterministicHash_Fnv1a32Word(h, m->color);
    const float values[] = {m->offset_x,     m->offset_y, m->width_scale,
                            m->length_scale, m->angle,    m->intensity};
    for (unsigned j = 0; j < 6; ++j) {
      uint32_t bits;
      memcpy(&bits, &values[j], 4);
      h = DeterministicHash_Fnv1a32Word(h, bits);
    }
  }
  h = DeterministicHash_Fnv1a32Word(h, frame->scenery.valid);
  h = DeterministicHash_Fnv1a32Word(h, frame->scenery.count);
  for (unsigned i = 0; i < frame->scenery.count; ++i) {
    const ActionMoonlightOccluder *o = &frame->scenery.rectangles[i];
    h = DeterministicHash_Fnv1a32Word(h, (uint16_t)o->x0 | ((uint32_t)(uint16_t)o->x1 << 16));
    h = DeterministicHash_Fnv1a32Word(h, (uint16_t)o->y0 | ((uint32_t)(uint16_t)o->y1 << 16));
  }
  h=DeterministicHash_Fnv1a32Word(h,frame->moonlight.valid);
  for (unsigned i=0;i<frame->moonlight.count;++i) {
    const ActionMoonlightOccluder *o=&frame->moonlight.rectangles[i];
    h=DeterministicHash_Fnv1a32Word(h,(uint16_t)o->x0|((uint32_t)(uint16_t)o->x1<<16));
    h=DeterministicHash_Fnv1a32Word(h,(uint16_t)o->y0|((uint32_t)(uint16_t)o->y1<<16));
  }
  return h;
}
