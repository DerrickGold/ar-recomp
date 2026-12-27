/* Host-side display policy and presentation cadence.
 *
 * SDL3 rendering remains synchronous on the SDL_Init/main thread. FrameSlot
 * is still the D6 boundary: this module may read live host settings to decide
 * when and how to present, while present.c receives only immutable slot data
 * and never reaches back into live game/PPU state.
 *
 * A between-ticks re-present reuses the exact captured frame and shared
 * deadline; capturing again would refresh its timestamp and break pair
 * continuity. A camera-reset replacement is allowed only after invalidation;
 * its zero-tick capture restores the image without seeding temporal history. */
#include "host_display.h"
#include "app/runtime_log.h"
#include "app/frame_trace.h"
#include "action/action_voxel.h"
#include "action/present_action_effects.h"
#include "dev/dev_automation.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "actraiser_game.h"
#include "actraiser/actraiser_rtl.h"
#include "diorama/diorama.h"
#include "diorama/diorama_frame_generation.h"
#include "present/display_geometry.h"
#include "render/presentation_layout.h"
#include "host_display_pacing.h"
#include "host_display_refresh_cache.h"
#include "host_display_reseed.h"
#include "host_display_status.h"
#include "present/present.h"
#include "present/presentation_frame_generation.h"
#include "present/presentation_view.h"
#include "platform/sdl/presentation_device_sdl.h"
#include "platform/sdl/presentation_geometry_sdl.h"
#include "platform/sdl/render_sdl.h"
#include "present/present_cadence_metrics.h"
#include "snesrecomp/runner.h"
#include "snesrecomp/game/audio_timing.h"
#include "app/settings.h"
#include "app/diagnostic_options.h"
#include "constants.h"
#include "render/render_device.h"
#include "app/performance_metrics.h"
#include "present/render_comparison.h"
#include "host/host_ppu_output.h"
#include "host/host_video.h"
#include "host/host_input.h"
#include "present/presentation_textures.h"
#include "host/host_frame_surfaces.h"
#include "host/frame_producer.h"
#include "host/frame_queue.h"
#include "sim/sim_frame_capture.h"
#include "host/frame_playout.h"
#ifdef __ANDROID__
#include "platform/android/android_platform.h"
#endif

const uint64_t kHostDisplayEmulationFrameIntervalNs = RTL_NTSC_FRAME_INTERVAL_NS;
int g_snes_width = kActRaiserAuthenticWidth,
    g_snes_height = kActRaiserAuthenticHeight;
int g_active_pixel_aspect = kPixelAspect_Crt43;

enum {
  kDeadlineResyncIntervalCount = 2,
  kPerformanceReportIntervalMs = 1000,
};

typedef struct RetainedPresentFrame {
  FrameSlot slot;
  bool valid;
  bool streamed;
} RetainedPresentFrame;

static RetainedPresentFrame s_retained_frame;
static uint64_t s_present_deadline_ns;
static uint64_t s_draw_estimate_ns = 2000000;
static unsigned long s_tick_present_count;
static unsigned long s_represent_count;
static float s_maximum_represent_alpha;
static unsigned long s_no_present_no_sleep_iteration_count;
static HostDisplayFpsCounter s_fps_counter;
static HostDisplayVsyncGuard s_vsync_guard;
static bool s_fps_measurement_active;
static int s_fps_refresh_mode = -1;
static HostDisplayPresentMode s_fps_present_mode = kHostDisplayPresent_None;
static bool s_present_failure_reported;
static int s_active_aspect_x;
static int s_active_aspect_y;
static bool s_widescreen_runtime_allowed;
static HostDisplayRefreshCache s_display_refresh_cache;
static SDL_DisplayID s_active_display_id;
static bool s_retained_upload_complete;
static HostDisplayReseedState s_camera_reseed;
static bool s_producer_pacing;
static bool s_present_trace_enabled;
static HostDisplayPresentTrace s_present_trace;
static HostDisplayYieldTrace s_yield_trace;
static HostFrameRefreshClock s_refresh_clock;
static HostDisplayPacingOptions CurrentPacingOptions(void);
static uint64_t PresentIntervalNs(HostDisplayPresentMode mode);

static bool FixedRefreshTimeline(void) {
  static int enabled = -1;
  if (enabled < 0) {
    const char *value = getenv("AR_FRAME_REFRESH_TIMELINE");
    enabled = !value || strcmp(value, "0");
  }
  return enabled != 0;
}

static uint64_t PreciseRefreshIntervalNs(uint64_t fallback_ns) {
  const uint64_t interval_ns = HostDisplayRefreshCache_IntervalNs(
      &s_display_refresh_cache, s_active_display_id);
  return interval_ns ? interval_ns : fallback_ns;
}

uint64_t HostDisplay_NativeFrameSampleTime(uint64_t now_ns) {
  if (HostDisplay_PacingSource() == 2)
    return s_present_deadline_ns > now_ns ? s_present_deadline_ns : now_ns;
  if (FixedRefreshTimeline() && g_settings.refresh_mode == kRefreshMode_Vsync &&
      s_refresh_clock.period_ns)
    return HostFrameRefreshClock_TimelineTime(s_refresh_clock, now_ns);
  return g_settings.refresh_mode == kRefreshMode_Vsync
      ? HostFrameRefreshClock_Next(s_refresh_clock, now_ns) : now_ns;
}

int HostDisplay_PacingSource(void) {
  const HostDisplayPacingOptions options = CurrentPacingOptions();
  if (s_vsync_guard.probing) return 3;
  if (HostDisplayPacing_GameIntervalNs(options, kHostDisplayEmulationFrameIntervalNs))
    return 2;
  return options.refresh_mode == kRefreshMode_Vsync && s_refresh_clock.period_ns ? 1 : 0;
}

void HostDisplay_EnablePresentTrace(bool enabled) {
  s_present_trace_enabled = enabled;
  s_present_trace = (HostDisplayPresentTrace){0};
  s_yield_trace = (HostDisplayYieldTrace){0};
  DioramaFrameGeneration_EnableWaitTrace(enabled);
  ArSdlRenderBackend_EnablePresentTrace(&g_render_device, enabled);
}

HostDisplayYieldTrace HostDisplay_EndPresentTrace(void) {
  const HostDisplayYieldTrace trace = s_yield_trace;
  HostDisplay_EnablePresentTrace(false);
  return trace;
}

HostDisplayPresentTrace HostDisplay_LastPresentTrace(void) {
  return s_present_trace;
}

uint64_t HostDisplay_NextPresentationDeadline(void) {
  return s_producer_pacing ? s_present_deadline_ns : 0;
}

void HostDisplay_SetProducerPacing(bool enabled) {
  const bool active = enabled && g_settings.refresh_mode != kRefreshMode_Vsync;
  if (active != s_producer_pacing) {
    s_present_deadline_ns = 0;
  }
  s_producer_pacing = active;
}

bool HostDisplay_CanPresentDuringProduction(void) {
  return HostFrameProducer_Enabled() &&
      s_retained_frame.valid &&
      s_retained_upload_complete && HostFramePacket_Supports(&s_retained_frame.slot) &&
      !RenderComparison_RequiresAuthenticFrame();
}

