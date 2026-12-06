#include "host/host_ppu_output.h"
#include "app/runtime_log.h"
#include "host/host_input.h"
#include "host/host_clock.h"

#include <stdio.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "actraiser/actraiser_rtl.h"
#include "actraiser/actraiser_sim_menu.h"
#include "snesrecomp/game/bootstrap.h"
#include "diorama/diorama.h"
#include "app/forced_input.h"
#include "app/input_map.h"
#include "present/present.h"
#include "app/runtime_settings.h"
#include "app/runtime_diagnostics.h"
#include "present/display_geometry.h"
#include "present/render_comparison.h"
#include "app/session_fatal.h"
#include "dev/host_dev_tools.h"
#include "dev/scene_inspector.h"
#include "app/settings.h"
#include "settings_overlay/settings_overlay.h"
#include "sim/sim3d/sim3d.h"
#include "constants.h"
#include "host/host_display.h"
#include "host/host_video.h"
#include "host/touch_controls.h"
#include "host/xbox_usb_gamepad.h"
#include "app/user_data_dir.h"
#include "manual/manual_reader.h"
#include "actraiser_game.h"
#include "snesrecomp/game/runtime.h"

#include "sim/sim3d/sim3d_textures.h"

static bool s_turbo;

static bool s_paused;
static bool s_inspector_owns_pause;
static bool s_paused_redraw_pending;
static uint32_t s_input_state;
static bool s_logged_key_down;
static bool s_logged_mouse_down;
static bool s_logged_suppressed_key;

static const char *DeviceModeName(int mode) {
  static const char *const kDeviceNames[] = {"Auto", "Keyboard", "Gamepad"};
  return mode >= 0 && mode < kInputDevice_Count ? kDeviceNames[mode] : "Unknown";
}

void HostInput_LogStatus(const char *reason) {
  SDL_Window *keyboard = SDL_GetKeyboardFocus();
  SDL_Window *mouse = SDL_GetMouseFocus();
  RuntimeLog_Printf("[input] %s: ms=%llu window=%u keyboard-focus=%u mouse-focus=%u flags=$%llx "
          "mode=%s resolved-mode=%s gamepads=%d pad-active=%d key-suppressed=%d "
          "overlay=%d capture=%d paused=%d inspector=%d inspector-selection=%d "
          "inspector-owns-pause=%d key-seen=%d mouse-click-seen=%d\n",
          reason, (unsigned long long)SDL_GetTicks(),
          g_window ? (unsigned)SDL_GetWindowID(g_window) : 0,
          keyboard ? (unsigned)SDL_GetWindowID(keyboard) : 0,
          mouse ? (unsigned)SDL_GetWindowID(mouse) : 0,
          (unsigned long long)(g_window ? SDL_GetWindowFlags(g_window) : 0),
          DeviceModeName(g_settings.input_device), DeviceModeName(InputMap_DeviceMode()),
          InputMap_GamepadCount(), InputMap_GamepadIsActive(), HostInput_KeyboardIsSuppressed(),
          SettingsOverlay_IsOpen(), SettingsOverlay_IsCapturing(), s_paused,
          g_settings.scene_inspector, SceneInspector_HasSelection(), s_inspector_owns_pause,
          s_logged_key_down, s_logged_mouse_down);
}

void HostInput_HandleKeyboard(int scancode, bool pressed, bool repeated) {
  InputMap_HandleKey(scancode, pressed, repeated);
  s_input_state = InputMap_State();
}

void HostInput_ClearHeld(void) {
  InputMap_Clear();
  s_input_state = 0;
}

uint32_t HostInput_SampleLiveInputs(void) {
  /* Re-read rather than trusting the last event: a gamepad's held bits are
   * owned by input_map.c and change without a keyboard event ever firing. */
  s_input_state = InputMap_State();
  if (ActRaiserSimMenu_OwnsInput()) {
    s_input_state &= ~(1u << kInputAction_X);
    if (InputMap_GameActionHeld(kInputAction_SimDescribe))
      s_input_state |= 1u << kInputAction_X;
  }
  return ForcedInput_Apply(s_input_state, snes_frame_counter);
}

uint32_t HostInput_ResolveActionInputs(uint32_t input) {
  /* Action-only producer owns the tick counter; no main-thread input state. */
  return ForcedInput_Apply(input, snes_frame_counter);
}

bool HostInput_MenuGamepadIsActive(void) {
  return InputMap_DeviceMode() != kInputDevice_Keyboard && InputMap_GamepadCount() > 0;
}

bool HostInput_MenuKeyboardIsActive(void) {
  const bool gamepad_connected = InputMap_GamepadCount() > 0;
  return InputMap_ShouldAcceptKeyboard(InputMap_DeviceMode(), gamepad_connected,
                                       gamepad_connected && InputMap_GamepadIsActive());
}

bool HostInput_KeyboardIsSuppressed(void) {
  /* Explicit device modes retain desktop host hotkeys outside modal menus. */
  return g_settings.input_device == kInputDevice_Auto && !HostInput_MenuKeyboardIsActive();
}

bool HostInput_IsPaused(void) {
  return s_paused;
}

