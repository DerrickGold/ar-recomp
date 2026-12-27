#ifndef AR_DIORAMA_H
#define AR_DIORAMA_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "diorama_coverage.h"
#include "diorama_heat.h"
#include "diorama_cloud_light.h"
#include "diorama_camera.h"
#include "diorama_render_options.h"
#include "diorama_planes.h"
#include "diorama_skybox_uv.h"
#include "present/presentation_outcome.h"
#include "render/render_device.h"
#include "action/action_ground_cover_light.h"

/* Decode deterministic named backdrop sources from immutable cart data. A
 * failed source remains unavailable and authored uses fall back to captured. */
bool Diorama_InitRomBackdrops(const uint8_t *rom_data, size_t rom_size);

/* Install the live-room, override, persistence and CGRAM hooks after loading
 * the manifest. The editor snapshots the palette only when its picker opens. */
void Diorama_InstallLayerEditor(void);
/* The room the draw loop is currently applying overrides to, for the layer
 * editor. False when no diorama room is running, in which case the outputs are
 * untouched -- so the editor reports a room exactly when authoring one would
 * have a visible effect. */
bool Diorama_LiveRoom(uint8_t *out_group, uint8_t *out_map,
                      uint8_t *out_section);
void Diorama_PublishLiveLayerSection(uint8_t map_group, uint8_t map_number,
                                     uint8_t section);

void Diorama_SeedCameraFromSettings(void);
void Diorama_AdjustCamera(float d_yaw, float d_pitch, float d_zoom);
bool Diorama_UpdateDynamicCamera(float elapsed_seconds, bool input_active);
/* Existing host shortcuts also restore scene layers. The Camera tab only
 * resets the two poses and motion strength. */
void Diorama_ResetCamera(void);
void Diorama_ResetCameraPose(void);
bool Diorama_IsActiveThisFrame(void);
/* Whether the frame being drawn is a diorama frame: the frame draw latches
 * Diorama_IsActiveThisFrame into it once per frame, and turning diorama mode
 * off clears it. The enhancements, FrameSlot_Capture and the host loop read
 * it. Defined in diorama_host.c. */
extern bool g_diorama_frame_active;
void Diorama_OnModeChanged(void);

float Diorama_DragRadPerPx(void);
float Diorama_ZoomStep(void);
bool Diorama_IsDragging(void);
void Diorama_SetDragging(bool dragging);

/* Shared by focal framing and the rendered layer mesh. */
enum { kDioramaPlaneSubdivY = 6 };

/* Register the capture's native viewport with the camera's world origin.
 * Redistributing extension rows changes the buffer origin, not the camera.
 * Apply before framing, including in Free Cam, so every depth retains its
 * native scroll and parallax. Invalid inputs leave the matrix untouched. */
bool Diorama_AlignCaptureToNativeCamera(
    float matrix[16], int capture_height, int authentic_y0);

/* Center the projected native playfield vertically. authentic_t0/t1 delimit
 * that band within the capture; extension rows do not control camera framing.
 * Changes only screen Y, preserving perspective, depth and horizontal framing.
 * Invalid/unprojectable geometry leaves the matrix untouched. */
bool Diorama_CenterCameraVertically(
    float matrix[16], float aspect_x, float height_scale,
    float z_world, float rake, float bow,
    float authentic_t0, float authentic_t1);

typedef struct DioramaVerticalBounds {
  bool valid;
  int plane;
  bool top_reached;
  bool bottom_reached;
  /* Finite world rows beyond the capture. Voxel framing uses these to
   * approach the world stop before the capture touches it. */
  int rows_above;
  int rows_below;
} DioramaVerticalBounds;

typedef struct DioramaHorizontalBounds {
  bool valid;
  int plane;
  /* Finite edges in normalized capture coordinates; guard columns may put
   * these just outside [0,1]. Unreached edges do not constrain framing. */
  float left, right;
  bool left_reached, right_reached;
} DioramaHorizontalBounds;

DioramaHorizontalBounds DioramaHorizontalBounds_Resolve(
    int plane, int camera_x, int world_x0, int world_width,
    int capture_width, int apron);

/* Keep finite scenery edges at or outside the projected viewport, including
 * perspective and shaped planes. Translate shared screen X only, preserving the vertical
 * stop, depth, and registration of every layer and attached effect. Rooms
 * narrower than the view keep their existing fit. */