static void RetainFrame(const FrameSlot *slot, bool streamed) {
  ActionVoxel_Retain(slot->diorama_voxel);
  ActionVoxel_Release(s_retained_frame.slot.diorama_voxel);
  DioramaTerrainSource_Retain(slot->diorama_terrain);
  DioramaTerrainSource_Release(s_retained_frame.slot.diorama_terrain);
  s_retained_frame.slot = *slot;
  s_retained_frame.valid = true;
  s_retained_frame.streamed = streamed;
  s_retained_upload_complete = false;
  if (HostFrameProducer_Enabled() &&
      HostFramePacket_Supports(slot) && !RenderComparison_RequiresAuthenticFrame()) {
    /* PresentUpload has consumed every CPU source. Draw uses renderer-owned
     * textures, masks and motion endpoints plus the value-copied metadata.
     * Remove every borrowed source so a future draw-time pixel read cannot
     * quietly race scanout. No extra full-surface copy is needed. */
    FrameSlot *retained = &s_retained_frame.slot;
    memset(&retained->ppu_surfaces, 0, sizeof(retained->ppu_surfaces));
    memset(&retained->sim3d_output_surfaces, 0, sizeof(retained->sim3d_output_surfaces));
    retained->sim_inputs = NULL;
    retained->background_packet = NULL;
    retained->background_owner = NULL;
    retained->hud_icon.surface = (SrPpuSurfaceView){0};
    retained->diorama_skybox_surface = (SrPpuSurfaceView){0};
    retained->diorama_trunk_guard.pixels = NULL;
    memset(retained->diorama_voxel_guard.pixels, 0, sizeof(retained->diorama_voxel_guard.pixels));
    retained->voxel_sprite_atlas = (SrPpuSurfaceView){0};
    s_retained_upload_complete = true;
  }
}

static void ResolveVideoGeometry(bool apply_runtime_changes,
                                 bool resize_window);

/* Refresh only the presentation-owned camera portion of a retained SIM frame.
 * The captured game/PPU snapshot, timestamp, interpolation pair, textures, and
 * object metadata remain untouched. This lets a retained re-present show the
 * current mouse orbit rather than either drawing a stale pose or waiting for
 * the next emulation tick. */
static void RefreshRetainedSimCamera(FrameSlot *slot) {
  if (slot) Sim3DCamera_SetPresentationScene(&slot->sim);
  if (!slot || (slot->sim.view != kSimView_Enhanced &&
                slot->sim.view != kSimView_WorldNavigation)) return;
  Sim3DCameraPresentationState camera;
  Sim3DCamera_CapturePresentationState(&camera);
  slot->sim.projection_pitch_mrad = (int16_t)camera.pitch_mrad;
  slot->sim.projection_yaw_mrad = (int16_t)camera.yaw_mrad;
  slot->sim.projection_distance_x100 = (uint16_t)camera.distance_x100;
  slot->sim_camera.mode = camera.mode;
  slot->sim_camera.orbit_yaw = camera.orbit_yaw;
  slot->sim_camera.orbit_pitch = camera.orbit_pitch;
}

/* Action's camera is presentation-owned for the same reason as SIM's. Only
 * these host fields are refreshed: velocity lean, hit/landing impulses, and
 * every game/PPU field stay paired with the retained tick that captured them. */
static void RefreshDioramaCamera(FrameSlot *slot) {
  if (!slot || !slot->diorama_active) return;
  Diorama_CaptureCameraPresentationState(&slot->diorama_camera.controls);
}

double HostDisplay_FramesPerSecond(void) {
  return s_fps_measurement_active
      ? HostDisplayPacing_FramesPerSecond(&s_fps_counter)
      : 0.0;
}

static bool RunningUnderGamescope(void) {
  static bool initialized;
  static bool running_under_gamescope;
  if (!initialized) {
    initialized = true;
    const char *display = getenv("GAMESCOPE_WAYLAND_DISPLAY");
    running_under_gamescope = display && display[0];
    if (running_under_gamescope) {
      RuntimeLog_Printf("[display] gamescope detected — deferring frame pacing "
              "to the compositor (its refresh report is advisory)\n");
    }
  }
  return running_under_gamescope;
}

bool HostDisplay_WindowPointToOutput(int window_x, int window_y,
                                    int *output_x, int *output_y) {
  if (!g_window || !ArRenderDevice_IsReady(&g_render_device)) return false;

  int window_width = 0;
  int window_height = 0;
  int output_width = 0;
  int output_height = 0;
  SDL_GetWindowSize(g_window, &window_width, &window_height);
  if (!ArRenderDevice_GetOutputSize(
          &g_render_device, &output_width, &output_height) ||
      window_width <= 0 || window_height <= 0 ||
      output_width <= 0 || output_height <= 0)
    return false;

  /* SDL3 reports mouse coordinates relative to the window (SDL_events.h
   * documents the ORIGIN; it does not state the unit, so treating them as
   * window-client coordinates and rescaling is the conservative reading).
   * Convert to renderer-output pixels; this covers a high-DPI backing scale in
   * one direction and a reduced render resolution in the other.
   *
   * W4-5: the arithmetic lives in host_display_pacing.c so its edge behaviour is
   * unit-tested — round-to-nearest alone overshoots by one pixel on the final
   * row/column when the output is half the window or smaller. */
  if (output_x)
    *output_x = HostDisplayPacing_WindowAxisToOutput(
        window_x, window_width, output_width);
  if (output_y)
    *output_y = HostDisplayPacing_WindowAxisToOutput(
        window_y, window_height, output_height);
  return true;
}

static HostDisplayPacingOptions CurrentPacingOptions(void) {
  return (HostDisplayPacingOptions){
      .refresh_mode = (RefreshMode)g_settings.refresh_mode,
      .frame_limit_fps = g_settings.frame_limit_fps,
      .nominal_refresh_hz = HostDisplayStatus_NominalRefreshHz(),
      .compositor_managed = RunningUnderGamescope(),
      .vsync_active = HostDisplayStatus_VsyncActive(),
      .vsync_software_fallback =
          s_vsync_guard.software_fallback_active &&
          HostDisplayStatus_VsyncActive(),
  };
}

uint64_t HostDisplay_NativePlayoutIntervalNs(void) {
  const HostDisplayPacingOptions options = CurrentPacingOptions();
  if (options.refresh_mode == kRefreshMode_Limit && s_producer_pacing && !options.vsync_active)
    return HostDisplayPacing_FrameLimitIntervalNs(options);
  if (options.refresh_mode != kRefreshMode_Vsync || !options.vsync_active ||
      options.vsync_software_fallback || options.compositor_managed || !FixedRefreshTimeline())
    return 0;
  return s_refresh_clock.nominal_ns;
}

uint64_t HostDisplay_VsyncDrawTimeNs(uint64_t lead_ns) {
  if (g_settings.refresh_mode != kRefreshMode_Vsync || !HostDisplay_NativePlayoutIntervalNs())
    return 0;
  return HostFrameRefreshClock_DrawTime(s_refresh_clock, lead_ns);
}

/* Advance an absolute deadline so scheduler oversleep is absorbed by the
 * following interval instead of permanently lowering the achieved rate. */
static void ThrottlePresent(uint64_t interval_ns) {
  uint64_t now_ns = SDL_GetTicksNS();
  if (!interval_ns) {
    s_present_deadline_ns = now_ns;
    return;
  }
  if (s_present_deadline_ns == 0 ||
      now_ns > s_present_deadline_ns +
                   kDeadlineResyncIntervalCount * interval_ns) {
    s_present_deadline_ns = now_ns + interval_ns;
    return;
  }
  if (now_ns < s_present_deadline_ns) {
    SDL_DelayNS(s_present_deadline_ns - now_ns);
    now_ns = SDL_GetTicksNS();
  }
  s_present_deadline_ns += interval_ns;
  if (s_present_deadline_ns < now_ns)
    s_present_deadline_ns = now_ns + interval_ns;
}

static uint64_t PresentIntervalNs(HostDisplayPresentMode mode) {
  const HostDisplayPacingOptions options = CurrentPacingOptions();
  switch (mode) {
    case kHostDisplayPresent_None:
    case kHostDisplayPresent_HeadlessVideo:
      return 0;
    case kHostDisplayPresent_Menu:
    case kHostDisplayPresent_Loading:
      return HostDisplayPacing_UiIntervalNs(
          options, kHostDisplayEmulationFrameIntervalNs);
    case kHostDisplayPresent_Paused:
      return HostDisplayPacing_PausedIntervalNs(
          options, kHostDisplayEmulationFrameIntervalNs);
    case kHostDisplayPresent_GameTick:
    default:
      return HostDisplayPacing_GameIntervalNs(
          options, kHostDisplayEmulationFrameIntervalNs);
  }
}