bool HostInput_IsTurbo(void) {
  return s_turbo;
}

void HostInput_TogglePause(void) {
  s_paused = !s_paused;
  RuntimeLog_Printf("[pause] %s\n", s_paused ? "on" : "off");
}

void HostInput_ToggleTurbo(void) {
  s_turbo = !s_turbo;
  if (s_turbo)
    RuntimeLog_Printf("[turbo] ON (%dx)\n", g_settings.turbo_multiplier);
  else
    RuntimeLog_Printf("[turbo] off\n");
}

void HostInput_RequestPausedRedraw(void) {
  s_paused_redraw_pending = true;
}

/* Camera pose is presentation-owned and can refresh a retained live frame
 * without redrawing the emulated scene. Only frozen emulation needs the legacy
 * redraw request to produce a new retained frame immediately. Marking every
 * live mouse event as a content redraw suppresses retained re-presentation
 * until the next ~60 Hz tick, which makes the FPS counter collapse while the
 * camera is moving. */
static void RequestCameraRedrawIfFrozen(void) {
  if (s_paused || SettingsOverlay_IsOpen())
    HostInput_RequestPausedRedraw();
}

bool HostInput_IsPausedRedrawPending(void) {
  return s_paused_redraw_pending;
}

bool HostInput_RedrawPausedFrameIfNeeded(void) {
  if ((!s_paused && !SettingsOverlay_IsOpen() &&
       !RenderComparison_FreezesGameplay()) ||
      !s_paused_redraw_pending) {
    return false;
  }
  (void)RtlGameDrawPpuFrame();
  s_paused_redraw_pending = false;
  return true;
}

void HostInput_MarkFrameDrawn(void) {
  s_paused_redraw_pending = false;
}

bool HostInput_InspectorOwnsPause(void) {
  return s_inspector_owns_pause;
}

void HostInput_OnInspectorSelection(bool had_selection) {
  if (!SceneInspector_HasSelection()) return;
  if (!had_selection) s_inspector_owns_pause = !s_paused;
  HostInput_ClearHeld();
  s_paused = true;
  if (!had_selection) HostInput_LogStatus("inspector-selected");
}

void HostInput_CloseInspectorSelection(void) {
  const bool had_selection = SceneInspector_HasSelection();
  SceneInspector_Clear();
  SettingsOverlay_HideDebugPanel();
  HostDevTools_ClearInspectorPresentation();
  if (s_inspector_owns_pause) s_paused = false;
  s_inspector_owns_pause = false;
  HostInput_ClearHeld();
  if (had_selection) HostInput_LogStatus("inspector-cleared");
}

void HostInput_AdjustSim3DCamera(float yaw_delta, float pitch_delta,
                                 float zoom_delta) {
  Sim3DCamera_Adjust(yaw_delta, pitch_delta, zoom_delta);
  RequestCameraRedrawIfFrozen();
}

void HostInput_ResetSim3DCamera(void) {
  Sim3DCamera_Reset();
  RequestCameraRedrawIfFrozen();
}

/* Both host loops share a clock, including handoffs between them. Streamed
 * presentation may only touch host camera state, never live runner/SIM state. */
static void ApplyAnalogCamera(bool diorama, bool sim3d, bool update_sim) {
  enum { kMaximumAnalogCameraElapsedMs = 100 };
  static const uint64_t kMaximumElapsedNs =
      (uint64_t)kMaximumAnalogCameraElapsedMs *
      kNanosecondsPerMillisecond;
  static const float kYawRadiansPerSecond = 1.2f;
  static const float kPitchRadiansPerSecond = 1.2f;
  static const float kZoomUnitsPerSecond = 6.0f;
  static uint64_t last_ns;

  const uint64_t now_ns = HostClock_Nanoseconds();
  uint64_t elapsed_ns = last_ns ? now_ns - last_ns : 0;
  last_ns = now_ns;
  /* A long stall (load, alt-tab) must not teleport the camera. */
  if (elapsed_ns > kMaximumElapsedNs) elapsed_ns = kMaximumElapsedNs;
  if (!elapsed_ns) return;

  const float elapsed_seconds =
      (float)elapsed_ns / (float)kNanosecondsPerSecond;
  const float gain =
      (float)g_settings.input_cam_sensitivity / (float)kPercentScale;

  float yaw = InputMap_AnalogAction(kInputAction_CamYawRight) -
              InputMap_AnalogAction(kInputAction_CamYawLeft);
  float pitch = InputMap_AnalogAction(kInputAction_CamPitchDown) -
                InputMap_AnalogAction(kInputAction_CamPitchUp);
  const float zoom = InputMap_AnalogAction(kInputAction_CamZoomOut) -
                     InputMap_AnalogAction(kInputAction_CamZoomIn);
  if (g_settings.input_cam_invert_y) pitch = -pitch;
  const bool orbit_input = yaw != 0.0f || pitch != 0.0f;
  const bool camera_input = orbit_input || zoom != 0.0f;

  const float yaw_delta =
      yaw * kYawRadiansPerSecond * gain * elapsed_seconds;
  const float pitch_delta =
      pitch * kPitchRadiansPerSecond * gain * elapsed_seconds;
  const float zoom_delta =
      zoom * kZoomUnitsPerSecond * gain * elapsed_seconds;
  if (diorama && camera_input)
    Diorama_AdjustCamera(yaw_delta, pitch_delta, zoom_delta);
  else if (sim3d && camera_input)
    HostInput_AdjustSim3DCamera(yaw_delta, pitch_delta, zoom_delta);

  const bool diorama_input_active =
      diorama && g_settings.diorama_camera_mode == kDioramaCam_Dynamic &&
      camera_input;
  const bool sim_orbit_held =
      sim3d && (orbit_input || Sim3DCamera_IsDragging());
  const bool diorama_changed = Diorama_UpdateDynamicCamera(
      elapsed_seconds, diorama_input_active);
  const bool sim_changed = update_sim && Sim3DCamera_UpdateDynamic(
      elapsed_seconds, sim_orbit_held);
  if ((diorama && camera_input) || (diorama && diorama_changed))
    RequestCameraRedrawIfFrozen();
  if (sim3d && sim_changed)
    RequestCameraRedrawIfFrozen();
}