bool Diorama_ClampCameraHorizontally(
    float matrix[16], float aspect_x, float height_scale,
    float z_world, float rake, float bow,
    const DioramaHorizontalBounds *bounds);

/* Fit the fixed capture budget, independent of finite world edges. Run before
 * the world stop, whose correction must never change the projection scale. */
bool Diorama_FitCameraToCapture(
    float matrix[16], float aspect_x, float height_scale,
    float z_world, float rake, float bow,
    const DioramaHorizontalBounds *world,
    float capture_left, float capture_right);

/* Locate the world edges relative to the capture. Scanline 1 samples
 * camera + 1: world row 0 belongs to the upper margin, and the native
 * bottom camera bound includes its one-row scroll guard. */
DioramaVerticalBounds DioramaVerticalBounds_Resolve(
    int plane, int camera_y, int world_height,
    int authentic_y0, int capture_height);

/* Ease into a reached world edge before framing would expose beyond it.
 * Uses both ends of each tilted edge and one world-space camera translation.
 * The optional offset lets backgrounds follow that same stop at their native
 * parallax rate, with perspective and attached effects kept registered.
 * If both world edges cannot cover the viewport, retain the fitted view. */
bool Diorama_ClampCameraVertically(
    float matrix[16], float aspect_x, float height_scale,
    float z_world, float rake, float bow,
    bool clamp_top, bool clamp_bottom, float *world_y_offset);

/* Voxel playfields are flat at the walking plane. Frame against their actual
 * world edges even when the current capture covers only part of the room. */
bool Diorama_ClampCameraToVerticalWorld(
    float matrix[16], float aspect_x, float height_scale, float z_world,
    const DioramaVerticalBounds *bounds, float *world_y_offset);

/* Manual gameplay orbit keeps the chosen scale. On each axis, keep edges
 * outside the view where possible and balance the margins otherwise. */
bool Diorama_FrameFreeCameraHorizontally(
    float matrix[16], float aspect_x, float height_scale,
    float z_world, float rake, float bow, const DioramaHorizontalBounds *world,
    float capture_left, float capture_right);
bool Diorama_FrameFreeCameraVertically(
    float matrix[16], float aspect_x, float height_scale,
    float z_world, float rake, float bow);

void Diorama_TranslateCameraWorldY(float matrix[16], float shift);
void Diorama_TranslateCameraWorldX(float matrix[16], float shift);
/* Authored view offset relative to native scroll, in native pixels. */
bool Diorama_OffsetCamera(float matrix[16], int x, int y, float pixel_aspect);

/* Additional background translation relative to the clamped playfield.
 * Ratio packs the native numerator/denominator nibbles from command 3. */
float Diorama_BackgroundClampOffset(
    int camera_y, int bg_camera_y, uint8_t ratio, int world_height,
    float world_y_offset);

enum { kDioramaObjectPriorityCount = 4 };

typedef struct DioramaPlaneProjection {
  bool valid;
  /* Final-arena native raster window uses viewport coordinates. Other planes
   * retain the shared actor/world camera; this marker is Voxel07/08-only. */
  bool native_atmosphere;
  /* Translation of current-capture pixels in a generated background texture. */
  ArRenderPointF capture_offset;
  /* Camera-space parallax correction; distinct from texture/clip coordinates. */
  float world_y_offset;
  /* Extra captured columns drawn beyond the mapping below. Keep the mapping
   * unchanged: widening its UVs would move/stretch attached effects. */
  int capture_apron;
  float u0, v0, u1, v1;
  /* A scaled Voxel rear plane changes its coordinate mapping, not its
   * captured artwork. Optional source UV bounds keep effect clipping at the
   * actual drawn image edges. Other planes default to the mapping above;
   * capture_apron and generated capture_offset still apply to these bounds. */
  bool source_bounds_valid;
  float source_u0, source_v0, source_u1, source_v1;
  float z_world;
  float rake;
  float bow;
  /* Optional continuation attached below this plane. Projecting BG-local
   * atmosphere through these exact fold parameters keeps it registered with
   * curved auxiliary geometry instead of extrapolating a flat billboard. */
  bool overflow_valid;
  float overflow_fold_t;
  float overflow_height;
  float overflow_overlap_t;
  float overflow_handoff_z;
  float overflow_front_z;
  float overflow_front_drop;
} DioramaPlaneProjection;