/* The two frame-production paths must agree on what a completed present is.
 * In particular, a rejected backend present is neither an FPS sample nor a
 * reason for the outer loop to skip its anti-spin yield. Sampling is dormant
 * while the overlay is hidden, and restarts across cadence changes so the
 * first visible result cannot mix menu/paused/old-refresh timing. */
static bool ReportPresentFailure(void) {
  PerformanceMetrics_Add(kPerformanceCount_FailedPresents, 1);
  if (!s_present_failure_reported) {
    RuntimeLog_Printf("[display] frame present failed: %s\n",
            ArRenderDevice_LastError(&g_render_device));
    s_present_failure_reported = true;
  }
  return false;
}

static bool s_first_gameplay_after_loading;
static uint64_t s_first_gameplay_start_ns;

void HostDisplay_LoadingCompleted(void) {
  s_first_gameplay_after_loading = true;
  s_first_gameplay_start_ns = 0;
}

/* Only the Builder's optional close-on-launch handshake uses this path.
 * A loading frame counts. Do not require keyboard focus: the Builder
 * itself can still own it until it closes. */
static void NotifyBuilderWindowPresented(void) {
  static bool finished;
  if (finished) return;
  const char *path = SDL_getenv("AR_WINDOW_READY_PATH");
  if (!path || !*path) {
    finished = true;
    return;
  }
  if (!g_window) return;
  SDL_WindowFlags flags = SDL_GetWindowFlags(g_window);
  int width, height;
  if ((flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) ||
      !SDL_GetWindowSizeInPixels(g_window, &width, &height) || width <= 0 || height <= 0)
    return;
  finished = true;
  if (!SDL_SaveFile(path, "1", 1))
    RuntimeLog_Printf("[window] Builder notification failed: %s\n", SDL_GetError());
}

static bool PresentCompositedFrame(HostDisplayPresentMode mode,
    const FrameSlot *source, bool streamed, bool interpolation) {
  if (mode == kHostDisplayPresent_Loading && PerformanceMetrics_Enabled()) {
    PerformanceContext context = {
      .scene = kPerformanceScene_Loading, .host_mode = 4,
      .refresh_mode = g_settings.refresh_mode,
      .vsync = HostDisplayStatus_VsyncActive(),
      .pacing_source = HostDisplay_PacingSource(),
    };
    (void)ArRenderDevice_GetOutputSize(&g_render_device, &context.width, &context.height);
    PerformanceMetrics_SetContext(&context);
  }
  const PerformanceScope pacing = PerformanceMetrics_Begin(kPerformance_Pacing);
  if (!s_producer_pacing)
    ThrottlePresent(s_vsync_guard.probing ? 0 : PresentIntervalNs(mode));
  PerformanceMetrics_End(pacing);
  const PerformanceScope swap = PerformanceMetrics_Begin(kPerformance_Swap);
  const bool resumed_gameplay =
      s_first_gameplay_after_loading && mode == kHostDisplayPresent_GameTick;
  const uint64_t swap_start_ns = resumed_gameplay ? SDL_GetTicksNS() : 0;
  if (s_present_trace_enabled) s_present_trace.submit_start_ns = SDL_GetTicksNS();
  const bool swapped = ArRenderDevice_Present(&g_render_device);
  PerformanceMetrics_End(swap);
  if (!swapped) return ReportPresentFailure();
  NotifyBuilderWindowPresented();
  s_present_failure_reported = false;

  const uint64_t completed_at_ns = SDL_GetTicksNS();
  FrameTrace *input_trace = source ? FrameTrace_InputLatency() : NULL;
  if (input_trace) {
    const FrameInputLatencyRow row = {
      .kind = streamed ? kFrameInputLatency_StreamPresent : kFrameInputLatency_SynchronousPresent,
      .time_ns = completed_at_ns, .tick = source->source_tick, .interpolation = interpolation,
      .map_group = source->diorama_map_group, .map_number = source->diorama_map_number,
    };
    FrameTrace_Record(input_trace, &row, sizeof(row));
  }
  if (resumed_gameplay) {
    s_first_gameplay_after_loading = false;
    const uint64_t started = s_first_gameplay_start_ns ? s_first_gameplay_start_ns : swap_start_ns;
    RuntimeLog_Printf("[display-loading] first-gameplay-present-ns=%" PRIu64
        " frame-ms=%.2f swap-ms=%.2f\n", completed_at_ns,
        (double)(completed_at_ns - started) / 1e6,
        (double)(completed_at_ns - swap_start_ns) / 1e6);
  }
  PerformanceMetrics_PresentCompleted(completed_at_ns);
  const HostDisplayPacingOptions options = CurrentPacingOptions();
  const uint64_t nominal_ns = options.refresh_mode == kRefreshMode_Vsync && options.vsync_active &&
          !options.vsync_software_fallback && options.nominal_refresh_hz > 0
          ? kNanosecondsPerSecond / options.nominal_refresh_hz : 0;
  if (FixedRefreshTimeline())
    HostFrameRefreshClock_Advance(&s_refresh_clock, completed_at_ns,
        nominal_ns ? PreciseRefreshIntervalNs(nominal_ns) : 0);
  else HostFrameRefreshClock_Observe(&s_refresh_clock, completed_at_ns, nominal_ns);
  const bool was_fallback = s_vsync_guard.software_fallback_active;
  if (HostDisplayPacing_RecordVsyncPresent(
          &s_vsync_guard,
          options.refresh_mode == kRefreshMode_Vsync &&
              options.vsync_active,
          options.nominal_refresh_hz, completed_at_ns)) {
    if (options.nominal_refresh_hz > 0) {
      RuntimeLog_Printf("[display] renderer Vsync is not pacing completed presents; "
              "using a %d Hz software safety cadence\n",
              options.nominal_refresh_hz);
    } else {
      RuntimeLog_Printf("[display] renderer Vsync is not pacing completed presents; "
              "using the native-rate software safety cadence\n");
    }
  }
  if (was_fallback && !s_vsync_guard.software_fallback_active) {
    s_present_deadline_ns = 0;
    RuntimeLog_Printf("[display] renderer Vsync pacing recovered after bounded probe\n");
  }

  if (!g_settings.show_fps) {
    if (s_fps_measurement_active) {
      HostDisplayPacing_ResetFpsCounter(&s_fps_counter);
      s_fps_measurement_active = false;
    }
    return true;
  }

  if (!s_fps_measurement_active ||
      s_fps_refresh_mode != g_settings.refresh_mode ||
      s_fps_present_mode != mode) {
    HostDisplayPacing_ResetFpsCounter(&s_fps_counter);
    s_fps_measurement_active = true;
    s_fps_refresh_mode = g_settings.refresh_mode;
    s_fps_present_mode = mode;
  }
  HostDisplayPacing_RecordPresent(&s_fps_counter, completed_at_ns);
  return true;
}

bool HostDisplay_PresentCompositedFrame(HostDisplayPresentMode mode) {
  return PresentCompositedFrame(mode, NULL, false, false);
}

void HostDisplay_SetWidescreenRuntimeAllowed(bool allowed) {
  s_widescreen_runtime_allowed = allowed;
}

static int WindowScaleInPoints(int scale) {
  const float density = Settings_HostPixelDensity();
  if (density <= 1.0f) return scale;
  const int points = (int)((float)scale / density + 0.5f);
  return points > 0 ? points : 1;
}