void HostInput_ApplyAnalogCamera(void) {
  const bool controls_enabled = !SettingsOverlay_IsOpen() &&
      !RenderComparison_FreezesGameplay();
  const bool diorama = controls_enabled && Diorama_IsActiveThisFrame();
  const bool sim3d = controls_enabled && !diorama &&
      Sim3DCamera_ControlsAvailable(Sim3DTextures_Ready());
  ApplyAnalogCamera(diorama, sim3d, true);
}

void HostInput_ApplySimPresentationCamera(void) {
  const bool enabled = !SettingsOverlay_IsOpen() && !RenderComparison_FreezesGameplay();
  ApplyAnalogCamera(false, enabled && Sim3DCamera_ControlsAvailable(Sim3DTextures_Ready()), true);
}

void HostInput_ApplyDioramaPresentationCamera(void) {
  const bool controls_enabled = !SettingsOverlay_IsOpen() &&
      !RenderComparison_FreezesGameplay();
  ApplyAnalogCamera(controls_enabled, false, false);
}

static bool AuthenticFrameReady(void) {
  const uint64_t captured = HostPpuOutput_AuthenticFrameSerial();
  return captured != 0 &&
      PresentAuthenticUploadedFrameSerial() == captured;
}

void HostInput_ServiceSimMenuRequests(void) {
  if (!ActRaiserSimMenu_TakeSystemMenuRequest() || SettingsOverlay_IsOpen())
    return;
  HostInput_ClearHeld();
  SettingsOverlay_Open();
}

void HostInput_UpdateRenderComparison(void) {
  if (RenderComparison_RequiresAuthenticFrame() &&
      !HostPpuOutput_AuthenticEnabled()) {
    SessionFatal_Request(
        "Authentic comparison could not create a native rendering surface. "
        "Restart the game. If this happens again, update your graphics "
        "driver or select a different SDL renderer.");
    return;
  }
  RenderComparison_Tick(
      SDL_GetTicks(), InputMap_ActionHeld(kInputAction_RenderCompare),
      AuthenticFrameReady());
  if (RenderComparison_IsAwaitingAuthenticFrame())
    HostInput_RequestPausedRedraw();
  if (RenderComparison_AuthenticWaitExpired()) {
    SessionFatal_Request(
        "Authentic comparison could not produce a current native-camera "
        "frame within %d ms. Restart the game; if the problem repeats, "
        "disable the comparison binding and report the current room and "
        "graphics settings.",
        kRenderComparisonAuthenticWaitMilliseconds);
  }
}

bool HostInput_RenderComparisonOwnsPause(void) {
  return RenderComparison_FreezesGameplay();
}

bool HostInput_RenderComparisonCaptureRequired(void) {
  const bool configured =
      g_settings.input_bind[kInputClass_Keyboard]
                           [kInputAction_RenderCompare] != 0 ||
      g_settings.input_bind[kInputClass_Gamepad]
                           [kInputAction_RenderCompare] != 0;
  return configured || RenderComparison_RequiresAuthenticFrame();
}

static void OnGamepadHostAction(InputAction action) {
  switch (action) {
    case kInputAction_Menu:
      if (SettingsOverlay_IsOpen()) {
        SettingsOverlay_Close();
      } else {
        HostInput_ClearHeld();
        SettingsOverlay_Open();
      }
      break;
    case kInputAction_Pause:
      HostInput_TogglePause();
      break;
    case kInputAction_CamReset:
      if (Diorama_IsActiveThisFrame()) {
        Diorama_ResetCamera();
      } else if (Sim3DCamera_ControlsAvailable(
                     Sim3DTextures_Ready())) {
        HostInput_ResetSim3DCamera();
      }
      break;
    case kInputAction_Turbo:
      HostInput_ToggleTurbo();
      break;
    case kInputAction_SaveState:
      (void)RuntimeSettings_HandleAction(Settings_Find("save_state"));
      break;
    case kInputAction_LoadState:
      (void)RuntimeSettings_HandleAction(Settings_Find("load_state"));
      break;
    case kInputAction_MagicCycle:
      /* Only records the request. The selection write and the OBJ tile
       * reload belong to the game thread's frame boundary, where nothing
       * else is touching WRAM or VRAM. */
      ActRaiser_RequestMagicCycle();
      break;
    case kInputAction_RenderCompare:
      if (!SettingsOverlay_IsOpen()) {
        RenderComparison_OnPress(SDL_GetTicks());
        RuntimeLog_Printf("[compare] pressed; waiting for click or hold\n");
      }
      break;
    default:
      break;
  }
}