/* Exact source rectangles and output row intervals of the skybox draw. Source
 * coordinates use the same display-capture space as the plane projectors;
 * blur insets, finite-view camera clamping and generated motion are already
 * included. Different horizontal row policies retain separate mappings. A
 * named ROM replacement uses the full display capture for ambient fields. */
typedef struct DioramaSkyboxBandProjection {
  float x0, y0, x1, y1;
  float output_y0, output_y1;
} DioramaSkyboxBandProjection;

typedef struct DioramaSkyboxProjection {
  ArRenderPointF capture_offset; /* Generated capture motion, excluding the OBJ apron. */
  ArRenderPointF texture_offset; /* Full source texture origin, including any apron. */
  bool to_texture, weather_composited;
  /* A periodic native page may share the foreground's world projection. */
  DioramaPlaneProjection world_plane;
  unsigned count;
  /* -1 selects the band containing a point. A drawing callback selects one
   * band so clipping and interpolation never bridge a row-policy boundary. */
  int active_band;
  DioramaSkyboxBandProjection bands[kDioramaBgMaxValidSpans];
  /* Optional GPU camera-follow inputs: low, high minus window height,
   * camera delta, authentic Y, available width, output aspect, pixel aspect,
   * window height (zero disables following). CPU projections include motion
   * in the bands; resident shaders repeat the same clamping and aspect crop. */
  float motion_follow[8];
  int motion_source; /* 0 private capture, 1 static art, 2 BG1, 3 BG2, 4 BG2 far */
  DioramaSkyboxSourceMapping resident;
} DioramaSkyboxProjection;

/* Resolved action-world projection for presentation-only overlays. The
 * compositor publishes the same camera, mesh dimensions, independent
 * source UV windows and per-room BG1/BG2/OBJ plane shapes used
 * by the captured planes; consumers therefore cannot duplicate auto-fit or
 * guess a parallel depth. */
enum { kDioramaFog_Floor = 1u << 0, kDioramaFog_Marsh = 1u << 1 };
typedef struct DioramaProjection {
  bool valid;
  uint8_t voxel_fog_claims; /* The compositor owns these surface mist passes. */
  bool voxel_scenery; /* Physical terrain/actor depths are published below. */
  /* Per-authored-effect ownership of the widened snow top. Ready empty
   * support still claims its bank; the WorldDust lip/grains stay independent. */
  uint64_t voxel_ground_cover_claims[2];
  float auto_distance; /* Resolved fit before manual zoom; controls may observe it. */
  float camera_distance; /* Actual render distance after fit, zoom and clamping. */
  float matrix[16];
  float aspect_x, height_scale;
  /* Texture column containing captured display x=0. Action-effect callers
   * speak in display-capture coordinates; the projection owns the hidden OBJ
   * resolve apron carried by every diorama layer surface. */
  int texture_x_origin;
  int texture_width, texture_height;
  int output_x, output_y;
  int output_width, output_height;
  DioramaPlaneProjection bg1_plane;
  DioramaPlaneProjection bg2_plane;
  DioramaPlaneProjection bg1_high_plane;
  DioramaPlaneProjection bg1_far_plane;
  DioramaPlaneProjection bg2_high_plane;
  DioramaSkyboxProjection bg2_skybox;
  /* Midpoint BG1/BG2 parallax relative to BG2's published transform. Keep
   * the backdrop geometry, but blend its camera stop and generated motion. */
  ArRenderPointF between_backgrounds_capture_offset;
  float between_backgrounds_world_y_offset;
  DioramaPlaneProjection object_planes[kDioramaObjectPriorityCount];
} DioramaProjection;

/* Atmosphere shares BG2's depth/shape, with its own midpoint camera stop.
 * Raster skyboxes express that correction in source pixels instead. */
DioramaPlaneProjection Diorama_BetweenBackgroundsPlane(const DioramaProjection *);
ArRenderPointF Diorama_BetweenBackgroundsSkyboxOffset(const DioramaProjection *);
bool Diorama_ProjectCapturedBetweenBackgroundsPoint(const DioramaProjection *,
    float x, float y, float anchor_y, bool anchored, ArRenderPointF *);

/* Finite drawable source in display-capture pixels, including guard columns
 * and generated-frame offsets. Projection UVs describe placement, not culling. */
bool Diorama_PlaneCaptureBounds(const DioramaProjection *, const DioramaPlaneProjection *,
    float *x0, float *y0, float *x1, float *y1);

