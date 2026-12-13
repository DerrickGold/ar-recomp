#include <stdio.h>
// Host and enhancement boundary for the DS build: every desktop-only feature reads as "off".
// The real modules (diorama, HD/music replacements, the native audio extension and mixer,
// dev censuses, performance metrics, the settings store and INI loader) are not built here.
// Each stub returns the value the core treats as "feature disabled" or "nothing to do".
//
// g_settings is zero-initialised, not loaded with the desktop defaults. M2 must check the
// fields the core actually reads (display mode, aspect, region rules) against settings.c.
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "app/input_replay.h"
#include "app/performance_metrics.h"
#include "app/session_fatal.h"
#include "app/settings.h"
#include "audio/native_audio_extension.h"
#include "audio/native_audio_mixer.h"
#include "dev/action_object_snapshot_capture.h"
#include "dev/hd_tile_census.h"
#include "dev/host_dev_tools.h"
#include "dev/native_audio_trace.h"
#include "dev/sfx_census.h"
#include "diorama/diorama.h"
#include "diorama/diorama_capture.h"
#include "diorama/diorama_capture_blend.h"
#include "diorama/diorama_layer_manifest.h"
#include "diorama/diorama_layer_order.h"
#include "diorama/diorama_performance.h"
#include "diorama/diorama_skybox_uv.h"
#include "diorama/diorama_trunk_guard.h"
#include "host/atomic_replace.h"
#include "host/host_clock.h"
#include "host/host_frame_surfaces.h"
#include "host/host_ppu_output.h"
#include "video.h"
#include "replacements/asset_condition.h"
#include "replacements/hd_replacements.h"
#include "replacements/music_replacements.h"
#include "action/action_obj_apron.h"
#include "snes_bgr555.h"

// ---- host surfaces and services -------------------------------------------------------
// The software path (video.c) needs the full apron-wide surface. The hardware path
// draws no pixels and binds no main output, so a placeholder keeps the symbols the
// (inactive) Sim3D, diorama and developer diagnostics reference: 1.7 MB saved.
#if SNESDS_VIDEO_SW
uint8_t g_pixels[kHostFrameSurfaceBytes];
#else
uint8_t g_pixels[4];
#endif
uint8_t g_hud_bg_pixels[4];  // only the developer-flag and diorama paths read it
uint8_t g_action_bg1_mask_pixels[kHostFrameSurfaceBytes];
uint8_t g_action_bg2_mask_pixels[kHostFrameSurfaceBytes];
uint8_t *g_diorama_layer_pixels[kDioramaPlane_Count];
uint8_t *HostFrameSurfaces_DioramaPlane(int plane) { (void)plane; return NULL; }

uint64_t HostClock_Nanoseconds(void) { return 0; }  // M3 replaces this with a DS timer
bool HostPpuOutput_AuthenticEnabled(void) { return false; }
void HostPpuOutput_AuthenticFrameCompleted(bool frame_valid) { (void)frame_valid; }
uint64_t HostPpuOutput_AuthenticFrameSerial(void) { return 0; }
bool InputReplay_PolicyChangesAllowed(void) { return true; }

static bool s_fatal;
void SessionFatal_Request(const char *format, ...) { (void)format; s_fatal = true; }
bool SessionFatal_Requested(void) { return s_fatal; }

uint32_t PerformanceMetrics_Epoch(void) { return 0; }
void PerformanceMetrics_Record(uint32_t epoch, PerformanceStage stage, uint64_t elapsed_ns)
{ (void)epoch; (void)stage; (void)elapsed_ns; }

// ---- dev tools -----------------------------------------------------------------------
bool ActionObjectSnapshotCapture_Enabled(void) { return false; }
void ActionObjectSnapshotCapture_StageAccents(const struct ActionSceneEffectFrame *scene,
                                              unsigned group, unsigned room, uint16_t clock)
{ (void)scene; (void)group; (void)room; (void)clock; }
void HdTileCensus_Frame(SrRunnerHandle *runner) { (void)runner; }
bool HostDevTools_DioramaDumpArmed(void) { return false; }
void SfxCensus_OnRequest(uint8_t id, const char *fn, unsigned game_frame, uint16_t cpu_x, uint16_t cpu_y)
{ (void)id; (void)fn; (void)game_frame; (void)cpu_x; (void)cpu_y; }
uint64_t NativeAudioTrace_OnCpuRequest(NativeAudioRequestKind kind, uint8_t id, int emitted,
                                       const char *caller, uint32_t site, uint32_t game_frame,
                                       uint16_t cpu_x, uint16_t cpu_y)
{
    // Test builds (-DSNESDS_APU_TRACE) record the game's sound requests: kind 0x30 | 1 for a COP
    // event (port 2), 0x30 for a BRK effect (port 3), | 2 when it was suppressed.
    extern void SnesDs_ApuTrace(unsigned kind, unsigned value);
    SnesDs_ApuTrace(0x30u | (kind == kNativeAudioRequest_Event ? 1u : 0u) | (emitted ? 0u : 2u), id);
    (void)caller; (void)site; (void)game_frame; (void)cpu_x; (void)cpu_y; return 0;
}