void HostInput_BeginSession(void) {
  HostXboxUsbGamepad_Start();
  TouchControls_Init();
  InputMap_Init();
  s_paused = s_turbo = s_inspector_owns_pause = s_paused_redraw_pending = false;
  HostInput_ClearHeld();
  InputMap_SetActionHandler(OnGamepadHostAction);
  s_logged_key_down = s_logged_mouse_down = s_logged_suppressed_key = false;
  HostInput_LogStatus("session-start");
}

void HostInput_EndSession(void) {
  InputMap_SetActionHandler(NULL);
  HostInput_ClearHeld();
  InputMap_Shutdown();
  HostXboxUsbGamepad_Stop();
  TouchControls_Shutdown();
}

/* Capture wins over hotkeys; then the active menu device gets first use.
 * Suppression applies only to key-down. Key-up remains in the event pump so
 * previously accepted keys can always be released. */
static bool IsHostHotkey(SDL_Keycode key) {
  switch (key) {
    case SDLK_ESCAPE: case SDLK_F1: case SDLK_P: case SDLK_T: case SDLK_F3:
    case SDLK_MINUS: case SDLK_KP_MINUS: case SDLK_EQUALS: case SDLK_PLUS:
    case SDLK_KP_PLUS: case SDLK_F5: case SDLK_F7: case SDLK_F9: case SDLK_F6:
    case SDLK_F2: case SDLK_C: case SDLK_D:
      return true;
    default: return false;
  }
}