/* Publish the extended terrain's source extent for BG1 effects. */
void Diorama_SetVoxelTerrainEffectBounds(DioramaProjection *projection,
    ArRenderRectI terrain, int primary_world_x, int primary_world_y);

bool Diorama_SkyboxCaptureBounds(const DioramaProjection *projection,
                                 float *x0, float *y0, float *x1, float *y1);

/* Coalesce only equivalent adjacent mappings in a weather source pass.
 * The final sky draw retains its original raster bands and depth policy. */
void Diorama_MergeSkyWeatherBands(DioramaSkyboxProjection *sky);

/* Airborne light inherits the mapping at its source, rather than bending with
 * each row band's independent texture stretch. Bounds still clip its drawing
 * to the active band's output rows, expressed through that source mapping. */
bool Diorama_SkyboxAnchorBounds(const DioramaProjection *projection, float anchor_y,
                                float *x0, float *y0, float *x1, float *y1);
/* Validated source band for a static anchor; borrowed from projection. */
const DioramaSkyboxBandProjection *Diorama_SkyboxAnchorBand(
    const DioramaProjection *projection, float anchor_y);
bool Diorama_ProjectSkyboxAnchorPoint(const DioramaProjection *projection, float anchor_y,
                                      float x, float y, ArRenderPointF *point);

/* Optional presentation hook inserted immediately after a drawable plane's
 * main mesh. It receives the same resolved projection the plane uses, making
 * BG-local enhancements part of painter order instead of a late world overlay. */
typedef void (*DioramaPlaneEffectFn)(void *userdata, int plane,
                                    const DioramaProjection *projection);

/* Pure eligibility contract shared by projection publication and drawing.
 * Resource booleans describe this frame's upload/content intersection.
 * Full-add subscreen inputs still need their main-screen BG2 color base,
 * including in skybox-only mode. */
bool Diorama_PlaneEligible(int plane, bool visible, bool has_texture,
                           bool has_pixels, bool hud_flat, bool skybox_only,
                           uint32_t additive_plane_mask);

/* Projection normally has the same current-pixel contract as drawing. A
 * current host effect is also current content for its authentic BG or OBJ
 * plane, even when that isolated hardware band has no winning pixels. */
bool Diorama_PlaneProjectable(int plane, bool visible, bool has_texture,
                              bool has_pixels, bool has_attached_effect,
                              bool hud_flat, bool skybox_only,
                              uint32_t additive_plane_mask);

/* Keeps required OBJ priorities whose plane was requested and either had no
 * source pixels or uploaded those pixels successfully. This distinguishes an
 * intentionally empty band from an upload failure before pixels[] collapses
 * both to NULL at composite time. */
uint8_t Diorama_FilterObjEffectProjectionMask(
    uint8_t required_priorities, uint32_t requested_planes,
    uint32_t content_planes, uint32_t uploaded_planes);

/* Keeps required BG transforms when their capture was intentionally empty,
 * but removes a content-bearing plane whose texture upload actually failed. */
uint32_t Diorama_FilterBgEffectProjectionMask(
    uint32_t required_planes, uint32_t requested_planes,
    uint32_t content_planes, uint32_t uploaded_planes);

/* Maps a captured framebuffer point onto its authentic action OBJ priority
 * plane. scale_x/scale_y are the projected lengths of one captured pixel. */
bool Diorama_ProjectCapturedPoint(const DioramaProjection *projection,
                                  float capture_x, float capture_y,
                                  unsigned obj_priority, ArRenderPointF *point,
                                  float *scale_x, float *scale_y);

/* Same mapping, using the resolved BG1-low plane. Environmental lights such
 * as wall torches stay registered to raked/bowed room geometry instead of
 * floating at an arbitrary OBJ depth. */
bool Diorama_ProjectCapturedBg1Point(const DioramaProjection *projection,
                                     float capture_x, float capture_y,
                                     ArRenderPointF *point,
                                     float *scale_x, float *scale_y);

/* Same mapping for BG1's priority-1 tile band. */
bool Diorama_ProjectCapturedBg1HighPoint(
    const DioramaProjection *projection,
    float capture_x, float capture_y, ArRenderPointF *point,
    float *scale_x, float *scale_y);

bool Diorama_ProjectCapturedBg1FarPoint(
    const DioramaProjection *projection,
    float capture_x, float capture_y, ArRenderPointF *point,
    float *scale_x, float *scale_y);