// ---- replacements --------------------------------------------------------------------
void AssetConditions_BindRunner(SrRunnerHandle *runner) { (void)runner; }
void HdReplacements_BindRunner(SrRunnerHandle *runner) { (void)runner; }
void HdReplacements_EvaluateFrame(void) {}
uint64_t MusicReplacements_GetOneShotSnapshot(bool *completed) { if (completed) *completed = false; return 0; }
void MusicReplacements_MixOutput(int16_t *stereo_buffer, int frames) { (void)stereo_buffer; (void)frames; }
void MusicReplacements_OnApuPortWrite(uint8_t port, uint8_t value) { (void)port; (void)value; }
void MusicReplacements_OnSpcUpload(uint32_t source24) { (void)source24; }

// ---- native audio extension and mixer: pass everything through untouched -------------
void NativeAudioExtension_ObserveGameState(const uint8_t *wram, size_t size) { (void)wram; (void)size; }
bool NativeAudioExtension_QueueGameRequest(const uint8_t *wram, size_t size, bool event_request,
                                           uint8_t id, uint32_t caller_pc, uint32_t game_frame,
                                           uint16_t actor_x, uint16_t actor_y, uint64_t trace_serial)
{ (void)wram; (void)size; (void)event_request; (void)id; (void)caller_pc; (void)game_frame;
  (void)actor_x; (void)actor_y; (void)trace_serial; return false; }
bool NativeAudioExtension_FilterDspWrite(RtlAudioExtensionContext *context, uint8_t address, uint8_t *value)
{ (void)context; (void)address; (void)value; return false; }
void NativeAudioExtension_PatchSpcOpcode(RtlAudioExtensionContext *context, uint16_t opcode_pc)
{ (void)context; (void)opcode_pc; }
int NativeAudioExtension_AdjustSpcOpcodeCycles(uint16_t opcode_pc, int cycles) { (void)opcode_pc; return cycles; }
void NativeAudioExtension_OnSpcUpload(RtlAudioExtensionContext *context, uint32_t source24)
{ (void)context; (void)source24; }
void NativeAudioExtension_SaveState(RtlAudioSaveContext *context) { (void)context; }
bool NativeAudioExtension_WantsSpcOpcode(uint16_t opcode_pc) { (void)opcode_pc; return false; }
void NativeAudioMixer_BindRunner(SrRunnerHandle *runner) { (void)runner; }
void NativeAudioMixer_RouteDspWrite(const RtlAudioDspWriteContext *context, RtlAudioDspWriteRouting *routing)
{ (void)context; (void)routing; }
void NativeAudioMixer_RouteStateLoaded(const RtlAudioStateLoadedContext *context, RtlAudioStateLoadedRouting *routing)
{ (void)context; (void)routing; }

// ---- diorama: never active -----------------------------------------------------------
bool g_diorama_frame_active;
bool Diorama_IsActiveThisFrame(void) { return false; }
bool Diorama_LiveRoom(uint8_t *out_group, uint8_t *out_map, uint8_t *out_section)
{ (void)out_group; (void)out_map; (void)out_section; return false; }
void Diorama_PublishLiveLayerSection(uint8_t map_group, uint8_t map_number, uint8_t section)
{ (void)map_group; (void)map_number; (void)section; }
void DioramaCapture_SetIndependentSubscreenSources(uint8_t sources) { (void)sources; }
bool DioramaPerformance_Enabled(void) { return false; }
DioramaPerformanceScope DioramaPerformance_Begin(DioramaPerformanceStage stage)
{ DioramaPerformanceScope s; memset(&s, 0, sizeof s); (void)stage; return s; }
void DioramaPerformance_End(DioramaPerformanceScope scope) { (void)scope; }

DioramaHorizontalBounds DioramaHorizontalBounds_Resolve(int plane, int camera_x, int world_x0,
                                                        int world_width, int capture_width, int apron)
{ DioramaHorizontalBounds b; memset(&b, 0, sizeof b);
  (void)plane; (void)camera_x; (void)world_x0; (void)world_width; (void)capture_width; (void)apron; return b; }
