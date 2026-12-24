#include "sim/voxels/sim_background_voxel_renderer.h"
#include "app/runtime_log.h"
#include "sim/sim3d/sim3d_performance.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "constants.h"
#include "app/performance_metrics.h"
#include "render/upload_rect_run.h"
#include "render/scene3d_math.h"
#include "sim/sim3d/sim3d_depth_pass.h"
#include "sim/sim3d/sim3d_mesh_set.h"
#include "sim/voxels/sim_background_bridge.h"
#include "sim/mountains/sim_background_mountain_render.h"
#include "sim/voxels/sim_background_voxel_biome.h"
#include "sim/voxels/sim_background_voxel_lod.h"
#include "sim/voxels/sim_background_voxel_model_cache.h"
#include "sim/voxels/sim_background_voxel_models.h"
#include "sim/voxels/sim_background_voxel_palette.h"
#include "sim/voxels/sim_background_voxel_project.h"
#include "sim/voxels/sim_background_voxel_proportions.h"
#include "sim/voxels/sim_background_voxel_region.h"
#include "sim/voxels/sim_background_voxel_terrain_depth.h"
#include "sim/voxels/sim_background_voxels.h"
#include "sim/town/sim_town_terrain.h"

#ifndef AR_SIM3D_TERRAIN_ELEVATION
#define AR_SIM3D_TERRAIN_ELEVATION 0
#endif

enum {
  /* Smooth 2x is intended for roughly 1080p-class output. At 1440p or 4K its
   * RGBA+D32 target would consume about 118/265 MiB and quadruple fill cost
   * before the final downsample, so large viewports remain native. */
  kMaxSupersampledPixels = 10 * 1024 * 1024,
};

/* Contact shading is a ground decal. It is lifted by a fraction of a source
 * pixel so it wins the depth test against the ground plane it sits on without
 * being separable from it at any supported zoom. */
static const float kContactLiftPixels = 0.06f;
static const float kObjectCullMarginPixels = 24.0f;

typedef struct SimBackgroundSolidProjectionKey {
  uint32_t scene_serial;
  uint8_t detail;
  uint8_t lod;
  uint8_t shading;
  uint8_t style;
  uint8_t facing;
  uint8_t render_scale;
  uint8_t town;
  uint16_t landscape_height_pct;
  uint16_t camera_x, camera_y;
  uint16_t town_screen_x0;
  uint16_t light_azimuth_deg;
  uint8_t light_elevation_deg;
  ArRenderRectI source;
  ArRenderRectI viewport;
  float matrix[16];
  float texture_to_clip[16];
  bool texture_to_clip_valid;
} SimBackgroundSolidProjectionKey;

typedef struct SimBackgroundCachedSolidFace {
  /* Depth-pass vertices are backend-neutral. Retaining them here avoids
   * leaking SDL GPU layout or resource ownership into the portable renderer;
   * the project-private depth-pass seam still performs the backend copy. */
  Sim3DDepthVertex vertices[4];
} SimBackgroundCachedSolidFace;

_Static_assert(sizeof(SimBackgroundCachedSolidFace) ==
                   sizeof(Sim3DDepthVertex) * 4,
               "cached solid faces must be contiguous depth vertices");

typedef struct SimBackgroundSolidProjectionBuilder {
  bool failed;
  bool source_space;
  Sim3DDepthLinearVertex corners[4];
} SimBackgroundSolidProjectionBuilder;

/* Only currently selected model/LOD geometry is published. Camera movement
 * changes uniforms; an object-set/LOD, terrain, palette or scene change rebuilds
 * the bounded source. This avoids retaining all four LODs of a developed town. */
typedef struct SimBackgroundSourceSelection {
  uint16_t index;
  uint8_t detail;
} SimBackgroundSourceSelection;
typedef struct SimBackgroundSourceModelKey {
  uint32_t scene_serial;
  uint16_t landscape_height_pct, light_azimuth_deg;
  uint8_t shading, style, town, light_elevation_deg;
} SimBackgroundSourceModelKey;
static struct {
  Sim3DMeshSet meshes;
  Sim3DDepthLinearVertex *vertices;
  size_t count, capacity;
  SimBackgroundSourceModelKey key;
  SimBackgroundSourceSelection selection[kSimBackgroundMaxObjects];
  uint16_t selection_count;
  bool observed, valid, rejected;
} s_source_models;
enum {
  kSourceModelMaximumVertices = kSimBackgroundMaxObjects * kSimBackgroundVoxelModelMaxFaces * 4
};
_Static_assert(kSourceModelMaximumVertices / 4 <= kSim3DMeshSetMaximumQuads,
    "every live town model must fit the partitioned source contract");
/* The pen shares terrain's upright axis 0. The other families retain their
 * existing kind+1 slots, keeping the backend's 16-axis layout unchanged. */
_Static_assert(kSimBackgroundVoxel_AnimalPen == kSimBackgroundVoxelKindCount - 1 &&
    kSimBackgroundVoxelKindCount <= kSim3DDepthLinearAxisCount,
    "SIM axes must fit the backend-neutral displacement table");

static bool SourceModelsEnabled(ArRenderDevice *device) {
  static int enabled = -1;
  if (enabled < 0) {
    const char *value = getenv("AR_SIM3D_TOWN_GPU_MODELS");
    /* Retain an explicit CPU reference override for diagnostics. */
    enabled = !value || strcmp(value, "0") != 0;
  }
  /* Preparation owns this decision. Do not rebuild a source each frame only
   * to discover that its pipeline was already rejected at video boot. */
  return enabled != 0 && Sim3DDepthPass_LinearMeshesAvailable(device);
}

/* One ordinary handle per pass, not per material. Only geometry is retained;
 * atlases, shadow masks and volcano effects remain live. Source-space models
 * have their own handle, preserving these actor/compositing boundaries. */
static const Sim3DDepthPassLayer kRetainedTownLayers[] = {
  kSim3DDepthPass_DepthOccluder, kSim3DDepthPass_Solid,
  kSim3DDepthPass_Mountain, kSim3DDepthPass_ShadowReceiver,
};
enum { kRetainedTownLayerCount =
    sizeof(kRetainedTownLayers) / sizeof(kRetainedTownLayers[0]) };

typedef struct SimBackgroundRetainedPass {
  Sim3DDepthMesh *mesh;
  SimBackgroundSolidProjectionKey key;
  Sim3DDepthGeometryRange ranges[kRetainedTownLayerCount];
  bool observed, attempted, valid, has_shadow;
  uint8_t shadow_opacity_pct;
} SimBackgroundRetainedPass;

static struct {
  ArRenderTexture ground;
  uint32_t uploaded_serial;
  uint32_t uploaded_ground_serial;
  uint32_t uploaded_atlas_serial;
  uint32_t uploaded_scene_serial;
  bool mountain_atlas_ready;
  bool allocation_failed;
  SimBackgroundVoxelBiome biome;
  SimBackgroundVoxelPalette palettes[kSimBackgroundMaxObjects];
  Sim3DDepthVertex scenery_vertices[kSimBackgroundMaxObjects * 4];
  SimBackgroundCachedSolidFace *projected_solids;
  size_t projected_solid_count;
  size_t projected_solid_capacity;
  SimBackgroundSolidProjectionKey projected_solid_key;
  bool projected_solids_valid;
  SimBackgroundRetainedPass solid_pass, shadow_pass;
  SimBackgroundGeometryBatch batch;
} g_renderer_state;