/* Same mapping for BG2's priority-1 water/foreground band. */
bool Diorama_ProjectCapturedBg2HighPoint(
    const DioramaProjection *projection,
    float capture_x, float capture_y, ArRenderPointF *point,
    float *scale_x, float *scale_y);

/* Same mapping, using the resolved BG2-low backdrop plane or its replacement
 * skybox. Waterfall accents
 * follow the independently-authored backdrop rake/depth instead of borrowing
 * BG1's playfield shape. */
bool Diorama_ProjectCapturedBg2Point(const DioramaProjection *projection,
                                     float capture_x, float capture_y,
                                     ArRenderPointF *point,
                                     float *scale_x, float *scale_y);

typedef struct DioramaSkyboxView {
  ArRenderTexture texture;
  uint64_t revision;
  int width;
  bool dynamic;
  bool periodic;
  ArRenderPointF capture_offset;
  /* Sub-texel part of the view's world origin; shifts sampling only. */
  float subpixel_x;
} DioramaSkyboxView;

/* Borrowed for this draw. Width excludes the capture guards; authentic_y0 is
 * the first native row inside the vertically expanded capture. A non-NULL
 * pixels entry certifies current content, not merely an allocated texture.
 * Valid BG2 spans bound skybox sampling and waterfall attachment, never the
 * ordinary world-registered layer UVs. */
typedef struct DioramaCapture {
  const struct ActionRoomSceneFrameState *voxel_frame;
  int width, height, authentic_y0, obj_apron;
  DioramaVerticalBounds vertical_bounds;
  DioramaHorizontalBounds horizontal_bounds;
  int framing_x, framing_y;
  /* Native camera relative to the capture center, in source pixels. This
   * registers asymmetric edge captures before authored or dynamic framing. */
  int camera_offset_x;
  uint8_t bg_apron_mask;
  /* Native camera and command-3 ratio, captured with these exact pixels. */
  int camera_y, bg2_camera_x, bg2_camera_y, bg2_world_height;
  uint8_t bg2_vertical_ratio;
  bool bg2_scroll_valid;
  const ArRenderTexture *textures;
  const uint8_t *const *pixels;
  const ArRenderPointF *plane_capture_offsets;
  /* Exact native map endpoints need continuous geometric placement. Only
   * these planes consume plane_capture_offsets in their own mesh transform. */
  uint32_t voxel_map_plane_mask;
  const bool *bg_transparent_fill_configured;
  const uint32_t *bg_transparent_fill_argb;
  const DioramaCoverageMask *coverage_masks;
  const DioramaBgValidSpanPlan *bg2_valid_spans;
  /* Per authentic row, BG2 raster scroll per playfield camera pixel (HDMA
   * parallax); NULL when no row follows the camera. The playfield camera of
   * these pixels and the camera the raster table was built from (a frame
   * earlier in the game) let a held band keep its exact native pixel. */
  const float *bg2_raster_camera_sensitivity;
  /* Per row, how far the table was past its last whole pixel; NULL keeps
   * floor(rate * camera)'s phase. */
  const float *bg2_raster_subtexel;
  int bg1_camera_x, bg2_raster_camera_x;
  const DioramaSkyboxView *skybox;
  /* Revision identifies captured pixels; dynamic marks interpolated pixels
   * that cannot reuse an immutable skybox prefilter result. */
  uint64_t bg2_revision;
  bool bg2_dynamic;
} DioramaCapture;

typedef struct DioramaView {
  DioramaCameraPose camera;
  /* Presentation-only translation in authentic pixels, after framing.
   * Positive X/Y moves the scene right/down without moving the capture. */
  ArRenderPointF camera_pan;
  /* Applied after auto-fit resolves camera.distance's zero sentinel. */
  float distance_scale;
  float distance_offset;
  float camera_framing_weight;
  bool fit_free_camera;
  int pixel_aspect;
  bool ignore_aspect_ratio;
  int visible_width;
  int visible_height; /* Requested Auto canvas; 0 keeps native/manual fit. */
  ArRenderRectI viewport;
} DioramaView;

struct SceneryShadingField;