DioramaVerticalBounds DioramaVerticalBounds_Resolve(int plane, int camera_y, int world_height,
                                                    int authentic_y0, int capture_height)
{ DioramaVerticalBounds b; memset(&b, 0, sizeof b);
  (void)plane; (void)camera_y; (void)world_height; (void)authentic_y0; (void)capture_height; return b; }

bool DioramaCaptureBlend_LayerIsHalfAdded(uint8_t cgwsel, uint8_t cgadsub, uint8_t screen_sub, uint8_t layer_bit)
{ (void)cgwsel; (void)cgadsub; (void)screen_sub; (void)layer_bit; return false; }
uint8_t DioramaCaptureBlend_FullAddSubscreenSources(uint8_t cgwsel, uint8_t cgadsub, uint8_t screen_main, uint8_t screen_sub)
{ (void)cgwsel; (void)cgadsub; (void)screen_main; (void)screen_sub; return 0; }
uint8_t DioramaCaptureBlend_IndependentSubscreenSources(bool voxel_ready, uint8_t cgwsel, uint8_t cgadsub,
                                                        uint8_t screen_main, uint8_t screen_sub)
{ (void)voxel_ready; (void)cgwsel; (void)cgadsub; (void)screen_main; (void)screen_sub; return 0; }
bool DioramaCaptureBlend_LayerUsesFixedColorSubtract(uint8_t cgwsel, uint8_t cgadsub, uint16_t fixed_color, uint8_t layer_bit)
{ (void)cgwsel; (void)cgadsub; (void)fixed_color; (void)layer_bit; return false; }

const DioramaLayerOrderTable *DioramaLayerManifest_Table(void) { return NULL; }
const DioramaRoomOverride *DioramaLayerManifest_TerrainRoom(const DioramaRoomOverride *room, unsigned profile)
{ (void)profile; return room; }
void DioramaLayerOrder_ClearRoom(DioramaRoomOverride *room) { if (room) memset(room, 0, sizeof *room); }
bool DioramaLayerOrder_ForTerrain(const DioramaRoomOverride *room, unsigned profile, DioramaRoomOverride *out)
{ (void)room; (void)profile; (void)out; return false; }
const DioramaTileStamp *DioramaLayerOrder_StampAt(const DioramaStampLayerOverride *layer, int x, int y)
{ (void)layer; (void)x; (void)y; return NULL; }
const DioramaTileStamp *DioramaLayerOrder_ExtendedRowStampAt(const DioramaStampLayerOverride *layer, int x, int y,
                                                             int native_width, int native_height, ActionBgEdgeMode row_edge)
{ (void)layer; (void)x; (void)y; (void)native_width; (void)native_height; (void)row_edge; return NULL; }
const DioramaPixelEdit *DioramaLayerOrder_PixelEditAt(const DioramaRoomOverride *room, unsigned bg,
                                                      int cell_x, int cell_y, int metatile)
{ (void)room; (void)bg; (void)cell_x; (void)cell_y; (void)metatile; return NULL; }
const DioramaRoomOverride *DioramaLayerOrder_Find(const DioramaLayerOrderTable *table, uint8_t map_group, uint8_t map_number)
{ (void)table; (void)map_group; (void)map_number; return NULL; }
const DioramaRoomOverride *DioramaLayerOrder_FindSection(const DioramaLayerOrderTable *table, uint8_t map_group,
                                                         uint8_t map_number, uint8_t section)
{ (void)table; (void)map_group; (void)map_number; (void)section; return NULL; }
bool DioramaLayerOrder_VirtualLayerIsAuthored(const DioramaVirtualLayerOverride *layer) { (void)layer; return false; }
bool DioramaLayerOrder_VirtualLayerHasClassification(const DioramaVirtualLayerOverride *layer) { (void)layer; return false; }
bool DioramaLayerOrder_ResolveTransparentFill(const DioramaLayerOrderTable *table, uint8_t map_group, uint8_t map_number,
                                              uint8_t section, int plane, DioramaTransparentFill *out_kind, uint8_t *out_cgram)
{ (void)table; (void)map_group; (void)map_number; (void)section; (void)plane; (void)out_kind; (void)out_cgram; return false; }

bool DioramaSkyboxScroll_Place(const DioramaSkyboxScrollInput *input, float *world_left)
{ (void)input; (void)world_left; return false; }
void DioramaBgSourceBounds_AddRow(DioramaBgSourceBounds *bounds, const ActionBgLayerPlan *layer, int authentic_y,
                                  int x0, int x1, unsigned mosaic_size)
{ (void)bounds; (void)layer; (void)authentic_y; (void)x0; (void)x1; (void)mosaic_size; }
bool DioramaTrunkGuard_Resolve(int world_x, int primary_y, int capture_width, int primary_height,
                               DioramaTrunkGuardBounds source, DioramaTrunkGuardLayout *out)
{ (void)world_x; (void)primary_y; (void)capture_width; (void)primary_height; (void)source; (void)out; return false; }

