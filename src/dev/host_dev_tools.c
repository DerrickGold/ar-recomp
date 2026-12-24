#include "action/action_obj_apron.h"
#include "host_dev_tools.h"

#include <string.h>

#include "actraiser/actraiser_rtl.h"
#include "actraiser_game.h"
#include "dev_tools.h"
#include "present/display_geometry.h"
#include "host/host_ppu_output.h"
#include "host/host_display.h"
#include "snesrecomp/game_runtime.h"
#include "host/host_input.h"
#include "platform/sdl/dev_tools_readback_sdl.h"
#include "present/present.h"
#include "snesrecomp/runner.h"
#include "scene_inspector.h"
#include "app/settings.h"
#include "host/host_video.h"
#include "render/present_hud.h"
#include "host/host_frame_surfaces.h"
#include "host/imported_world_travel.h"

/* What the renderer highlights for the inspector selection. The developer
 * tools write it through their context; FrameSlot_Capture copies it.
 * InspectorPresentationKind comes from the portable HUD-layout contract;
 * InspectorPresentationSelection lives in present.h. Both are shared by the
 * live hit-test and the FrameSlot-fed renderer. */
static InspectorPresentationSelection s_inspector_presentation;

const InspectorPresentationSelection *HostDevTools_InspectorPresentation(void) {
  return &s_inspector_presentation;
}

void HostDevTools_ClearInspectorPresentation(void) {
  memset(&s_inspector_presentation, 0, sizeof(s_inspector_presentation));
}

static DevToolsContext CurrentContext(void) {
  DevToolsContext context = {
    .readback = {
      .capture_rgb24 = ArSdlDevTools_CaptureRgb24,
      .context = &g_render_device,
    },
    .render_device = &g_render_device,
    .hud_bg_texture = PresentHud_BackgroundTexture(),
    .hud_obj_texture = PresentHud_ObjectTexture(),
    .runner = RtlGameRunner(),
    .framebuffer_pixels =
        g_pixels + ActionApron_DisplayOffset(SR_PPU_OBJ_APRON) +
        g_ws_extra_top * (g_snes_width + (int)SR_PPU_OBJ_APRON * 2) * 4,
    .framebuffer_pitch =
        (g_snes_width + (int)SR_PPU_OBJ_APRON * 2) * 4,
    .obj_apron = SR_PPU_OBJ_APRON,
    .hud_bg_pixels = g_hud_bg_pixels,
    .hud_obj_pixels = ActRaiser_HudIconFrame().surface.data,
    .diorama_layer_pixels = g_diorama_layer_pixels,
    .inspector_presentation = &s_inspector_presentation,
    .snes_width = g_snes_width,
    .snes_height = g_snes_height,
    .visible_width = Settings_VisibleWidth(),
    .visible_x0 = Settings_VisibleX0(),
    .visible_height = g_snes_height,
    .pixel_aspect = g_active_pixel_aspect,
    .widescreen_extra = g_ws_extra,
    .widescreen_active = g_ws_active,
    .ignore_aspect_ratio = Settings_IgnoreAspectRatio(),
    .paused = HostInput_IsPaused(),
    .turbo = HostInput_IsTurbo(),
  };
  const SnesRunnerApi *api = sr_runner_get_api(SR_RUNNER_ABI_VERSION);
  if (!api || !context.runner ||
      api->struct_size < SNES_RUNNER_API_PPU_FRAME_STATE_SIZE ||
      (api->capabilities &
       (SR_RUNNER_CAP_PPU_STATE | SR_RUNNER_CAP_PPU_FRAME_STATE |
        SR_RUNNER_CAP_BORROWED_BYTE_SPANS |
        SR_RUNNER_CAP_BORROWED_U16_SPANS)) !=
          (SR_RUNNER_CAP_PPU_STATE | SR_RUNNER_CAP_PPU_FRAME_STATE |
           SR_RUNNER_CAP_BORROWED_BYTE_SPANS |
           SR_RUNNER_CAP_BORROWED_U16_SPANS))
    return context;

  context.ppu_state.struct_size = sizeof(context.ppu_state);
  context.ppu_frame.struct_size = sizeof(context.ppu_frame);
  context.oam.struct_size = sizeof(context.oam);
  context.high_oam.struct_size = sizeof(context.high_oam);
  if (api->query_ppu_state(context.runner, &context.ppu_state) !=
          SR_RESULT_OK ||
      api->query_ppu_frame_state(context.runner, &context.ppu_frame) !=
          SR_RESULT_OK ||
      api->borrow_u16_memory(context.runner, SR_MEMORY_OAM, &context.oam) !=
          SR_RESULT_OK ||
      api->borrow_memory(context.runner, SR_MEMORY_HIGH_OAM,
                         &context.high_oam) != SR_RESULT_OK)
    return context;

  const uint64_t generation = context.ppu_state.lifetime_generation;
  context.ppu_snapshot_valid =
      context.ppu_frame.lifetime_generation == generation &&
      context.oam.lifetime_generation == generation &&
      context.high_oam.lifetime_generation == generation;
  if (DisplayGeometry_UsesAutoCanvas(g_settings.extended_aspect)) {
    const bool action = context.ppu_snapshot_valid &&
        ActRaiser_IsActionMapGroup(g_ram[kActRaiserWram_MapGroup]) &&
        context.ppu_state.bg_mode != 7;
    if (action) {
      context.visible_top = g_actraiser_display_geometry->auto_vertical_budget;
      context.visible_height += 2 * context.visible_top;
    } else if (context.ppu_snapshot_valid && !g_settings.sim3d_mode &&
               ActRaiser_IsSimulationTown(g_ram[kActRaiserWram_MapGroup],
                                           g_ram[kActRaiserWram_CurrentMap])) {
      /* Match the actual flat town capture, including an asymmetric edge. */
      context.visible_top = context.ppu_state.margin_top;
      context.visible_height += context.visible_top + context.ppu_state.margin_bottom;
    } else {
      context.visible_width = kFrameSlotAuthenticWidth;
      context.visible_x0 = context.widescreen_extra;
    }
  }
  return context;
}