void HostDisplay_CalculateWindowSize(int scale, int *width, int *height) {
  const int window_height = g_snes_height * scale;
  int window_width = Settings_VisibleWidth() * scale;

  if (g_settings.display_mode == kDisplayMode_43) {
    if (g_active_pixel_aspect == kPixelAspect_Crt43)
      window_width = (window_height * 4 + 1) / 3;
  } else if (g_ws_active && s_active_aspect_x && s_active_aspect_y &&
             g_active_pixel_aspect == kPixelAspect_Crt43) {
    window_width =
        (window_height * s_active_aspect_x + s_active_aspect_y / 2) /
        s_active_aspect_y;
  }

  if (width) *width = window_width;
  if (height) *height = window_height;
}

bool HostDisplay_ResolvePresetWindowSize(uint32_t display, float pixel_density,
                                         int *width, int *height) {
  const int pixels = ArPresentationLayout_RenderHeight(g_settings.render_resolution);
  if (!pixels || g_settings.window_mode != kWindowMode_Windowed) return false;
  const bool automatic = DisplayGeometry_UsesAutoCanvas(g_settings.extended_aspect);
  int aspect_x = Settings_ExtendedAspectX(), aspect_y = Settings_ExtendedAspectY();
  if (automatic && g_window) {
    SDL_GetWindowSize(g_window, &aspect_x, &aspect_y);
  }
  if (aspect_x <= 0 || aspect_y <= 0) {
    aspect_x = automatic ? 16 : 4;
    aspect_y = automatic ? 9 : 3;
  }
  const float density = pixel_density > 0.0f ? pixel_density : 1.0f;
  const int pixel_width = (int)(((int64_t)pixels * aspect_x + aspect_y / 2) / aspect_y);
  int w = (int)(pixel_width / density + 0.5f), h = (int)(pixels / density + 0.5f);
  SDL_Rect usable;
  if (SDL_GetDisplayUsableBounds(display, &usable) && (w > usable.w || h > usable.h)) {
    const ArRenderRectI fit = ArPresentationLayout_ResolveViewport(
        usable.w, usable.h, false, false, aspect_x, aspect_y);
    w = fit.w;
    h = fit.h;
  }
  *width = w > 0 ? w : 1;
  *height = h > 0 ? h : 1;
  return true;
}

void HostDisplay_RecomputeLogicalPresentation(void) {
  if (!g_window || !ArRenderDevice_IsReady(&g_render_device)) return;
  /* Drawable pixels, not window points or the desktop mode. The apply path
   * never changes the window size. It runs at boot and on both resize events. */
  if (g_settings.extended_aspect == kScreenAspect_Auto ||
      g_settings.extended_aspect == kScreenAspect_Stretch)
    ResolveVideoGeometry(true, false);
  ArSdlPresentationDevice_ApplyLogical(
      &g_render_device, Settings_IgnoreAspectRatio(),
      g_active_pixel_aspect == kPixelAspect_Crt43,
      Settings_VisibleWidth(), g_snes_height);
}

void HostDisplay_ApplyWindowScale(void) {
  if (!g_window || !ArRenderDevice_IsReady(&g_render_device)) return;
  const int configured_scale =
      g_settings.window_scale ? g_settings.window_scale : 3;
  const int point_scale = WindowScaleInPoints(configured_scale);
  int window_width;
  int window_height;
  HostDisplay_CalculateWindowSize(
      point_scale, &window_width, &window_height);

  const bool preset = HostDisplay_ResolvePresetWindowSize(
      SDL_GetDisplayForWindow(g_window), Settings_HostPixelDensity(),
      &window_width, &window_height);
  HostDisplay_RecomputeLogicalPresentation();
  if (preset || (g_settings.window_mode == kWindowMode_Windowed &&
                 !DisplayGeometry_UsesAutoCanvas(g_settings.extended_aspect)))
    SDL_SetWindowSize(g_window, window_width, window_height);
}

void HostDisplay_ResolveVideoGeometry(bool apply_runtime_changes) {
  ResolveVideoGeometry(apply_runtime_changes, true);
}

static void ResolveVideoGeometry(bool apply_runtime_changes,
                                 bool resize_window) {
  const int previous_display_mode = g_settings.display_mode;
  const int previous_extra = g_ws_extra;
  const int previous_display_extra = g_ws_display_extra;
  const int previous_rows =
      g_actraiser_display_geometry->auto_vertical_budget;
  const int previous_par = g_active_pixel_aspect;
  g_active_pixel_aspect = g_settings.pixel_aspect;

  int width = 0, height = 0;
  const bool have_output = ArRenderDevice_GetOutputSize(&g_render_device, &width, &height);
  if (have_output) {
    ArRenderRectI chrome;
    DisplayGeometry_SetOutputSize(width, height,
        ArSdlRenderBackend_ChromeRect(&g_render_device, &chrome));
  }
  s_active_aspect_x = Settings_ExtendedAspectX();
  s_active_aspect_y = Settings_ExtendedAspectY();
  const bool automatic = DisplayGeometry_UsesAutoCanvas(g_settings.extended_aspect);
  int extra_rows = 0;
  int extra_columns = 0;
  if (automatic && s_widescreen_runtime_allowed) {
    ActRaiserAutoCanvas canvas;
    if (have_output &&
        DisplayGeometry_ResolveAutoCanvas(
            width, height, g_active_pixel_aspect == kPixelAspect_Crt43,
            &canvas)) {
      extra_columns = canvas.extra_columns;
      extra_rows = canvas.extra_rows;
    } else {
      /* A minimized/unready drawable does not destroy the last valid budget. */
      extra_columns = previous_display_extra;
      extra_rows = previous_rows;
    }
  } else {
    const ActRaiserDisplayGeometry geometry = DisplayGeometry_CalculateHorizontal(
        g_snes_height, s_widescreen_runtime_allowed ? s_active_aspect_x : 0,
        s_active_aspect_y, g_active_pixel_aspect == kPixelAspect_Crt43,
        false);
    extra_columns = geometry.display_extra;
  }

  /* Diorama's perspective sees past the displayed columns at every ratio,
   * 4:3 included, so it always captures the full stream budget. */
  const int display_extra = extra_columns;
  if (g_settings.diorama_mode && s_widescreen_runtime_allowed)
    extra_columns = kActRaiserWidescreenExtraMax;

  DisplayGeometry_SetAutoVerticalBudget(extra_rows);
  DisplayGeometry_SetHorizontal(extra_columns, display_extra);
  g_snes_width =
      kActRaiserAuthenticWidth + 2 * extra_columns;

  if (!resize_window && previous_extra == extra_columns &&
      previous_display_extra == display_extra && previous_rows == extra_rows &&
      previous_par == g_active_pixel_aspect)
    return;

  if (apply_runtime_changes) {
    /* Aspect/PAR changes alter the framebuffer budget, not the selected HLE
     * correction profile. */
    /* A drawable resize changes capture budgets, not persisted profiles. */
    if (resize_window)
      Settings_ReconcileDisplayModeAfterGeometryChange(previous_display_mode);
    memset(g_pixels, 0, sizeof(g_pixels));
    memset(g_authentic_pixels, 0, sizeof(g_authentic_pixels));
    memset(g_hud_bg_pixels, 0, sizeof(g_hud_bg_pixels));
    memset(g_hud_obj_pixels, 0, sizeof(g_hud_obj_pixels));
    HostPpuOutput_Rebind();
    if (resize_window && (!automatic || g_settings.render_resolution))
      HostDisplay_ApplyWindowScale();
    HostDisplay_InvalidatePresentHistory();
  }

  RuntimeLog_Printf("[video-geometry] %s %s -> %d extra columns/side "
          "(render width %d, requested canvas %dx%d)\n",
          automatic ? "Auto" : s_active_aspect_x
              ? (s_active_aspect_y == 9 ? "16:9" : "16:10")
              : "4:3",
          g_active_pixel_aspect == kPixelAspect_Crt43
              ? "4:3-PAR"
              : "square-PAR",
          g_ws_extra,
          g_snes_width,
          kActRaiserAuthenticWidth + 2 * display_extra,
          kActRaiserAuthenticHeight + 2 * extra_rows);
}