static void HandleKeyDown(const SDL_Event *event, bool imported) {
  if (SettingsOverlay_HandleCaptureEvent(event))
    return;
  if (event->key.key == SDLK_ESCAPE && !event->key.repeat &&
      SettingsOverlay_TryDismissStickTester()) return;
  /* A soft keyboard's Backspace and Enter arrive as keys. While the touch
   * menu edits text they belong to the field, whatever device is active. */
  if (SettingsOverlay_TouchMode() && SettingsOverlay_IsEditing()) {
    (void)SettingsOverlay_HandleKey(event->key.key, true, event->key.repeat != 0);
    return;
  }
  if (HostInput_KeyboardIsSuppressed()) {
    if (!s_logged_suppressed_key) {
      s_logged_suppressed_key = true;
      HostInput_LogStatus("key-down suppressed by gamepad activity");
    }
    return;
  }
  if (SettingsOverlay_IsOpen()) {
    if (HostInput_MenuKeyboardIsActive()) {
      bool was_open = true;
      bool consumed = SettingsOverlay_HandleKey(event->key.key, true,
                                                event->key.repeat != 0);
      if (was_open && !SettingsOverlay_IsOpen())
        HostInput_ClearHeld();
      if (consumed)
        return;
    } else {
      return;
    }
  }
  /* Shared with producer-time routing: a new hard-wired host command must
   * be classified above, so both paths retain its ownership barrier. */
  if (!IsHostHotkey(event->key.key)) {
    HostInput_HandleKeyboard((int)event->key.scancode, true,
                             event->key.repeat != 0);
    return;
  }
  if (imported) {
    switch (event->key.key) {
    case SDLK_ESCAPE: case SDLK_F1: case SDLK_P:
    case SDLK_MINUS: case SDLK_KP_MINUS: case SDLK_EQUALS: case SDLK_PLUS:
    case SDLK_KP_PLUS: case SDLK_F2: case SDLK_C: case SDLK_D: case SDLK_F9:
      break;
    default: return; /* AR1 gameplay/debug commands require its active runtime. */
    }
    if ((event->key.mod & SDL_KMOD_SHIFT) &&
        (event->key.key == SDLK_D || event->key.key == SDLK_F9)) return;
  }
  if (!event->key.repeat &&
      (event->key.key == SDLK_ESCAPE || event->key.key == SDLK_F1)) {
    HostInput_ClearHeld();
    SettingsOverlay_Open();
  } else if (event->key.key == SDLK_P) {
    if (!imported && SceneInspector_HasSelection()) {
      const bool inspector_owned_pause = HostInput_InspectorOwnsPause();
      HostInput_CloseInspectorSelection();
      if (!inspector_owned_pause)
        HostInput_TogglePause();
    } else {
      HostInput_TogglePause();
    }
  } else if (event->key.key == SDLK_T) {
    HostInput_ToggleTurbo();
  } else if (event->key.key == SDLK_F3) {
    if (!event->key.repeat) {
      const SettingDesc *inspector = Settings_Find("scene_inspector");
      SettingChangeResult result =
          Settings_SetLong(inspector, !g_settings.scene_inspector);
      char settings_path[kHostPathCapacity];
      UserDataFile(settings_path, sizeof settings_path, "settings.ini");
      if (result > kSettingChange_Unchanged && !Settings_Save(settings_path))
        RuntimeLog_Printf("[scene-inspector] could not save settings.ini\n");
      RuntimeLog_Printf("[scene-inspector] %s (%s)\n",
              g_settings.scene_inspector ? "enabled — click the game to inspect"
                                         : "disabled",
              Settings_ChangeResultName(result));
    }
  } else if (event->key.key == SDLK_MINUS || event->key.key == SDLK_KP_MINUS) {
    if (!event->key.repeat)
      HostDevTools_AdjustHudOutputScale(-25);
  } else if (event->key.key == SDLK_EQUALS || event->key.key == SDLK_PLUS ||
             event->key.key == SDLK_KP_PLUS) {
    if (!event->key.repeat)
      HostDevTools_AdjustHudOutputScale(25);
  } else if (event->key.key == SDLK_F5) {
    (void)RuntimeSettings_HandleAction(Settings_Find("save_state"));
  } else if (event->key.key == SDLK_F7) {
    (void)RuntimeSettings_HandleAction(Settings_Find("load_state"));
  } else if (event->key.key == SDLK_F9) {
    if (event->key.repeat) {
    } else if (event->key.mod & SDL_KMOD_SHIFT) {
      DumpDiagState("hotkey");
    } else if (!g_ws_active) {
      RuntimeLog_Printf("[display] F9 needs ExtendedAspectRatio "
                      "(e.g. 16:9) in config.ini; staying 4:3\n");
    } else {
      int m = Settings_CycleDisplayMode();
      RuntimeLog_Printf("[display] mode %d/%d -> %s\n", m + 1,
              kDisplayMode_PresetCount, Settings_DisplayModeName(m));
    }
  } else if (event->key.key == SDLK_F6) {
    (void)RuntimeSettings_HandleAction(Settings_Find("warp_now"));
  } else if (event->key.key == SDLK_F2 || event->key.key == SDLK_C) {
    HostDevTools_TakeFullSnapshot();
  } else if (event->key.key == SDLK_D && !event->key.repeat) {
    if (event->key.mod & SDL_KMOD_SHIFT) {
      if (!ActRaiser_IsActionMapGroup(g_ram[kActRaiserWram_MapGroup])) {
        RuntimeLog_Printf("[diorama] layer dump requires an action stage "
                "($18=%02x)\n",
                g_ram[kActRaiserWram_MapGroup]);
      } else {
        HostDevTools_ArmDioramaDump();
        RuntimeLog_Printf("[diorama] layer capture armed for next frame\n");
      }
    } else {
      const SettingDesc *mode = Settings_Find("diorama_mode");
      if (mode && !Settings_IsAvailable(mode)) {
        RuntimeLog_Printf("[diorama] requires the new renderer\n");
      } else if (mode) {
        Settings_SetLong(mode, (g_settings.diorama_mode + 1) % kAction3D_Count);
        char value[32];
        Settings_FormatValue(mode, value, sizeof(value));
        RuntimeLog_Printf("[action 3d] %s\n", value);
      }
    }
  } else {
    HostInput_HandleKeyboard((int)event->key.scancode, true,
                             event->key.repeat != 0);
  }
}

typedef enum InputScene {
  kInputScene_Native,
  kInputScene_ImportedLevel,
  kInputScene_ImportedTransition,
} InputScene;

/* Manual-reader mouse input is modal. Otherwise camera controls precede
 * flat scene inspection; mouse-up releases drags independently of eligibility.
 */
