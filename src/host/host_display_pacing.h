#ifndef AR_HOST_DISPLAY_PACING_H
#define AR_HOST_DISPLAY_PACING_H
/* HostDisplayPacing: presentation pacing policy: the emulation frame
 * interval, a guard that notices when VSync stops pacing presents, and the
 * rolling FPS counter the player sees.
 * Phase: pure.
 * Tests: tests/host_display_pacing_test.c */

#include <stdbool.h>
#include <stdint.h>

#include "app/settings.h"

typedef struct HostDisplayPacingOptions {
  RefreshMode refresh_mode;
  int frame_limit_fps;
  int nominal_refresh_hz;
  bool compositor_managed;
  bool vsync_active;
  bool vsync_software_fallback;
} HostDisplayPacingOptions;

/* SDL can report renderer VSync as active even when completed presents are not
 * being paced (for example while a window is occluded on some platforms).
 * Observe sustained completion rate rather than individual present duration:
 * rendering immediately before the swap can legitimately make one working
 * VSync call return quickly. */
typedef struct HostDisplayVsyncGuard {
  uint64_t sample_start_ns;
  uint32_t completed_intervals;
  uint8_t excessive_rate_windows;
  bool initialized;
  bool software_fallback_active;
  /* Probe without software sleeps for at most nine presents every five
   * seconds. A startup/occlusion burst must not latch fallback forever. */
  uint64_t probe_after_ns, probe_previous_ns;
  uint8_t probe_intervals, probe_paced_intervals;
  bool probing;
} HostDisplayVsyncGuard;

/* Rolling completed-present rate. Count intervals between present-completion
 * timestamps rather than emulation ticks, so retained-frame redraws and a
 * blocking SDL_RenderPresent are both reflected in the number the user sees. */
typedef struct HostDisplayFpsCounter {
  uint64_t sample_start_ns;
  uint32_t completed_intervals;
  double frames_per_second;
  bool initialized;
} HostDisplayFpsCounter;

/* Software caps schedule submission, so drawing starts ahead of the deadline.
 * The measured draw estimate excludes sleeping and VSync. Bound the lead to
 * this output interval; no extra frame is queued or added to content delay. */
uint64_t HostDisplayPacing_DrawLeadNs(uint64_t draw_ns, uint64_t interval_ns);

/* Select the emulation/source cadence independently from host presentation.
 * Test30 is intentionally scoped to an active interpolated Diorama frame. */
uint64_t HostDisplayPacing_SourceFrameIntervalNs(
    uint64_t native_interval_ns, bool diorama_active,
    bool interpolation_enabled, InterpolationSourceRate source_rate);

void HostDisplayPacing_ResetFpsCounter(HostDisplayFpsCounter *counter);
void HostDisplayPacing_RecordPresent(
    HostDisplayFpsCounter *counter, uint64_t completed_at_ns);
double HostDisplayPacing_FramesPerSecond(
    const HostDisplayFpsCounter *counter);

void HostDisplayPacing_ResetVsyncGuard(HostDisplayVsyncGuard *guard);
/* Returns true exactly when this sample activates software pacing. The guard
 * requires two sustained excessive-rate windows. Bounded probes allow
 * recovery if startup or occlusion temporarily removed renderer pacing. */
bool HostDisplayPacing_RecordVsyncPresent(
    HostDisplayVsyncGuard *guard, bool vsync_expected,
    int nominal_refresh_hz, uint64_t completed_at_ns);

/* Keep VSync latency to one queued frame. Software-paced and unlimited modes
 * need two so the GPU renderer can overlap submission with the preceding
 * frame instead of serializing each SDL_RenderPresent. */
uint32_t HostDisplayPacing_AllowedFramesInFlight(RefreshMode refresh_mode, int requested);

uint64_t HostDisplayPacing_FrameLimitIntervalNs(
    HostDisplayPacingOptions options);
/* Software presentation deadline. VSync returns zero while the accepted
 * renderer policy demonstrably paces presents; its safety fallback follows
 * nominal display metadata. Uncapped follows nominal display metadata; Limit
 * follows the user target; Unlimited returns zero deliberately. */
uint64_t HostDisplayPacing_UiIntervalNs(
    HostDisplayPacingOptions options,
    uint64_t emulation_frame_interval_ns);
uint64_t HostDisplayPacing_PausedIntervalNs(
    HostDisplayPacingOptions options,
    uint64_t emulation_frame_interval_ns);
uint64_t HostDisplayPacing_GameIntervalNs(
    HostDisplayPacingOptions options,
    uint64_t emulation_frame_interval_ns);

/* A valid refresh mode owns host presentation cadence independently of whether
 * the retained frame can be visually interpolated. The caller separately
 * decides whether to apply interpolation or present the retained tick exactly.
 * A pending content redraw is the only ordinary suppression: presenting the
 * older retained frame then would visibly move backward for one host frame. */
bool HostDisplayPacing_ShouldRepresentFrame(
    RefreshMode refresh_mode, bool redraw_pending);

/* Retain enough accumulated time for the normal spiral-of-death window and
 * for one deliberately slow explicit-Limit present plus the next emulation
 * tick. No nominal display property may affect this emulation-side bound. */
uint64_t HostDisplayPacing_CatchupCapNs(
    HostDisplayPacingOptions options,
    uint64_t emulation_frame_interval_ns,
    int maximum_catchup_frames);

/* Maps one axis of a window-client coordinate onto renderer-output pixels.
 *
 * Pure so it can be unit-tested: the interesting behaviour is at the edges and
 * the two sizes are rarely equal (a high-DPI backing store makes output larger;
 * a reduced render resolution would make it smaller).
 *
 * Rounds to nearest and CLAMPS to the last valid pixel. The clamp is the point:
 * round-to-nearest alone returns `extent` — one past the end — for the final
 * window pixel whenever output <= window/2, which is exactly the ratio a 2x
 * downscale produces. Every current caller happens to bounds-check, so the
 * visible symptom can be only a one-pixel dead edge, but SDL permits mouse
 * coordinates outside the window, so no caller may assume the
 * result is in range unless this guarantees it.
 *
 * Returns 0 for a non-positive extent rather than dividing by zero. */
int HostDisplayPacing_WindowAxisToOutput(int window_position,
                                         int window_extent,
                                         int output_extent);

#endif /* AR_HOST_DISPLAY_PACING_H */
