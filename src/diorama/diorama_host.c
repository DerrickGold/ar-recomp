#include "diorama/diorama_layer_manifest.h"
#include "diorama.h"

#include <string.h>

#include "actraiser_game.h"
#include "actraiser/actraiser_action_camera.h"
#include "actraiser/actraiser_rtl.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game_runtime.h"
#include "diorama_layer_order.h"
#include "host/host_ppu_output.h"
#include "host/host_display.h"
#include "host/host_input.h"
#include "present/display_geometry.h"
#include "snesrecomp/runner.h"
#include "app/settings.h"
#include "settings_overlay/settings_overlay.h"
#include "host/host_frame_surfaces.h"

bool g_diorama_frame_active;

static DioramaCameraObserver s_camera_observer = DIORAMA_CAMERA_OBSERVER_INIT;

void DioramaCamera_CaptureMotion(DioramaCameraFrame *frame, int elapsed_ticks) {
  frame->reactive_strength = Settings_CameraReactivity(g_settings.diorama_reactive_strength);
  uint16_t minimum, maximum;
  const bool horizontal_locked = Diorama_IsActiveThisFrame() &&
      ActRaiser_ActionCameraTravel(&minimum, &maximum) && minimum == maximum;
  const DioramaCameraObservation input = {
    .velocity_x = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_PlayerVelocityX),
    .velocity_y = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_PlayerVelocityY),
    .hp = g_ram[kActRaiserWram_PlayerHp],
    .boost = g_ram[kActRaiserWram_PlayerBoost] != 0,
    .horizontal_locked = horizontal_locked,
  };
  frame->motion = DioramaCamera_Observe(&s_camera_observer, &input, elapsed_ticks);
}

/* The single diorama gate: capture and rendering both call this definition, so
 * mode and map-group policy cannot drift apart. The renderer capability that
 * used to be a third term here is gone: the PPU has one path now, so it was
 * always true. */
bool Diorama_IsActiveThisFrame(void) {
  return g_settings.diorama_mode &&
         ActRaiser_IsActionMapGroup(g_ram[kActRaiserWram_MapGroup]);
}

/* The live room for the layer editor: the ($18,$19) pair the draw loop keys its
 * override lookup on (the DioramaLayerOrder_Resolve call in diorama.c), reported
 * only while a diorama room is actually running.
 *
 * The gate is Diorama_IsActiveThisFrame rather than just the map group, so the
 * editor reports a room exactly when the renderer would apply its overrides --
 * with the diorama off there is nothing on screen to compare, and offering to
 * author a room whose settings would not be used is worse than saying so. */
static uint8_t s_layer_section_group;
static uint8_t s_layer_section_map;
static uint8_t s_layer_section;

void Diorama_PublishLiveLayerSection(uint8_t map_group, uint8_t map_number,
                                     uint8_t section) {
  s_layer_section_group = map_group;
  s_layer_section_map = map_number;
  s_layer_section = section;
}

bool Diorama_LiveRoom(uint8_t *out_group, uint8_t *out_map,
                      uint8_t *out_section) {
  if (!Diorama_IsActiveThisFrame()) return false;
  const uint8_t group = g_ram[kActRaiserWram_MapGroup];
  const uint8_t map = g_ram[kActRaiserWram_CurrentMap];
  if (out_group) *out_group = group;
  if (out_map) *out_map = map;
  if (out_section) {
    *out_section = s_layer_section_group == group &&
                       s_layer_section_map == map
        ? s_layer_section : kDioramaLayerSection_Room;
  }
  return true;
}

static bool LayerEditorLiveCgram(
    uint16_t out_cgram[kSettingsOverlayLayerPaletteEntries]) {
  const SnesRunnerApi *api = sr_runner_get_api(SR_RUNNER_ABI_VERSION);
  SrRunnerHandle *runner = RtlGameRunner();
  SrBorrowedU16Span cgram = {
    .struct_size = sizeof(cgram),
  };
  if (!api || !runner || !out_cgram ||
      api->struct_size < SNES_RUNNER_API_PPU_STATE_SIZE ||
      !(api->capabilities & SR_RUNNER_CAP_BORROWED_U16_SPANS) ||
      api->borrow_u16_memory(runner, SR_MEMORY_CGRAM, &cgram) !=
          SR_RESULT_OK ||
      cgram.element_count < kSettingsOverlayLayerPaletteEntries)
    return false;
  memcpy(out_cgram, cgram.data,
         sizeof(uint16_t) * kSettingsOverlayLayerPaletteEntries);
  return true;
}

void Diorama_InstallLayerEditor(void) {
  SettingsOverlay_SetLayerEditorHooks(DioramaLayerManifest_Edit, Diorama_LiveRoom,
                                      DioramaLayerManifest_Save);
  SettingsOverlay_SetLayerPaletteProvider(LayerEditorLiveCgram);
}

/* The render margin widens while diorama mode is armed. Re-resolve geometry,
 * clear buffers at their new pitch, and rebind the PPU output surfaces. */
void Diorama_OnModeChanged(void) {
  if (!g_settings.diorama_mode) g_diorama_frame_active = false;
  if (!RtlGameRunner()) return;

  /* At 4:3 the toggle alone moves the capture between native and wide, so
   * the display profile follows it exactly as an aspect change would. */
  const bool was_wide = g_ws_active;
  const int previous_display_mode = g_settings.display_mode;
  HostDisplay_ResolveVideoGeometry(false);
  if (g_ws_active != was_wide)
    Settings_ReconcileDisplayModeAfterGeometryChange(previous_display_mode);
  memset(g_pixels, 0,
         SR_PPU_SURFACE_MAX_WIDTH * 4 * kHostDisplayFramebufferHeight);
  memset(g_hud_bg_pixels, 0,
         SR_PPU_SURFACE_MAX_WIDTH * 4 * kHostDisplayFramebufferHeight);
  memset(g_hud_obj_pixels, 0,
         SR_PPU_SURFACE_MAX_WIDTH * 4 * kHostDisplayFramebufferHeight);
  HostPpuOutput_Rebind();
  HostInput_RequestPausedRedraw();
  HostDisplay_InvalidatePresentHistory();
}