static void HandleMouse(const SDL_Event *event, InputScene scene) {
  const bool imported = scene != kInputScene_Native;
  const bool diorama = imported ? scene == kInputScene_ImportedLevel && g_settings.diorama_mode
                                : Diorama_IsActiveThisFrame();
  switch (event->type) {
  case SDL_EVENT_MOUSE_BUTTON_DOWN:
    if (ManualReader_IsOpen()) {
      (void)ManualReader_HandleMouse(event);
      break;
    }
    if (!SettingsOverlay_IsOpen() && !RenderComparison_FreezesGameplay() &&
        diorama) {
      if (event->button.button == SDL_BUTTON_RIGHT)
        Diorama_SetDragging(true);
      else if (event->button.button == SDL_BUTTON_MIDDLE)
        Diorama_ResetCamera();
    } else if (!imported && !SettingsOverlay_IsOpen() &&
               !RenderComparison_FreezesGameplay() &&
               Sim3DCamera_ControlsAvailable(Sim3DTextures_Ready())) {
      if (event->button.button == SDL_BUTTON_RIGHT)
        Sim3DCamera_SetDragging(true);
      else if (event->button.button == SDL_BUTTON_MIDDLE)
        HostInput_ResetSim3DCamera();
    } else if (!imported && !SettingsOverlay_IsOpen() && g_settings.scene_inspector) {
      if (event->button.button == SDL_BUTTON_RIGHT) {
        HostInput_CloseInspectorSelection();
      } else if (event->button.button == SDL_BUTTON_LEFT) {
        int event_x = (int)event->button.x;
        int event_y = (int)event->button.y;
        int output_x = 0, output_y = 0;
        if (!HostDisplay_WindowPointToOutput(event_x, event_y, &output_x,
                                             &output_y) ||
            !SettingsOverlay_BeginDebugPanelDrag(output_x, output_y))
          (void)HostDevTools_InspectWindowPoint(event_x, event_y);
      }
    }
    break;
  case SDL_EVENT_MOUSE_MOTION:
    if (ManualReader_IsOpen()) {
      (void)ManualReader_HandleMouse(event);
      break;
    }
    if (!RenderComparison_FreezesGameplay() && Diorama_IsDragging() &&
        diorama) {
      Diorama_AdjustCamera(event->motion.xrel * Diorama_DragRadPerPx(),
                           event->motion.yrel * Diorama_DragRadPerPx(), 0.0f);
    } else if (!imported && !RenderComparison_FreezesGameplay() &&
               Sim3DCamera_IsDragging() &&
               Sim3DCamera_ControlsAvailable(Sim3DTextures_Ready())) {
      HostInput_AdjustSim3DCamera(event->motion.xrel * Diorama_DragRadPerPx(),
                                  event->motion.yrel * Diorama_DragRadPerPx(),
                                  0.0f);
    } else if (SettingsOverlay_IsDebugPanelDragging()) {
      int output_x = 0, output_y = 0;
      if (HostDisplay_WindowPointToOutput(
              (int)event->motion.x, (int)event->motion.y, &output_x, &output_y))
        SettingsOverlay_DragDebugPanel(output_x, output_y);
    }
    break;
  case SDL_EVENT_MOUSE_WHEEL:
    if (ManualReader_IsOpen()) {
      (void)ManualReader_HandleMouse(event);
      break;
    }
    if (!SettingsOverlay_IsOpen() && !RenderComparison_FreezesGameplay() &&
        diorama)
      Diorama_AdjustCamera(0.0f, 0.0f, -event->wheel.y * Diorama_ZoomStep());
    else if (!imported && !SettingsOverlay_IsOpen() && !RenderComparison_FreezesGameplay() &&
             Sim3DCamera_ControlsAvailable(Sim3DTextures_Ready()))
      HostInput_AdjustSim3DCamera(0.0f, 0.0f,
                                  -event->wheel.y * Diorama_ZoomStep());
    break;
  case SDL_EVENT_MOUSE_BUTTON_UP:
    if (ManualReader_IsOpen()) {
      (void)ManualReader_HandleMouse(event);
      break;
    }
    if (event->button.button == SDL_BUTTON_RIGHT) {
      Diorama_SetDragging(false);
      Sim3DCamera_SetDragging(false);
    }
    if (event->button.button == SDL_BUTTON_LEFT)
      SettingsOverlay_EndDebugPanelDrag();
    break;
  }
}

/* The touch menu and the on-screen controls share the touch screen. Each
 * finger's owner is decided when it lands and kept until it lifts, so a
 * finger that opened the menu on its Menu button still releases that button,
 * and one that lands on the menu never presses a control. The menu takes two
 * fingers at most (a pinch on the manual): `pointer` says which of its two a
 * finger is, and is -1 for a third, which nothing receives. */
enum { kTouchRouteFingers = 10 };
static struct {
  SDL_FingerID id;
  bool active, menu;
  int pointer;
} s_touch_route[kTouchRouteFingers];

static int FreeMenuPointer(void) {
  bool used[2] = {false, false};
  for (int i = 0; i < kTouchRouteFingers; i++)
    if (s_touch_route[i].active && s_touch_route[i].menu && s_touch_route[i].pointer >= 0)
      used[s_touch_route[i].pointer] = true;
  return !used[0] ? 0 : !used[1] ? 1 : -1;
}