struct ActionTrunkAssets;
struct DioramaTrunkGuardView;
struct DioramaVoxelGuardView;
struct ActionSceneEffectFrame;
struct DioramaDepthSink;
enum { kDioramaVoxelTerrainMaximum = 1024 };
typedef struct DioramaVoxelTerrainCapture {
  ArRenderRectI bounds;
  ArRenderRectI visible; /* Optional conservative world footprint inside bounds. */
  ArRenderTexture textures[3]; /* Rear, native high and foreground. */
  uint8_t binary_alpha_mask; /* Bits match textures[] and certify all texels. */
} DioramaVoxelTerrainCapture;

typedef bool (*DioramaCaptureVoxelTerrainFn)(void *userdata,
    const DioramaProjection *projection, DioramaVoxelTerrainCapture *out);

typedef struct DioramaScene {
  const DioramaRenderOptions *render; /* Required immutable policy for this draw. */
  uint8_t map_group, map_number, layer_section;
  /* Presentation intent is independent of optional terrain contours. */
  bool voxel_mode;
  const struct ActionTrunkAssets *trunk;
  const struct DioramaTrunkGuardView *trunk_guard;
  const struct DioramaVoxelGuardView *voxel_guard;
  DioramaCaptureVoxelTerrainFn capture_voxel_terrain;
  void *capture_voxel_terrain_userdata;
  const DioramaVoxelTerrainCapture *voxel_terrain;
  DioramaTrunkSettings trunk_settings;
  /* Shared environmental input for ground cover, mist, wet/ice finishes and
   * the tree enclosure. Tree geometry/ambience controls stay in trunk_settings. */
  const struct ActionSceneEffectFrame *environment_effects;
  /* Optional native snow lighting; omitted by geometry-only replay tools. */
  ActionGroundCoverLightSamplesFn ground_cover_light;
  bool environment_lighting, environment_particles;
  uint32_t additive_plane_mask;
  /* 0 leaves authored color intact; 1 darkens BG1 low/high/far to black.
   * Applied to existing face/depth geometry, without changing layer alpha. */
  float bg1_dimming;
  /* Optional source-UV ramp for depth-dependent scenery exposure. */
  ArRenderRectF bg1_dimming_ramp;
  /* Optional synchronous source-UV brightness modifier for BG1 low/high/far.
   * Borrowed only during Composite, like plane_effect; not snapshot state. */
  const struct SceneryShadingField *scenery_exposure;
  DioramaSceneryGrade scenery_grade;
  DioramaNativeBloom native_bloom;
  uint16_t native_bloom_clock; /* Paused gameplay clock, shared with environmental effects. */
  float
      native_bloom_dimming; /* Captured master fade for added dust; native art is already faded. */
  /* Draw only incident BG1 light, at half strength, into the compositor's
   * current target. Prepared once per presentation after projection; never
   * read back. On success, attached effects omit that surface contribution. */
  bool (*scenery_light)(void *userdata, const DioramaProjection *projection);
  bool (*actor_light)(void *userdata, const DioramaProjection *, unsigned receiver);
  /* Draw background weather/particles into the current source-sized texture,
   * before blur. Uses an inverse sky mapping or an unwarped finite plane;
   * no framebuffer readback. */
  /* submit=false checks for intersecting geometry without drawing. This
   * avoids copying/filtering the sky for an active but offscreen strike. */
  bool (*sky_weather)(void *userdata, const DioramaProjection *, bool submit);
  /* 0 builds a map; 1 reuses scenery, 2 reuses player. */
  uint8_t actor_light_reuse[2];
  ArRenderTexture actor_lightmaps[2];
  ArRenderTexture scenery_lightmap; /* Compositor-owned, not snapshot state. */
  DioramaCloudLight cloud_light;
  DioramaHeat background_heat; /* Displaces only background texture samples. */
  DioramaHeat scenery_heat; /* BG1 low/high/far share a world-anchored warp. */
  /* Current effects retain projection on an intentionally empty plane. */
  uint8_t effect_obj_priority_mask;
  uint32_t effect_bg_plane_mask;
  DioramaPlaneEffectFn plane_effect;
  void *plane_effect_userdata;
  /* Draw a host-owned background in the current local viewport before all
   * native planes. Restore the caller's render target before returning; the
   * compositor restores its viewport. The caller suppresses replaced planes. */
  PresentationOutcome (*backdrop)(void *userdata, ArRenderRectI viewport);
  void *backdrop_userdata;
  /* Optional immutable castle geometry, owned by the room/capture producer.
   * Borrowed for a synchronous draw; retained frame owners hold a reference.
   * NULL uses ordinary layer policy. */
  const struct ActionVoxelGeometry *voxel_geometry;
  const struct ActionVoxelSpriteFrame *voxel_sprites;
  ArRenderTexture voxel_sprite_atlas;
  /* Optional shared world-depth backend, borrowed for Composite. NULL keeps
   * the current renderer. Backends must retain all material/priority behavior
   * before enabling this in the game; it is currently an integration seam. */
  const struct DioramaDepthSink *depth_sink;
} DioramaScene;