void HostDevTools_FormatInspectorInfo(char *buffer, size_t buffer_size) {
  const DevToolsContext context = CurrentContext();
  DevTools_FormatInspectorInfo(&context, buffer, buffer_size);
}

bool HostDevTools_DumpSceneAssets(void) {
  HostInput_RedrawPausedFrameIfNeeded();
  const DevToolsContext context = CurrentContext();
  return DevTools_DumpSceneAssets(&context);
}

void HostDevTools_TakeFullSnapshot(void) {
  if (ImportedWorldTravel_Active()) {
    ImportedWorldTravel_RequestSnapshot();
    return;
  }
  HostInput_RedrawPausedFrameIfNeeded();
  const DevToolsContext context = CurrentContext();
  DevTools_TakeFullSnapshot(&context);
}

void HostDevTools_AdjustHudOutputScale(int delta_percent) {
  const DevToolsContext context = CurrentContext();
  DevTools_AdjustHudOutputScale(&context, delta_percent);
}

bool HostDevTools_InspectWindowPoint(int window_x, int window_y) {
  const bool had_selection = SceneInspector_HasSelection();
  const DevToolsContext context = CurrentContext();
  if (!DevTools_InspectWindowPoint(&context, window_x, window_y)) return false;
  HostInput_OnInspectorSelection(had_selection);
  return true;
}

static bool s_diorama_dump_armed;

void HostDevTools_ArmDioramaDump(void) {
  s_diorama_dump_armed = true;
}

bool HostDevTools_DioramaDumpArmed(void) {
  return s_diorama_dump_armed;
}

/* The dump frame borrowed the diorama bindings; with diorama mode off, give
 * the flat frame its own bindings back. */
void HostDevTools_ServiceDioramaDump(void) {
  if (!s_diorama_dump_armed) return;
  const DevToolsContext context = CurrentContext();
  DevTools_DumpDioramaLayers(&context);
  s_diorama_dump_armed = false;
  if (!g_settings.diorama_mode)
    HostPpuOutput_Rebind();
}

DevToolsCaptureResult HostDevTools_WriteFramebufferPpm(FILE *file, bool require_composite) {
  const DevToolsContext context = CurrentContext();
  return DevTools_WriteFramebufferPpm(file, &context, require_composite);
}

DevToolsCaptureResult HostDevTools_WriteFramebufferPngAtPhase(FILE *file, bool require_composite,
    float phase, const struct FrameSlot *uploaded_frame) {
  const DevToolsContext context = CurrentContext();
  return DevTools_WriteFramebufferPngAtPhase(file, &context, require_composite, phase,
                                             uploaded_frame);
}

DevToolsCaptureResult HostDevTools_WriteFramebufferPpmAtPhase(
    FILE *file, bool require_composite, float phase,
    const struct FrameSlot *uploaded_frame) {
  const DevToolsContext context = CurrentContext();
  return DevTools_WriteFramebufferPpmAtPhase(file, &context, require_composite, phase,
                                             uploaded_frame);
}