static bool RouteFingerToMenu(const SDL_Event *event) {
  if (!event || (event->type != SDL_EVENT_FINGER_DOWN && event->type != SDL_EVENT_FINGER_MOTION &&
                 event->type != SDL_EVENT_FINGER_UP && event->type != SDL_EVENT_FINGER_CANCELED))
    return false;
  if (SDL_GetTouchDeviceType(event->tfinger.touchID) != SDL_TOUCH_DEVICE_DIRECT) return false;
  const SDL_FingerID id = event->tfinger.fingerID;
  int slot = -1;
  for (int i = 0; i < kTouchRouteFingers; i++)
    if (s_touch_route[i].active && s_touch_route[i].id == id) slot = i;
  if (event->type == SDL_EVENT_FINGER_DOWN) {
    if (slot < 0)
      for (int i = 0; i < kTouchRouteFingers && slot < 0; i++)
        if (!s_touch_route[i].active) slot = i;
    if (slot < 0) return false;
    const bool menu = SettingsOverlay_TouchMode() && SettingsOverlay_IsOpen() &&
        !(SettingsOverlay_TouchWantsControls() &&
          TouchControls_HitTest(event->tfinger.x, event->tfinger.y));
    s_touch_route[slot].pointer = menu ? FreeMenuPointer() : -1;
    s_touch_route[slot].id = id;
    s_touch_route[slot].active = true;
    s_touch_route[slot].menu = menu;
  }
  if (slot < 0 || !s_touch_route[slot].menu) {
    if (slot >= 0 && (event->type == SDL_EVENT_FINGER_UP ||
                      event->type == SDL_EVENT_FINGER_CANCELED))
      s_touch_route[slot].active = false;
    return false;
  }
  SettingsOverlayPointerPhase phase = kOverlayPointer_Move;
  if (event->type == SDL_EVENT_FINGER_DOWN) phase = kOverlayPointer_Down;
  else if (event->type == SDL_EVENT_FINGER_UP) phase = kOverlayPointer_Up;
  else if (event->type == SDL_EVENT_FINGER_CANCELED) phase = kOverlayPointer_Cancel;
  if (phase == kOverlayPointer_Up || phase == kOverlayPointer_Cancel)
    s_touch_route[slot].active = false;
  if (s_touch_route[slot].pointer == 0)
    SettingsOverlay_TouchPointer(phase, event->tfinger.x, event->tfinger.y);
  else if (s_touch_route[slot].pointer == 1)
    SettingsOverlay_TouchSecondPointer(phase, event->tfinger.x, event->tfinger.y);
  return true;
}

/* In the Touch layout the left mouse button stands in for a finger. */
static bool RouteMouseToMenu(const SDL_Event *event) {
  static bool s_mouse_down;
  if (!event || !g_window) return false;
  if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP) {
    if (event->button.which == SDL_TOUCH_MOUSEID || event->button.button != SDL_BUTTON_LEFT)
      return false;
  } else if (event->type == SDL_EVENT_MOUSE_MOTION) {
    if (event->motion.which == SDL_TOUCH_MOUSEID || !s_mouse_down) return false;
  } else {
    return false;
  }
  if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN && !SettingsOverlay_TouchOwnsScreen())
    return false;
  int w = 0, h = 0;
  if (!SDL_GetWindowSize(g_window, &w, &h) || w <= 0 || h <= 0) return false;
  const float x = (event->type == SDL_EVENT_MOUSE_MOTION ? event->motion.x : event->button.x) / w;
  const float y = (event->type == SDL_EVENT_MOUSE_MOTION ? event->motion.y : event->button.y) / h;
  if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
    s_mouse_down = true;
    SettingsOverlay_TouchPointer(kOverlayPointer_Down, x, y);
  } else if (event->type == SDL_EVENT_MOUSE_MOTION) {
    SettingsOverlay_TouchPointer(kOverlayPointer_Move, x, y);
  } else {
    if (!s_mouse_down) return false;
    s_mouse_down = false;
    SettingsOverlay_TouchPointer(kOverlayPointer_Up, x, y);
  }
  return true;
}

/* The touch Menu button and Android's Back button both open the menu, or
 * step back out of it. Back is the system key on every Android phone. */
static bool IsMenuRequest(const SDL_Event *event) {
  if (TouchControls_IsMenuEvent(event)) return true;
#ifdef __ANDROID__
  if (event && (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
                event->type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
      event->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) return true;
#endif
  return event && (event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_KEY_UP) &&
      event->key.key == SDLK_AC_BACK;
}

static bool HandleEvent(const SDL_Event *event, InputScene scene) {
  if (RouteFingerToMenu(event) || RouteMouseToMenu(event)) return true;
  if (TouchControls_HandleEvent(event)) return true;
  if (IsMenuRequest(event)) {
    if (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
        (event->type == SDL_EVENT_KEY_DOWN && !event->key.repeat)) {
      /* The touch menu steps back through its own sheets and pages. */
      if (event->type == SDL_EVENT_KEY_DOWN && SettingsOverlay_TouchBack()) {
        HostInput_ClearHeld();
        return true;
      }
      /* Always available, even if gamepad bindings or the selected input
       * mode have changed. Escape cancels a pending capture before the
       * ordinary close/open behavior. */
      SDL_Event escape = {.type = SDL_EVENT_KEY_DOWN};
      escape.key.scancode = SDL_SCANCODE_ESCAPE;
      escape.key.key = SDLK_ESCAPE;
      if (!SettingsOverlay_HandleCaptureEvent(&escape)) {
        if (SettingsOverlay_IsOpen())
          (void)SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false);
        else
          SettingsOverlay_Open();
        HostInput_ClearHeld();
      }
    }
    return true;
  }
  switch (event->type) {
    case SDL_EVENT_KEY_DOWN:
      if (!s_logged_key_down) {
        s_logged_key_down = true;
        HostInput_LogStatus("first-key-down");
      }
      HandleKeyDown(event, scene != kInputScene_Native);
      break;
    case SDL_EVENT_TEXT_INPUT:
      if (SettingsOverlay_IsOpen())
        (void)SettingsOverlay_HandleText(event->text.text);
      break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN && !s_logged_mouse_down) {
        s_logged_mouse_down = true;
        HostInput_LogStatus("first-mouse-button-down");
      }
      HandleMouse(event, scene);
      break;
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
      InputMap_HandleEvent(event);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      if (SettingsOverlay_IsOpen()) {
        InputMap_ObserveStickMotion(event);
        if (SettingsOverlay_HandleCaptureEvent(event)) break;
        if (HostInput_MenuGamepadIsActive() ||
            (SettingsOverlay_TouchWantsControls() && TouchControls_IsButtonEvent(event)))
          (void)SettingsOverlay_HandleGamepadEvent(event);
        break;
      }
      InputMap_HandleEvent(event);
      break;
    case SDL_EVENT_KEY_UP:
      if (SettingsOverlay_IsOpen()) {
        /* A pad taking ownership must not strand a keyboard value hold. */
        (void)SettingsOverlay_HandleKey(event->key.key, false, false);
      } else {
        HostInput_HandleKeyboard((int)event->key.scancode, false, false);
      }
      break;
    default:
      return false;
  }
  return true;
}

