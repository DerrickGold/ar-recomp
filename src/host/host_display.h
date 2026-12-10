#ifndef AR_HOST_DISPLAY_H
#define AR_HOST_DISPLAY_H
/* HostDisplay: the display side of the host frame loop. Decides whether each
 * emulated tick is dropped, presented or sent to the headless compositor,
 * sizes the host frame surfaces, and presents at the display's cadence.
 * Phase: host (main thread). */

#include <stdbool.h>
#include <stdint.h>

typedef enum HostDisplayPresentMode {
  kHostDisplayPresent_None,
  kHostDisplayPresent_GameTick,
  /* A visual-regression run is still headless for input, timing, and save
   * policy, but owns a hidden real GPU window. Submit every emulated tick
   * without the host throttle so automation exercises the compositor as fast
   * as the platform's swapchain permits. */
  kHostDisplayPresent_HeadlessVideo,
  kHostDisplayPresent_Paused,
  kHostDisplayPresent_Menu,
  /* Replace an invalidated Voxel camera capture without advancing native
   * time. Retain its zero-tick image, but never count it as a native tick. */
  kHostDisplayPresent_CameraReseed,
  kHostDisplayPresent_Loading,
} HostDisplayPresentMode;

/* Resolve whether an emulated tick is discarded, presented interactively, or
 * sent through the host-unpaced hidden compositor. Keeping this policy explicit
 * prevents AR_HEADLESS_VIDEO from allocating a renderer that the frame loop
 * then silently bypasses. */
static inline HostDisplayPresentMode HostDisplay_EmulatedFramePresentMode(
    bool headless, bool headless_video) {
  if (!headless) return kHostDisplayPresent_GameTick;
  return headless_video ? kHostDisplayPresent_HeadlessVideo
                        : kHostDisplayPresent_None;
}

/* Row capacity of every host-side ARGB frame surface. 240 covered the authentic
 * 224 lines plus the 239-line overscan mode; it now also has to cover the
 * diorama's vertical margin bands, so it tracks the PPU's own render-target
 * height (224 + 2*kPpuExtraTopBottom = 352). Authentic scanline 0 sits at row
 * PpuVerticalOrigin(ppu) -- NOT row 0 -- whenever a top margin is live, exactly
 * as texture column 0 means screen x = -ws_extra on the horizontal axis. */
enum { kHostDisplayFramebufferHeight = 352 };

/* The active frame geometry, resolved by HostDisplay_ResolveVideoGeometry:
 * the rendered width (the authentic 256 columns plus both widescreen margins)
 * and the authentic height (vertical margin rows are counted separately, in
 * g_ws_extra_top/bottom). Every frame surface and texture uses only this
 * leading extent. */
extern int g_snes_width, g_snes_height;
/* The pixel-aspect mode in force (a PixelAspect value), latched from
 * g_settings.pixel_aspect when the geometry is resolved. */
extern int g_active_pixel_aspect;

/* Mean NTSC field period, including the alternate field's four-cycle short line. */
extern const uint64_t kHostDisplayEmulationFrameIntervalNs;

void HostDisplay_SetWidescreenRuntimeAllowed(bool allowed);
void HostDisplay_ResolveVideoGeometry(bool apply_runtime_changes);
void HostDisplay_CalculateWindowSize(int scale, int *width, int *height);
bool HostDisplay_ResolvePresetWindowSize(uint32_t display, float pixel_density,
                                         int *width, int *height);
void HostDisplay_RecomputeLogicalPresentation(void);
void HostDisplay_ApplyWindowScale(void);

void HostDisplay_ApplyWindowMode(void);
void HostDisplay_UpdateProperties(void);
void HostDisplay_WindowDisplayChanged(void);
void HostDisplay_WindowDisplayScaleChanged(void);
void HostDisplay_DisplayModeChanged(uint32_t display_id);
#ifdef __ANDROID__
void HostDisplay_AndroidRefreshRateChanged(void);
#endif
void HostDisplay_DisplayRemoved(uint32_t display_id);
void HostDisplay_ApplyRefreshVsync(void);
void HostDisplay_DisableVsync(void);
/* A visibility/focus transition may restore blocking renderer VSync after the
 * completion-rate guard selected software pacing while the window was not
 * being presented normally. Re-evaluate it from a clean observation window. */
void HostDisplay_ResetVsyncPacing(void);
bool HostDisplay_WindowPointToOutput(int window_x, int window_y,
                                    int *output_x, int *output_y);

