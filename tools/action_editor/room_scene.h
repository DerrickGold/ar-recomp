#ifndef AR_ROOM_SCENE_H
#define AR_ROOM_SCENE_H

/* Room scene inputs and guide geometry for the action editor. */
#include "action/action_scene_snapshot.h"
#include "action/action_environment_scene.h"
#include "action/action_effect_recipes.h"
#include "action/action_effect_preview.h"
#include "diorama/diorama.h"
#include "diorama/diorama_trunk_guard.h"
#include "diorama/diorama_voxel_guard.h"
#include "snesrecomp/runner/scene_renderer.h"
#include "action/action_camera_bounds.h"

typedef struct EditorRoomScene EditorRoomScene;
struct DioramaObjectSnapshotView;
/* Stable default source inventory, independent of the preview camera or edits. */
typedef struct EditorRoomEffectSource {
  ActionEffectInstance effect;
  float map_scale_x, map_scale_y;
} EditorRoomEffectSource;
unsigned EditorRoomScene_DefaultSourceCount(EditorRoomScene *room);
const EditorRoomEffectSource *EditorRoomScene_DefaultSource(EditorRoomScene *room, unsigned index);
/* Semantic source/receiver regions, never camera-window aggregate origins.
 * Coordinates belong to the source's BG layer. Linked terrain guides edit the
 * common field definition; they are not independent runtime emitters. */
unsigned EditorRoomScene_DefaultGuideCount(EditorRoomScene *room, unsigned index);
bool EditorRoomScene_DefaultGuide(EditorRoomScene *room, unsigned index, unsigned guide,
                                  ArRenderRectF *bounds);
EditorRoomScene *EditorRoomScene_Create(const ActionSceneSnapshot *assets);
EditorRoomScene *EditorRoomScene_CreateConfigured(const ActionSceneSnapshot *assets,
    const char *scenery,Action3DMode mode,char *error,size_t error_size);
void EditorRoomScene_SetEvent(EditorRoomScene *room,const ActionEffectPreviewEvent *event);
/* Offline tools start in Voxel 3D; flat scanout remains a separate path. */
void EditorRoomScene_Set3DMode(EditorRoomScene *room, Action3DMode mode);
Action3DMode EditorRoomScene_3DMode(const EditorRoomScene *room);
void EditorRoomScene_Destroy(EditorRoomScene *room);
/* Complete selected-room INI text; parser/terrain resolution are production C.
 * Bad edits leave the previous configuration intact. */
bool EditorRoomScene_Configure(EditorRoomScene *room, const char *text);
/* Leave the active geometry available while preparing an atomic room load. */
void EditorRoomScene_TrimVoxelAnimationCache(EditorRoomScene *room);
/* Failed edits retain the previous scene; empty after a successful configure. */
const char *EditorRoomScene_SceneryError(const EditorRoomScene *room);
/* Query the production planner before/after saved overrides at this camera. */
bool EditorRoomScene_BgPolicy(const EditorRoomScene *room, int x, int y,
                              uint32_t frame, bool defaults, ActionBgPlan *out, int camera_x[2]);
/* Resolve once per view, then pass the same policy to scanout. Guard columns
 * and finite skybox placement also depend on the view when X is unchanged. */
typedef struct EditorRoomCamera {
  int x, y, maximum_y;
  int minimum_x, maximum_x;
  ActionCameraAxisBounds travel;
  uint8_t bg_apron_mask;
} EditorRoomCamera;
bool EditorRoomScene_ResolveCamera(const EditorRoomScene *room, int x, int y,
    uint32_t frame, int extra_x, int vertical_budget, const DioramaView *view,
    DioramaSkyMode skybox, EditorRoomCamera *out);
/* Pure camera/coverage query: no PPU scanout, effects, uploads or draw calls.
 * footprint is in BG world pixels; generated policy/skybox fills are reported
 * separately so the editor does not request unnecessary painted extensions.
 * fill: 0 finite scenery, 1 policy-generated background, 2 skybox. */
bool EditorRoomScene_MeasureView(const EditorRoomScene *, uint32_t frame,
    int extra, int vertical, const DioramaView *, DioramaSkyMode,
    const EditorRoomCamera *, unsigned bg, ArRenderRectF *footprint, int *fill);
/* A NULL camera selects the unprojected 16:10 capture policy for raw captures. */
bool EditorRoomScene_Render(EditorRoomScene *room, int x, int y, uint32_t frame,
                            int extra_x, int vertical_budget, const EditorRoomCamera *camera);
/* Standard non-Diorama widescreen baseline: native 224 rows, production PPU
 * composition and camera bounds. Ignores authored Diorama scenery and effects.
 * The merged framebuffer is in Surfaces()->backdrop after its 64px apron;
 * as in the game's base framebuffer, RGB is valid and alpha must be ignored. */
bool EditorRoomScene_RenderFlat(EditorRoomScene *room, int x, int y, uint32_t frame,
                                int extra_x, EditorRoomCamera *camera);