DioramaPlaneProjection Diorama_BetweenBackgroundsPlane(const DioramaProjection *p)
{ DioramaPlaneProjection r; memset(&r, 0, sizeof r); (void)p; return r; }
ArRenderPointF Diorama_BetweenBackgroundsSkyboxOffset(const DioramaProjection *p)
{ ArRenderPointF r; memset(&r, 0, sizeof r); (void)p; return r; }
bool Diorama_ProjectCapturedBetweenBackgroundsPoint(const DioramaProjection *p, float x, float y, float anchor_y,
                                                    bool anchored, ArRenderPointF *out)
{ (void)p; (void)x; (void)y; (void)anchor_y; (void)anchored; (void)out; return false; }
bool Diorama_PlaneCaptureBounds(const DioramaProjection *p, const DioramaPlaneProjection *plane,
                                float *x0, float *y0, float *x1, float *y1)
{ (void)p; (void)plane; (void)x0; (void)y0; (void)x1; (void)y1; return false; }
bool Diorama_SkyboxCaptureBounds(const DioramaProjection *p, float *x0, float *y0, float *x1, float *y1)
{ (void)p; (void)x0; (void)y0; (void)x1; (void)y1; return false; }
bool Diorama_SkyboxAnchorBounds(const DioramaProjection *p, float anchor_y, float *x0, float *y0, float *x1, float *y1)
{ (void)p; (void)anchor_y; (void)x0; (void)y0; (void)x1; (void)y1; return false; }
const DioramaSkyboxBandProjection *Diorama_SkyboxAnchorBand(const DioramaProjection *p, float anchor_y)
{ (void)p; (void)anchor_y; return NULL; }
bool Diorama_ProjectSkyboxAnchorPoint(const DioramaProjection *p, float anchor_y, float x, float y, ArRenderPointF *point)
{ (void)p; (void)anchor_y; (void)x; (void)y; (void)point; return false; }
#define ARDS_PROJECT_STUB(name) \
  bool name(const DioramaProjection *p, float cx, float cy, ArRenderPointF *pt, float *sx, float *sy) \
  { (void)p; (void)cx; (void)cy; (void)pt; (void)sx; (void)sy; return false; }
ARDS_PROJECT_STUB(Diorama_ProjectCapturedBg1Point)
ARDS_PROJECT_STUB(Diorama_ProjectCapturedBg1HighPoint)
ARDS_PROJECT_STUB(Diorama_ProjectCapturedBg2Point)
ARDS_PROJECT_STUB(Diorama_ProjectCapturedBg2HighPoint)
bool Diorama_ProjectCapturedPoint(const DioramaProjection *p, float cx, float cy, unsigned obj_priority,
                                  ArRenderPointF *pt, float *sx, float *sy)
{ (void)p; (void)cx; (void)cy; (void)obj_priority; (void)pt; (void)sx; (void)sy; return false; }
bool Diorama_ResolveCaptureCameraRange(const DioramaCapture *capture, const DioramaView *view,
                                       const DioramaScene *scene, int camera_x, int *minimum, int *maximum)
{ (void)capture; (void)view; (void)scene; (void)camera_x; (void)minimum; (void)maximum; return false; }
void Diorama_ResolveVoxelTerrainAxis(int world_start, int world_size, int primary_start, int primary_end,
                                     unsigned before, unsigned after, int *start, int *end)
{ (void)world_size; (void)before; (void)after; (void)world_start;
  if (start) *start = primary_start;
  if (end) *end = primary_end; }

// ---- real bodies for helpers whose source file was dropped (see ports/actraiser/core_dropped.txt) ----
// From sim3d.c: SNES BGR555 + brightness to ARGB8888.
uint32_t ActRaiser_BackdropArgb(uint16_t color, uint8_t brightness)
{
    return 0xff000000u | (uint32_t)ExpandColor5(color & 0x1f, brightness) << 16 |
           (uint32_t)ExpandColor5((color >> 5) & 0x1f, brightness) << 8 |
           ExpandColor5((color >> 10) & 0x1f, brightness);
}
// From actraiser_diorama_capture.c with diorama off: no OBJ apron.
#include "present/display_geometry.h"
ActionApronGeometry ActRaiser_ObjApronGeometry(void) { ActionApronGeometry g = { g_ws_extra, 0 }; return g; }