static bool SameRenderRect(ArRenderRectI a, ArRenderRectI b) {
  return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static bool ProjectionKeyMatches(const SimBackgroundSolidProjectionKey *key,
    const SimBackgroundVoxelRenderParams *params, uint32_t scene_serial) {
  return key->scene_serial == scene_serial &&
      key->detail == params->detail && key->lod == params->lod &&
      key->shading == params->shading && key->style == params->style &&
      key->facing == params->facing &&
      key->render_scale == params->render_scale &&
      key->town == params->town &&
      key->landscape_height_pct == params->landscape_height_pct &&
      key->camera_x == params->camera_x && key->camera_y == params->camera_y &&
      key->town_screen_x0 == params->town_screen_x0 &&
      key->light_azimuth_deg == params->light_azimuth_deg &&
      key->light_elevation_deg == params->light_elevation_deg &&
      SameRenderRect(key->source, params->source) &&
      SameRenderRect(key->viewport, params->viewport) &&
      key->texture_to_clip_valid == params->texture_to_clip_valid &&
      memcmp(key->matrix, params->matrix, sizeof(key->matrix)) == 0 &&
      memcmp(key->texture_to_clip, params->texture_to_clip,
             sizeof(key->texture_to_clip)) == 0;
}

static bool SolidProjectionCacheMatches(
    const SimBackgroundVoxelRenderParams *params, uint32_t scene_serial) {
  return g_renderer_state.projected_solids_valid && ProjectionKeyMatches(
      &g_renderer_state.projected_solid_key, params, scene_serial);
}

static void SaveProjectionKey(SimBackgroundSolidProjectionKey *key,
    const SimBackgroundVoxelRenderParams *params, uint32_t scene_serial) {
  *key = (SimBackgroundSolidProjectionKey){
    .scene_serial = scene_serial,
    .detail = params->detail,
    .lod = params->lod,
    .shading = params->shading,
    .style = params->style,
    .facing = params->facing,
    .render_scale = params->render_scale,
    .town = params->town,
    .landscape_height_pct = params->landscape_height_pct,
    .camera_x = params->camera_x,
    .camera_y = params->camera_y,
    .town_screen_x0 = params->town_screen_x0,
    .light_azimuth_deg = params->light_azimuth_deg,
    .light_elevation_deg = params->light_elevation_deg,
    .source = params->source,
    .viewport = params->viewport,
    .texture_to_clip_valid = params->texture_to_clip_valid,
  };
  memcpy(key->matrix, params->matrix, sizeof(key->matrix));
  memcpy(key->texture_to_clip, params->texture_to_clip,
         sizeof(key->texture_to_clip));
}

static bool PrepareRetainedPass(SimBackgroundRetainedPass *cache,
    const SimBackgroundVoxelRenderParams *params, uint32_t scene_serial) {
  static int enabled = -1;
  if (enabled < 0) {
    const char *value = getenv("AR_SIM3D_TOWN_RETAINED");
    enabled = !value || strcmp(value, "0") != 0;
  }
  if (!enabled) {
    Sim3DPerformance_AddPath(kSim3DPath_OptOut);
    return false;
  }
  const bool has_shadow = ArRenderTexture_IsValid(params->shadow_mask);
  if (!cache->observed || !ProjectionKeyMatches(&cache->key, params, scene_serial) ||
      cache->has_shadow != has_shadow ||
      cache->shadow_opacity_pct != params->shadow_opacity_pct) {
    SaveProjectionKey(&cache->key, params, scene_serial);
    cache->has_shadow = has_shadow;
    cache->shadow_opacity_pct = params->shadow_opacity_pct;
    cache->observed = true;
    cache->attempted = cache->valid = false;
    /* Wait for a repeated projection before spending a publication. Continuous
     * camera motion must not pay for a second, never-reused upload each frame. */
    return false;
  }
  if (cache->valid && !Sim3DDepthPass_MeshReady(cache->mesh))
    cache->attempted = cache->valid = false; /* Backend resource reset. */
  return true;
}

static bool AppendRetainedPass(SimBackgroundRetainedPass *cache) {
  if (!cache->valid) {
    if (cache->attempted) Sim3DPerformance_AddPath(kSim3DPath_Rejected);
    return false;
  }
  const bool ok = Sim3DDepthPass_AppendGeometryRanges(
      cache->mesh, cache->ranges, kRetainedTownLayerCount);
  Sim3DPerformance_AddPath(ok ? kSim3DPath_GpuReuse : kSim3DPath_Rejected);
  return ok;
}

static void CaptureRetainedPass(SimBackgroundRetainedPass *cache) {
  if (cache->attempted) return;
  /* Failure is optional and latched for this key; the already collected
   * ordinary pass remains complete. Never partially queue retained ranges. */
  cache->attempted = true;
  if (!cache->mesh) cache->mesh = Sim3DDepthPass_CreateGeometryMesh();
  cache->valid = cache->mesh && Sim3DDepthPass_CaptureGeometryLayers(
      cache->mesh, kRetainedTownLayers, kRetainedTownLayerCount, cache->ranges);
  Sim3DPerformance_AddPath(cache->valid ? kSim3DPath_Publish : kSim3DPath_Rejected);
}

static bool RetainProjectedSolidFace(
    const Sim3DDepthVertex vertices[4]) {
  if (g_renderer_state.projected_solid_count ==
      g_renderer_state.projected_solid_capacity) {
    size_t capacity = g_renderer_state.projected_solid_capacity
        ? g_renderer_state.projected_solid_capacity * 2u : 2048u;
    if (capacity < g_renderer_state.projected_solid_capacity ||
        capacity > SIZE_MAX / sizeof(*g_renderer_state.projected_solids))
      return false;
    SimBackgroundCachedSolidFace *faces = realloc(
        g_renderer_state.projected_solids,
        capacity * sizeof(*g_renderer_state.projected_solids));
    if (!faces) return false;
    g_renderer_state.projected_solids = faces;
    g_renderer_state.projected_solid_capacity = capacity;
  }
  g_renderer_state.projected_solids[g_renderer_state.projected_solid_count++] =
      (SimBackgroundCachedSolidFace){0};
  memcpy(g_renderer_state.projected_solids[
             g_renderer_state.projected_solid_count - 1].vertices,
         vertices, sizeof(g_renderer_state.projected_solids[0].vertices));
  return true;
}

static void AppendSolidFace(
    const SimBackgroundProjectedFace *face,
    uint16_t palette_index,
    const SimBackgroundVoxelRenderParams *params,
    SimBackgroundSolidProjectionBuilder *builder) {
  if (palette_index >= kSimBackgroundMaxObjects) return;
  Sim3DDepthVertex vertices[4];
  if (!SimBackgroundVoxelProject_ResolveFace(
          face, &g_renderer_state.palettes[palette_index],
          (SimBackgroundVoxelShading)params->shading, vertices))
    return;
  if (builder && builder->source_space) {
    if (builder->failed) return;
    if (s_source_models.count + 4 > s_source_models.capacity) {
      size_t capacity = s_source_models.capacity ? s_source_models.capacity * 2 : 4096;
      /* Bound by the complete legal scene, not one GPU allocation. Uploads
       * are partitioned without lowering LOD or omitting visible faces. */
      if (capacity > kSourceModelMaximumVertices) capacity = kSourceModelMaximumVertices;
      if (capacity < s_source_models.count + 4) { builder->failed = true; return; }
      Sim3DDepthLinearVertex *source = realloc(s_source_models.vertices,
          capacity * sizeof(*source));
      if (!source) { builder->failed = true; return; }
      s_source_models.vertices = source;
      s_source_models.capacity = capacity;
    }
    for (unsigned p = 0; p < 4; ++p) {
      builder->corners[p].color = vertices[p].color;
      s_source_models.vertices[s_source_models.count++] = builder->corners[p];
    }
    return;
  }
  Sim3DDepthPass_AppendQuad(kSim3DDepthPass_Solid, vertices);
  if (builder && !builder->failed &&
      !RetainProjectedSolidFace(vertices))
    builder->failed = true;
}

/* Build camera-independent source attributes or execute the reference
 * projection. All placement/shading callers are shared between the two paths;
 * in particular foundations and contacts never inherit a facade's lean. */
static bool BuildSolidVertex(const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundProjectionAxis *axis, unsigned axis_index,
    float x, float y, float height, float ground, float depth_ground,
    SimBackgroundProjectedFace *face, unsigned point,
    SimBackgroundSolidProjectionBuilder *builder) {
  if (builder && builder->source_space) {
    builder->corners[point] = (Sim3DDepthLinearVertex){
      .position = {x + params->camera_x - params->town_screen_x0,
                   y + params->camera_y, ground},
      .displacement = height, .axis = (float)axis_index,
      .depth_offset = depth_ground - ground,
    };
    return !builder->failed;
  }
  return SimBackgroundVoxelProject_GroundedVertexWithDepthGround(params, axis,
      x, y, height, ground, depth_ground, &face->points[point], &face->gpu_depth[point]);
}

static bool SolidFaceDegenerate(const SimBackgroundProjectedFace *face,
    const SimBackgroundSolidProjectionBuilder *builder) {
  return !(builder && builder->source_space) &&
      SimBackgroundVoxelProject_IsDegenerate(face->points);
}

static ArRenderTexture CreateGroundTexture(ArRenderDevice *device) {
  const ArRenderTextureDesc desc = {
    .width = kSimTownCanvasPixels,
    .height = kSimTownCanvasPixels,
    .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Streaming,
    .filter = kArRenderFilter_Linear,
    .blend = kArRenderBlendMode_Alpha,
  };
  ArRenderTexture texture = ArRenderTexture_Invalid();
  (void)ArRenderDevice_CreateTexture(device, &desc, &texture);
  return texture;
}

static bool UploadGroundRect(ArRenderDevice *device, const uint32_t *ground,
                             int pitch, ArRenderRectI rect) {
  if (!ArRenderDevice_UpdateTexture(
          device, g_renderer_state.ground, &rect,
          ground + (size_t)rect.y * kSimTownCanvasPixels + (size_t)rect.x,
          pitch))
    return false;
  Sim3DPerformance_AddUpload(
      (uint64_t)rect.w * (uint64_t)rect.h * sizeof(uint32_t));
  return true;
}

void SimBackgroundVoxelRenderer_Upload(ArRenderDevice *device) {
  uint32_t serial = SimBackgroundVoxels_Serial();
  if (!ArRenderDevice_IsReady(device) || !serial ||
      serial == g_renderer_state.uploaded_serial ||
      g_renderer_state.allocation_failed)
    return;
  bool created_ground = false;
  if (!ArRenderTexture_IsValid(g_renderer_state.ground)) {
    g_renderer_state.ground = CreateGroundTexture(device);
    created_ground = ArRenderTexture_IsValid(g_renderer_state.ground);
  }
  if (!ArRenderTexture_IsValid(g_renderer_state.ground)) {
    g_renderer_state.allocation_failed = true;
    RuntimeLog_Printf("[sim-bg-voxels] texture allocation failed: %s\n",
            ArRenderDevice_LastError(device));
    return;
  }
  int pitch = kSimTownCanvasPixels * (int)sizeof(uint32_t);
  uint32_t ground_serial = SimBackgroundVoxels_GroundSerial();
  if (created_ground ||
      ground_serial != g_renderer_state.uploaded_ground_serial) {
    const uint32_t *ground = SimBackgroundVoxels_GroundPixels();
    bool upload_ok = true;
    bool uploaded_region = false;
    if (!created_ground && g_renderer_state.uploaded_ground_serial) {
      /* Dirty spans are tracked per PIXEL row, so an animated patch arrives as
       * up to one rectangle per row (95-155 per animation step in Aitos).
       * `ground` is the complete current image, so coalescing may re-send
       * clean pixels (upload_rect_run.h). */
      UploadRectRun run = {0};
      ArRenderRectI dirty;
      int x, y, width, height;
      while (upload_ok && SimBackgroundVoxels_TakeGroundDirtyRect(
                 &x, &y, &width, &height)) {
        uploaded_region = true;
        if (UploadRectRun_Add(&run, (ArRenderRectI){x, y, width, height},
                              &dirty))
          upload_ok = UploadGroundRect(device, ground, pitch, dirty);
      }
      if (upload_ok && UploadRectRun_Finish(&run, &dirty))
        upload_ok = UploadGroundRect(device, ground, pitch, dirty);
    }
    /* A new texture is undefined everywhere. A serial mismatch with no dirty
     * region means a previous partial attempt failed after consuming its
     * cursor; recover with one complete publication. */
    if (created_ground || !g_renderer_state.uploaded_ground_serial ||
        !uploaded_region) {
      upload_ok = ArRenderDevice_UpdateTexture(
          device, g_renderer_state.ground, NULL, ground, pitch);
      if (upload_ok) {
        Sim3DPerformance_AddUpload(
            (uint64_t)kSimTownCanvasPixels * kSimTownCanvasPixels *
            sizeof(uint32_t));
        int x, y, width, height;
        while (SimBackgroundVoxels_TakeGroundDirtyRect(
                   &x, &y, &width, &height)) {}
      }
    }
    if (!upload_ok) {
      g_renderer_state.uploaded_ground_serial = 0;
      RuntimeLog_Printf("[sim-bg-voxels] texture upload failed: %s\n",
              ArRenderDevice_LastError(device));
      return;
    }
    g_renderer_state.uploaded_ground_serial = ground_serial;
  }

  const SimBackgroundVoxelScene *scene = SimBackgroundVoxels_Scene();
  const bool atlas_required = scene->mountains.cell_count != 0 || scene->billboard_scenery;
  uint32_t atlas_serial = SimBackgroundVoxels_AtlasSerial();
  if (atlas_required &&
      (!g_renderer_state.mountain_atlas_ready ||
       atlas_serial != g_renderer_state.uploaded_atlas_serial)) {
    ArRenderRectI regions[kSimTownCanvasPixels];
    int region_count = 0;
    uint64_t uploaded_bytes = 0;
    if (!g_renderer_state.mountain_atlas_ready) {
      regions[region_count++] = (ArRenderRectI){
        0, 0, kSimTownCanvasPixels, kSimTownCanvasPixels,
      };
      int x, y, width, height;
      while (SimBackgroundVoxels_TakeAtlasDirtyRect(
                 &x, &y, &width, &height)) {}
    } else {
      int x, y, width, height;
      while (region_count < kSimTownCanvasPixels &&
             SimBackgroundVoxels_TakeAtlasDirtyRect(
                 &x, &y, &width, &height)) {
        regions[region_count++] = (ArRenderRectI){x, y, width, height};
      }
      /* A serial mismatch without retained regions means an earlier consumer
       * lost its cursor. Recover the complete pass-owned resource rather than
       * accepting a mixed atlas generation. */
      if (!region_count)
        regions[region_count++] = (ArRenderRectI){
          0, 0, kSimTownCanvasPixels, kSimTownCanvasPixels,
        };
    }
    for (int region = 0; region < region_count; region++)
      uploaded_bytes += (uint64_t)regions[region].w *
          (uint64_t)regions[region].h * sizeof(uint32_t);
    const PerformanceScope atlas_performance =
        PerformanceMetrics_Begin(kPerformance_VoxelAtlasUpload);
    const bool atlas_uploaded = Sim3DDepthPass_UploadMountainAtlasRegions(
            device, SimBackgroundVoxels_AtlasPixels(),
            kSimTownCanvasPixels, kSimTownCanvasPixels, pitch,
            regions, region_count);
    PerformanceMetrics_End(atlas_performance);
    if (!atlas_uploaded) {
      RuntimeLog_Printf("[sim-bg-voxels] GPU town cutout atlas upload failed: %s\n",
              Sim3DDepthPass_LastError());
      g_renderer_state.allocation_failed = true;
      return;
    }
    /* This shader-owned texture does not pass through UpdateTexture, so
     * account for it here while the presentation upload scope is active.
     * Otherwise the performance report hides one complete 512x512 transfer
     * whenever the mountain atlas changes. */
    Sim3DPerformance_AddUpload(uploaded_bytes);
    g_renderer_state.uploaded_atlas_serial = atlas_serial;
    g_renderer_state.mountain_atlas_ready = true;
  }

  uint32_t scene_serial = SimBackgroundVoxels_SceneSerial();
  if (scene_serial != g_renderer_state.uploaded_scene_serial) {
    const PerformanceScope palette_performance =
        PerformanceMetrics_Begin(kPerformance_VoxelPalette);
    g_renderer_state.biome = SimBackgroundVoxelBiome_ForTown(scene->town);
    for (uint16_t i = 0; i < scene->object_count; i++) {
      if (scene->billboard_scenery && SimBackgroundVoxel_IsScenery(scene->objects[i].kind))
        continue;
      SimBackgroundVoxelPalette_Build(
          &scene->objects[i], g_renderer_state.biome,
          &g_renderer_state.palettes[i]);
    }
    g_renderer_state.uploaded_scene_serial = scene_serial;
    PerformanceMetrics_End(palette_performance);
  }
  g_renderer_state.uploaded_serial = serial;
}

bool SimBackgroundVoxelRenderer_Ready(uint32_t serial) {
  return serial && serial == g_renderer_state.uploaded_serial &&
      ArRenderTexture_IsValid(g_renderer_state.ground);
}

ArRenderTexture SimBackgroundVoxelRenderer_GroundTexture(uint32_t serial) {
  return SimBackgroundVoxelRenderer_Ready(serial) ? g_renderer_state.ground
                                                   : ArRenderTexture_Invalid();
}

static float ObjectOriginX(const SimBackgroundVoxelObject *object) {
  if (object->kind == kSimBackgroundVoxel_Bridge) {
    return SimBackgroundBridge_ResolveBounds(object).origin_x;
  }
  return object->cell_x * kSimBackgroundCellPixels;
}

static float ObjectOriginY(const SimBackgroundVoxelObject *object) {
  if (object->kind == kSimBackgroundVoxel_Bridge) {
    return SimBackgroundBridge_ResolveBounds(object).origin_y;
  }
  return (object->cell_y + object->source_cells_h -
          object->footprint_cells_d) * kSimBackgroundCellPixels;
}

static float ObjectFootprintWidth(const SimBackgroundVoxelObject *object) {
  if (object->kind == kSimBackgroundVoxel_Bridge) {
    return SimBackgroundBridge_ResolveBounds(object).width;
  }
  return object->footprint_cells_w * (float)kSimBackgroundCellPixels;
}

static float ObjectFootprintDepth(const SimBackgroundVoxelObject *object) {
  if (object->kind == kSimBackgroundVoxel_Bridge) {
    return SimBackgroundBridge_ResolveBounds(object).depth;
  }
  return object->footprint_cells_d * (float)kSimBackgroundCellPixels;
}

static float BridgeApproachLiftPixels(
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelRenderParams *params) {
#if AR_SIM3D_TERRAIN_ELEVATION
  float approach, envelope;
  if (!SimBackgroundBridge_TerrainHeights(object, params->town, &approach, &envelope))
    return 0.0f;
  return SimBackgroundVoxelProject_TerrainUnitsToPixels(params, approach);
#else
  (void)object;
  (void)params;
  return 0.0f;
#endif
}

static float BridgeDepthLiftPixels(
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelRenderParams *params) {
#if AR_SIM3D_TERRAIN_ELEVATION
  float approach, envelope;
  if (!SimBackgroundBridge_TerrainHeights(object, params->town, &approach, &envelope))
    return 0.0f;
  return SimBackgroundVoxelProject_TerrainUnitsToPixels(params, envelope);
#else
  (void)object;
  (void)params;
  return 0.0f;
#endif
}

static float ObjectTerrainLiftPixels(
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelRenderParams *params,
    float local_x, float local_y) {
  if (object->kind == kSimBackgroundVoxel_Bridge) {
    (void)local_x;
    (void)local_y;
    return BridgeApproachLiftPixels(object, params);
  }
  return SimBackgroundVoxelProject_TerrainLiftPixels(
      params,
      ObjectOriginX(object) + local_x,
      ObjectOriginY(object) + local_y);
}

static float ObjectModelLiftPixels(
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelRenderParams *params,
    float local_x, float local_y) {
  if (object->kind == kSimBackgroundVoxel_Bridge)
    return ObjectTerrainLiftPixels(object, params, local_x, local_y);
  /* A rigid model belongs at the natural height of its plot anchor. Sampling
   * the highest footprint corner lifted whole houses into conspicuous towers;
   * the buried foundation below closes only the downhill gap instead. */
  return ObjectTerrainLiftPixels(
      object, params,
      ObjectFootprintWidth(object) * 0.5f,
      ObjectFootprintDepth(object) * 0.5f);
}

#if AR_SIM3D_TERRAIN_ELEVATION
enum {
  kFoundationGapSamplesPerEdge = 5,
  kFoundationMaximumSegmentsPerEdge = 12,
  kFoundationTopBrightness = 214,
  kFoundationBrightnessVariation = 5,
};

static const float kFoundationPrepassVisibleGapPixels = 0.14f;
static const float kFoundationApronPixels = 0.40f;
static const float kFoundationTopInsetPixels = 0.05f;
static const float kFoundationSegmentPixels = 3.5f;
static const float kFoundationFaceVisibleGapPixels = 0.12f;
static const uint8_t kFoundationEdgeBrightness[4] = {178, 194, 210, 186};
#endif

static SimBackgroundVoxelModelContact ScaledContactBounds(
    SimBackgroundVoxelModelContact bounds,
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelProportions *proportions) {
  float center_x = ObjectFootprintWidth(object) * 0.5f;
  float center_y = ObjectFootprintDepth(object) * 0.5f;
  return (SimBackgroundVoxelModelContact){
    center_x + (bounds.x0 - center_x) * proportions->footprint_scale,
    center_y + (bounds.y0 - center_y) * proportions->footprint_scale,
    center_x + (bounds.x1 - center_x) * proportions->footprint_scale,
    center_y + (bounds.y1 - center_y) * proportions->footprint_scale,
  };
}

static void AppendGroundContact(
    const SimBackgroundVoxelObject *object,
    uint16_t palette_index,
    const SimBackgroundVoxelRenderParams *params,
    float origin_x, float origin_y,
    const SimBackgroundVoxelProportions *proportions,
    SimBackgroundSolidProjectionBuilder *builder) {
  if (params->shading < kSimBackgroundVoxelShading_AmbientOcclusion)
    return;
  SimBackgroundVoxelModelContact bounds[kSimBackgroundVoxelModelMaxContacts];
  int count = SimBackgroundVoxelModel_Contacts(object, bounds);
  for (int at = 0; at < count; at++) {
    SimBackgroundVoxelModelContact scaled = ScaledContactBounds(
        bounds[at], object, proportions);
    float x0 = scaled.x0, x1 = scaled.x1;
    float y0 = scaled.y0, y1 = scaled.y1;
    const float local_x[4] = {x0, x1, x1, x0};
    const float local_y[4] = {y0, y0, y1, y1};
    SimBackgroundProjectedFace face = {
      .material = kSimVoxelMaterial_Contact,
      .brightness = {255, 255, 255, 255},
    };
    bool valid = true;
    for (int point = 0; point < 4; point++) {
      float terrain_lift = ObjectTerrainLiftPixels(
          object, params, local_x[point], local_y[point]);
      if (!BuildSolidVertex(
              params, &kSimBackgroundUprightProjectionAxis, 0,
              origin_x + local_x[point], origin_y + local_y[point],
              kContactLiftPixels, terrain_lift, terrain_lift,
              &face, point, builder)) {
        valid = false;
        break;
      }
    }
    if (valid && !SolidFaceDegenerate(&face, builder))
      AppendSolidFace(&face, palette_index, params, builder);
  }
}

#if AR_SIM3D_TERRAIN_ELEVATION
static bool ObjectUsesBuriedFoundation(
    const SimBackgroundVoxelObject *object) {
  if (!object) return false;
  switch ((SimBackgroundVoxelKind)object->kind) {
    case kSimBackgroundVoxel_House:
    case kSimBackgroundVoxel_Cathedral:
    case kSimBackgroundVoxel_Windmill:
    case kSimBackgroundVoxel_Factory:
    case kSimBackgroundVoxel_BloodpoolCastle:
    case kSimBackgroundVoxel_MarahnaTemple:
    case kSimBackgroundVoxel_Pyramid:
      return true;
    case kSimBackgroundVoxel_Tree:
    case kSimBackgroundVoxel_BroadTree:
    case kSimBackgroundVoxel_Palm:
    case kSimBackgroundVoxel_Boulder:
    case kSimBackgroundVoxel_Rocks:
    case kSimBackgroundVoxel_AnimalPen:
    case kSimBackgroundVoxel_Shrub:
    case kSimBackgroundVoxel_StoryTree:
    case kSimBackgroundVoxel_Bridge:
      return false;
  }
  return false;
}

static void AppendFoundationFace(
    const SimBackgroundVoxelRenderParams *params,
    uint16_t palette_index,
    float origin_x, float origin_y,
    const float local_x[4], const float local_y[4],
    const float absolute_z[4], SimBackgroundVoxelMaterial material,
    uint8_t brightness,
    SimBackgroundSolidProjectionBuilder *builder) {
  SimBackgroundProjectedFace face = {
    .material = (uint8_t)material,
    .brightness = {brightness, brightness, brightness, brightness},
  };
  for (int point = 0; point < 4; point++)
    if (!BuildSolidVertex(
            params, &kSimBackgroundUprightProjectionAxis, 0,
            origin_x + local_x[point], origin_y + local_y[point],
            0.0f, absolute_z[point], absolute_z[point],
            &face, point, builder))
      return;
  if (!SolidFaceDegenerate(&face, builder))
    AppendSolidFace(&face, palette_index, params, builder);
}

static bool FoundationHasExposedGap(
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelRenderParams *params,
    SimBackgroundVoxelModelContact bounds, float foundation_top) {
  for (int edge = 0; edge < 4; edge++)
    for (int sample = 0; sample < kFoundationGapSamplesPerEdge; sample++) {
      float t = sample / (float)(kFoundationGapSamplesPerEdge - 1);
      float x, y;
      if (edge == 0 || edge == 2) {
        x = bounds.x0 + (bounds.x1 - bounds.x0) * t;
        y = edge == 0 ? bounds.y0 : bounds.y1;
      } else {
        x = edge == 1 ? bounds.x1 : bounds.x0;
        y = bounds.y0 + (bounds.y1 - bounds.y0) * t;
      }
      if (foundation_top - ObjectTerrainLiftPixels(
              object, params, x, y) >
          kFoundationPrepassVisibleGapPixels)
        return true;
    }
  return false;
}

static void AppendBuildingFoundation(
    const SimBackgroundVoxelObject *object,
    uint16_t palette_index,
    const SimBackgroundVoxelRenderParams *params,
    float origin_x, float origin_y,
    const SimBackgroundVoxelProportions *proportions,
    float anchor_lift,
    SimBackgroundSolidProjectionBuilder *builder) {
  if (!ObjectUsesBuriedFoundation(object)) return;

  /* The top sits fractionally inside the model base. The depth-tested terrain
   * buries its uphill portion; only exposed downhill infill survives. */
  const float foundation_top = anchor_lift - kFoundationTopInsetPixels;
  SimBackgroundVoxelModelContact authored[kSimBackgroundVoxelModelMaxContacts];
  int count = SimBackgroundVoxelModel_Contacts(object, authored);
  for (int part = 0; part < count; part++) {
    SimBackgroundVoxelModelContact bounds = ScaledContactBounds(
        authored[part], object, proportions);
    float apron = kFoundationApronPixels * proportions->footprint_scale;
    bounds.x0 = fmaxf(0.0f, bounds.x0 - apron);
    bounds.y0 = fmaxf(0.0f, bounds.y0 - apron);
    bounds.x1 = fminf(ObjectFootprintWidth(object), bounds.x1 + apron);
    bounds.y1 = fminf(ObjectFootprintDepth(object), bounds.y1 + apron);
    if (!FoundationHasExposedGap(
            object, params, bounds, foundation_top))
      continue;

    const float top_x[4] = {bounds.x0, bounds.x1, bounds.x1, bounds.x0};
    const float top_y[4] = {bounds.y0, bounds.y0, bounds.y1, bounds.y1};
    const float top_z[4] = {
      foundation_top, foundation_top, foundation_top, foundation_top,
    };
    AppendFoundationFace(
        params, palette_index, origin_x, origin_y,
        top_x, top_y, top_z, kSimVoxelMaterial_Foundation,
        kFoundationTopBrightness, builder);

    for (int edge = 0; edge < 4; edge++) {
      float edge_length = edge == 0 || edge == 2
          ? bounds.x1 - bounds.x0 : bounds.y1 - bounds.y0;
      int segment_count = (int)ceilf(edge_length /
          kFoundationSegmentPixels);
      if (segment_count < 1) segment_count = 1;
      if (segment_count > kFoundationMaximumSegmentsPerEdge)
        segment_count = kFoundationMaximumSegmentsPerEdge;
      for (int segment = 0; segment < segment_count; segment++) {
        float a = segment / (float)segment_count;
        float b = (segment + 1) / (float)segment_count;
        float x0, y0, x1, y1;
        switch (edge) {
          case 0:
            x0 = bounds.x0 + (bounds.x1 - bounds.x0) * a;
            x1 = bounds.x0 + (bounds.x1 - bounds.x0) * b;
            y0 = y1 = bounds.y0;
            break;
          case 1:
            x0 = x1 = bounds.x1;
            y0 = bounds.y0 + (bounds.y1 - bounds.y0) * a;
            y1 = bounds.y0 + (bounds.y1 - bounds.y0) * b;
            break;
          case 2:
            x0 = bounds.x1 - (bounds.x1 - bounds.x0) * a;
            x1 = bounds.x1 - (bounds.x1 - bounds.x0) * b;
            y0 = y1 = bounds.y1;
            break;
          default:
            x0 = x1 = bounds.x0;
            y0 = bounds.y1 - (bounds.y1 - bounds.y0) * a;
            y1 = bounds.y1 - (bounds.y1 - bounds.y0) * b;
            break;
        }
        float ground0 = ObjectTerrainLiftPixels(object, params, x0, y0);
        float ground1 = ObjectTerrainLiftPixels(object, params, x1, y1);
        /* An uphill endpoint is embedded in the terrain, never extruded upward
         * as an inverted wall. A single exposed endpoint naturally becomes a
         * triangular wedge along the hillside. */
        if (ground0 > foundation_top) ground0 = foundation_top;
        if (ground1 > foundation_top) ground1 = foundation_top;
        if (foundation_top - ground0 < kFoundationFaceVisibleGapPixels &&
            foundation_top - ground1 < kFoundationFaceVisibleGapPixels)
          continue;
        const float side_x[4] = {x0, x1, x1, x0};
        const float side_y[4] = {y0, y1, y1, y0};
        const float side_z[4] = {
          foundation_top, foundation_top, ground1, ground0,
        };
        int variation = ((segment + part + object->record_slot) & 1)
            ? kFoundationBrightnessVariation
            : -kFoundationBrightnessVariation;
        uint8_t brightness = (uint8_t)(
            kFoundationEdgeBrightness[edge] + variation);
        AppendFoundationFace(
            params, palette_index, origin_x, origin_y,
            side_x, side_y, side_z, kSimVoxelMaterial_Foundation,
            brightness, builder);
      }
    }
  }
}
#endif

static float ModelAuthoredHeight(const SimBackgroundVoxelObject *object) {
  return SimBackgroundVoxelRegion_AuthoredHeight(object);
}

static bool ObjectMayBeVisible(
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundProjectionAxis *axis,
    float model_lift) {
  const SimBackgroundVoxelProportions *proportions =
      SimBackgroundVoxelProportions_Get(
          (SimBackgroundVoxelKind)object->kind);
  float origin_x = (float)params->town_screen_x0 - params->camera_x +
      ObjectOriginX(object);
  float origin_y = -(float)params->camera_y + ObjectOriginY(object);
  float center_x = ObjectFootprintWidth(object) * 0.5f;
  float center_y = ObjectFootprintDepth(object) * 0.5f;
  float half_x = center_x * proportions->footprint_scale;
  float half_y = center_y * proportions->footprint_scale;
  float x[2] = {origin_x + center_x - half_x,
                origin_x + center_x + half_x};
  float y[2] = {origin_y + center_y - half_y,
                origin_y + center_y + half_y};
  float z[2] = {0.0f,
                ModelAuthoredHeight(object) * proportions->height_scale};
  float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
  bool any = false;
  for (int zi = 0; zi < 2; zi++)
    for (int yi = 0; yi < 2; yi++)
      for (int xi = 0; xi < 2; xi++) {
        Scene3DPoint point;
        if (!SimBackgroundVoxelProject_GroundedPoint(
                params, axis, x[xi], y[yi], z[zi], model_lift,
                &point, NULL))
          continue;
        if (!any) {
          min_x = max_x = point.x;
          min_y = max_y = point.y;
          any = true;
        } else {
          if (point.x < min_x) min_x = point.x;
          if (point.x > max_x) max_x = point.x;
          if (point.y < min_y) min_y = point.y;
          if (point.y > max_y) max_y = point.y;
        }
      }
  if (!any) return false;
  /* Output-space padding covers projecting edges whose corners straddle the
   * near plane, while remaining independent of source zoom and aspect. */
  const float margin = kObjectCullMarginPixels *
      (params->render_scale == kSimBackgroundVoxelRenderScale_2x
          ? 2.0f : 1.0f);
  return max_x >= params->viewport.x - margin &&
      min_x <= params->viewport.x + params->viewport.w + margin &&
      max_y >= params->viewport.y - margin &&
      min_y <= params->viewport.y + params->viewport.h + margin;
}

static SimBackgroundVoxelDetail EffectiveDetail(
    const SimBackgroundVoxelObject *object,
    const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundProjectionAxis *axis,
    float origin_x, float origin_y,
    const SimBackgroundVoxelProportions *proportions,
    float center_x, float center_y, float model_lift) {
  SimBackgroundVoxelDetail requested =
      (SimBackgroundVoxelDetail)params->detail;
  if (params->lod != kSimBackgroundVoxelLod_Adaptive) return requested;
  Scene3DPoint bottom, top;
  float height = ModelAuthoredHeight(object) * proportions->height_scale;
  if (!SimBackgroundVoxelProject_GroundedPoint(
          params, axis, origin_x + center_x, origin_y + center_y,
          0.0f, model_lift, &bottom, NULL) ||
      !SimBackgroundVoxelProject_GroundedPoint(
          params, axis, origin_x + center_x, origin_y + center_y,
          height, model_lift, &top, NULL))
    return requested;
  float dx = top.x - bottom.x;
  float dy = top.y - bottom.y;
  float projected_height = sqrtf(dx * dx + dy * dy);
  if (params->render_scale == kSimBackgroundVoxelRenderScale_2x)
    projected_height *= 0.5f;
  return SimBackgroundVoxelLod_Resolve(
      requested, kSimBackgroundVoxelLod_Adaptive,
      projected_height);
}

static void DrawModel(
    const SimBackgroundVoxelObject *object,
    uint16_t palette_index,
    const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundProjectionAxis *axis,
    float anchor_lift, float depth_lift,
    SimBackgroundVoxelDetail detail,
    SimBackgroundSolidProjectionBuilder *builder) {
  float origin_x = (float)params->town_screen_x0 - params->camera_x +
      ObjectOriginX(object);
  float origin_y = -(float)params->camera_y + ObjectOriginY(object);
  const SimBackgroundVoxelProportions *proportions =
      SimBackgroundVoxelProportions_Get(
          (SimBackgroundVoxelKind)object->kind);
  float center_x = ObjectFootprintWidth(object) * 0.5f;
  float center_y = ObjectFootprintDepth(object) * 0.5f;
  /* Shading rides along with the geometry: none of its inputs move with the
   * camera, so the cache resolves it once per model per lighting state. */
  const SimBackgroundVoxelModelShadingKey shading_key = {
    .light_azimuth_deg = params->light_azimuth_deg,
    .light_elevation_deg = params->light_elevation_deg,
    .shading = params->shading,
    .biome = (uint8_t)g_renderer_state.biome,
  };
  const SimBackgroundVoxelModelShading *shading = NULL;
  const SimBackgroundVoxelModelView *model = SimBackgroundVoxelModelCache_Get(
      object, detail, (SimBackgroundVoxelStyle)params->style, &shading_key, &shading);
  if (!model || !shading) {
    /* A transient compact-cache allocation failure must not turn a partial
     * town into a valid held-view cache. Retry missing models next frame. */
    if (builder) builder->failed = true;
    return;
  }
  if (!model->face_count || model->overflow) return;
#if AR_SIM3D_TERRAIN_ELEVATION
  AppendBuildingFoundation(
      object, palette_index, params, origin_x, origin_y,
      proportions, anchor_lift, builder);
#endif
  AppendGroundContact(object, palette_index, params, origin_x, origin_y,
                      proportions, builder);
  /* Both representations share authored proportions, placement and shading.
   * The ordinary reference retains projected faces for a settled camera;
   * source-space publication retains these attributes before camera lean. */
  for (uint16_t face_index = 0; face_index < model->face_count; face_index++) {
    const SimBackgroundVoxelModelFace *source = &model->faces[face_index];
    SimBackgroundProjectedFace face = {
      .material = shading->material[face_index],
    };
    memcpy(face.brightness, shading->brightness[face_index],
           sizeof(face.brightness));
    bool valid = true;
    for (int point = 0; point < 4; point++) {
      float local_x = center_x +
          (source->points[point].x - center_x) *
              proportions->footprint_scale;
      float local_y = center_y +
          (source->points[point].y - center_y) *
              proportions->footprint_scale;
      float local_z = source->points[point].z *
          proportions->height_scale;
      unsigned axis_index = object->kind == kSimBackgroundVoxel_AnimalPen
          ? 0 : object->kind + 1;
      bool projected = BuildSolidVertex(params, axis, axis_index,
          origin_x + local_x, origin_y + local_y, local_z, anchor_lift,
          object->kind == kSimBackgroundVoxel_Bridge ? depth_lift : anchor_lift,
          &face, point, builder);
      if (!projected) {
        valid = false;
        break;
      }
    }
    if (!valid || SolidFaceDegenerate(&face, builder)) continue;
    AppendSolidFace(&face, palette_index, params, builder);
  }
}

typedef struct SimBackgroundVisibleModel {
  uint16_t index;
  uint8_t detail;
  SimBackgroundProjectionAxis axis;
  float anchor_lift;
  float depth_lift;
} SimBackgroundVisibleModel;

typedef struct SimBackgroundVisibleModelList {
  uint16_t count;
  SimBackgroundVisibleModel entries[kSimBackgroundMaxObjects];
} SimBackgroundVisibleModelList;

static bool RenderParamsValid(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params) {
  if (!ArRenderDevice_IsReady(device) || !params || !params->matrix ||
      params->source.w <= 0 ||
      params->source.h <= 0 || params->viewport.w <= 0 ||
      params->viewport.h <= 0 ||
      !SimBackgroundVoxelRenderer_Ready(params->serial))
    return false;
  return true;
}

static void BuildVisibleModelList(
    const SimBackgroundVoxelRenderParams *params,
    SimBackgroundVisibleModelList *list) {
  list->count = 0;
  const SimBackgroundVoxelScene *scene = SimBackgroundVoxels_Scene();
  SimBackgroundProjectionAxis axes[kSimBackgroundVoxelKindCount];
  SimBackgroundVoxelProject_ResolveAxes(params, axes);
  for (uint16_t i = 0; i < scene->object_count; i++) {
    const SimBackgroundVoxelObject *object = &scene->objects[i];
    if (object->kind >= kSimBackgroundVoxelKindCount ||
        (scene->billboard_scenery && SimBackgroundVoxel_IsScenery(object->kind)))
      continue;
    SimBackgroundVisibleModel entry = {
      .index = i,
      .axis = axes[object->kind],
    };
    const float center_x = ObjectFootprintWidth(object) * 0.5f;
    const float center_y = ObjectFootprintDepth(object) * 0.5f;
    entry.anchor_lift = ObjectModelLiftPixels(
        object, params, center_x, center_y);
    entry.depth_lift = object->kind == kSimBackgroundVoxel_Bridge
        ? BridgeDepthLiftPixels(object, params) : entry.anchor_lift;
    if (!ObjectMayBeVisible(
            object, params, &entry.axis, entry.anchor_lift))
      continue;
    entry.detail = EffectiveDetail(object, params, &entry.axis,
        params->town_screen_x0 - (float)params->camera_x + ObjectOriginX(object),
        -(float)params->camera_y + ObjectOriginY(object),
        SimBackgroundVoxelProportions_Get((SimBackgroundVoxelKind)object->kind),
        center_x, center_y, entry.anchor_lift);
    list->entries[list->count++] = entry;
  }
}

static void CollectSceneryBillboards(const SimBackgroundVoxelRenderParams *params) {
  const SimBackgroundVoxelScene *scene = SimBackgroundVoxels_Scene();
  if (!scene->billboard_scenery) return;
  const SimBackgroundProjectionAxis axis = SimBackgroundVoxelProject_Axis(params,
      SimBackgroundVoxelProject_CameraFacingLean(params, 1.0f));
  const float right_x = params->texture_to_clip[0], right_y = params->texture_to_clip[1];
  const float right_length = hypotf(right_x, right_y);
  if (right_length <= 0.0f) return;
  const float unit_x = right_x / right_length, unit_y = right_y / right_length;
  const float inverse_atlas = 1.0f / kSimTownCanvasPixels;
  static const float side[4] = {-0.5f, 0.5f, 0.5f, -0.5f};
  static const int bottom[4] = {0, 0, 1, 1};
  const ArRenderRectI viewport = params->viewport;
  size_t count = 0;
  for (uint16_t i = 0; i < scene->object_count; i++) {
    const SimBackgroundVoxelObject *object = &scene->objects[i];
    if (!SimBackgroundVoxel_IsScenery(object->kind)) continue;
    const float width = object->source_cells_w * (float)kSimBackgroundCellPixels;
    const float height = object->source_cells_h * (float)kSimBackgroundCellPixels;
    const float center_x = ObjectFootprintWidth(object) * 0.5f;
    const float center_y = ObjectFootprintDepth(object) * 0.5f;
    const float ground = ObjectModelLiftPixels(object, params, center_x, center_y);
    const float x =
        params->town_screen_x0 - (float)params->camera_x + ObjectOriginX(object) + center_x;
    const float y = ObjectOriginY(object) + center_y - (float)params->camera_y;
    const float u = object->cell_x * (float)kSimBackgroundCellPixels;
    const float v = object->cell_y * (float)kSimBackgroundCellPixels;
    Sim3DDepthVertex *vertices = g_renderer_state.scenery_vertices + count * 4;
    bool visible = true;
    float x_min = FLT_MAX, x_max = -FLT_MAX, y_min = FLT_MAX, y_max = -FLT_MAX;
    for (int corner = 0; corner < 4; corner++) {
      const float offset = width * side[corner];
      Scene3DPoint point;
      float depth;
      if (!SimBackgroundVoxelProject_GroundedVertex(params, &axis,
              x + offset * unit_x, y + offset * unit_y,
              bottom[corner] ? 0.0f : height, ground, &point, &depth)) {
        visible = false;
        break;
      }
      vertices[corner] = (Sim3DDepthVertex){
        .x = point.x, .y = point.y, .depth = depth,
        .color = {1, 1, 1, 1},
        .uv = {(u + (side[corner] > 0 ? width : 0.0f)) * inverse_atlas,
               (v + (bottom[corner] ? height : 0.0f)) * inverse_atlas},
      };
      x_min = fminf(x_min, point.x);
      x_max = fmaxf(x_max, point.x);
      y_min = fminf(y_min, point.y);
      y_max = fmaxf(y_max, point.y);
    }
    if (visible && x_max >= viewport.x && x_min <= viewport.x + viewport.w &&
        y_max >= viewport.y && y_min <= viewport.y + viewport.h)
      count++;
  }
  /* The mountain layer already binds this atlas and rejects transparent texels
   * before writing depth, so all visible scenery fits in one batch. */
  if (count) Sim3DDepthPass_AppendQuads(
      kSim3DDepthPass_Mountain, g_renderer_state.scenery_vertices, count);
}

static void CollectTerrainGeometry(
    const SimBackgroundVoxelRenderParams *params,
    int mountain_relief_count) {
  /* Submission order is intentionally immaterial. One opaque mountain draw
   * and one solid-model draw share the same D32 attachment; the GPU resolves
   * visibility per pixel instead of relying on CPU object/face ordering. */
#if AR_SIM3D_TERRAIN_ELEVATION
  SimBackgroundVoxelTerrainDepth_Append(params);
#endif
  SimBackgroundMountainRender_SubmitFaces(mountain_relief_count);
  CollectSceneryBillboards(params);
}

static void CollectSolidGeometry(
    const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundVisibleModelList *list,
    uint32_t scene_serial, bool solid_projection_cached) {
  const SimBackgroundVoxelScene *scene = SimBackgroundVoxels_Scene();

  if (solid_projection_cached) {
    if (g_renderer_state.projected_solid_count)
      Sim3DDepthPass_AppendQuads(
          kSim3DDepthPass_Solid,
          g_renderer_state.projected_solids[0].vertices,
          g_renderer_state.projected_solid_count);
    return;
  }

  g_renderer_state.projected_solid_count = 0;
  g_renderer_state.projected_solids_valid = false;
  SimBackgroundSolidProjectionBuilder builder = {0};
  for (uint16_t at = 0; at < list->count; at++) {
    const SimBackgroundVisibleModel *entry = &list->entries[at];
    uint16_t index = entry->index;
    const SimBackgroundVoxelObject *object = &scene->objects[index];
    DrawModel(object, index, params, &entry->axis,
              entry->anchor_lift, entry->depth_lift,
              (SimBackgroundVoxelDetail)entry->detail, &builder);
  }
  if (!builder.failed) {
    SaveProjectionKey(&g_renderer_state.projected_solid_key, params, scene_serial);
    g_renderer_state.projected_solids_valid = true;
  } else {
    g_renderer_state.projected_solid_count = 0;
  }
}

static bool SourceModelKeyMatches(const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundVisibleModelList *list, uint32_t serial) {
  const SimBackgroundSourceModelKey *key = &s_source_models.key;
  if (!s_source_models.observed || key->scene_serial != serial ||
      key->shading != params->shading || key->style != params->style ||
      key->town != params->town || key->landscape_height_pct != params->landscape_height_pct ||
      key->light_azimuth_deg != params->light_azimuth_deg ||
      key->light_elevation_deg != params->light_elevation_deg ||
      s_source_models.selection_count != list->count) return false;
  for (unsigned i = 0; i < list->count; ++i)
    if (s_source_models.selection[i].index != list->entries[i].index ||
        s_source_models.selection[i].detail != list->entries[i].detail) return false;
  return true;
}

static bool DrawSourceModels(const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundVisibleModelList *list, uint32_t serial) {
  if (!list->count) {
    /* Empty views need no source residency and are not backend failures. */
    if (s_source_models.meshes.count) Sim3DMeshSet_Destroy(&s_source_models.meshes);
    s_source_models.observed = s_source_models.valid = s_source_models.rejected = false;
    s_source_models.count = 0;
    return true;
  }
  const bool matching = SourceModelKeyMatches(params, list, serial);
  if (matching && s_source_models.rejected) return false;
  if (!matching || !s_source_models.valid || !Sim3DMeshSet_Ready(&s_source_models.meshes)) {
    s_source_models.valid = false;
    s_source_models.observed = true;
    s_source_models.rejected = true; /* Cleared only after a complete publication. */
    s_source_models.key = (SimBackgroundSourceModelKey){
      .scene_serial = serial,
      .landscape_height_pct = params->landscape_height_pct,
      .light_azimuth_deg = params->light_azimuth_deg,
      .shading = params->shading,
      .style = params->style,
      .town = params->town,
      .light_elevation_deg = params->light_elevation_deg,
    };
    s_source_models.selection_count = list->count;
    for (unsigned i = 0; i < list->count; ++i)
      s_source_models.selection[i] = (SimBackgroundSourceSelection){
        list->entries[i].index, list->entries[i].detail};
    s_source_models.count = 0;
    SimBackgroundSolidProjectionBuilder builder = {.source_space = true};
    SimBackgroundVoxelRenderParams source_params = *params;
    source_params.camera_x = source_params.camera_y = source_params.town_screen_x0 = 0;
    const SimBackgroundVoxelScene *scene = SimBackgroundVoxels_Scene();
    for (unsigned i = 0; i < list->count && !builder.failed; ++i) {
      const SimBackgroundVisibleModel *entry = &list->entries[i];
      DrawModel(&scene->objects[entry->index], entry->index, &source_params,
          &entry->axis, entry->anchor_lift, entry->depth_lift,
          (SimBackgroundVoxelDetail)entry->detail, &builder);
    }
    if (builder.failed) return false;
    if (!Sim3DMeshSet_UpdateLinear(&s_source_models.meshes,
            s_source_models.vertices, s_source_models.count / 4)) return false;
    s_source_models.valid = true;
    s_source_models.rejected = false;
    Sim3DPerformance_AddPath(kSim3DPath_Publish);
  }
  Sim3DDepthLinearTransform transform = {
    .offset = {params->town_screen_x0 - (float)params->camera_x,
               -(float)params->camera_y, 0},
    .pixel_centers = params->render_scale == kSimBackgroundVoxelRenderScale_PixelClean,
    .axes = {{0, 0, 1}},
  };
  for (unsigned row = 0; row < 4; ++row)
    for (unsigned col = 0; col < 4; ++col)
      transform.matrix[col * 4 + row] = params->texture_to_clip[row * 4 + col];
  SimBackgroundProjectionAxis axes[kSimBackgroundVoxelKindCount];
  SimBackgroundVoxelProject_ResolveAxes(params, axes);
  for (unsigned kind = 0; kind < kSimBackgroundVoxelKindCount; ++kind) {
    if (kind == kSimBackgroundVoxel_AnimalPen) continue;
    transform.axes[kind+1][0] = axes[kind].x_per_height;
    transform.axes[kind+1][1] = axes[kind].y_per_height;
    transform.axes[kind+1][2] = axes[kind].height_scale;
  }
  if (!Sim3DMeshSet_AppendLinear(&s_source_models.meshes, &transform)) return false;
  Sim3DPerformance_AddPath(kSim3DPath_GpuReuse);
  return true;
}

static void GroundDepthRange(
    const SimBackgroundVoxelRenderParams *params,
    float *minimum, float *maximum) {
#if AR_SIM3D_TERRAIN_ELEVATION
  SimBackgroundVoxelTerrainDepth_GroundDepthRange(params, minimum, maximum);
#else
  *minimum = FLT_MAX;
  *maximum = -FLT_MAX;
  const float x[2] = {(float)params->source.x,
                      (float)(params->source.x + params->source.w)};
  const float y[2] = {(float)params->source.y,
                      (float)(params->source.y + params->source.h)};
  for (int yi = 0; yi < 2; yi++)
    for (int xi = 0; xi < 2; xi++) {
      float world_x, world_y, world_z;
      SimBackgroundVoxelProject_TexturePointToWorld(params, x[xi], y[yi], 0.0f,
                          &world_x, &world_y, &world_z);
      float depth = Scene3D_ClipDepth(
          params->matrix, world_x, world_y, world_z);
      if (depth < *minimum) *minimum = depth;
      if (depth > *maximum) *maximum = depth;
    }
#endif
}

static bool BeginDepthTarget(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params,
    SimBackgroundVoxelRenderParams *draw_params) {
  if (!RenderParamsValid(device, params) || !draw_params) return false;
  *draw_params = *params;
  int output_scale = params->render_scale ==
          kSimBackgroundVoxelRenderScale_2x &&
      params->detail >= kSimBackgroundVoxelDetail_High ? 2 : 1;
  const uint64_t supersampled_pixels =
      (uint64_t)params->viewport.w * (uint64_t)params->viewport.h * 4u;
  if (output_scale == 2 &&
      supersampled_pixels > kMaxSupersampledPixels)
    output_scale = 1;
  if (params->viewport.w > INT_MAX / output_scale ||
      params->viewport.h > INT_MAX / output_scale)
    return false;
  draw_params->viewport = (ArRenderRectI){
    0, 0,
    params->viewport.w * output_scale,
    params->viewport.h * output_scale,
  };
  SimBackgroundVoxelProject_Prepare(draw_params);
  ArRenderFilter output_filter =
      params->render_scale == kSimBackgroundVoxelRenderScale_PixelClean
          ? kArRenderFilter_Nearest : kArRenderFilter_Linear;
  return Sim3DDepthPass_Begin(
      device, draw_params->viewport.w, draw_params->viewport.h,
      output_filter);
}

static void CompositeDepthTarget(
    ArRenderDevice *device, ArRenderTexture texture,
    const SimBackgroundVoxelRenderParams *params) {
  if (!ArRenderTexture_IsValid(texture)) return;
  ArRenderRectF destination = {
    (float)params->viewport.x, (float)params->viewport.y,
    (float)params->viewport.w, (float)params->viewport.h,
  };
  if (ArRenderDevice_DrawTexture(device, texture, NULL, &destination))
    Sim3DPerformance_AddDraw(0, 0);
}

static void DrawDepthLayers(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params,
    SimBackgroundVoxelDepthLayerCallback callback, void *userdata,
    bool interleaved) {
  SimBackgroundVoxelRenderParams draw_params;
  if (!BeginDepthTarget(device, params, &draw_params)) return;

  const uint32_t scene_serial = SimBackgroundVoxels_SceneSerial();
  const bool source_models = SourceModelsEnabled(device);
  const bool solid_projection_cached = !source_models &&
      SolidProjectionCacheMatches(&draw_params, scene_serial);
  SimBackgroundVisibleModelList list = {0};
  Sim3DPerformanceScope cull_performance =
      Sim3DPerformance_Begin(kSim3DPerformance_DepthCull);
  if (!solid_projection_cached)
    BuildVisibleModelList(&draw_params, &list);
  Sim3DPerformance_End(cull_performance);
  Sim3DPerformanceScope mountain_performance =
      Sim3DPerformance_Begin(kSim3DPerformance_DepthMountain);
  int mountain_relief_count =
      SimBackgroundMountainRender_BuildFaces(&draw_params);
  Sim3DPerformance_End(mountain_performance);
  float visible_minimum = 0.0f, visible_maximum = 0.0f;
  if (callback && interleaved)
    GroundDepthRange(&draw_params, &visible_minimum, &visible_maximum);
  Sim3DPerformanceScope project_performance =
      Sim3DPerformance_Begin(kSim3DPerformance_DepthProject);
  SimBackgroundRetainedPass *cache = &g_renderer_state.solid_pass;
  const bool stable = PrepareRetainedPass(cache, &draw_params, scene_serial);
  if (source_models) {
    /* The retained ordinary cache contains only terrain/mountains on this
     * path. Capture before appending any model, preserving original Solid
     * depth order and the two actor/compositing boundaries. */
    if (!stable || !AppendRetainedPass(cache)) {
      CollectTerrainGeometry(&draw_params, mountain_relief_count);
      if (stable) CaptureRetainedPass(cache);
    }
    if (!DrawSourceModels(&draw_params, &list, scene_serial)) {
      Sim3DPerformance_AddPath(kSim3DPath_Rejected);
      const bool cached = SolidProjectionCacheMatches(&draw_params, scene_serial);
      Sim3DPerformance_AddPath(cached ? kSim3DPath_CpuStage : kSim3DPath_CpuProject);
      CollectSolidGeometry(&draw_params, &list, scene_serial, cached);
    }
  } else if (!solid_projection_cached || !stable || !AppendRetainedPass(cache)) {
    Sim3DPerformance_AddPath(solid_projection_cached ? kSim3DPath_CpuStage : kSim3DPath_CpuProject);
    CollectTerrainGeometry(&draw_params, mountain_relief_count);
    CollectSolidGeometry(&draw_params, &list, scene_serial, solid_projection_cached);
    if (stable && g_renderer_state.projected_solids_valid)
      CaptureRetainedPass(cache);
  }
  Sim3DPerformance_End(project_performance);
  Sim3DPerformanceScope submit_performance =
      Sim3DPerformance_Begin(kSim3DPerformance_DepthSubmit);
  ArRenderTexture depth_composite = Sim3DDepthPass_Submit(
      device, ArRenderTexture_Invalid());
  Sim3DPerformance_End(submit_performance);
  /* Actors standing on ordinary ground go UNDER the composite, so the town's
   * own geometry hides them: a villager behind a peak or behind a house is
   * covered by it. The overhead camera means anything merely beside a building
   * still shows, because a model only occludes what is behind it on screen.
   *
   * Actors standing on a mountain cell go over it instead, lifted onto the
   * surface -- that is the town event that sends a villager up a peak, and the
   * authentic 2D map already says which case an actor is in. */
  if (callback && interleaved)
    callback(userdata, params, visible_minimum, visible_maximum,
             kSimBackgroundVoxelActorBand_Ground);
  CompositeDepthTarget(device, depth_composite, params);
  if (callback && interleaved) {
    callback(userdata, params, visible_minimum, visible_maximum,
             kSimBackgroundVoxelActorBand_Mountain);
    callback(userdata, params, 0.0f, 0.0f,
             kSimBackgroundVoxelActorBand_Overhead);
  }
}

void SimBackgroundVoxelRenderer_DrawTerrainShadow(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params) {
#if AR_SIM3D_TERRAIN_ELEVATION
  if (!params || !ArRenderTexture_IsValid(params->shadow_mask) ||
      !params->shadow_opacity_pct)
    return;
  SimBackgroundVoxelRenderParams draw_params;
  if (!BeginDepthTarget(device, params, &draw_params)) return;
  /* This pass deliberately contains no model geometry. It runs at BG1Low so
   * the clipped mask darkens only the ground; later actor/model ranks retain
   * the authentic painter relationship and cover it normally. */
  SimBackgroundRetainedPass *cache = &g_renderer_state.shadow_pass;
  const bool stable = PrepareRetainedPass(
      cache, &draw_params, SimBackgroundVoxels_SceneSerial());
  if (!stable || !AppendRetainedPass(cache)) {
    Sim3DPerformance_AddPath(kSim3DPath_CpuStage);
    SimBackgroundVoxelTerrainDepth_Append(&draw_params);
    if (stable) CaptureRetainedPass(cache);
  }
  ArRenderTexture shadow_composite = Sim3DDepthPass_Submit(
      device, draw_params.shadow_mask);
  CompositeDepthTarget(device, shadow_composite, params);
#else
  (void)device;
  (void)params;
#endif
}

void SimBackgroundVoxelRenderer_Draw(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params) {
  DrawDepthLayers(device, params, NULL, NULL, false);
}

void SimBackgroundVoxelRenderer_DrawInterleaved(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params,
    SimBackgroundVoxelDepthLayerCallback callback, void *userdata) {
  DrawDepthLayers(device, params, callback, userdata, true);
}

static void AppendSolidQuad(SimBackgroundGeometryBatch *batch,
                            const Scene3DPoint points[4]) {
  if (batch->vertex_count + 4 > kSimBackgroundBatchMaxVertices ||
      batch->index_count + 6 > kSimBackgroundBatchMaxIndices)
    return;
  const ArRenderColorF black = {0.0f, 0.0f, 0.0f, 1.0f};
  int base = batch->vertex_count;
  for (int i = 0; i < 4; i++)
    batch->vertices[batch->vertex_count++] =
        (ArRenderVertex2D){{points[i].x, points[i].y}, black, {0, 0}};
  static const int indices[] = {0, 1, 2, 0, 2, 3};
  for (int i = 0; i < 6; i++)
    batch->indices[batch->index_count++] = base + indices[i];
}

typedef struct SimBackgroundShadowBounds {
  float x0, y0, x1, y1, height;
} SimBackgroundShadowBounds;

enum {
  kSimBackgroundMaxShadowVolumes = 3,
  /* A volume emits its base and offset caps plus one bridge per edge. */
  kShadowQuadsPerVolume = 6,
  kMaxShadowQuadsPerObject =
      kSimBackgroundMaxShadowVolumes * kShadowQuadsPerVolume,
};

_Static_assert(kSimBackgroundBatchMaxQuads >= kMaxShadowQuadsPerObject,
               "the shadow batch must hold one caster's volumes outright");

static int ShadowBounds(const SimBackgroundVoxelObject *object,
                        SimBackgroundShadowBounds *out) {
  if (!SimBackgroundVoxelModel_CastsShadow(object)) return 0;
  bool construction =
      (object->flags & kSimBackgroundVoxel_UnderConstruction) != 0;
  switch ((SimBackgroundVoxelKind)object->kind) {
    case kSimBackgroundVoxel_House:
      out[0] = (SimBackgroundShadowBounds){
        1.0f, 2.0f, 15.0f, 15.5f,
        SimBackgroundVoxelRegion_AuthoredHeight(object)};
      return 1;
    case kSimBackgroundVoxel_Cathedral:
      out[0] = (SimBackgroundShadowBounds){
        0.0f, 8.5f, 32.0f, 32.0f, 24.0f};
      return 1;
    case kSimBackgroundVoxel_Windmill:
      out[0] = (SimBackgroundShadowBounds){
        5.0f, 2.0f, 27.0f, 16.0f, construction ? 24.0f : 32.0f};
      return 1;
    case kSimBackgroundVoxel_Factory:
      if (construction) {
        out[0] = (SimBackgroundShadowBounds){
          0.5f, 0.5f, 31.5f, 32.0f, 10.0f};
        return 1;
      }
      /* Match the authored sideways-U mass instead of darkening its grass
       * courtyard with the old full-footprint approximation. */
      out[0] = (SimBackgroundShadowBounds){
        0.5f, 0.5f, 21.5f, 11.5f, 17.0f};
      out[1] = (SimBackgroundShadowBounds){
        0.5f, 20.5f, 21.5f, 31.5f, 17.0f};
      out[2] = (SimBackgroundShadowBounds){
        21.5f, 0.5f, 31.5f, 31.5f, 17.0f};
      return 3;
    /* Foliage casts its canopy outline instead; a cell-sized box read as a
     * dark square tile under every palm and broad canopy. */
    case kSimBackgroundVoxel_Tree:
    case kSimBackgroundVoxel_BroadTree:
    case kSimBackgroundVoxel_Palm:
    case kSimBackgroundVoxel_Shrub:
    case kSimBackgroundVoxel_StoryTree:
    case kSimBackgroundVoxel_Boulder:
    case kSimBackgroundVoxel_Rocks:
    case kSimBackgroundVoxel_AnimalPen:
      return 0;
    case kSimBackgroundVoxel_BloodpoolCastle:
    case kSimBackgroundVoxel_MarahnaTemple:
      out[0] = (SimBackgroundShadowBounds){
        1.0f, 3.0f, 31.0f, 31.5f,
        SimBackgroundVoxelRegion_AuthoredHeight(object)};
      return 1;
    case kSimBackgroundVoxel_Pyramid:
      out[0] = (SimBackgroundShadowBounds){
        0.5f, 1.5f, 31.5f, 31.5f,
        SimBackgroundVoxelRegion_AuthoredHeight(object)};
      return 1;
    case kSimBackgroundVoxel_Bridge:
      /* Its shallow dark underside is self-shading; a large directional mask
       * would paint an implausible opaque stripe across the river. */
      return 0;
  }
  return 0;
}

static void AppendShadowVolume(
    SimBackgroundGeometryBatch *batch,
    const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundVoxelObject *object,
    SimBackgroundShadowBounds bounds, float axis_z_scale,
    float light_x, float light_y) {
  if (bounds.x1 <= bounds.x0 || bounds.y1 <= bounds.y0 ||
      bounds.height <= 0.0f)
    return;
  const SimBackgroundVoxelProportions *proportions =
      SimBackgroundVoxelProportions_Get(
          (SimBackgroundVoxelKind)object->kind);
  float center_x = ObjectFootprintWidth(object) * 0.5f;
  float center_y = ObjectFootprintDepth(object) * 0.5f;
  float local_x[2] = {
    center_x + (bounds.x0 - center_x) *
        proportions->footprint_scale,
    center_x + (bounds.x1 - center_x) *
        proportions->footprint_scale,
  };
  float local_y[2] = {
    center_y + (bounds.y0 - center_y) *
        proportions->footprint_scale,
    center_y + (bounds.y1 - center_y) *
        proportions->footprint_scale,
  };
  float origin_x = (float)params->town_screen_x0 - params->camera_x +
      ObjectOriginX(object);
  float origin_y = -(float)params->camera_y + ObjectOriginY(object);
  float height_world = bounds.height * proportions->height_scale *
      axis_z_scale / params->source.h;
  Scene3DPoint base[4], offset[4];
  for (int corner = 0; corner < 4; corner++) {
    const float corner_x = local_x[corner == 1 || corner == 2];
    const float corner_y = local_y[corner >= 2];
    const float terrain_lift = ObjectTerrainLiftPixels(
        object, params, corner_x, corner_y);
    float world_x, world_y, world_z;
    SimBackgroundVoxelProject_TexturePointToWorld(
        params, origin_x + corner_x,
        origin_y + corner_y, terrain_lift,
        &world_x, &world_y, &world_z);
    if (!Scene3D_ProjectWorldPoint(
            params->matrix, world_x, world_y, world_z,
            params->viewport.w, params->viewport.h, &base[corner]) ||
        !Scene3D_ProjectWorldPoint(
            params->matrix,
            world_x + height_world * light_x,
            world_y + height_world * light_y, world_z,
            params->viewport.w, params->viewport.h, &offset[corner]))
      return;
    base[corner].x += params->viewport.x;
    base[corner].y += params->viewport.y;
    offset[corner].x += params->viewport.x;
    offset[corner].y += params->viewport.y;
  }
  AppendSolidQuad(batch, base);
  AppendSolidQuad(batch, offset);
  for (int edge = 0; edge < 4; edge++) {
    int next = (edge + 1) & 3;
    Scene3DPoint bridge[4] = {
      base[edge], base[next], offset[next], offset[edge],
    };
    if (!SimBackgroundVoxelProject_IsDegenerate(bridge))
      AppendSolidQuad(batch, bridge);
  }
}

typedef struct SimBackgroundFoliageShadowCacheEntry {
  uint16_t variant;
  int count;
  SimBackgroundVoxelModelPoint points[kSimBackgroundVoxelFoliageShadowMaxPoints];
} SimBackgroundFoliageShadowCacheEntry;

enum {
  kRetainedShadowHullSets = 128, kRetainedShadowHullWays = 4,
  kRetainedShadowSampleSets = 64, kRetainedShadowSampleWays = 4,
};
typedef struct SimBackgroundRetainedShadowHull {
  SimBackgroundFoliageShadowCacheEntry hull;
  float cast_x, cast_y;
  uint8_t kind;
  uint64_t used;
} SimBackgroundRetainedShadowHull;

/* Render-owner cache of model-local outlines, before terrain/camera projection.
 * The shape variant and exact shear are the complete inputs to the pure hull
 * builder. Camera/light changes miss naturally; town growth, animated atlases
 * and unrelated scene serials do not discard unchanged canopy shapes. Four
 * ways retain nearby views and prevent boundary variants thrashing interiors.
 * Storage is bounded at about 400 KiB and owns no GPU resources. */
static struct {
  SimBackgroundRetainedShadowHull entries[kRetainedShadowHullSets][kRetainedShadowHullWays];
  uint64_t clock;
} s_shadow_hulls;

typedef struct SimBackgroundRetainedShadowSamples {
  SimBackgroundVoxelModelPoint points[kSimBackgroundVoxelFoliageShadowMaxSamples];
  int count;
  uint16_t variant;
  uint8_t kind;
  uint64_t used;
} SimBackgroundRetainedShadowSamples;

/* The camera may change every frame. Retaining only its final 2D hull would
 * still rebuild all of the trigonometric crown/branch samples on each miss.
 * This independent, bounded 3 MiB source cache keeps moving views inexpensive.
 * Entries are plain CPU data owned by this renderer and reset with it. */
static struct {
  SimBackgroundRetainedShadowSamples
      entries[kRetainedShadowSampleSets][kRetainedShadowSampleWays];
  uint64_t clock;
} s_shadow_samples;

static uint32_t ShadowShapeHash(uint8_t kind, uint16_t variant) {
  uint32_t hash = variant | ((uint32_t)kind << 16);
  hash ^= hash >> 16;
  hash *= UINT32_C(0x7feb352d);
  return hash ^ (hash >> 15);
}

static const SimBackgroundRetainedShadowSamples *RetainedFoliageShadowSamples(
    const SimBackgroundVoxelObject *object, uint16_t variant) {
  SimBackgroundRetainedShadowSamples *set = s_shadow_samples.entries[
      ShadowShapeHash(object->kind, variant) % kRetainedShadowSampleSets];
  SimBackgroundRetainedShadowSamples *oldest = set;
  for (int way = 0; way < kRetainedShadowSampleWays; ++way) {
    SimBackgroundRetainedShadowSamples *entry = &set[way];
    if (entry->used && entry->kind == object->kind && entry->variant == variant) {
      entry->used = ++s_shadow_samples.clock;
      return entry;
    }
    if (entry->used < oldest->used) oldest = entry;
  }
  oldest->count = SimBackgroundVoxelModel_FoliageShadowSamples(object, oldest->points);
  oldest->kind = object->kind;
  oldest->variant = variant;
  oldest->used = ++s_shadow_samples.clock;
  return oldest;
}

static void BuildFoliageShadowHull(const SimBackgroundVoxelObject *object,
    float cast_x, float cast_y, uint16_t variant,
    SimBackgroundFoliageShadowCacheEntry *out) {
  const PerformanceScope scope = PerformanceMetrics_Begin(kPerformance_ShadowHulls);
  out->count = SimBackgroundVoxelModel_FoliageShadowHull(object, cast_x, cast_y, out->points);
  out->variant = variant;
  PerformanceMetrics_End(scope);
}

static const SimBackgroundFoliageShadowCacheEntry *RetainedFoliageShadowHull(
    const SimBackgroundVoxelObject *object, float cast_x, float cast_y, uint16_t variant) {
  const uint32_t hash = ShadowShapeHash(object->kind, variant);
  SimBackgroundRetainedShadowHull *set =
      s_shadow_hulls.entries[hash % kRetainedShadowHullSets];
  SimBackgroundRetainedShadowHull *oldest = set;
  for (int way = 0; way < kRetainedShadowHullWays; ++way) {
    SimBackgroundRetainedShadowHull *entry = &set[way];
    if (entry->used && entry->kind == object->kind && entry->hull.variant == variant &&
        entry->cast_x == cast_x && entry->cast_y == cast_y) {
      entry->used = ++s_shadow_hulls.clock;
      return &entry->hull;
    }
    if (entry->used < oldest->used) oldest = entry;
  }
  const PerformanceScope scope = PerformanceMetrics_Begin(kPerformance_ShadowHulls);
  const SimBackgroundRetainedShadowSamples *samples =
      RetainedFoliageShadowSamples(object, variant);
  oldest->hull.count = SimBackgroundVoxelModel_ProjectFoliageShadow(
      samples->points, samples->count, cast_x, cast_y, oldest->hull.points);
  oldest->hull.variant = variant;
  PerformanceMetrics_End(scope);
  oldest->kind = object->kind;
  oldest->cast_x = cast_x;
  oldest->cast_y = cast_y;
  oldest->used = ++s_shadow_hulls.clock;
  return &oldest->hull;
}

enum {
  /* Singles and forest interiors have dedicated seeded slots. Boundary
   * overhangs and palms use small pools; a boundary must not evict the much
   * more frequent interior crowns or neighboring isolated trees. */
  kFoliageShadowForestSlots = 16 + 32,
  kFoliageShadowConiferSlots = 16,
  kFoliageShadowConiferForestSlots = kFoliageShadowConiferSlots,
  kFoliageShadowShrubSlot = kFoliageShadowConiferForestSlots + kFoliageShadowForestSlots,
  kFoliageShadowStoryTreeSlot,
  kFoliageShadowBroadSlots,
  kFoliageShadowBroadForestSlots = kFoliageShadowBroadSlots + 4,
  kFoliageShadowPalmSlots = kFoliageShadowBroadForestSlots + kFoliageShadowForestSlots,
  kFoliageShadowPalmSlotCount = 8,
  kFoliageShadowCacheSlots = kFoliageShadowPalmSlots + kFoliageShadowPalmSlotCount,
};

static int ForestShadowCacheSlot(uint16_t variant) {
  if (((variant >> 8) & 15u) == 15) return variant & 15u;
  return 16 + ((variant * 13u ^ (variant >> 8)) & 31u);
}

static int FoliageShadowCacheSlot(const SimBackgroundVoxelObject *object,
                                  uint16_t variant) {
  switch ((SimBackgroundVoxelKind)object->kind) {
    case kSimBackgroundVoxel_Shrub: return kFoliageShadowShrubSlot;
    case kSimBackgroundVoxel_StoryTree: return kFoliageShadowStoryTreeSlot;
    case kSimBackgroundVoxel_BroadTree:
      return object->tree_edges ? kFoliageShadowBroadForestSlots + ForestShadowCacheSlot(variant)
          : kFoliageShadowBroadSlots + (variant & 3u);
    case kSimBackgroundVoxel_Palm:
      return kFoliageShadowPalmSlots + variant % kFoliageShadowPalmSlotCount;
    default: return object->tree_edges
        ? kFoliageShadowConiferForestSlots + ForestShadowCacheSlot(variant)
        : variant % kFoliageShadowConiferSlots;
  }
}

static void AppendFoliageShadow(
    ArRenderDevice *device, SimBackgroundGeometryBatch *batch,
    const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundVoxelObject *object, const SimBackgroundProjectionAxis *axis,
    float light_x, float light_y, bool retain_hulls,
    SimBackgroundFoliageShadowCacheEntry cache[kFoliageShadowCacheSlots]) {
  const SimBackgroundVoxelProportions *proportions =
      SimBackgroundVoxelProportions_Get((SimBackgroundVoxelKind)object->kind);
  float aspect = (float)params->viewport.w / params->viewport.h;
  float height_ratio = proportions->height_scale / proportions->footprint_scale;
  /* Cast from where the foliage is drawn, including its camera-facing lean.
   * World +Y is texture -Y; X also carries the source/viewport aspect ratio. */
  float cast_x = height_ratio * (axis->x_per_height + axis->height_scale * light_x *
      params->source.w / (params->source.h * aspect));
  float cast_y = height_ratio * (axis->y_per_height - axis->height_scale * light_y);
  uint16_t variant = SimBackgroundVoxelModel_FoliageShadowVariant(object);
  SimBackgroundFoliageShadowCacheEntry *entry = &cache[FoliageShadowCacheSlot(object, variant)];
  if (!entry->count || entry->variant != variant) {
    if (retain_hulls) {
      const SimBackgroundFoliageShadowCacheEntry *retained =
          RetainedFoliageShadowHull(object, cast_x, cast_y, variant);
      entry->count = retained->count;
      entry->variant = retained->variant;
      memcpy(entry->points, retained->points, (size_t)retained->count * sizeof(*entry->points));
    } else {
      BuildFoliageShadowHull(object, cast_x, cast_y, variant, entry);
    }
  }
  const SimBackgroundVoxelModelPoint *hull = entry->points;
  int count = entry->count;
  if (count < 3) return;
  float origin_x = (float)params->town_screen_x0 - params->camera_x + ObjectOriginX(object);
  float origin_y = -(float)params->camera_y + ObjectOriginY(object);
  /* Scale about the footprint centre, as the model itself is drawn: the
   * ancient tree's plot is two cells square. */
  const float center_x = ObjectFootprintWidth(object) * 0.5f;
  const float center_y = ObjectFootprintDepth(object) * 0.5f;
  Scene3DPoint projected[kSimBackgroundVoxelFoliageShadowMaxPoints];
  for (int i = 0; i < count; i++) {
    float x = center_x + (hull[i].x - center_x) * proportions->footprint_scale;
    float y = center_y + (hull[i].y - center_y) * proportions->footprint_scale;
    float ground = ObjectTerrainLiftPixels(object, params, x, y);
    if (!SimBackgroundVoxelProject_GroundedPoint(params, &kSimBackgroundUprightProjectionAxis,
            origin_x + x, origin_y + y, 0, ground, &projected[i], NULL)) return;
  }
  /* Pack two fan triangles per quad; only an odd tail needs a collapsed edge. */
  int quads = (count - 1) / 2;
  if (batch->vertex_count + quads * 4 > kSimBackgroundBatchMaxVertices ||
      batch->index_count + quads * 6 > kSimBackgroundBatchMaxIndices)
    SimBackgroundVoxelProject_FlushBatch(device, batch);
  for (int i = 1; i + 1 < count; i += 2) {
    int last = i + 2 < count ? i + 2 : i + 1;
    Scene3DPoint quad[4] = {projected[0], projected[i], projected[i + 1], projected[last]};
    AppendSolidQuad(batch, quad);
  }
}

static void DrawShadowMaskResolved(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params,
    const SimBackgroundProjectionAxis axes[kSimBackgroundVoxelKindCount],
    bool cull, float light_x, float light_y) {
  const SimBackgroundVoxelScene *scene = SimBackgroundVoxels_Scene();
  /* The light and per-kind axis are constant during this pass, so build each
   * repeated outline once. Per-pass storage avoids shared mutable state or
   * camera invalidation. */
  SimBackgroundFoliageShadowCacheEntry foliage_cache[kFoliageShadowCacheSlots] = {0};
  /* Retain exact model-local samples and light/camera shears. The native frame
   * scheduler now preserves cadence with the cheaper moving-view path. Keep
   * the fresh builder available as an explicit diagnostic opt-out. */
  const char *cache_option = getenv("AR_SIM_SHADOW_HULL_CACHE");
  const bool retain_hulls = !cache_option || strcmp(cache_option, "1") == 0;
  SimBackgroundGeometryBatch *batch = &g_renderer_state.batch;
  batch->vertex_count = 0;
  batch->index_count = 0;
  for (uint16_t i = 0; i < scene->object_count; i++) {
    const SimBackgroundVoxelObject *object = &scene->objects[i];
    if (!SimBackgroundVoxelModel_CastsShadow(object) ||
        (scene->billboard_scenery && SimBackgroundVoxel_IsScenery(object->kind)))
      continue;
    const SimBackgroundProjectionAxis *axis = &axes[object->kind];
    const float center_x = ObjectFootprintWidth(object) * 0.5f;
    const float center_y = ObjectFootprintDepth(object) * 0.5f;
    const float model_lift = ObjectModelLiftPixels(
        object, params, center_x, center_y);
    if (cull && !ObjectMayBeVisible(object, params, axis, model_lift)) continue;
    if (SimBackgroundVoxelModel_UsesFoliageShadow(object)) {
      AppendFoliageShadow(device, batch, params, object, axis, light_x, light_y,
          retain_hulls, foliage_cache);
      continue;
    }
    SimBackgroundShadowBounds bounds[kSimBackgroundMaxShadowVolumes];
    int volume_count = ShadowBounds(object, bounds);
    /* Flush ahead of the caster that would not fit. AppendSolidQuad drops
     * silently when full, and a developed town can ask for more than this
     * batch holds - 1160 objects at three volumes is 20880 quads - so
     * without this the shadows nearest the end of the scene simply stop
     * appearing. Splitting the mask across draws is free: it is opaque black
     * into an offscreen target, so overlap is idempotent and order does not
     * matter, and the OBJ caster pass already issues one draw apiece. */
    if (batch->vertex_count + kMaxShadowQuadsPerObject * 4 >
            kSimBackgroundBatchMaxVertices ||
        batch->index_count + kMaxShadowQuadsPerObject * 6 >
            kSimBackgroundBatchMaxIndices)
      SimBackgroundVoxelProject_FlushBatch(device, batch);
    for (int volume = 0; volume < volume_count; volume++)
      AppendShadowVolume(batch, params, object, bounds[volume],
                         axis->height_scale,
                         light_x, light_y);
  }
  SimBackgroundVoxelProject_FlushBatch(device, batch);
}

void SimBackgroundVoxelRenderer_DrawShadowMask(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *params,
    float light_x, float light_y) {
  if (!RenderParamsValid(device, params)) return;
  SimBackgroundVoxelRenderParams prepared = *params;
  SimBackgroundVoxelProject_Prepare(&prepared);
  SimBackgroundProjectionAxis axes[kSimBackgroundVoxelKindCount];
  SimBackgroundVoxelProject_ResolveAxes(&prepared, axes);
  DrawShadowMaskResolved(device, &prepared, axes, true, light_x, light_y);
}

void SimBackgroundVoxelRenderer_DrawTownShadowMask(
    ArRenderDevice *device, const SimBackgroundVoxelRenderParams *town_params,
    const SimBackgroundVoxelRenderParams *presentation_params,
    float light_x, float light_y) {
  if (!RenderParamsValid(device, town_params) ||
      !RenderParamsValid(device, presentation_params) ||
      town_params->serial != presentation_params->serial ||
      town_params->town != presentation_params->town) return;
  SimBackgroundProjectionAxis axes[kSimBackgroundVoxelKindCount];
  SimBackgroundVoxelProject_ResolveAxes(presentation_params, axes);
  /* Resolve the real facade heights without preparing a second camera or
   * changing the published mountain/contact projection. The whole town fits
   * this mask, including casters outside the current screen rectangle. */
  DrawShadowMaskResolved(device, town_params, axes, false, light_x, light_y);
}

void SimBackgroundVoxelRenderer_Reset(ArRenderDevice *device) {
  if (s_shadow_hulls.clock) memset(&s_shadow_hulls, 0, sizeof(s_shadow_hulls));
  if (s_shadow_samples.clock) memset(&s_shadow_samples, 0, sizeof(s_shadow_samples));
  ArRenderDevice_DestroyTexture(device, g_renderer_state.ground);
  Sim3DDepthPass_DestroyMesh(g_renderer_state.solid_pass.mesh);
  Sim3DDepthPass_DestroyMesh(g_renderer_state.shadow_pass.mesh);
  Sim3DMeshSet_Destroy(&s_source_models.meshes);
  free(s_source_models.vertices);
  memset(&s_source_models, 0, sizeof(s_source_models));
  g_renderer_state.solid_pass = (SimBackgroundRetainedPass){0};
  g_renderer_state.shadow_pass = (SimBackgroundRetainedPass){0};
  Sim3DDepthPass_Reset(device);
  g_renderer_state.ground = ArRenderTexture_Invalid();
  g_renderer_state.uploaded_serial = 0;
  g_renderer_state.uploaded_ground_serial = 0;
  g_renderer_state.uploaded_atlas_serial = 0;
  g_renderer_state.uploaded_scene_serial = 0;
  g_renderer_state.mountain_atlas_ready = false;
  g_renderer_state.allocation_failed = false;
  g_renderer_state.biome = kSimBackgroundVoxelBiome_Temperate;
  free(g_renderer_state.projected_solids);
  g_renderer_state.projected_solids = NULL;
  g_renderer_state.projected_solid_count = 0;
  g_renderer_state.projected_solid_capacity = 0;
  g_renderer_state.projected_solids_valid = false;
  SimBackgroundMountainRender_Reset();
  SimBackgroundVoxelModelCache_Reset();
  g_renderer_state.batch.vertex_count = 0;
  g_renderer_state.batch.index_count = 0;
#if AR_SIM3D_TERRAIN_ELEVATION
  SimBackgroundVoxelTerrainDepth_Reset();
#endif
}