const DioramaCapture *EditorRoomScene_Capture(const EditorRoomScene *room);
typedef struct EditorRoomTerrainSource {
  uint64_t geometry_revision;
  uint16_t fixed_color;
  uint8_t animation_phase, brightness, cgwsel, cgadsub, main_screen, sub_screen;
} EditorRoomTerrainSource;
static inline bool EditorRoomTerrainSource_Equals(EditorRoomTerrainSource a,
                                                 EditorRoomTerrainSource b) {
  return a.geometry_revision == b.geometry_revision &&
      a.fixed_color == b.fixed_color && a.animation_phase == b.animation_phase &&
      a.brightness == b.brightness && a.cgwsel == b.cgwsel && a.cgadsub == b.cgadsub &&
      a.main_screen == b.main_screen && a.sub_screen == b.sub_screen;
}
/* Returns a camera-independent identity only for a supported finite BG1
 * source. Compare identities within the same loaded room. */
bool EditorRoomScene_VoxelTerrainSource(const EditorRoomScene *room,
    EditorRoomTerrainSource *out);
/* Prototype finite BG1 raster. Bands are rear, native high and foreground. */
bool EditorRoomScene_CaptureVoxelTerrain(EditorRoomScene *room,
    ArRenderRectI bounds, uint32_t *bands[3], uint32_t *native_low);
const DioramaScene *EditorRoomScene_Scene(const EditorRoomScene *room);
const DioramaRoomOverride *EditorRoomScene_Terrain(const EditorRoomScene *room);
const SrSceneSurfaces *EditorRoomScene_Surfaces(const EditorRoomScene *room);
/* Same-frame native guard pixels; NULL outside supported Voxel tree rooms. */
const DioramaTrunkGuardSource *EditorRoomScene_TrunkGuard(const EditorRoomScene *room);
/* Independent native Low/High/Far below a finite generic Voxel capture. */
const DioramaVoxelGuardSource *EditorRoomScene_VoxelGuard(const EditorRoomScene *room);
/* Diagnostic count of PPU scanouts, excluding reused tile images. */
unsigned EditorRoomScene_RasterCount(const EditorRoomScene *room);
bool EditorRoomScene_ConfigureEffects(EditorRoomScene *room, const char *text, size_t size,
                                      unsigned *line);
const char *EditorRoomScene_RecipeError(const EditorRoomScene *room);
const ActionSceneEffectFrame *EditorRoomScene_Effects(const EditorRoomScene *room);
void EditorRoomScene_EnableEffects(EditorRoomScene *room,bool enabled);
const ActionEnvironmentScene *EditorRoomScene_Environment(const EditorRoomScene *room);
unsigned EditorRoomScene_TerrainProfile(const EditorRoomScene *room);
/* Native scenery identity at a packet's own camera/clock, without changing
 * the current editor render or retained actor frame. */
bool EditorRoomScene_NativeSection(const EditorRoomScene *, int x, int y, uint32_t frame,
                                   unsigned *section);
/* A native packet replaces synthetic receiver/binding facts, including an
 * intentionally empty native actor frame. Facts retain their world space. */
/* The frame must remain owned by the caller until cleared or replaced. */
void EditorRoomScene_SetNativeCapture(EditorRoomScene *,const struct DioramaObjectSnapshotView *);
const ActionAtmosphereField *EditorRoomScene_AtmosphereField(const EditorRoomScene *room);
bool EditorRoomScene_PreviewBinding(EditorRoomScene *, bool enabled, uint32_t source, int x, int y,
                                    unsigned start);
void EditorRoomScene_AdvanceReceivers(EditorRoomScene *, unsigned mask, const int x[2],
                                      const int feet_y[2], uint32_t frame);
const ActionSurfaceField *EditorRoomScene_SurfaceField(const EditorRoomScene *,unsigned index);
const ActionProjectileField *EditorRoomScene_ProjectileField(const EditorRoomScene *,
                                                             unsigned index);
const ActionArcField *EditorRoomScene_ArcField(const EditorRoomScene *,unsigned index);
const ActionGlowField *EditorRoomScene_GlowField(const EditorRoomScene *);
const ActionCastleField *EditorRoomScene_CastleField(const EditorRoomScene *);
const ActionMarshField *EditorRoomScene_MarshField(const EditorRoomScene *);
const ActionMoonField *EditorRoomScene_MoonField(const EditorRoomScene *room);
const ActionWaterField *EditorRoomScene_WaterField(const EditorRoomScene *room);
double EditorRoomScene_WaterFieldMapScale(const EditorRoomScene *room,unsigned axis);
const ActionRayField *EditorRoomScene_RayField(const EditorRoomScene *room);
double EditorRoomScene_RayFieldMapScale(const EditorRoomScene *room, unsigned axis);
/* Stable CPU-surface digest for native/WASM regression checks. */
uint32_t EditorRoomScene_EffectHash(const EditorRoomScene *room);
uint32_t EditorRoomScene_Hash(const EditorRoomScene *room);
unsigned EditorRoomScene_Width(const EditorRoomScene *room);
unsigned EditorRoomScene_Height(const EditorRoomScene *room);
#endif