static int DisplayModeRefreshHz(const SDL_DisplayMode *mode) {
  if (!mode) return 0;
  if (mode->refresh_rate_numerator > 0 &&
      mode->refresh_rate_denominator > 0) {
    const uint64_t numerator = (uint64_t)mode->refresh_rate_numerator;
    const uint64_t denominator =
        (uint64_t)mode->refresh_rate_denominator;
    return (int)((numerator + denominator / 2u) / denominator);
  }
  return mode->refresh_rate > 0.0f
      ? (int)(mode->refresh_rate + 0.5f)
      : 0;
}

#ifndef __ANDROID__
static bool SameFullscreenMode(const SDL_DisplayMode *a, const SDL_DisplayMode *b) {
  return a == b || (a && b && a->displayID == b->displayID &&
      a->format == b->format && a->w == b->w && a->h == b->h &&
      a->pixel_density == b->pixel_density && a->refresh_rate == b->refresh_rate &&
      a->refresh_rate_numerator == b->refresh_rate_numerator &&
      a->refresh_rate_denominator == b->refresh_rate_denominator);
}

static void UpdateDesktopVsyncModes(SDL_DisplayID display_id, bool apply_mode) {
  if (g_settings.window_mode != kWindowMode_Exclusive || !display_id) {
    Settings_SetVsyncRefreshRates(NULL, 0);
    return;
  }
  const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode(display_id);
  const SDL_DisplayMode *selected = desktop;
  const char *driver = SDL_GetCurrentVideoDriver();
  SDL_DisplayMode **modes = NULL;
  int rates[kVsyncRefreshHzMax] = {0};

  /* Wayland emulates exclusive modes. Gamescope owns output mode selection. */
  if (desktop && driver && strcmp(driver, "wayland") != 0 && !RunningUnderGamescope()) {
    const int requested = g_settings.refresh_mode == kRefreshMode_Vsync
        ? g_settings.vsync_refresh_hz : 0;
    const int desktop_hz = DisplayModeRefreshHz(desktop);
    if (desktop_hz > 0 && desktop_hz <= kVsyncRefreshHzMax)
      rates[desktop_hz - 1] = desktop_hz;
    int count = 0;
    modes = SDL_GetFullscreenDisplayModes(display_id, &count);
    double best_difference = 1.0;
    for (int i = 0; modes && i < count; ++i) {
      const SDL_DisplayMode *mode = modes[i];
      if (mode->w != desktop->w || mode->h != desktop->h ||
          mode->pixel_density != desktop->pixel_density || mode->format != desktop->format)
        continue;
      const int hz = DisplayModeRefreshHz(mode);
      if (hz <= 0 || hz > kVsyncRefreshHzMax) continue;
      rates[hz - 1] = hz;
      if (hz == requested) {
        const double refresh_rate = mode->refresh_rate_numerator > 0 &&
            mode->refresh_rate_denominator > 0
            ? (double)mode->refresh_rate_numerator / mode->refresh_rate_denominator
            : mode->refresh_rate;
        const double difference = SDL_fabs(refresh_rate - hz);
        if (difference < best_difference) {
          best_difference = difference;
          selected = mode;
        }
      }
    }
  }
  Settings_SetVsyncRefreshRates(rates, SDL_arraysize(rates));

  if (apply_mode && !SameFullscreenMode(selected, SDL_GetWindowFullscreenMode(g_window)) &&
      !SDL_SetWindowFullscreenMode(g_window, selected)) {
    RuntimeLog_Printf("[display] fullscreen mode request rejected: %s\n", SDL_GetError());
    if (selected == desktop || !SDL_SetWindowFullscreenMode(g_window, desktop))
      SDL_SetWindowFullscreenMode(g_window, NULL);
  }
  SDL_free(modes);
}
#endif

void HostDisplay_ApplyWindowMode(void) {
  if (!g_window) return;
  switch (g_settings.window_mode) {
    case kWindowMode_Windowed:
      SDL_SetWindowFullscreen(g_window, false);
      break;
    case kWindowMode_Exclusive: {
      const SDL_DisplayID display = SDL_GetDisplayForWindow(g_window);
#ifdef __ANDROID__
      SDL_SetWindowFullscreenMode(g_window, SDL_GetDesktopDisplayMode(display));
#else
      UpdateDesktopVsyncModes(display, true);
#endif
      SDL_SetWindowFullscreen(g_window, true);
      break;
    }
    case kWindowMode_Borderless:
    default:
      SDL_SetWindowFullscreenMode(g_window, NULL);
      SDL_SetWindowFullscreen(g_window, true);
      break;
  }
}

static void QueryDisplayRefreshRate(SDL_DisplayID display_id) {
  if (!display_id) return;
#ifdef __ANDROID__
  if (display_id == s_active_display_id) {
    int rates[64];
    size_t count = 0;
    const int millihz = AndroidPlatform_GetDisplayRefreshRates(
        rates, SDL_arraysize(rates), &count);
    Settings_SetVsyncRefreshRates(rates, count);
    if (millihz > 0) {
      HostDisplayRefreshCache_RememberMillihertz(
          &s_display_refresh_cache, display_id, millihz);
      return;
    }
  }
#endif
  const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(display_id);
  int refresh_hz = DisplayModeRefreshHz(mode);
  if (refresh_hz <= 0) {
    mode = SDL_GetDesktopDisplayMode(display_id);
    refresh_hz = DisplayModeRefreshHz(mode);
  }
  if (refresh_hz <= 0) return;
  const uint64_t interval_ns =
      mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0
      ? (kNanosecondsPerSecond * (uint64_t)mode->refresh_rate_denominator +
          mode->refresh_rate_numerator / 2) / mode->refresh_rate_numerator
      : (uint64_t)((double)kNanosecondsPerSecond / mode->refresh_rate + 0.5);
  HostDisplayRefreshCache_Remember(
      &s_display_refresh_cache, display_id, refresh_hz, interval_ns);
}

/* Select the window's session-stable display ID and publish its last valid
 * nominal rate. A failed/unspecified query never destroys a cached value.
 * `force_query` is reserved for boot and actual display-mode events; ordinary
 * mode transitions reuse the per-display cache. */
static void UpdateRefreshRate(bool force_query) {
  if (!g_window) {
    s_active_display_id = 0;
    Settings_SetVsyncRefreshRates(NULL, 0);
    HostDisplayStatus_SetNominalRefreshHz(0);
    return;
  }
  const SDL_DisplayID display_id = SDL_GetDisplayForWindow(g_window);
  if (!display_id) return;  /* Transient SDL failure: preserve known state. */

#ifndef __ANDROID__
  const bool display_changed = display_id != s_active_display_id;
  if (force_query || display_changed) UpdateDesktopVsyncModes(display_id, false);
#endif
  s_active_display_id = display_id;
  int refresh_hz = HostDisplayRefreshCache_Get(
      &s_display_refresh_cache, display_id);
  if (force_query || refresh_hz <= 0) QueryDisplayRefreshRate(display_id);
  refresh_hz = HostDisplayRefreshCache_Get(
      &s_display_refresh_cache, display_id);
  HostDisplayStatus_SetNominalRefreshHz(refresh_hz);
}

static void UpdatePixelDensity(void) {
  if (!g_window) {
    Settings_SetHostPixelDensity(1.0f);
    return;
  }
  const float density = SDL_GetWindowPixelDensity(g_window);
  Settings_SetHostPixelDensity(density > 0.0f ? density : 1.0f);
}