uint64_t HostDisplay_CatchupCapNs(uint64_t emulation_frame_interval_ns,
                                  int maximum_catchup_frames);

void HostDisplay_InvalidatePresentHistory(void);
/* Bracket only the synchronous camera-reset settings transaction. A pending
 * request is single-use and expires on any later history invalidation. */
uint64_t HostDisplay_BeginVoxelCameraReset(void);
void HostDisplay_EndVoxelCameraReset(uint64_t token);
bool HostDisplay_TakeVoxelCameraReseed(bool owner_eligible);
struct SimFrameData;
bool HostDisplay_SubmitFrame(HostDisplayPresentMode mode, float alpha,
                             const struct SimFrameData *annotated_sim);
struct FrameSlot;
/* Present an already composited scene using the common refresh policy and
 * completed-frame accounting. Imported sessions own their capture/clock. */
bool HostDisplay_PresentCompositedFrame(HostDisplayPresentMode mode);
void HostDisplay_LoadingCompleted(void);
bool HostDisplay_StageOwnedFrame(const struct FrameSlot *frame);
bool HostDisplay_CanPresentDuringProduction(void);
/* Software-paced producer: prepare captures early, draw with measured lead,
 * then wait for the submission deadline. VSync keeps backend pacing. */
void HostDisplay_SetProducerPacing(bool enabled);
/* Recompose the retained frame between emulation ticks at the selected host
 * cadence. Visual interpolation is optional: with it disabled, the exact
 * retained tick is presented while host-owned camera/effect time can advance. */
bool HostDisplay_TryRepresentFrame(float alpha,
                                   bool diorama_frame_active,
                                   bool interpolation_enabled,
                                   bool redraw_pending);
/* Opt-in presenter-thread diagnostics. CPU wall times, not GPU timestamps or
 * physical display times. Cleared for each TryRepresentFrame attempt.
 * submit_start_ns separates backend presentation work from drawing. */
typedef struct HostDisplayPresentTrace {
  uint64_t deadline_ns, draw_start_ns, draw_ns, swap_ns, vector_wait_ns;
  uint64_t draw_cpu_ns;
  uint64_t submit_start_ns;
  uint64_t backend_flush_ns, backend_acquire_ns, backend_submit_ns;
  uint64_t backend_command_ns, backend_swapchain_ns, backend_blit_ns, backend_queue_submit_ns;
} HostDisplayPresentTrace;
typedef struct HostDisplayYieldTrace {
  uint64_t slow_yields, maximum_ns;
} HostDisplayYieldTrace;
void HostDisplay_EnablePresentTrace(bool enabled);
HostDisplayYieldTrace HostDisplay_EndPresentTrace(void);
HostDisplayPresentTrace HostDisplay_LastPresentTrace(void);
/* Absolute next presentation deadline for the independent producer.
 * Zero means that clock is not active. */
uint64_t HostDisplay_NextPresentationDeadline(void);
/* The start of the measured draw window for the next software-paced frame. */
/* Native content timestamp, not a CPU deadline or measured scanout time.
 * Vsync selects against the last completed output slot and advances by the
 * precise refresh period; ordinary queue recovery can leave it before now. */
uint64_t HostDisplay_NativeFrameSampleTime(uint64_t now_ns);
/* The interval of an observed VSync clock or an explicit software frame cap.
 * Zero means the selected presentation mode has no eligible clock. */
uint64_t HostDisplay_NativePlayoutIntervalNs(void);
/* Earliest draw for experimental late VSync selection, or zero without a
 * usable hardware refresh clock. */
uint64_t HostDisplay_VsyncDrawTimeNs(uint64_t lead_ns);
/* 0 immediate, 1 renderer refresh, 2 software deadline, 3 VSync probe. */
int HostDisplay_PacingSource(void);
/* Rolling completed backend presents per second. */
double HostDisplay_FramesPerSecond(void);

/* Enforce the render-loop invariant that every iteration presents or yields,
 * while recording any produced frame that somehow did neither. */
void HostDisplay_YieldIfNoPresent(bool presented,
                                  bool window_hidden,
                                  bool produced_frame);

/* Apply live settings here, beside the subsystem they configure. */
struct SettingDesc;
void HostDisplay_ApplySetting(const struct SettingDesc *desc);

#endif /* AR_HOST_DISPLAY_H */