bool HostInput_HandleEvent(const SDL_Event *event) {
  return HandleEvent(event, kInputScene_Native);
}

bool HostInput_HandleImportedEvent(const SDL_Event *event, bool level_camera) {
  return HandleEvent(event,
      level_camera ? kInputScene_ImportedLevel : kInputScene_ImportedTransition);
}

bool HostInput_TryHandleStreamEvent(const SDL_Event *event, bool sim_town) {
  /* Touches only publish gamepad events, which are classified on their own. */
  /* Imported travel requests must be handled after the producer acknowledges
   * pause, even if their gameplay binding would otherwise stay on the stream. */
  if (event && ((event->type == SDL_EVENT_KEY_DOWN &&
                 event->key.scancode == SDL_SCANCODE_C) ||
                (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                 event->gbutton.button == SDL_GAMEPAD_BUTTON_BACK))) return false;
  if (event && RouteFingerToMenu(event)) return true;
  if (event && TouchControls_HandleEvent(event)) return true;
  if (IsMenuRequest(event)) return false;
  if (!event || s_paused || ManualReader_IsOpen() || SettingsOverlay_IsOpen() ||
      SettingsOverlay_IsCapturing() || g_settings.scene_inspector ||
      RenderComparison_FreezesGameplay()) return false;
  if (event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_KEY_UP) {
    if (IsHostHotkey(event->key.key) ||
        InputMap_KeyRequiresHandoff(event->key.scancode)) return false;
    /* Preserve normal device arbitration, suppression, repeat and key-up
     * behavior. Classification above guarantees no host callback can run. */
    return HostInput_HandleEvent(event);
  }
  if (sim_town) {
    switch (event->type) {
      case SDL_EVENT_MOUSE_MOTION:
        if (Sim3DCamera_IsDragging() && Sim3DCamera_ControlsAvailable(Sim3DTextures_Ready()))
          HostInput_AdjustSim3DCamera(event->motion.xrel * Diorama_DragRadPerPx(),
              event->motion.yrel * Diorama_DragRadPerPx(), 0.0f);
        return true;
      case SDL_EVENT_MOUSE_WHEEL:
        if (Sim3DCamera_ControlsAvailable(Sim3DTextures_Ready()))
          HostInput_AdjustSim3DCamera(0.0f, 0.0f, -event->wheel.y * Diorama_ZoomStep());
        return true;
      case SDL_EVENT_MOUSE_BUTTON_DOWN:
      case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event->button.button == SDL_BUTTON_MIDDLE) return false;
        if (event->button.button == SDL_BUTTON_RIGHT)
          Sim3DCamera_SetDragging(event->type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        return true;
      default: return InputMap_TryHandleStreamEvent(event);
    }
  }
  /* The caller guarantees an active action diorama. Do not query the live
   * runner here. Camera reset still needs ownership because it edits settings. */
  switch (event->type) {
    case SDL_EVENT_MOUSE_MOTION:
      if (Diorama_IsDragging())
        Diorama_AdjustCamera(event->motion.xrel * Diorama_DragRadPerPx(),
            event->motion.yrel * Diorama_DragRadPerPx(), 0.0f);
      return true;
    case SDL_EVENT_MOUSE_WHEEL:
      Diorama_AdjustCamera(0.0f, 0.0f, -event->wheel.y * Diorama_ZoomStep());
      return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (event->button.button == SDL_BUTTON_MIDDLE) return false;
      if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN && !s_logged_mouse_down) {
        s_logged_mouse_down = true;
        HostInput_LogStatus("first-mouse-button-down");
      }
      if (event->button.button == SDL_BUTTON_RIGHT)
        Diorama_SetDragging(event->type == SDL_EVENT_MOUSE_BUTTON_DOWN);
      return true;
    default: break;
  }
  return InputMap_TryHandleStreamEvent(event);
}

void HostInput_ApplySetting(const SettingDesc *desc) {
  if (desc->field == &g_settings.scene_inspector &&
      !g_settings.scene_inspector)
    HostInput_CloseInspectorSelection();
}