void HostDisplay_UpdateProperties(void) {
  HostDisplay_ResetVsyncPacing();
  UpdateRefreshRate(true);
  UpdatePixelDensity();
}

void HostDisplay_WindowDisplayChanged(void) {
  HostDisplay_ResetVsyncPacing();
#ifndef __ANDROID__
  const SDL_DisplayID previous = s_active_display_id;
#endif
  UpdateRefreshRate(false);
#ifndef __ANDROID__
  if (s_active_display_id != previous && g_window &&
      (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN))
    UpdateDesktopVsyncModes(s_active_display_id, true);
#endif
  UpdatePixelDensity();
}

void HostDisplay_WindowDisplayScaleChanged(void) {
  UpdatePixelDensity();
}

void HostDisplay_DisplayModeChanged(uint32_t display_id) {
  const SDL_DisplayID id = (SDL_DisplayID)display_id;
  QueryDisplayRefreshRate(id);
  if (id == s_active_display_id) {
#ifndef __ANDROID__
    UpdateDesktopVsyncModes(id, false);
#endif
    HostDisplay_ResetVsyncPacing();
    HostDisplayStatus_SetNominalRefreshHz(
        HostDisplayRefreshCache_Get(&s_display_refresh_cache, id));
    UpdatePixelDensity();
  }
}

#ifdef __ANDROID__
void HostDisplay_AndroidRefreshRateChanged(void) {
  if (!g_window) return;
  const uint64_t previous = HostDisplayRefreshCache_IntervalNs(
      &s_display_refresh_cache, s_active_display_id);
  UpdateRefreshRate(true);
  if (previous != HostDisplayRefreshCache_IntervalNs(
          &s_display_refresh_cache, s_active_display_id))
    HostDisplay_ResetVsyncPacing();
}
#endif

void HostDisplay_DisplayRemoved(uint32_t display_id) {
  const SDL_DisplayID id = (SDL_DisplayID)display_id;
  HostDisplayRefreshCache_Forget(&s_display_refresh_cache, id);
  if (id != s_active_display_id) return;
  HostDisplay_ResetVsyncPacing();
  s_active_display_id = 0;
  Settings_SetVsyncRefreshRates(NULL, 0);
  HostDisplayStatus_SetNominalRefreshHz(0);
  /* SDL may already have reassigned the window to another connected display.
   * Select its cached value immediately if so; its window-change event remains
   * the authoritative follow-up. */
  UpdateRefreshRate(false);
  UpdatePixelDensity();
}

static void SetRenderVsync(int requested) {
  HostDisplay_ResetVsyncPacing();
  if (!ArRenderDevice_IsReady(&g_render_device)) return;
  bool active = false;
  if (!ArSdlRenderBackend_SetVSync(
          &g_render_device, requested, &active)) {
    RuntimeLog_Printf("[display] vsync request %d rejected: %s\n",
            requested, SDL_GetError());
  }
  HostDisplayStatus_SetVsyncActive(active);
}

static void ApplyFramesInFlight(RefreshMode mode) {
  if (!ArRenderDevice_IsReady(&g_render_device)) return;
  const uint32_t requested = HostDisplayPacing_AllowedFramesInFlight(
      mode, g_settings.gpu_frames_in_flight);
  bool changed = false;
  if (!ArSdlRenderBackend_SetAllowedFramesInFlight(
          &g_render_device, requested, &changed)) {
    RuntimeLog_Printf("[display] SDL_SetGPUAllowedFramesInFlight(%" PRIu32
            ") rejected: %s\n",
            requested, SDL_GetError());
    return;
  }
  if (!changed) return;
  RuntimeLog_Printf("[display] GPU frames in flight: %" PRIu32 "\n",
          requested);
}

void HostDisplay_ApplyRefreshVsync(void) {
  const RefreshMode mode = (RefreshMode)g_settings.refresh_mode;
#ifdef __ANDROID__
  AndroidPlatform_SetDisplayRefreshRate(
      mode == kRefreshMode_Vsync ? g_settings.vsync_refresh_hz : 0);
#else
  if (g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN))
    UpdateDesktopVsyncModes(SDL_GetDisplayForWindow(g_window), true);
#endif
  SetRenderVsync(mode == kRefreshMode_Vsync ? 1 : 0);
  ApplyFramesInFlight(mode);
}

void HostDisplay_DisableVsync(void) {
  SetRenderVsync(0);
  ApplyFramesInFlight(kRefreshMode_Unlimited);
}

void HostDisplay_ResetVsyncPacing(void) {
  HostDisplayPacing_ResetVsyncGuard(&s_vsync_guard);
  s_refresh_clock = (HostFrameRefreshClock){0};
  s_present_deadline_ns = 0;
  s_draw_estimate_ns = 2000000;
}

uint64_t HostDisplay_CatchupCapNs(uint64_t emulation_frame_interval_ns,
                                  int maximum_catchup_frames) {
  return HostDisplayPacing_CatchupCapNs(
      CurrentPacingOptions(),
      emulation_frame_interval_ns,
      maximum_catchup_frames);
}

void HostDisplay_InvalidatePresentHistory(void) {
  HostDisplayReseed_Invalidate(&s_camera_reseed);
  ActionVoxel_Release(s_retained_frame.slot.diorama_voxel);
  s_retained_frame.slot.diorama_voxel = NULL;
  DioramaTerrainSource_Release(s_retained_frame.slot.diorama_terrain);
  s_retained_frame.slot.diorama_terrain = NULL;
  s_retained_frame.valid = false;
  DioramaFrameGeneration_InvalidateHistory();
}

uint64_t HostDisplay_BeginVoxelCameraReset(void) {
  return HostDisplayReseed_Begin(&s_camera_reseed,
      g_settings.diorama_mode == kAction3D_Voxel &&
      s_retained_frame.slot.diorama_active &&
      s_retained_frame.slot.diorama_voxel_mode &&
      HostDisplay_CanPresentDuringProduction());
}

void HostDisplay_EndVoxelCameraReset(uint64_t token) {
  HostDisplayReseed_End(&s_camera_reseed, token,
      g_settings.diorama_mode == kAction3D_Voxel && !s_retained_frame.valid);
}

bool HostDisplay_TakeVoxelCameraReseed(bool owner_eligible) {
  return HostDisplayReseed_Take(&s_camera_reseed, owner_eligible &&
      g_settings.diorama_mode == kAction3D_Voxel && !s_retained_frame.valid);
}

static void ReportPresentPerformance(uint64_t render_start_ms,
                                     uint64_t vsync_start_ms) {
  const uint64_t now_ms = SDL_GetTicks();
  const uint64_t render_ms = vsync_start_ms - render_start_ms;
  const uint64_t vsync_ms = now_ms - vsync_start_ms;
  static uint64_t window_start_ms;
  static uint64_t render_sum_ms;
  static uint64_t render_max_ms;
  static uint64_t vsync_sum_ms;
  static uint64_t vsync_max_ms;
  static int window_frame_count;

  render_sum_ms += render_ms;
  if (render_ms > render_max_ms) render_max_ms = render_ms;
  vsync_sum_ms += vsync_ms;
  if (vsync_ms > vsync_max_ms) vsync_max_ms = vsync_ms;
  window_frame_count++;
  if (!window_start_ms) window_start_ms = now_ms;
  if (now_ms - window_start_ms < kPerformanceReportIntervalMs) return;

  RuntimeLog_Printf("[present-perf] frames=%d present-ms avg=%.1f max=%" PRIu64 " "
          "vsync-wait avg=%.1f max=%" PRIu64 " (no present thread)\n",
          window_frame_count,
          (double)render_sum_ms / window_frame_count,
          render_max_ms,
          (double)vsync_sum_ms / window_frame_count,
          vsync_max_ms);
  window_start_ms = now_ms;
  render_sum_ms = 0;
  render_max_ms = 0;
  vsync_sum_ms = 0;
  vsync_max_ms = 0;
  window_frame_count = 0;
}