/* Resolve the same painter order/shapes used by Composite. The output holds
 * at least kDioramaPlane_Count entries. No game state or GPU work is read. */
int Diorama_ResolveSceneLayers(const DioramaScene *scene,
                               DioramaResolvedLayer *resolved);

/* Before scanout: horizontal camera interval containing the projected view
 * inside finite scenery. Uses the compositor's exact framing/zoom/plane shape,
 * without pixels, textures, allocation or GPU calls. camera_x is the native
 * camera used to resolve capture->horizontal_bounds. False leaves outputs
 * unchanged (unbounded/hidden playfield, free camera, or room too narrow). */
bool Diorama_ResolveCaptureCameraRange(const DioramaCapture *capture,
    const DioramaView *view, const DioramaScene *scene, int camera_x,
    int *minimum, int *maximum);

/* Viewport footprint on a scenery plane, in display-capture pixels. Uses the
 * same fit, edge stops, framing and piecewise-linear rake/bow as Composite.
 * Extends the first/last mesh strip to report uncovered edges, rather than
 * silently clipping the recommendation to the existing capture. Pure math;
 * false leaves out unchanged for hidden planes or non-finite projections. */
bool Diorama_ResolveCaptureFootprint(const DioramaCapture *capture,
    const DioramaView *view, const DioramaScene *scene, int plane,
    ArRenderRectF *out);

/* The native world rectangle behind the unexpanded Voxel projection, clipped
 * to finite room bounds and rounded outward to tile boundaries. The result
 * covers the whole depth interval, including the actor plane between its ends.
 * Empty intersections succeed. A horizon crossing or invalid input leaves
 * the result untouched so callers can retain their existing capture. */
bool Diorama_ResolveVoxelFootprint(const DioramaProjection *projection,
    ArRenderRectI capture, ArRenderRectI world, ArRenderPointF capture_offset,
    float near_depth, float far_depth, ArRenderRectI *out);
/* Fit the requested margins around the native capture, within the room and
 * the terrain texture budget. The primary interval is retained in full. */
void Diorama_ResolveVoxelTerrainAxis(int world_start, int world_size, int primary_start,
    int primary_end, unsigned before, unsigned after, int *start, int *end);

/* Draws in viewport-local coordinates, restoring the full output viewport.
 * Enter without a custom GPU state bound; the compositor owns all effects it
 * binds. Complete/OptionalOmitted produce a usable scene. CoreFailure clears
 * the published projection; a failed backend restore may also lose target
 * ownership, so the caller must stop rather than publish a partial frame. */
PresentationOutcome Diorama_Composite(ArRenderDevice *device,
                                      const DioramaCapture *capture,
                                      const DioramaView *view,
                                      const DioramaScene *scene,
                                      DioramaProjection *out_projection);

#ifdef AR_DIORAMA_VOXEL_CACHE_TEST
typedef struct DioramaVoxelCacheWork {
  unsigned contour_spans, authored_queries, authored_reservations;
} DioramaVoxelCacheWork;
DioramaVoxelCacheWork Diorama_VoxelCacheWork(void);
#endif

/* Drops backend-owned targets/effects after a render-device reset so they are
 * lazily recreated against the current device. */
void Diorama_ResetRendererResources(ArRenderDevice *device);
/* Core-only resources. One render device per module, sequenced on its render
 * thread. Reset against the OLD device before replacing or destroying it. */
void Diorama_ResetCompositorResources(ArRenderDevice *device);
void Diorama_SetAutoCameraDistance(float distance);

/* Releases backend-owned supersample and optional GPU-effect resources.
 * Call before destroying the render device. */
void Diorama_Shutdown(ArRenderDevice *device);

void Diorama_FlushSettingsIfDirty(void);

/* Apply live settings here, beside the subsystem they configure. */
struct SettingDesc;
void Diorama_ApplySetting(const struct SettingDesc *desc);

#endif  /* AR_DIORAMA_H */