static bool PresentPerformanceEnabled(void) {
  static int enabled = -1;
  if (enabled < 0) enabled = DiagnosticOptionEnabled("AR_PERF");
  return enabled != 0;
}

static void PerformanceContextForFrame(const FrameSlot *slot, HostDisplayPresentMode mode) {
  if (!PerformanceMetrics_Enabled()) return;
  PerformanceContext context = {
    .scene = slot->diorama_active ? kPerformanceScene_Action : kPerformanceScene_Native,
    .host_mode = mode == kHostDisplayPresent_Menu ? 2 : mode == kHostDisplayPresent_Paused ? 1 : 0,
    .map_group = slot->diorama_map_group, .map_number = slot->diorama_map_number,
    .refresh_mode = g_settings.refresh_mode,
    .limit_fps = g_settings.refresh_mode == kRefreshMode_Limit ? g_settings.frame_limit_fps : 0,
    .vsync = HostDisplayStatus_VsyncActive(),
    .pacing_source = HostDisplay_PacingSource(),
  };
  const PresentationViewDecision view = PresentationView_Resolve(
      slot, RenderComparison_PresentView());
  context.scene = view.scene;
  if (RenderComparison_PresentView() != kRenderComparison_Enhanced) context.host_mode = 3;
  (void)ArRenderDevice_GetOutputSize(&g_render_device, &context.width, &context.height);
  PerformanceMetrics_SetContext(&context);
  if (view.unexpected_native)
    PerformanceMetrics_Add(kPerformanceCount_Fallbacks, 1);
}

bool HostDisplay_SubmitFrame(HostDisplayPresentMode mode, float alpha,
                             const SimFrameData *annotated_sim) {
  if (mode == kHostDisplayPresent_None ||
      !ArRenderDevice_IsReady(&g_render_device) ||
      !ArRenderTexture_IsValid(g_texture))
    return false;

  if (s_first_gameplay_after_loading && mode == kHostDisplayPresent_GameTick)
    s_first_gameplay_start_ns = SDL_GetTicksNS();
  const bool performance_enabled = PresentPerformanceEnabled();

  const bool game_tick = mode == kHostDisplayPresent_GameTick ||
                         mode == kHostDisplayPresent_HeadlessVideo;
  const bool camera_reseed = mode == kHostDisplayPresent_CameraReseed;
  FrameSlot slot;
  PerformanceScope pipeline = PerformanceMetrics_Begin(kPerformance_Capture);
  FrameSlot_Capture(&slot, annotated_sim);
  /* The owner has redrawn the same native state after a settings reset. A
   * changed native counter is a failed reseed, not a replacement endpoint. */
  if (camera_reseed && (slot.capture_ticks || !slot.diorama_active ||
                        !slot.diorama_voxel_mode)) {
    PerformanceMetrics_End(pipeline);
    return false;
  }
  RefreshDioramaCamera(&slot);
  RefreshRetainedSimCamera(&slot);
  PerformanceMetrics_End(pipeline);
  PerformanceContextForFrame(&slot, mode);
  const uint64_t render_start_ms =
      performance_enabled ? SDL_GetTicks() : 0;
  pipeline = PerformanceMetrics_Begin(kPerformance_Upload);
  PresentUpload(&slot);
  PerformanceMetrics_End(pipeline);

  if (game_tick || camera_reseed) {
    RetainFrame(&slot, false);
  }
  pipeline = PerformanceMetrics_Begin(kPerformance_Presentation);
  PresentFrame(&slot,
               game_tick ? alpha : kPresentationFrameGenerationPhaseNone,
               HostDisplay_FramesPerSecond());
  PerformanceMetrics_End(pipeline);

  DevAutomation_CaptureScheduledScreenshot(&slot);

  const uint64_t vsync_start_ms =
      performance_enabled ? SDL_GetTicks() : 0;
  const bool presented = PresentCompositedFrame(
      camera_reseed ? kHostDisplayPresent_GameTick : mode,
      game_tick || camera_reseed ? &slot : NULL, false,
      game_tick && slot.diorama_active && slot.interp_setting_enabled && alpha >= 0.0f);
  if (presented && game_tick) s_tick_present_count++;
  if (presented && camera_reseed) s_represent_count++;
  if (presented && performance_enabled)
    ReportPresentPerformance(render_start_ms, vsync_start_ms);
  return presented;
}

static bool StagePreparedFrame(const FrameSlot *slot) {
  PerformanceContextForFrame(slot, kHostDisplayPresent_GameTick);
  const PerformanceScope upload = PerformanceMetrics_Begin(kPerformance_Upload);
  static int trace_staging = -1;
  if (trace_staging < 0) trace_staging = DiagnosticOptionEnabled("AR_TRACE_FRAME_STAGING");
  const uint64_t start = trace_staging ? SDL_GetTicksNS() : 0;
  PresentUpload(slot);
  const uint64_t uploaded = trace_staging ? SDL_GetTicksNS() : 0;
  RetainFrame(slot, true);
  const uint64_t retained = trace_staging ? SDL_GetTicksNS() : 0;
  PresentActionEffects_PrepareSourcePackets(&s_retained_frame.slot, slot);
  if (trace_staging && slot->diorama_voxel_mode && slot->diorama_active)
    RuntimeLog_Printf("[frame-staging] start=%" PRIu64 " upload=%" PRIu64
        " retain=%" PRIu64 " effects=%" PRIu64 "\n", start,
        uploaded - start, retained - uploaded, SDL_GetTicksNS() - retained);
  PerformanceMetrics_End(upload);
  return s_retained_frame.valid;
}

bool HostDisplay_StageOwnedFrame(const FrameSlot *slot) {
  if (!slot || !ArRenderDevice_IsReady(&g_render_device) ||
      !ArRenderTexture_IsValid(g_texture)) return false;
  if (!slot->sim_inputs) return StagePreparedFrame(slot);
  FrameSlot prepared = *slot;
  SimFrameCapture_PrepareOwned(&prepared.sim, prepared.sim_inputs);
  RefreshRetainedSimCamera(&prepared);
  return StagePreparedFrame(&prepared);
}

bool HostDisplay_TryRepresentFrame(float alpha,
                                   bool diorama_frame_active,
                                   bool interpolation_enabled,
                                   bool redraw_pending) {
  if (s_present_trace_enabled)
    s_present_trace = (HostDisplayPresentTrace){0};
  const bool use_interpolation =
      diorama_frame_active && interpolation_enabled;
  if (!s_retained_frame.valid ||
      !ArRenderDevice_IsReady(&g_render_device) ||
      !ArRenderTexture_IsValid(g_texture) ||
      !HostDisplayPacing_ShouldRepresentFrame(
          (RefreshMode)g_settings.refresh_mode, redraw_pending)) {
    return false;
  }

  uint64_t draw_deadline = 0;
  const uint64_t interval = s_producer_pacing
      ? PresentIntervalNs(kHostDisplayPresent_GameTick) : 0;
  if (s_producer_pacing) {
    const uint64_t now = SDL_GetTicksNS();
    if (s_present_trace_enabled) s_present_trace.deadline_ns = s_present_deadline_ns;
    const uint64_t lead = HostDisplayPacing_DrawLeadNs(s_draw_estimate_ns, interval);
    if (interval && s_present_deadline_ns > now && s_present_deadline_ns - now > lead)
      return false;
    if (!s_present_deadline_ns || !interval ||
        now > s_present_deadline_ns + kDeadlineResyncIntervalCount * interval)
      s_present_deadline_ns = now;
    draw_deadline = interval ? s_present_deadline_ns : 0;
    s_present_deadline_ns += interval;
  }

  if (use_interpolation) {
    SDL_assert(s_retained_frame.slot.diorama_active);
    SDL_assert(alpha >= 0.0f && alpha < 1.0f);
  }
  if (s_retained_frame.slot.snes_width != g_snes_width ||
      s_retained_frame.slot.snes_height != g_snes_height ||
      s_retained_frame.slot.ws_extra != g_ws_extra) {
    SDL_assert(false &&
               "retained slot geometry disagrees with live geometry");
    s_retained_frame.valid = false;
    return false;
  }

  const bool performance_enabled = PresentPerformanceEnabled();
  const uint64_t render_start_ms =
      performance_enabled ? SDL_GetTicks() : 0;
  /* Streaming can stay in the presentation loop indefinitely. Advance held
   * input and manual return on each due present, without borrowing the runner
   * or waiting for its next ownership handoff. */
  if (s_retained_frame.slot.diorama_active)
    HostInput_ApplyDioramaPresentationCamera();
  else if (s_retained_frame.slot.sim.view == kSimView_Enhanced)
    HostInput_ApplySimPresentationCamera();
  RefreshDioramaCamera(&s_retained_frame.slot);
  RefreshRetainedSimCamera(&s_retained_frame.slot);
  s_retained_frame.slot.performance_overlay = g_settings.performance_overlay;
  PerformanceContextForFrame(&s_retained_frame.slot, kHostDisplayPresent_GameTick);

  const PerformanceScope pipeline = PerformanceMetrics_Begin(kPerformance_Presentation);
  const uint64_t draw_cpu_start = s_present_trace_enabled
      ? HostFrameProducer_ThreadCpuTimeNs() : 0;
  const uint64_t draw_started_ns = SDL_GetTicksNS();
  if (s_first_gameplay_after_loading) s_first_gameplay_start_ns = draw_started_ns;
  if (s_present_trace_enabled) s_present_trace.draw_start_ns = draw_started_ns;
  PresentFrame(&s_retained_frame.slot,
               use_interpolation
                   ? alpha : kPresentationFrameGenerationPhaseNone,
               HostDisplay_FramesPerSecond());
  PerformanceMetrics_End(pipeline);
  if (s_present_trace_enabled) {
    s_present_trace.draw_ns = SDL_GetTicksNS() - s_present_trace.draw_start_ns;
    const uint64_t cpu_end = HostFrameProducer_ThreadCpuTimeNs();
    s_present_trace.draw_cpu_ns = draw_cpu_start && cpu_end >= draw_cpu_start
        ? cpu_end - draw_cpu_start : 0;
    s_present_trace.vector_wait_ns = DioramaFrameGeneration_LastWaitNs();
  }
  if (interval) {
    const uint64_t draw_ns = SDL_GetTicksNS() - draw_started_ns;
    /* Follow cost increases immediately; decay gradually across cheap repeats
     * so the next new endpoint keeps enough preparation time. */
    s_draw_estimate_ns = draw_ns > s_draw_estimate_ns ? draw_ns :
        s_draw_estimate_ns - (s_draw_estimate_ns - draw_ns) / 32;
    const uint64_t now = SDL_GetTicksNS();
    if (draw_deadline > now) {
      const PerformanceScope pacing = PerformanceMetrics_Begin(kPerformance_Pacing);
      SDL_DelayPrecise(draw_deadline - now);
      PerformanceMetrics_End(pacing);
    }
  }
  PerformanceMetrics_Add(kPerformanceCount_Represents, 1);
  const uint64_t vsync_start_ms =
      performance_enabled ? SDL_GetTicks() : 0;
  const uint64_t swap_start = s_present_trace_enabled ? SDL_GetTicksNS() : 0;
  const bool completed = PresentCompositedFrame(kHostDisplayPresent_GameTick,
      &s_retained_frame.slot, s_retained_frame.streamed, use_interpolation);
  if (s_present_trace_enabled) {
    s_present_trace.swap_ns = SDL_GetTicksNS() - swap_start;
    const ArSdlPresentTrace backend = ArSdlRenderBackend_LastPresentTrace(&g_render_device);
    s_present_trace.backend_flush_ns = backend.flush_ns;
    s_present_trace.backend_acquire_ns = backend.acquire_ns;
    s_present_trace.backend_submit_ns = backend.submit_ns;
    s_present_trace.backend_command_ns = backend.command_ns;
    s_present_trace.backend_swapchain_ns = backend.swapchain_ns;
    s_present_trace.backend_blit_ns = backend.blit_ns;
    s_present_trace.backend_queue_submit_ns = backend.queue_submit_ns;
  }
  if (!completed) return false;
  s_represent_count++;
  if (use_interpolation && alpha > s_maximum_represent_alpha)
    s_maximum_represent_alpha = alpha;
  if (performance_enabled)
    ReportPresentPerformance(render_start_ms, vsync_start_ms);
  return true;
}

void HostDisplay_YieldIfNoPresent(bool presented,
                                  bool window_hidden,
                                  bool produced_frame) {
  if (presented) return;
  if (!window_hidden && produced_frame)
    s_no_present_no_sleep_iteration_count++;
  const PerformanceScope pacing = PerformanceMetrics_Begin(kPerformance_Pacing);
  const uint64_t yield_start = s_present_trace_enabled ? SDL_GetTicksNS() : 0;
  const uint64_t requested_ns = 1000000;
  SDL_Delay(1);
  if (s_present_trace_enabled) {
    const uint64_t elapsed = SDL_GetTicksNS() - yield_start;
    if (elapsed > requested_ns + 2000000) {
      ++s_yield_trace.slow_yields;
      if (elapsed > s_yield_trace.maximum_ns) s_yield_trace.maximum_ns = elapsed;
    }
  }
  PerformanceMetrics_End(pacing);
}

PresentCadenceMetrics PresentCadence_GetMetrics(void) {
  return (PresentCadenceMetrics){
      .tick_present_count = s_tick_present_count,
      .represent_count = s_represent_count,
      .maximum_represent_alpha = s_maximum_represent_alpha,
      .no_present_no_sleep_iteration_count =
          s_no_present_no_sleep_iteration_count,
  };
}

void HostDisplay_ApplySetting(const SettingDesc *desc) {
  if (desc->field == &g_settings.gpu_frames_in_flight) {
    ApplyFramesInFlight((RefreshMode)g_settings.refresh_mode);
    return;
  }
  if (desc->field == &g_settings.window_mode && g_window) {
    HostDisplay_ApplyWindowMode();
    HostDisplay_UpdateProperties();
    HostDisplay_ApplyWindowScale();
  }
  if ((desc->field == &g_settings.refresh_mode ||
       desc->field == &g_settings.vsync_refresh_hz ||
       desc->field == &g_settings.uncapped_framerate) && g_window)
    HostDisplay_ApplyRefreshVsync();
  if (desc->field == &g_settings.extended_aspect ||
      desc->field == &g_settings.pixel_aspect ||
      desc->field == &g_settings.ignore_aspect_ratio) {
    HostDisplay_ResolveVideoGeometry(true);
    HostInput_RequestPausedRedraw();
    return;
  }
  if (desc->field == &g_settings.window_scale || desc->field == &g_settings.render_resolution)
    HostDisplay_ApplyWindowScale();
  else if (desc->field == &g_settings.display_mode ||
           desc->category == kSettingCat_Widescreen)
    HostDisplay_ApplyWindowScale();
  if (desc->category == kSettingCat_Display ||
      desc->category == kSettingCat_Crt ||
      desc->category == kSettingCat_Localization ||
      desc->category == kSettingCat_LocalizationFont ||
      desc->category == kSettingCat_Widescreen ||
      Settings_CategoryIsSim3D(desc->category))
    HostInput_RequestPausedRedraw();

  HostDisplay_InvalidatePresentHistory();
}
