#include "app/game_loop.h"
#include "host/imported_world_travel.h"
#include "actraiser2/ar2_content.h"
#include "sim/world_nav/world_navigation_travel.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <SDL3/SDL.h>

#include "actraiser/actraiser_rtl.h"
#include "actraiser/actraiser_rumble.h"
#include "actraiser/actraiser_action_bg.h"
#include "actraiser/actraiser_angel.h"
#include "actraiser_game.h"
#include "action/present_action_effects.h"
#include "app/diagnostic_options.h"
#include "app/frame_trace.h"
#include "app/runtime_log.h"
#include "app/input_replay.h"
#include "app/input_map.h"
#include "app/performance_metrics.h"
#include "app/runtime_settings.h"
#include "app/scheduled_settings.h"
#include "app/session_fatal.h"
#include "app/settings.h"
#include "app/settings_session.h"
#include "audio/audio_presentation_policy.h"
#include "audio/audio_session.h"
#include "constants.h"
#include "dev/dev_automation.h"
#include "dev/host_dev_tools.h"
#include "dev/host_runtime_diagnostics.h"
#include "dev/oracle_trace.h"
#include "diorama/diorama.h"
#include "diorama/diorama_depth_gpu.h"
#include "diorama/diorama_frame_generation.h"
#include "diorama/diorama_performance.h"
#include "host/host_comparison_window.h"
#include "host/host_display.h"
#include "host/host_display_pacing.h"
#include "host/host_display_status.h"
#include "host/host_input.h"
#include "host/xbox_usb_gamepad.h"
#include "host/host_localization.h"
#include "host/host_ppu_output.h"
#include "host/host_video.h"
#include "host/touch_controls.h"
#include "host/frame_producer.h"
#include "host/frame_queue.h"
#include "host/frame_playout.h"
#include "manual/manual_reader.h"
#include "platform/sdl/render_sdl.h"
#include "platform/sdl/metal_drawable_sdl.h"
#ifdef __ANDROID__
#include "platform/android/android_platform.h"
#endif
#include "present/display_geometry.h"
#include "present/present.h"
#include "present/preparation_indicator.h"
#include "present/presentation_frame_generation.h"
#include "present/presentation_textures.h"
#include "present/render_comparison.h"
#include "present/render_preparation.h"
#include "render/crt_post.h"
#include "render/render_output.h"
#include "render/presentation_layout.h"
#include "replacements/hd_replacement_host.h"
#include "save/save_slot_host.h"
#include "settings_overlay/settings_overlay.h"
#include "settings_overlay/settings_overlay_render.h"
#include "sim/sim3d/sim3d.h"
#include "sim/sim_frame_capture.h"
#include "sim/sim_world_map.h"
#include "actraiser/actraiser_sim_menu.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game_runtime.h"
#include "snesrecomp/game/types.h"

/* The window survives game resets; its visibility does too. */
static bool s_window_hidden;
enum { kUninitializedEnvironmentOption = -2 };

/* Only the runner touches WRAM and only the event thread touches SDL pads.
 * Keep the strongest impact across catch-up ticks in a single atomic word.
 * The low two bits encode left, center, right as 0, 1, 2. */
static atomic_bool s_observe_rumble;
static atomic_uint s_pending_rumble;

static void PublishImpact(RumbleImpact impact) {
  if (!impact.cue) return;
  const unsigned event = ((unsigned)impact.cue << 2) | (unsigned)(impact.side + 1);
  unsigned prior = atomic_load(&s_pending_rumble);
  while ((prior >> 2) < (unsigned)impact.cue &&
         !atomic_compare_exchange_weak(&s_pending_rumble, &prior, event)) {}
}

static void ServiceRumble(bool playing) {
  const unsigned event = atomic_exchange(&s_pending_rumble, 0);
  RumbleImpact impact = {(RumbleCue)(event >> 2), (int)(event & 3) - 1};
  atomic_store(&s_observe_rumble, InputMap_UpdateRumble(playing, impact, SDL_GetTicks()));
}

static void RtlDrawPpuFrame(void) {
  (void)RtlGameDrawPpuFrame();
}

/* Execute one canonical application-owned runner transaction. Replay input,
 * the emulated frame, post-frame diagnostics, and replay completion must stay
 * indivisible so turbo and ordinary pacing cannot acquire different ordering
 * as new per-frame services are added. */
static bool RunOneRecompiledFrame(uint32 live_inputs, uint32 angel_stick, uint8 angel_shot,
                                  bool *stop_running) {
  InputReplayFrameResult replay = InputReplay_Resolve(live_inputs);
  if (InputReplay_Failed()) {
    SessionFatal_Request("Input replay failed: %s",
                         InputReplay_LastError());
    *stop_running = true;
    return false;
  }
  if (replay.stop_requested) *stop_running = true;

  /* Canonical recordings currently carry buttons only. Diagnostic runs must
   * never consume unrecorded live axes or twin-stick shots, including
   * replay's live handoff. */
  const bool live_policy = InputReplay_PolicyChangesAllowed();
  ActRaiserAngel_SetInput(live_policy ? angel_stick : 0, live_policy ? angel_shot : 0,
      g_ram[kActRaiserWram_MapGroup], g_ram[kActRaiserWram_CurrentMap]);
  if (g_ram[kActRaiserWram_TransitionRequest] & kActRaiserTransitionRequestBit)
    ActRaiser_PrepareUpcomingVoxelRoom(g_ram[kActRaiserWram_DestinationMapGroup],
        g_ram[kActRaiserWram_DestinationMap]);
  const uint32 inputs = WorldNavigationTravel_Input(
      g_ram, kSnesWramSize, Ar2Content_Atlas(), replay.inputs);
  FrameTrace *input_trace = FrameTrace_InputLatency();
  const uint64_t tick_start_ns = input_trace ? SDL_GetTicksNS() : 0;
  const bool observe = live_policy && atomic_load(&s_observe_rumble);
  if (observe) ActRaiserRumble_Begin(g_ram);
  (void)RtlRunFrame(inputs);
  if (observe) PublishImpact(ActRaiserRumble_End());
  if (input_trace) {
    const FrameInputLatencyRow row = {.kind = kFrameInputLatency_Tick,
        .time_ns = tick_start_ns, .tick = snes_frame_counter, .inputs = inputs};
    FrameTrace_Record(input_trace, &row, sizeof(row));
  }
  OracleTrace_CompleteTick();
  if (SessionFatal_Requested()) {
    *stop_running = true;
    return false;
  }
  if (!InputReplay_CompleteTick(RtlGameRunner())) {
    SessionFatal_Request("Input replay failed: %s",
                         InputReplay_LastError());
    *stop_running = true;
    return false;
  }
  PerformanceMetrics_Add(kPerformanceCount_Ticks, 1);
  return true;
}

/* One emulated tick: sample input, run the recompiled game logic, apply
 * turbo's extra same-input sub-frames (§3.2 — unchanged mechanism, just
 * relocated so it fires once per emulated tick instead of once per outer
 * host iteration), and the AR_PERF/SNESRECOMP_APU_PROFILE instrumentation that measures
 * it (§3.5 — "wrap the per-tick RtlRunFrame"). Called once per outer
 * iteration by the headless loop (§3.6) and 0-N times per outer iteration by
 * the non-headless fixed-timestep accumulator loop (§3.1). */
static void RunOneEmulatedTickWork(uint32 live_inputs, uint32 angel_stick, uint8 angel_shot,
                                   int multiplier, bool *stop_running) {
  const HostRuntimeTickProfile profile = HostRuntimeDiagnostics_BeginTick();

  /* Do not hold the APU lock for a whole frame. Every APU-touching path takes
   * RtlApuLock itself (RtlApuWrite,
   * snes_readBBus, ReadRegWord, the SPC upload HLE), and the engine's
   * audio thread renders in short locked batches precisely so the two
   * threads interleave. Holding the lock across the whole frame starved
   * the audio callback during transition frames — a map-load frame runs
   * 20-55 ms of collapsed multi-hardware-frame work ([apuprof] loops
   * 25k-75k vs ~3k normal), the callback missed 2-3 fill deadlines, and
   * every level/song transition audibly dropped out even with 250 ms of
   * DSP ring buffered. It also pinned scheduled port-write latency at the
   * produced+3-quanta ceiling (~50 ms) because `produced` could not
   * advance while the game thread held the lock. */
  if (!RunOneRecompiledFrame(live_inputs, angel_stick, angel_shot, stop_running)) return;
  /* TURBO ('t' toggle): real fast-forward = run extra game frames per
   * emulated TICK (not per rendered/present frame — that decoupling is
   * M5's job). Same input word each sub-frame (level-held buttons repeat;
   * fine for skipping sim waits). Cheats/pins apply inside RtlRunFrame, so
   * they hold during the skipped frames too. */
  if (multiplier > 1 && !*stop_running) {
    for (int tf = 1; tf < multiplier && !SessionFatal_Requested() &&
         !*stop_running; tf++) {
      if (!RunOneRecompiledFrame(live_inputs, angel_stick, angel_shot, stop_running)) break;
    }
    if (SessionFatal_Requested()) {
      *stop_running = true;
      return;
    }
  }
  HostRuntimeDiagnostics_EndTick(profile);
}

enum { kStreamButtonMask = 0xfff, kStreamShotShift = 16, kStreamPressShift = 20 };
static const uint_fast64_t kStreamPressMask = (uint_fast64_t)kStreamButtonMask << kStreamPressShift;

typedef struct TickJob {
  uint32 inputs;
  uint32 angel_stick;
  uint8 angel_shot;
  int multiplier;
  bool stop_requested;
} TickJob;

static void RunTickOnOwner(void *context) {
  TickJob *job = context;
  const PerformanceScope performance = PerformanceMetrics_Begin(kPerformance_Emulation);
  RunOneEmulatedTickWork(job->inputs, job->angel_stick, job->angel_shot, job->multiplier,
                         &job->stop_requested);
  PerformanceMetrics_End(performance);
}

static TickJob LatchTickJob(void) {
  return (TickJob){
    .inputs = HostInput_SampleLiveInputs(),
    .angel_stick = InputMap_AnalogAngel(),
    .angel_shot = InputMap_TwinStickShot(),
    .multiplier = HostInput_IsTurbo() ? g_settings.turbo_multiplier : 1,
  };
}

static void RunOneEmulatedTick(bool *stop_running) {
  TickJob job = LatchTickJob();
  if (HostFrameProducer_Enabled()) {
    /* Even boot, paused transitions and synchronous scenes use this owner. Never
     * resume a Windows fiber or POSIX ucontext on a different thread. */
    if (!HostFrameProducer_Submit(RunTickOnOwner, &job)) {
      SessionFatal_Request("Frame producer rejected a synchronous tick.");
      *stop_running = true;
      return;
    }
    HostFrameProducer_Wait();
  } else {
    RunTickOnOwner(&job);
  }
  *stop_running = job.stop_requested;
}

static void DestroyProducerCoroutine(void *unused) {
  (void)unused;
  ActRaiser_DestroyGameCoroutine();
}

static bool StreamPresentFencePolling(const char *override) {
  if (override) return *override && *override != '0';
#ifdef _WIN32
  const GpuBackend backend = (GpuBackend)Settings_GpuBackendActive();
  return g_settings.refresh_mode == kRefreshMode_Vsync &&
      HostDisplayStatus_VsyncActive() &&
      g_settings.gpu_frames_in_flight <= 1 &&
      (backend == kGpuBackend_Direct3D12 || backend == kGpuBackend_Vulkan);
#else
  return false;
#endif
}

typedef struct StreamJob {
  HostFrameQueue *queue;
  atomic_uint_fast64_t input_sample; /* buttons and stick in one immutable sample */
  atomic_uint_fast32_t input_time_ms; /* diagnostic age, independent of gameplay */
  uint64_t next_ns, interval_ns, service_deadline_ns;
  uint64_t stall_ns; /* lag that ended the stream, for the service log */
  HostFramePlayout playout;
  uint8_t map_group, map_number;
  uint32_t underlay_serial;
  bool sim_town;
  unsigned frames, full_waits;
  bool stopped, transition, maintenance, measure_cpu, latch_button_presses;
} StreamJob;

static void PublishStreamInput(StreamJob *stream, uint32_t pressed) {
  /* Buttons occupy the low 12 bits; the twin-stick shot rides above them. */
  const uint64_t sample = ((uint64_t)InputMap_AnalogAngel() << 32) |
      ((uint64_t)InputMap_TwinStickShot() << kStreamShotShift) | InputMap_State();
  atomic_store_explicit(&stream->input_time_ms, (uint32_t)SDL_GetTicks(), memory_order_relaxed);
  if (!stream->latch_button_presses) {
    atomic_store_explicit(&stream->input_sample, sample, memory_order_release);
    return;
  }
  const uint_fast64_t new_presses = (uint_fast64_t)(pressed & kStreamButtonMask)
                                    << kStreamPressShift;
  uint_fast64_t prior = atomic_load_explicit(&stream->input_sample, memory_order_relaxed);
  /* Publish held state and merge edges together. If a tick consumes the
   * old edges during publication, the retry sees the cleared bits. */
  while (!atomic_compare_exchange_strong_explicit(&stream->input_sample, &prior,
                                                  sample | new_presses | (prior & kStreamPressMask),
                                                  memory_order_release, memory_order_relaxed)) {
  }
}

static void ProduceFrameStream(void *context) {
  StreamJob *stream = context;
  stream->frames = stream->full_waits = 0;
  stream->stall_ns = 0;
  stream->maintenance = false;
  while (!HostFrameQueue_PauseRequested(stream->queue)) {
    const uint64_t now = SDL_GetTicksNS();
    if (now < stream->next_ns) {
      const uint64_t left = stream->next_ns - now;
      SDL_DelayNS(left < 1000000 ? left : 1000000);
      continue;
    }
    /* A host stall (a first-use GPU pipeline compile, a blocked present)
     * keeps every slot full while real time runs on. Producing that backlog
     * back to back would replay the stall at up to double speed. End the
     * stream instead: the owner's transition path drops the old timeline and
     * restarts from a fresh synchronous frame, the same rule it applies to a
     * long interruption between streams. */
    if (now > stream->next_ns + 3 * stream->interval_ns) {
      stream->stall_ns = now - stream->next_ns;
      stream->transition = true;
      break;
    }
    HostFramePacket *packet = HostFrameQueue_BeginWrite(stream->queue);
    if (!packet) { ++stream->full_waits; SDL_Delay(1); continue; }
    packet->started_ns = SDL_GetTicksNS();
    const uint64_t cpu_start = stream->measure_cpu ? HostFrameProducer_ThreadCpuTimeNs() : 0;
    packet->source_ns = stream->next_ns;
    const uint64_t sample = stream->latch_button_presses
        ? atomic_fetch_and_explicit(&stream->input_sample, ~kStreamPressMask, memory_order_acquire)
        : atomic_load_explicit(&stream->input_sample, memory_order_acquire);
    const uint32_t input_time_ms =
        (uint32_t)atomic_load_explicit(&stream->input_time_ms, memory_order_relaxed);
    const uint32_t age_ms = (uint32_t)SDL_GetTicks() - input_time_ms;
    packet->input_ns = packet->started_ns - (uint64_t)age_ms * 1000000;
    const uint32_t buttons =
        (uint32_t)(sample | ((sample & kStreamPressMask) >> kStreamPressShift));
    TickJob tick = {.inputs = HostInput_ResolveActionInputs(buttons & kStreamButtonMask),
        .angel_stick = (uint32_t)(sample >> 32),
        .angel_shot = (uint8_t)((sample >> kStreamShotShift) & 7u),
        .multiplier = 1};
    RunTickOnOwner(&tick);
    AudioSession_AfterTicks();
    stream->stopped = tick.stop_requested || DevAutomation_ShouldQuit();
    if (SessionFatal_Requested()) { stream->stopped = true; break; }
    /* Every room change crosses the host boundary before the next capture.
     * New resources, settings, unsupported views and Mode 7 stay synchronous
     * until a supported, fully uploaded endpoint establishes ownership. */
    if (g_ram[kActRaiserWram_MapGroup] != stream->map_group ||
        g_ram[kActRaiserWram_CurrentMap] != stream->map_number ||
        (!stream->sim_town && !Diorama_IsActiveThisFrame()) ||
        (stream->sim_town && (ActRaiserSimMenu_OwnsInput() ||
                             ActRaiserSimMenu_OwnsPresentation()))) {
      stream->transition = true;
      break;
    }
    const uint64_t profile = HostRuntimeDiagnostics_BeginDraw();
    SrPpuBgPacket *background_target = stream->sim_town ? NULL :
        HostFramePacket_BackgroundTarget(packet);
    SimFrameInputs *sim_inputs = stream->sim_town ? HostFramePacket_SimTarget(packet) : NULL;
    if (stream->sim_town ? !sim_inputs : !background_target) {
      HostRuntimeDiagnostics_EndDraw(profile);
      SessionFatal_Request("Frame stream could not allocate source packet storage.");
      stream->stopped = true;
      break;
    }
    ActRaiser_SetBackgroundPacketTarget(background_target);
    RtlDrawPpuFrame();
    SimFrameData sim;
    if (sim_inputs) SimFrameCapture_ProduceOwned(&sim, sim_inputs, stream->underlay_serial);
    else SimFrameCapture_Produce(&sim);
    const PerformanceScope capture = PerformanceMetrics_Begin(kPerformance_Capture);
    FrameSlot_Capture(&packet->frame, &sim);
    packet->frame.timestamp_ns = packet->source_ns;
    packet->frame.sim_inputs = sim_inputs;
    PerformanceMetrics_End(capture);
    if (!HostFramePacket_Supports(&packet->frame)) {
      HostRuntimeDiagnostics_EndDraw(profile);
      stream->transition = true;
      break;
    }
    const uint64_t copy_start = SDL_GetTicksNS();
    if (!HostFramePacket_OwnPixels(packet)) {
      HostRuntimeDiagnostics_EndDraw(profile);
      SessionFatal_Request("Frame stream could not own the captured surfaces.");
      stream->stopped = true;
      break;
    }
    packet->copy_ns = SDL_GetTicksNS() - copy_start;
    packet->tick = snes_frame_counter;
    packet->completed_ns = SDL_GetTicksNS();
    const uint64_t cpu_end = cpu_start ? HostFrameProducer_ThreadCpuTimeNs() : 0;
    packet->cpu_ns = cpu_end >= cpu_start ? cpu_end - cpu_start : 0;
    HostRuntimeDiagnostics_EndDraw(profile);
    PresentActionEffects_QueueSourcePreparation(&packet->frame);
    HostFrameQueue_Publish(stream->queue);
    ++stream->frames;
    stream->next_ns += stream->interval_ns;
    if (stream->stopped) break;
    if (ScheduledSettings_IsDue() || DevAutomation_RequiresHostService()) break;
    /* Offer routine maintenance just after publishing a source, when the
     * owner has a full inter-tick idle window. A main-thread timer could stop
     * it just before the next tick while main was about to wait for present. */
    if (stream->service_deadline_ns &&
        SDL_GetTicksNS() >= stream->service_deadline_ns) {
      stream->maintenance = true;
      break;
    }
  }
  ActRaiser_SetBackgroundPacketTarget(NULL);
}

/* Per-outer-iteration draw + present (§3.5 — "PPM screenshot capture" and
 * the draw step both stay per-outer-iteration, not per-tick: even if the
 * accumulator ran several catch-up ticks this iteration, we draw/present
 * only the LAST one's resulting PPU state once). Caller gates this on
 * "did at least one tick actually run" (headless: always; non-headless:
 * produced_frame).
 *
 * alpha (R17/C4): the sub-tick phase, forwarded to the present. Both headless
 * modes pass kPresentationFrameGenerationPhaseNone and retain
 * one-tick-per-iteration cadence (§3.6):
 * pure headless skips submission, while headless-video submits that tick to
 * its unpaced hidden compositor. */
static void FinishFrameCapture(uint64_t profile, SimFrameData *sim) {
  DioramaPerformanceScope host_post_performance = {0};
  if (Diorama_IsActiveThisFrame())
    host_post_performance =
        DioramaPerformance_Begin(kDioramaPerformance_HostPost);
  /* This annotation is reused by frame submission after the host work below. */
  SimFrameCapture_Produce(sim);
  DevAutomation_ArmScheduledDioramaDump();
  HostDevTools_ServiceDioramaDump();
  DioramaPerformance_End(host_post_performance);
  HostInput_MarkFrameDrawn();
  HostRuntimeDiagnostics_EndDraw(profile);
}

static bool DrawAndPresentFrame(HostDisplayPresentMode present_mode,
                                float alpha) {
  const uint64_t profile = HostRuntimeDiagnostics_BeginDraw();
  RtlDrawPpuFrame();
  SimFrameData sim;
  FinishFrameCapture(profile, &sim);

  const bool presented = present_mode != kHostDisplayPresent_None &&
      HostDisplay_SubmitFrame(present_mode, alpha, &sim);
  if (!presented) DevAutomation_CaptureScheduledScreenshot(NULL);
  return presented;
}

typedef struct VoxelActivation {
  int mode;
  DioramaDepthTarget target;
  DioramaDepthPreparation depth;
  bool waiting_for_room, target_dirty;
  uint64_t started_ns, depth_started_ns, first_feedback_ns, last_feedback_ns;
  double depth_ms;
  unsigned feedback_frames;
} VoxelActivation;

static ArRenderRectI VoxelActivationViewport(ArRenderExtentI *output) {
  return ComputePresentationViewportWithOutput(
      &g_render_device, Settings_IgnoreAspectRatio(), g_settings.pixel_aspect,
      g_snes_width - 2 * (g_ws_extra - g_ws_display_extra), g_snes_height, output);
}

static DioramaDepthTarget VoxelActivationTarget(void) {
  const CrtPostConfig crt = Present_CaptureCrtConfig();
  ArRenderExtentI output = {0};
  ArRenderRectI viewport = VoxelActivationViewport(&output);
  const bool crt_active = CrtPost_RequiresTarget(&crt);
  if (crt_active) {
    const ArRenderExtentI target = CrtPost_TargetExtent(&crt, output);
    if (target.height != output.height)
      viewport = ArPresentationLayout_ResolveViewport(
          target.width, target.height, Settings_IgnoreAspectRatio(),
          g_settings.pixel_aspect == kPixelAspect_Crt43,
          g_snes_width - 2 * (g_ws_extra - g_ws_display_extra), g_snes_height);
  }
  if (ArRenderSceneScale_RequiresTarget(&g_render_device, viewport,
          g_settings.render_resolution, g_settings.scene_supersampling,
          g_settings.scene_antialiasing))
    return kDioramaDepthTarget_SceneScale;
  return crt_active ? kDioramaDepthTarget_Crt : kDioramaDepthTarget_Output;
}

static void PresentVoxelActivation(VoxelActivation *activation) {
  const uint64_t now = SDL_GetTicksNS();
  if (s_window_hidden || (activation->last_feedback_ns &&
      now - activation->last_feedback_ns < kHostDisplayEmulationFrameIntervalNs))
    return;
  ArRenderExtentI output = {0};
  const ArRenderRectI viewport = VoxelActivationViewport(&output);
  if (!ArRenderOutput_UseFull(&g_render_device, NULL, NULL) ||
      !ArRenderDevice_Clear(&g_render_device, (ArRenderColorF){0, 0, 0, 1}))
    return;
  /* The settings menu keeps its own status line; otherwise this is the same
   * loading screen as boot preparation. */
  if (SettingsOverlay_IsOpen())
    SettingsOverlay_RenderVoxelPreparation(viewport, output);
  else
    PreparationIndicator_DrawFrame(&g_render_device, output,
                                   (now - activation->started_ns) / 1000000u);
  if (HostDisplay_PresentCompositedFrame(kHostDisplayPresent_Loading)) {
    activation->last_feedback_ns = SDL_GetTicksNS();
    if (!activation->feedback_frames) {
      activation->first_feedback_ns = activation->last_feedback_ns;
      RuntimeLog_Printf("[voxel-activation] feedback-ns=%" PRIu64 "\n",
                        activation->first_feedback_ns);
    }
    ++activation->feedback_frames;
  }
}

static void FallBackFromVoxel(void) {
  Settings_FallBackToDiorama();
  SettingsOverlay_ReportVoxelUnavailable();
}

/* Called with runner ownership after polling input. Loading-frame presents
 * have a separate metrics context, regardless of the surrounding scenes. */
static bool ServiceVoxelActivation(VoxelActivation *activation) {
  if (g_settings.diorama_mode != kAction3D_Voxel) {
    if (activation->mode == kAction3D_Voxel) {
      DioramaDepthGpu_CancelPreparation();
      if (activation->started_ns) {
        RuntimeLog_Printf("[voxel-activation] result=cancelled\n");
        if (activation->feedback_frames) HostDisplay_LoadingCompleted();
      }
      *activation = (VoxelActivation){.mode = g_settings.diorama_mode};
    }
    (void)DioramaDepthGpu_Poll(&g_render_device); /* Reap a cancelled job without blocking. */
    return false;
  }
  if (!ArRenderDevice_IsReady(&g_render_device)) return false;
  const bool mode_changed = activation->mode != kAction3D_Voxel;
  /* Check layout at activation and while settings can change it. An active
   * renderer can also prepare an unusual bound target lazily. */
  const DioramaDepthTarget target =
      (mode_changed || activation->target_dirty || SettingsOverlay_IsOpen())
          ? VoxelActivationTarget()
          : activation->target;
  activation->target_dirty = false;
  if (mode_changed || target != activation->target ||
      activation->depth == kDioramaDepthPreparation_Idle) {
    if (mode_changed || !activation->started_ns)
      *activation = (VoxelActivation){.mode = kAction3D_Voxel};
    activation->target = target;
    activation->depth_started_ns = SDL_GetTicksNS();
    if (!activation->started_ns) activation->started_ns = activation->depth_started_ns;
    activation->depth = DioramaDepthGpu_Request(&g_render_device, target);
    if (mode_changed && activation->depth != kDioramaDepthPreparation_Failed &&
        !ImportedWorldTravel_Active())
      activation->waiting_for_room = ActRaiser_PrepareCurrentVoxelRoom();
    if (!activation->waiting_for_room && activation->depth == kDioramaDepthPreparation_Ready) {
      if (activation->feedback_frames) HostDisplay_LoadingCompleted();
      activation->started_ns = 0;
      return false;
    }
    AudioSession_SetPaused(true);
  }
  if (activation->depth != kDioramaDepthPreparation_Pending)
    (void)DioramaDepthGpu_Poll(&g_render_device); /* Reap work displaced by a ready target. */
  if (!activation->started_ns) return false;
  if (activation->depth == kDioramaDepthPreparation_Pending) {
    activation->depth = DioramaDepthGpu_Poll(&g_render_device);
    if (activation->depth == kDioramaDepthPreparation_Cancelled ||
        activation->depth == kDioramaDepthPreparation_Idle)
      activation->depth = DioramaDepthGpu_Request(&g_render_device, activation->target);
    if (activation->depth != kDioramaDepthPreparation_Pending)
      activation->depth_ms = (double)(SDL_GetTicksNS() - activation->depth_started_ns) / 1e6;
  }
  const bool failed = activation->depth == kDioramaDepthPreparation_Failed;
  const bool room_pending = !failed && activation->waiting_for_room &&
      (ActRaiserActionBg_VoxelPrebuildPending() || ActRaiser_PrepareCurrentVoxelRoom());
  if (activation->depth == kDioramaDepthPreparation_Pending || room_pending) {
    SettingsOverlay_Tick();
    HostDisplay_SetProducerPacing(false);
    PresentVoxelActivation(activation);
    SDL_Delay(1);
    return true;
  }

  const uint64_t now = SDL_GetTicksNS();
  const double interval_ms = activation->feedback_frames > 1
      ? (double)(activation->last_feedback_ns - activation->first_feedback_ns) /
          (1e6 * (activation->feedback_frames - 1)) : 0;
  RuntimeLog_Printf("[voxel-activation] result=%s completed-ns=%" PRIu64 " elapsed-ms=%.1f "
      "depth-ms=%.1f room-worker=%d feedback-frames=%u feedback-interval-ms=%.2f\n",
      failed ? "failed" : "ready", now, (double)(now - activation->started_ns) / 1e6,
      activation->depth_ms, activation->waiting_for_room, activation->feedback_frames, interval_ms);
  if (activation->feedback_frames) HostDisplay_LoadingCompleted();
  activation->started_ns = 0;
  if (failed) FallBackFromVoxel();
  /* Exclude time spent preparing from the next tick's catch-up budget. */
  return true;
}

/* Host-side work that follows one or more completed emulation ticks. Catch-up
 * still coalesces it to one pass, but retained-frame redraws do not run it:
 * host presentation can outpace emulation (dramatically in Unlimited), and
 * multiplying SRAM scans or host/APU policy checks by presentation throughput
 * both wastes work and contaminates the rendering measurement. */
/* Requires an idle runner owner, but preserves captured scene/resources. This
 * may run with independently owned future packets still in the display queue.
 * Keep warps, captures and settings application at the full drained boundary. */
static void RunPersistenceHousekeeping(void) {
  const PerformanceScope performance = PerformanceMetrics_Begin(kPerformance_Housekeeping);
  Diorama_FlushSettingsIfDirty();
  Sim3DCamera_FlushSettingsIfDirty();
  SettingsSession_PollWrites();

  SaveSlotHost_AfterTicks();
  PerformanceMetrics_End(performance);
}

static void RunPostTickHousekeeping(void) {
  AudioSession_AfterTicks();
  DevAutomation_AfterTicks();
  RunPersistenceHousekeeping();
}



/* Drop resource caches before checking the rebuilt feature set. A retained
 * frame carries old texture handles, so it must be discarded after reset. */
static void AppLoop_HandleGraphicsReset(const GameSessionConfig *config, Uint32 event_type) {
  HostComparisonWindow_Destroy();
  HostDisplay_ResetVsyncPacing();
  ArSdlRenderBackend_ResetTextureTransfers(&g_render_device);
  if (event_type == SDL_EVENT_RENDER_DEVICE_RESET) {
    CrtPost_Shutdown(&g_render_device);
    Diorama_ResetRendererResources(&g_render_device);
    PresentationTextures_HandleDeviceReset();
  }
  ManualReader_DestroyTextures();
  PreparationIndicator_ReleaseTextures(&g_render_device);
  HdReplacementHost_ReloadTextures();
  if (!SettingsOverlay_ReloadTextures(config->rom_data, config->rom_size)) {
    SessionFatal_RequestKind(
        kSessionFailure_GraphicsReset,
        "overlay resources could not be restored after graphics reset: %s",
        SDL_GetError());
  }
  PresentRendererResources_Reset();
  {
    RenderFeatureMask prepared_features = 0;
    if (!RenderPreparation_Prepare(&g_render_device, &prepared_features) ||
        !Settings_RenderCapabilitiesRetained(prepared_features))
      SessionFatal_RequestKind(
          kSessionFailure_GraphicsReset,
          "graphics reset could not restore the prepared feature set; "
          "restart the game to recheck hardware support");
  }
  HostInput_RequestPausedRedraw();
  HostDisplay_InvalidatePresentHistory();
}

/* Snapshot before routing so rejected events, held repeats and duplicate
 * bindings cannot appear as gameplay input edges in the trace. */
static uint32_t InputTrace_BeforeEvent(const SDL_Event *event) {
  if (!FrameTrace_InputLatency()) return UINT32_MAX;
  switch (event->type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
      return event->key.repeat ? UINT32_MAX : InputMap_State();
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      return InputMap_State();
    default:
      return UINT32_MAX;
  }
}

static void InputTrace_AfterEvent(const SDL_Event *event, uint32_t before) {
  if (before == UINT32_MAX) return;
  const uint32_t after = InputMap_State();
  if (after == before) return;
  const bool keyboard = event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_KEY_UP;
  const uint64_t touch_ns = TouchControls_ButtonSourceTime(event);
  FrameInputLatencyKind source =
      keyboard ? kFrameInputLatency_Keyboard : kFrameInputLatency_Gamepad;
  if (touch_ns) source = kFrameInputLatency_Touch;
  const FrameInputLatencyRow row = {
    .kind = source, .time_ns = SDL_GetTicksNS(),
    .event_ns = touch_ns ? touch_ns : event->common.timestamp,
    .inputs = after, .changed = before ^ after,
  };
  FrameTrace_Record(FrameTrace_InputLatency(), &row, sizeof(row));
}

typedef struct InputLatencyProbe {
  SDL_WindowID window;
  SDL_Semaphore *stop;
  int hold_ms;
} InputLatencyProbe;

/* Put a repeatable series of A-key presses into SDL's queue upstream of the
 * normal event pump. Vary the gap so samples exercise different tick phases. */
static int SDLCALL RunInputLatencyProbe(void *context) {
  const InputLatencyProbe *probe = context;
  for (int i = 0; i < 120; ++i) {
    if (SDL_WaitSemaphoreTimeout(probe->stop, 120 + i * 11 % 47)) return 0;
    SDL_Event event = {.key = {.type = SDL_EVENT_KEY_DOWN, .timestamp = SDL_GetTicksNS(),
        .windowID = probe->window, .scancode = SDL_SCANCODE_A, .key = SDLK_A, .down = true}};
    if (!SDL_PushEvent(&event)) return 1;
    if (SDL_WaitSemaphoreTimeout(probe->stop, probe->hold_ms)) return 0;
    event.key.type = SDL_EVENT_KEY_UP;
    event.key.timestamp = SDL_GetTicksNS();
    event.key.down = false;
    if (!SDL_PushEvent(&event)) return 1;
  }
  return 0;
}

/* Event routing stays flat; helpers own resource reset and modal input
 * precedence. Device add/remove and key release always reach their owners. */
static void AppLoop_PumpEventBatch(const GameSessionConfig *config, bool *running,
                                   VoxelActivation *activation) {
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
#ifdef __ANDROID__
    if (AndroidPlatform_IsDisplayRefreshEvent(event.type)) {
      HostDisplay_AndroidRefreshRateChanged();
      HostInput_RequestPausedRedraw();
      continue;
    }
#endif
    if (HostComparisonWindow_HandleEvent(&event) || ImportedWorldTravel_HandleEvent(&event))
      continue;
    const uint32_t before = InputTrace_BeforeEvent(&event);
    const bool handled = HostInput_HandleEvent(&event);
    InputTrace_AfterEvent(&event, before);
    if (handled) continue;
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
      *running = false;
      break;

    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
      activation->target_dirty = true;
      HostDisplay_WindowDisplayChanged();
      HostInput_RequestPausedRedraw();
      break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      activation->target_dirty = true;
      HostDisplay_WindowDisplayScaleChanged();
      HostInput_RequestPausedRedraw();
      break;
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
    case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
    case SDL_EVENT_DISPLAY_ADDED:
      HostDisplay_DisplayModeChanged(event.display.displayID);
      HostInput_RequestPausedRedraw();
      break;
    case SDL_EVENT_DISPLAY_REMOVED:
      HostDisplay_DisplayRemoved(event.display.displayID);
      HostInput_RequestPausedRedraw();
      break;

    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      activation->target_dirty = true;
      HostDisplay_RecomputeLogicalPresentation();
      HostInput_RequestPausedRedraw();
      break;
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_HIDDEN:
      s_window_hidden = true;
      break;
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_SHOWN:
      s_window_hidden = false;
      HostDisplay_ResetVsyncPacing();
      HostInput_RequestPausedRedraw();
      break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
      if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED && g_window &&
          event.window.windowID == SDL_GetWindowID(g_window))
        HostInput_LogStatus("focus-gained");
      HostDisplay_ResetVsyncPacing();
      HostInput_RequestPausedRedraw();
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      if (g_window && event.window.windowID == SDL_GetWindowID(g_window))
        HostInput_LogStatus("focus-lost");
      break;

    case SDL_EVENT_RENDER_TARGETS_RESET:
    case SDL_EVENT_RENDER_DEVICE_RESET:
      activation->target_dirty = true;
      if (event.type == SDL_EVENT_RENDER_DEVICE_RESET)
        activation->depth = kDioramaDepthPreparation_Idle;
      AppLoop_HandleGraphicsReset(config, event.type);
      break;
    case SDL_EVENT_RENDER_DEVICE_LOST:
      SessionFatal_RequestKind(kSessionFailure_GraphicsLost,
                               "graphics device lost: %s", SDL_GetError());
      break;

    }
  }
}

static void AppLoop_PumpEvents(const GameSessionConfig *config, bool *running,
                               VoxelActivation *activation) {
  const unsigned button_generation = TouchControls_ButtonGeneration();
  AppLoop_PumpEventBatch(config, running, activation);
  /* The first poll batch can end at SDL's sentinel ahead of the virtual pad
   * events generated by a touch. Give those events one more bounded batch
   * before the next tick or a potentially blocking window present. */
  if (*running && TouchControls_ButtonGeneration() != button_generation)
    AppLoop_PumpEventBatch(config, running, activation);
}

/* The frame loop: pump events, then either service a host pause, step uncapped
 * (headless), or advance the M6 fixed-timestep accumulator. */
void GameLoop_Run(const GameSessionConfig *config) {
  /* SDL presentation/upload stay on main. The action producer publishes owned
   * packets on the source clock and lends no live state to presentation.
   * Unsupported scenes retain the synchronous fixed-timestep accumulator. */

  bool running = true;
  /* Session input mode is fixed before this loop and remains immutable while
   * the producer runs. Do not inspect live replay state from the main thread. */
  const bool live_controls = InputReplay_PolicyChangesAllowed();
  unsigned delay_permille = kHostFramePlayoutDefaultDelayPermille;
  /* A zero override retains the old newest-completed policy for A/B traces. */
  int native_delay_us = -1;
  const char *native_delay_option = getenv("AR_FRAME_STREAM_NATIVE_DELAY_US");
  if (native_delay_option) {
    char *end;
    const long value = strtol(native_delay_option, &end, 10);
    if (end != native_delay_option && !*end && value >= 0 && value <= 33000)
      native_delay_us = (int)value;
  }
  const char *delay_option = getenv("AR_FRAME_STREAM_DELAY_PERMILLE");
  if (delay_option) {
    char *end;
    const unsigned long value = strtoul(delay_option, &end, 10);
    if (end != delay_option && !*end && value >= 1000 && value <= 3000)
      delay_permille = (unsigned)value;
  }
  uint64_t vsync_draw_lead_ns = 0;
  const char *vsync_lead_option = getenv("AR_FRAME_VSYNC_LATE_SELECT_US");
  if (vsync_lead_option) {
    char *end;
    const long value = strtol(vsync_lead_option, &end, 10);
    if (end != vsync_lead_option && !*end && value >= 1000 && value <= 12000)
      vsync_draw_lead_ns = (uint64_t)value * 1000;
  }
  const char *stream_option = getenv("AR_FRAME_STREAM");
  /* Enabled for ordinary play; AR_FRAME_STREAM=0 keeps a diagnostic fallback.
   * Headless replay/oracle runs retain their deterministic synchronous path. */
  const bool stream_enabled = !config->headless &&
      (!stream_option || strcmp(stream_option, "0") != 0);
  const char *present_fence_override = getenv("AR_GPU_PRESENT_FENCE_POLL");
  const char *vulkan_acquire_override = getenv("AR_VULKAN_NONBLOCKING_ACQUIRE");
  const bool try_vulkan_acquire = vulkan_acquire_override &&
      *vulkan_acquire_override && *vulkan_acquire_override != '0';
  bool stream_try_vulkan_acquire = false;
  uint64_t deferred_window_images = 0;
  if (try_vulkan_acquire && !ArSdlRenderBackend_SupportsNonblockingAcquire(&g_render_device))
    RuntimeLog_Printf("[vulkan-acquire] SDL has no nonblocking acquisition support\n");
  const char *latch_override = getenv("AR_INPUT_LATCH_SHORT_PRESSES");
  const bool latch_button_presses = !latch_override || (*latch_override && *latch_override != '0');
#ifdef SDL_PLATFORM_MACOS
  const char *display_link_override = getenv("AR_METAL_DISPLAY_LINK");
  const bool allow_metal_display_link = !display_link_override ||
      (*display_link_override && *display_link_override != '0');
#else
  const bool allow_metal_display_link = false;
#endif
  bool metal_display_link = false, metal_display_link_tried = false;
  uint64_t metal_display_link_ready_ns = 0;
  bool poll_present_fences = false;
  uint64_t deferred_presents = 0;
  if (stream_enabled)
    RuntimeLog_Printf("[frame-producer] bounded frame pipeline %s\n",
        HostFrameProducer_Init(DestroyProducerCoroutine, NULL)
            ? "enabled" : "unavailable; synchronous fallback");
  const char *sim_stream_option = getenv("AR_SIM_FRAME_STREAM");
  const char *world_oracle_option = getenv("AR_WORLDMAP_HLE_COMPARE");
  const char *sim_metadata_trace = getenv("AR_SIM3D_D1_TRACE");
  /* Town streaming keeps the same native source clock. Diagnostics needing
   * live CPU transactions or fully prepared capture metadata stay synchronous. */
  const bool sim_stream_enabled = (!sim_stream_option || strcmp(sim_stream_option, "0")) &&
      (!world_oracle_option || !world_oracle_option[0] || !strcmp(world_oracle_option, "0")) &&
      (!sim_metadata_trace || !sim_metadata_trace[0]);
  StreamJob stream = {0};
  atomic_init(&stream.input_sample, 0);
  atomic_init(&stream.input_time_ms, 0);
  bool stream_pending = false;
  bool stream_done = false;
  /* Diagnostic isolation of periodic ownership handoffs. Host events and
   * scheduled service still pause production even when this timer is zero. */
  uint64_t service_interval_ns = 1000000000;
  const char *service_option = getenv("AR_FRAME_STREAM_SERVICE_MS");
  if (service_option) {
    char *end;
    const unsigned long ms = strtoul(service_option, &end, 10);
    if (end != service_option && !*end && ms <= 10000)
      service_interval_ns = (uint64_t)ms * 1000000;
  }
  uint64_t stream_owner_service_ns = 0;
  uint64_t stream_endpoint_ns = 0, stream_report_ns = 0;
  uint64_t stream_epoch = 0;
  uint64_t stream_frames = 0;
  double stream_work_ms = 0, stream_copy_ms = 0, stream_bytes = 0, stream_age_ms = 0;
  const bool stream_log = stream_enabled && DiagnosticOptionEnabled("AR_FRAME_STREAM_LOG");
  unsigned stream_event = 0;
  int stream_tick = 0, cadence_tick = 0;
  uint64_t cadence_epoch = 0;
  FrameTrace *stream_trace = FrameTrace_Open(
      stream_enabled ? getenv("AR_FRAME_STREAM_TRACE") : NULL, kFrameTrace_Stream);
  FrameTrace *pacing_trace = FrameTrace_Open(
      stream_enabled ? getenv("AR_FRAME_PACING_TRACE") : NULL, kFrameTrace_Pacing);
  FrameTrace *sync_trace = FrameTrace_Open(
      config->headless ? NULL : getenv("AR_FRAME_SYNC_TRACE"), kFrameTrace_Synchronous);
  FrameTrace *gpu_prepare_trace = FrameTrace_Open(
      getenv("AR_GPU_PREPARE_TRACE"), kFrameTrace_GpuPrepare);
  FrameTrace *input_trace = FrameTrace_Open(
      config->headless ? NULL : getenv("AR_INPUT_LATENCY_TRACE"),
      kFrameTrace_InputLatency);
  FrameTrace_SetInputLatency(input_trace);
  const char *probe_option = input_trace ? getenv("AR_INPUT_LATENCY_PROBE_AT") : NULL;
  long probe_tick = probe_option ? strtol(probe_option, NULL, 10) : 0;
  InputLatencyProbe probe = {.hold_ms = 80};
  const char *probe_hold_option = probe_tick > 0 ? getenv("AR_INPUT_LATENCY_PROBE_HOLD_MS") : NULL;
  if (probe_hold_option) {
    char *end;
    const long value = strtol(probe_hold_option, &end, 10);
    if (end != probe_hold_option && !*end && value >= 1 && value <= 80)
      probe.hold_ms = (int)value;
  }
  SDL_Thread *probe_thread = NULL;
  DioramaFrameGeneration_SetPrepareTrace(gpu_prepare_trace);
  stream.measure_cpu = pacing_trace != NULL;
  HostDisplay_EnablePresentTrace(pacing_trace != NULL);
  uint64_t trace_producer_start = 0, trace_producer_complete = 0, trace_input = 0;
  uint64_t trace_producer_cpu = 0;
  if (stream_enabled && HostFrameProducer_Enabled()) {
    stream.queue = HostFrameQueue_Create();
    if (!stream.queue) {
      /* No game tick has run yet, so abandoning the owner here cannot migrate
       * a live coroutine. Allocation failure preserves the normal renderer. */
      HostFrameProducer_Shutdown();
      RuntimeLog_Printf("[frame-producer] packet allocation failed; synchronous fallback\n");
    }
  }
  bool logged_input_ready = false;
  uint64_t last_tick = SDL_GetTicks();  /* headless-only pacing (§3.6) */
  const uint32 emulation_frame_interval_ms =
      (uint32)(kHostDisplayEmulationFrameIntervalNs /
               kNanosecondsPerMillisecond);

  /* M6/§3.1,§3.3: fixed-timestep accumulator, non-headless only. */
  static const int kMaxCatchupFrames = 3;     /* spiral-of-death cap, §3.1 */
  uint64_t accumulator = 0;
  uint64_t sync_source_ns = 0, sync_epoch = 0;
  int sync_last_tick = 0, sync_pacing = -1;
  bool sync_reset = true;
  uint64_t last_time_ns = SDL_GetTicksNS();
  const HostDisplayPresentMode emulated_frame_present_mode =
      HostDisplay_EmulatedFramePresentMode(
          config->headless, config->headless_video);
  VoxelActivation voxel_activation = {0};
  while (running) {
    if (!stream_pending && metal_display_link) {
      ArSdlMetalDisplayLink_SetEnabled(g_window, false);
      metal_display_link = false;
    }
    if (!config->headless) {
      HostXboxUsbGamepad_Update();
      ServiceRumble(live_controls && g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) &&
          !HostInput_IsPaused() && !SettingsOverlay_IsOpen() && !HostInput_RenderComparisonOwnsPause());
    }
    /* A reset request is valid only in the owner iteration that handled it.
     * Early exits (pause, transition, shutdown) must not defer a recapture. */
    (void)HostDisplay_TakeVoxelCameraReseed(false);
    bool camera_reseed_handoff = false;
    /* Stream metadata is fixed until ownership returns. Runner memory is only
     * read on the synchronous path, after the producer has acknowledged pause. */
    const uint8 map_group = stream_pending ? stream.map_group : g_ram[kActRaiserWram_MapGroup];
    const uint8 map_number = stream_pending ? stream.map_number : g_ram[kActRaiserWram_CurrentMap];
    if (probe_tick > 0 && (stream_pending ? stream_tick : snes_frame_counter) >= probe_tick) {
      probe_tick = 0;
      probe.window = SDL_GetWindowID(g_window);
      probe.stop = SDL_CreateSemaphore(0);
      if (probe.window && probe.stop)
        probe_thread = SDL_CreateThread(RunInputLatencyProbe, "input-latency-probe", &probe);
      if (!probe_thread)
        RuntimeLog_Printf("[input-latency] synthetic probe could not start: %s\n", SDL_GetError());
    }
    InputMap_SetAngelControlsActive(live_controls &&
        ActRaiser_IsSimulationTown(map_group, map_number));
    InputMap_SetTwinStickActive(live_controls &&
        ActRaiser_IsSimulationTown(map_group, map_number) &&
        ActRaiserAngel_PlayerControlled());
    if (stream_pending) {
      const uint64_t trace_loop_ns = pacing_trace ? SDL_GetTicksNS() : 0;
      if (SessionFatal_Requested()) {
        HostFrameQueue_RequestPause(stream.queue);
        HostFrameProducer_Wait();
        stream_pending = false;
        running = false;
        continue;
      }
      if (DioramaDepthGpu_DrawFailed()) {
        HostFrameQueue_RequestPause(stream.queue);
        HostFrameProducer_Wait();
        while (HostFrameQueue_Read(stream.queue)) HostFrameQueue_Release(stream.queue);
        stream_pending = false;
        if (stream.stopped) running = false;
        stream.next_ns = stream_endpoint_ns = 0;
        accumulator = 0;
        sync_reset = true;
        last_time_ns = SDL_GetTicksNS();
        continue;
      }
      /* Handle game input and presentation controls without live runner reads.
       * Other events wait for the producer to acknowledge ownership. */
      SDL_PumpEvents();
      const uint64_t trace_pump_end = pacing_trace ? SDL_GetTicksNS() : 0;
      /* PumpEvents adds this bookkeeping marker even when nobody supplied
       * input. It is not a reason to interrupt the independent source clock. */
      SDL_FlushEvent(SDL_EVENT_POLL_SENTINEL);
      SDL_Event pending_event;
      bool has_event = false;
      uint32_t pressed_buttons = 0;
      while (SDL_PeepEvents(&pending_event, 1, SDL_PEEKEVENT,
                 SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0) {
        const unsigned type = pending_event.type;
        /* Auxiliary controls can change settings or destroy their window.
         * Leave their events queued until the producer returns ownership;
         * neither camera input nor the main-window shortcuts may consume them. */
        if (HostComparisonWindow_OwnsEvent(&pending_event)) {
          has_event = true;
          break;
        }
        /* These notifications are ignored by the ordinary event loop too. */
        const bool ignored = (type >= SDL_EVENT_JOYSTICK_AXIS_MOTION &&
            type <= SDL_EVENT_JOYSTICK_UPDATE_COMPLETE) ||
            type == SDL_EVENT_GAMEPAD_UPDATE_COMPLETE ||
            type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE ||
            type == SDL_EVENT_WINDOW_MOUSE_ENTER || type == SDL_EVENT_WINDOW_MOUSE_LEAVE ||
            type == SDL_EVENT_WINDOW_MOVED || type == SDL_EVENT_WINDOW_EXPOSED ||
            type == SDL_EVENT_WINDOW_OCCLUDED;
        /* Focus notifications do not change runner state or display timing. */
        const bool focus = type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
            type == SDL_EVENT_WINDOW_FOCUS_LOST;
        if (focus && g_window && pending_event.window.windowID == SDL_GetWindowID(g_window))
          HostInput_LogStatus(type == SDL_EVENT_WINDOW_FOCUS_GAINED ? "focus-gained"
                                                                    : "focus-lost");
        if (!ignored && !focus) {
          const uint32_t before = InputTrace_BeforeEvent(&pending_event);
          const bool latch_event = stream.latch_button_presses &&
              (type == SDL_EVENT_KEY_DOWN || type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
          const uint32_t held_before = latch_event ? InputMap_State() : 0;
          if (!HostInput_TryHandleStreamEvent(&pending_event, stream.sim_town)) {
            has_event = true;
            break;
          }
          if (latch_event)
            pressed_buttons |= InputMap_State() & ~held_before;
          InputTrace_AfterEvent(&pending_event, before);
        }
        SDL_PeepEvents(&pending_event, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST);
      }
      PublishStreamInput(&stream, pressed_buttons);
      /* Only the classified event above requests ownership. A second peek
       * races asynchronously posted gamepad updates: even an ignored sensor
       * or update-complete notification could otherwise pause the stream. */
      const uint64_t trace_events_end = pacing_trace ? SDL_GetTicksNS() : 0;
      if (has_event) stream_event = pending_event.type;
      if (has_event || SessionFatal_Requested())
        HostFrameQueue_RequestPause(stream.queue);
      stream_done = stream_done || HostFrameProducer_Poll();
      if (stream_done && stream.maintenance &&
          !has_event && !stream.stopped && !stream.transition &&
          !ScheduledSettings_IsDue() && !DevAutomation_RequiresHostService()) {
        /* A periodic persistence pass needs ownership, not an empty playout
         * queue. Draining future endpoints here held the producer idle until
         * their display time and made the next source tick start late. Poll's
         * acknowledgement makes runner reads safe; Resume preserves every
         * owned packet and the existing source/presentation clocks. */
        const uint64_t service_start_ns = stream_log ? SDL_GetTicksNS() : 0;
        RunPersistenceHousekeeping();
        const uint64_t service_end_ns = SDL_GetTicksNS();
        if (stream_log) RuntimeLog_Printf(
            "[stream-service] frames=%u full-waits=%u event=0 elapsed-ms=%.3f "
            "retained=%u work-ms=%.3f resume-slack-ms=%.3f tick=%d\n",
            stream.frames, stream.full_waits,
            (double)(service_end_ns - stream_owner_service_ns) / 1e6,
            HostFrameQueue_ReadyCount(stream.queue),
            (double)(service_end_ns - service_start_ns) / 1e6,
            ((double)stream.next_ns - (double)service_end_ns) / 1e6,
            snes_frame_counter);
        if (SessionFatal_Requested()) continue;
        stream_owner_service_ns = service_end_ns;
        stream.service_deadline_ns = service_interval_ns
            ? service_end_ns + service_interval_ns : 0;
        HostFrameQueue_Resume(stream.queue);
        if (!HostFrameProducer_Submit(ProduceFrameStream, &stream)) {
          SessionFatal_Request("Frame producer rejected its maintenance resume.");
          continue;
        }
        stream_done = false;
      }
      const uint64_t present_start_ns = SDL_GetTicksNS();
      HostFramePlayout playout = stream.playout;
      if (!stream.sim_town && native_delay_us < 0 && !playout.interpolate)
        playout = HostFramePlayout_ForMatchingOutputRate(
            playout, HostDisplay_NativePlayoutIntervalNs());
      const bool native_vsync_stream =
          !stream.sim_town && !playout.interpolate && !playout.delay_ns &&
          g_settings.refresh_mode == kRefreshMode_Vsync && HostDisplayStatus_VsyncActive();
      if (allow_metal_display_link && native_vsync_stream && !metal_display_link_tried &&
          !stream_done && !has_event && !SessionFatal_Requested()) {
        metal_display_link_tried = true;
        metal_display_link = ArSdlMetalDisplayLink_SetEnabled(g_window, true);
        metal_display_link_ready_ns = present_start_ns;
        if (metal_display_link)
          RuntimeLog_Printf("[metal-display-link] callback presentation active\n");
      }
      if (metal_display_link &&
          (!native_vsync_stream || stream_done || has_event || SessionFatal_Requested())) {
        ArSdlMetalDisplayLink_SetEnabled(g_window, false);
        metal_display_link = false;
      }
      if (vsync_draw_lead_ns && !metal_display_link && native_vsync_stream &&
          !stream_done && !has_event && !SessionFatal_Requested() &&
          present_start_ns < HostDisplay_VsyncDrawTimeNs(vsync_draw_lead_ns)) {
        /* Keep pumping input until there is enough time left to stage and
         * draw for the next refresh. Leave newer captures in the queue. */
        HostDisplay_YieldIfNoPresent(false, false, false);
        continue;
      }
      const uint64_t preparation_ns =
          !playout.interpolate && playout.delay_ns
              ? HostDisplay_NativeFrameSampleTime(present_start_ns)
              : HostFramePlayout_PreparationTime(playout, present_start_ns,
                                                 HostDisplay_NextPresentationDeadline());
      const uint64_t target_ns = HostFramePlayout_Target(playout, preparation_ns);
      const HostFramePacket *packet;
      /* Keep future endpoints queued. A latest-frame mailbox advances the
       * interpolation pair too early and then repeatedly clamps/holds it. */
      unsigned ready = HostFrameQueue_ReadyCount(stream.queue);
      const unsigned trace_queue_before = ready;
      unsigned trace_uploads = 0;
      if (!playout.interpolate) {
        /* No interpolation history is needed. Discard stale captures before
         * upload, not after doing their CPU/GPU preparation. Ticks still ran. */
        while (ready > 1 &&
            (packet = HostFrameQueue_Peek(stream.queue, 1)) &&
            HostFramePlayout_AcceptsPacket(playout, packet->source_ns, target_ns)) {
          HostFrameQueue_Release(stream.queue);
          --ready;
        }
      }
      if (metal_display_link) {
        if (ArSdlMetalDisplayLink_Ready(g_window)) {
          metal_display_link_ready_ns = present_start_ns;
        } else if (present_start_ns - metal_display_link_ready_ns < 500000000 ||
                   (SDL_GetWindowFlags(g_window) & SDL_WINDOW_OCCLUDED)) {
          HostDisplay_YieldIfNoPresent(false, false, false);
          continue;
        } else {
          RuntimeLog_Printf("[metal-display-link] no drawable callback; using SDL presentation\n");
          ArSdlMetalDisplayLink_SetEnabled(g_window, false);
          metal_display_link = false;
        }
      }
      if (poll_present_fences && !stream.sim_town && !playout.interpolate &&
          !stream_done && !has_event && !SessionFatal_Requested() &&
          !ArSdlRenderBackend_PresentFenceReady(&g_render_device)) {
        /* Keep polling input while saturated. The queue already discarded
         * stale due captures, so the next draw can still select a fresh one. */
        ++deferred_presents;
        HostDisplay_YieldIfNoPresent(false, false, false);
        continue;
      }
      if (stream_try_vulkan_acquire && !stream_done && !has_event && !SessionFatal_Requested()) {
        bool image_ready = false;
        if (!ArSdlRenderBackend_TryAcquireWindowImage(&g_render_device, &image_ready)) {
          RuntimeLog_Printf("[vulkan-acquire] trying an image failed, using SDL presentation: %s\n",
              SDL_GetError());
          stream_try_vulkan_acquire = false;
        } else if (!image_ready) {
          /* Leave the capture in the queue and service input until a real
           * image is available. The next iteration can choose a newer tick. */
          ++deferred_window_images;
          HostDisplay_YieldIfNoPresent(false, false, false);
          continue;
        }
      }
      while (ready && HostFramePlayout_NeedsEndpoint(
                 playout, stream_endpoint_ns, target_ns) &&
             (packet = HostFrameQueue_Read(stream.queue)) &&
             HostFramePlayout_AcceptsPacket(playout, packet->source_ns, target_ns)) {
        --ready;
        if (!HostDisplay_StageOwnedFrame(&packet->frame)) {
          HostFrameQueue_RequestPause(stream.queue);
          SessionFatal_Request("Frame pipeline could not upload its owned endpoint.");
          break;
        }
        stream_endpoint_ns = packet->source_ns;
        stream_tick = packet->tick;
        if (pacing_trace) {
          ++trace_uploads;
          trace_producer_start = packet->started_ns;
          trace_producer_complete = packet->completed_ns;
          trace_input = packet->input_ns;
          trace_producer_cpu = packet->cpu_ns;
        }
        const uint64_t now = stream_log ? SDL_GetTicksNS() : 0;
        if (stream_log) {
          if (!stream_report_ns) stream_report_ns = now;
          stream_frames++;
          stream_work_ms += (double)(packet->completed_ns - packet->started_ns) / 1e6;
          stream_copy_ms += (double)packet->copy_ns / 1e6;
          stream_bytes += (double)packet->copied_bytes / (1024 * 1024);
          stream_age_ms += (double)(now - packet->source_ns) / 1e6;
        }
        HostFrameQueue_Release(stream.queue);
        if (stream_log && now - stream_report_ns >= kNanosecondsPerSecond) {
          RuntimeLog_Printf("[frame-stream] captures-hz=%.3f work-ms=%.3f copy-ms=%.3f "
              "copy-MiB=%.3f upload-age-ms=%.3f source-age-ms=%.3f\n",
              stream_frames * 1e9 / (double)(now - stream_report_ns),
              stream_work_ms / stream_frames, stream_copy_ms / stream_frames,
              stream_bytes / stream_frames, stream_age_ms / stream_frames,
              (double)(now - stream_endpoint_ns) / 1e6);
          stream_report_ns = now;
          stream_frames = 0;
          stream_work_ms = stream_copy_ms = stream_bytes = stream_age_ms = 0;
        }
      }
      if (!stream_done || HostFrameQueue_Read(stream.queue)) {
        const uint64_t trace_ready_ns = pacing_trace ? SDL_GetTicksNS() : 0;
        const uint64_t sample_now_ns = SDL_GetTicksNS();
        const uint64_t present_deadline_ns = HostDisplay_NextPresentationDeadline();
        const uint64_t sample_ns =
            !playout.interpolate && playout.delay_ns ? preparation_ns :
                HostFramePlayout_PreparationTime(playout, sample_now_ns,
                    present_deadline_ns);
        const uint64_t present_target_ns = HostFramePlayout_Target(playout, sample_ns);
        /* An early draw must not clamp an old pair just because the producer
         * has not reached the output-time endpoint yet. Keep servicing it
         * until that endpoint arrives or the output deadline itself is due. */
        const bool await_endpoint = HostFramePlayout_AwaitEndpoint(
            playout, stream_endpoint_ns, present_target_ns, sample_now_ns, sample_ns) ||
            HostFramePlayout_AwaitNativeDeadline(playout, stream_endpoint_ns,
                present_target_ns, sample_now_ns, present_deadline_ns);
        const float phase = HostFramePlayout_Phase(
            playout, stream_endpoint_ns, present_target_ns);
        const bool presented = !await_endpoint && HostDisplay_TryRepresentFrame(
            phase, true, playout.interpolate, false);
        if (!presented && stream_try_vulkan_acquire &&
            ArSdlRenderBackend_FinishUnusedWindowImage(&g_render_device)) {
          RuntimeLog_Printf(
              "[vulkan-acquire] draw abandoned an acquired image, using SDL presentation\n");
          stream_try_vulkan_acquire = false;
        }
        if (presented && !playout.interpolate && stream_endpoint_ns) {
          PerformanceMetrics_Add(kPerformanceCount_NativePresents, 1);
          if (cadence_epoch == stream_epoch) {
            if (stream_tick == cadence_tick)
              PerformanceMetrics_Add(kPerformanceCount_SourceHolds, 1);
            else if (stream_tick > cadence_tick + 1)
              PerformanceMetrics_Add(kPerformanceCount_SourceSkips, stream_tick - cadence_tick - 1);
          }
          cadence_epoch = stream_epoch;
          cadence_tick = stream_tick;
        }
        const uint64_t trace_complete_ns = (stream_trace || pacing_trace)
            ? SDL_GetTicksNS() : 0;
        if (presented && stream_trace) {
          const FrameStreamTraceRow row = {
            .start_ns = present_start_ns, .complete_ns = trace_complete_ns,
            .endpoint_ns = stream_endpoint_ns, .alpha = phase, .target_ns = present_target_ns,
            .tick = stream_tick, .interval_ns = stream.interval_ns,
            .interpolation = playout.interpolate, .epoch = stream_epoch,
          };
          FrameTrace_Record(stream_trace, &row, sizeof(row));
        }
        /* Keep slow idle iterations for event-pump and owner-ack attribution. */
        if (pacing_trace && (presented || trace_uploads ||
                            trace_ready_ns - trace_loop_ns > kNanosecondsPerMillisecond)) {
          const FramePacingTraceRow row = {
              .loop_ns = trace_loop_ns,
              .prepare_ns = present_start_ns,
              .ready_ns = trace_ready_ns,
              .complete_ns = trace_complete_ns,
              .uploads = trace_uploads,
              .queue_before = trace_queue_before,
              .queue_after = HostFrameQueue_ReadyCount(stream.queue),
              .presented = presented,
              .tick = stream_tick,
              .epoch = stream_epoch,
              .source_ns = stream_endpoint_ns,
              .producer_start_ns = trace_producer_start,
              .producer_complete_ns = trace_producer_complete,
              .input_ns = trace_input,
              .pump_ns = trace_pump_end - trace_loop_ns,
              .input_events_ns = trace_events_end - trace_pump_end,
              .owner_poll_ns = present_start_ns - trace_events_end,
              .producer_cpu_ns = trace_producer_cpu,
              .playout_target_ns = present_target_ns,
              .sample_ns = sample_ns,
              .interval_ns = stream.interval_ns,
              .interpolation = playout.interpolate,
              .pacing_source = HostDisplay_PacingSource(),
              .render =
                  await_endpoint ? (HostDisplayPresentTrace){0} : HostDisplay_LastPresentTrace(),
          };
          FrameTrace_Record(pacing_trace, &row, sizeof(row));
        }
        HostDisplay_YieldIfNoPresent(presented, false, false);
        continue;
      }
      stream_pending = false;
      camera_reseed_handoff = !stream.sim_town && !stream.transition &&
          !stream.stopped && g_settings.diorama_mode == kAction3D_Voxel;
      if (stream_log) {
        char stall[64] = "";
        if (stream.stall_ns)
          snprintf(stall, sizeof(stall), " stall-dropped-ms=%.3f", (double)stream.stall_ns / 1e6);
        RuntimeLog_Printf("[stream-service] frames=%u full-waits=%u event=%u elapsed-ms=%.3f%s\n",
            stream.frames, stream.full_waits, stream_event,
            (double)(SDL_GetTicksNS() - stream_owner_service_ns) / 1e6, stall);
      }
      stream_event = 0;
      RunPostTickHousekeeping();
      HostInput_MarkFrameDrawn();
      DevAutomation_ArmScheduledDioramaDump();
      HostDevTools_ServiceDioramaDump();
      DevAutomation_CaptureScheduledScreenshot(NULL);
      if (stream.transition && !SessionFatal_Requested()) {
        stream.next_ns = stream_endpoint_ns = 0;
        HostDisplay_SetProducerPacing(false);
        HostDisplay_InvalidatePresentHistory();
        DrawAndPresentFrame(emulated_frame_present_mode, 0.0f);
      }
      if (stream.stopped || SessionFatal_Requested()) { running = false; continue; }
      accumulator = 0;
      sync_reset = true;
      last_time_ns = SDL_GetTicksNS();
    }
    const bool pipeline_log = HostRuntimeDiagnostics_PipelineLoggingEnabled();
    PerformanceMetrics_Configure(g_settings.performance_overlay != 0 || pipeline_log,
        pipeline_log);
    const PerformanceScope events = PerformanceMetrics_Begin(kPerformance_Events);
    AppLoop_PumpEvents(config, &running, &voxel_activation);
    PerformanceMetrics_End(events);
    if (!logged_input_ready) {
      logged_input_ready = true;
      HostInput_LogStatus("event-loop-ready");
    }

    if (HostLocalization_ExitRequested() ||
        RuntimeSettings_LifecycleRequest() != kRuntimeLifecycle_None ||
        SessionFatal_Requested()) {
      running = false;
      continue;
    }

    if (!running) continue;
    if (SettingsOverlay_IsOpen()) {
      SettingsSession_PollWrites();
      if (SettingsSession_TakeWriteFailure()) SettingsOverlay_ReportSaveFailure();
    }
    if (DioramaDepthGpu_TakeDrawFailure() && g_settings.diorama_mode == kAction3D_Voxel)
      FallBackFromVoxel();
    const bool show_voxel_feedback = !config->headless && !config->headless_video;
    if (show_voxel_feedback && ServiceVoxelActivation(&voxel_activation)) {
      HostDisplay_SetProducerPacing(false);
      stream.next_ns = stream_endpoint_ns = 0;
      accumulator = 0;
      sync_reset = true;
      last_time_ns = SDL_GetTicksNS();
      continue;
    }
    if (!ImportedWorldTravel_Active() && ImportedWorldTravel_Pending())
      ImportedWorldTravel_Begin();
    if (ImportedWorldTravel_Active()) {
      HostDisplay_SetProducerPacing(false);
      running = ImportedWorldTravel_Update(s_window_hidden);
      if (running && ImportedWorldTravel_DrawWorld()) {
        RenderPreparation_PrepareSelectedFeatures(&g_render_device);
        const bool presented = !s_window_hidden &&
            DrawAndPresentFrame(emulated_frame_present_mode, 0);
        HostDisplay_YieldIfNoPresent(presented, s_window_hidden, false);
      }
      stream.next_ns = stream_endpoint_ns = 0;
      accumulator = 0;
      sync_reset = true;
      last_time_ns = SDL_GetTicksNS();
      HostInput_RequestPausedRedraw();
      continue;
    }

    HostInput_ApplyAnalogCamera();
    HostPpuOutput_SetAuthenticEnabled(
        HostInput_RenderComparisonCaptureRequired());
    HostInput_UpdateRenderComparison();
    HostInput_ServiceSimMenuRequests();

    /* Host-owned pauses do not issue the game's native SPC $F2 command. The
     * coordinator above freezes authentic music, replacement music, and SFX. */
    const bool host_paused =
        HostInput_IsPaused() || SettingsOverlay_IsOpen() ||
        HostInput_RenderComparisonOwnsPause();
    AudioSession_SetPaused(host_paused);
    AudioPresentationPolicy_SetAuthentic(
        RenderComparison_UsesAuthenticAudio());

    if (host_paused) {
      HostDisplay_SetProducerPacing(false);
      stream.next_ns = stream_endpoint_ns = 0;
      /* §3.4: don't accumulate wall-clock time spent paused — otherwise
       * unpausing would fire a burst of catch-up ticks. last_time_ns is
       * re-stamped every paused iteration below, so it's always "just now"
       * by the time the game actually unpauses. */
      accumulator = 0;
      sync_reset = true;
      /* R17/C2: a pause can last minutes, and a settings change applied during
       * it (ScheduledSettings_ApplyIfDue runs below, on the first unpaused
       * iteration, BEFORE any tick can fire) re-derives geometry. Drop the
       * retained slot so the first iteration after unpausing cannot
       * re-present a pre-pause frame at pre-change geometry. */
      HostDisplay_InvalidatePresentHistory();
      /* Advance hold-to-accelerate value stepping. Wall-clock scheduled, so
       * it is correct at whatever rate this loop runs; a value it changes
       * sets g_paused_redraw_pending, which the redraw below honors. */
      SettingsOverlay_Tick();
      RenderPreparation_PrepareSelectedFeatures(&g_render_device);
      /* Re-render the emulated frame only when something changed (a settings
       * edit, a resize); it is not re-rendered per iteration. */
      HostInput_RedrawPausedFrameIfNeeded();
      /* Re-present unconditionally to keep the window alive while paused. The
       * present is paced by HostDisplay_SubmitFrame's selected host cadence.
       * game_tick=false: no tick ran, so this must not capture a new image
       * endpoint or advance pair timing. */
      bool presented = false;
      if (!config->headless && !s_window_hidden) {
        const HostDisplayPresentMode present_mode =
            SettingsOverlay_IsOpen()
                ? kHostDisplayPresent_Menu
                : kHostDisplayPresent_Paused;
        presented = HostDisplay_SubmitFrame(
            present_mode, kPresentationFrameGenerationPhaseNone, NULL);
      }
      /* Pacing comes from the present itself (vsync block or the selected
       * software throttle in HostDisplay_SubmitFrame), so menu input polling
       * and repaints follow Refresh rate too. The fixed sleep remains only as
       * the anti-spin fallback when nothing presents (hidden window,
       * headless). */
      if (!presented) {
        const PerformanceScope pacing = PerformanceMetrics_Begin(kPerformance_Pacing);
        SDL_Delay(emulation_frame_interval_ms);
        PerformanceMetrics_End(pacing);
      }
      last_time_ns = SDL_GetTicksNS();
      continue;
    }

    ScheduledSettings_ApplyIfDue();
    if (RuntimeSettings_LifecycleRequest() != kRuntimeLifecycle_None)
      continue; /* An import/reset must not execute another old-session tick. */
    if (show_voxel_feedback && voxel_activation.mode != g_settings.diorama_mode &&
        g_settings.diorama_mode == kAction3D_Voxel)
      continue; /* Present the activation cue before the first Voxel capture. */

    RenderPreparation_PrepareSelectedFeatures(&g_render_device);
    if (config->headless) {
      /* Headless mode is uncapped by default and advances exactly one tick per
       * outer iteration. Oracle/replay tooling depends on it running as fast as
       * the CPU allows. */
      bool stop_requested = false;
      RunOneEmulatedTick(&stop_requested);
      if (stop_requested) running = false;
      RunPostTickHousekeeping();
      DrawAndPresentFrame(emulated_frame_present_mode,
                          kPresentationFrameGenerationPhaseNone);

      if (DevAutomation_ShouldQuit()) running = false;
      /* AR_PACE=1: throttle headless to ~60fps for real-time listening and
       * observation. The default turbo path advances the serialized APU target
       * with each game tick, so handshake timing remains emulated-time
       * deterministic even when those ticks run faster than wall time. */
      static int pace = kUninitializedEnvironmentOption;
      if (pace == kUninitializedEnvironmentOption)
        pace = getenv("AR_PACE") ? 1 : 0;
      if (pace) {
        uint64_t now = SDL_GetTicks();
        uint64_t elapsed = now - last_tick;
        if (elapsed < emulation_frame_interval_ms) {
          const PerformanceScope pacing = PerformanceMetrics_Begin(kPerformance_Pacing);
          SDL_Delay((Uint32)(emulation_frame_interval_ms - elapsed));
          PerformanceMetrics_End(pacing);
        }
        last_tick = SDL_GetTicks();
      }
      continue;
    }

    const uint64_t source_interval_ns = HostDisplayPacing_SourceFrameIntervalNs(
        kHostDisplayEmulationFrameIntervalNs, Diorama_IsActiveThisFrame(),
        g_settings.gpu_interp_enabled,
        Settings_InterpolationSourceRate());
    const bool source_interpolation = Diorama_IsActiveThisFrame() && g_settings.gpu_interp_enabled;
    const uint64_t source_now_ns = SDL_GetTicksNS();
    if (stream.queue && stream.playout.interval_ns &&
        (stream.interval_ns != source_interval_ns ||
         stream.playout.interpolate != source_interpolation ||
         (stream.next_ns && source_now_ns > stream.next_ns + 3 * source_interval_ns))) {
      /* A changed source clock or long host interruption invalidates the old
       * interpolation pair. Establish a fresh synchronous capture before
       * streaming again; never reinterpret that pair with the new period. */
      stream.next_ns = stream_endpoint_ns = 0;
      HostDisplay_InvalidatePresentHistory();
    }
    stream.interval_ns = source_interval_ns;
    stream.playout = HostFramePlayout_Create(source_interval_ns,
        source_interpolation, delay_permille);
    if (!stream.playout.interpolate) {
      if (native_delay_us >= 0) stream.playout.delay_ns = (uint64_t)native_delay_us * 1000;
      if (g_settings.refresh_mode == kRefreshMode_Unlimited) stream.playout.delay_ns = 0;
    }
    /* Below-source software limits intentionally coalesce several ticks into
     * one draw. Keep that established accumulator behavior; a bounded image
     * queue must not throttle the game clock down to the requested render rate. */
    const bool low_render_limit = g_settings.refresh_mode == kRefreshMode_Limit &&
        (uint64_t)g_settings.frame_limit_fps < kNanosecondsPerSecond / source_interval_ns;
    const bool stream_allowed =
        stream.queue && !low_render_limit && !s_window_hidden && !HostInput_IsTurbo() &&
        (Diorama_IsActiveThisFrame() ||
         (sim_stream_enabled &&
          ActRaiser_IsSimulationTown(g_ram[kActRaiserWram_MapGroup],
                                     g_ram[kActRaiserWram_CurrentMap]) &&
          !ActRaiserSimMenu_OwnsInput() && !ActRaiserSimMenu_OwnsPresentation())) &&
        !g_settings.scene_inspector;
    if (HostDisplay_TakeVoxelCameraReseed(camera_reseed_handoff &&
            stream_allowed && !config->headless && stream.next_ns &&
            stream.map_group == g_ram[kActRaiserWram_MapGroup] &&
            stream.map_number == g_ram[kActRaiserWram_CurrentMap])) {
      /* History is already invalidated and the producer has acknowledged
       * ownership. Recapture this native state with the reset settings now,
       * rather than waiting a whole accumulator period to execute a tick.
       * capture_ticks remains zero; next_ns and the source identity survive. */
      const uint64_t reseed_start_ns = SDL_GetTicksNS();
      const int reseed_tick_before = snes_frame_counter;
      const bool reseeded = DrawAndPresentFrame(kHostDisplayPresent_CameraReseed,
          kPresentationFrameGenerationPhaseNone);
      RuntimeLog_Printf("[camera-reseed] tick-before=%d tick=%d capture-ticks=%d "
          "source-ns=%llu next-source-ns=%llu "
          "start-ns=%llu complete-ns=%llu presented=%d\n",
          reseed_tick_before, snes_frame_counter, reseeded ? 0 : -1,
          (unsigned long long)stream_endpoint_ns,
          (unsigned long long)stream.next_ns, (unsigned long long)reseed_start_ns,
          (unsigned long long)SDL_GetTicksNS(), reseeded);
      if (!reseeded) HostDisplay_InvalidatePresentHistory();
    }
    if (stream_allowed && HostDisplay_CanPresentDuringProduction()) {
      HostDisplay_SetProducerPacing(true);
      metal_display_link_tried = false;
      stream.sim_town = !Diorama_IsActiveThisFrame();
      stream.latch_button_presses = latch_button_presses && !stream.sim_town;
      poll_present_fences = !stream.sim_town && !stream.playout.interpolate &&
          StreamPresentFencePolling(present_fence_override);
      ArSdlRenderBackend_EnablePresentFencePolling(&g_render_device, poll_present_fences);
      stream_try_vulkan_acquire = try_vulkan_acquire && !stream.sim_town &&
          !stream.playout.interpolate && g_settings.refresh_mode == kRefreshMode_Vsync &&
          HostDisplayStatus_VsyncActive() &&
          ArSdlRenderBackend_SupportsNonblockingAcquire(&g_render_device);
      if (stream_try_vulkan_acquire)
        RuntimeLog_Printf("[vulkan-acquire] nonblocking presentation active\n");
      if (!stream.sim_town && g_settings.diorama_mode == kAction3D_Voxel)
        PresentActionEffects_StartSourceWorker();
      stream.underlay_serial = stream.sim_town ? SimWorldMap_Serial() : 0;
      stream.map_group = g_ram[kActRaiserWram_MapGroup];
      stream.map_number = g_ram[kActRaiserWram_CurrentMap];
      const uint64_t now = SDL_GetTicksNS();
      if (!stream.next_ns) {
        stream.next_ns = now;
        ++stream_epoch;
      }
      /* The worker has returned ownership. Do not carry edges from a prior
       * batch across a menu, focus, or room handoff. */
      if (stream.latch_button_presses)
        atomic_store_explicit(&stream.input_sample, 0, memory_order_relaxed);
      PublishStreamInput(&stream, 0);
      stream.stopped = stream.transition = false;
      stream_owner_service_ns = now;
      stream.service_deadline_ns = service_interval_ns ? now + service_interval_ns : 0;
      HostFrameQueue_Resume(stream.queue);
      if (!HostFrameProducer_Submit(ProduceFrameStream, &stream)) {
        SessionFatal_Request("Frame producer rejected its bounded stream.");
        continue;
      }
      stream_pending = true;
      stream_done = false;
      continue;
    }
    stream.next_ns = stream_endpoint_ns = 0;

    HostDisplay_SetProducerPacing(false);

    /* M6/§3.1: fixed-timestep accumulator (non-headless only). The game
     * thread is no longer paced by a fixed millisecond delay here —
     * HostDisplay_SubmitFrame owns the present wait, and this wall-clock
     * accumulator owns the emulated tick rate independently. */
    {
      const uint64_t emulation_frame_interval_ns =
          HostDisplayPacing_SourceFrameIntervalNs(
              kHostDisplayEmulationFrameIntervalNs,
              Diorama_IsActiveThisFrame(),
              g_settings.gpu_interp_enabled,
              Settings_InterpolationSourceRate());
      uint64_t now_ns = SDL_GetTicksNS();
      uint64_t dt = now_ns - last_time_ns;
      last_time_ns = now_ns;
      accumulator += dt;
      /* Spiral-of-death cap (§3.1) with Limit-aware headroom. Refresh=Limit
       * sleeps on this thread, so at Limit <~30fps
       * one deliberate present interval exceeds three emulation ticks and the
       * fixed cap would discard wall time EVERY iteration, permanently
       * slowing the game (~58.3Hz at Limit=25; exactly 60.000Hz at 20 — the
       * audio-drift rate the emulation interval protects). Allow one limit
       * interval + one tick so the intentional sleep always banks; genuine
       * hitches beyond that still clamp. No other presentation mode contributes
       * headroom to this emulation-side safety bound. */
      const uint64_t catchup_cap_ns =
          HostDisplay_CatchupCapNs(
              emulation_frame_interval_ns, kMaxCatchupFrames);
      const bool catchup_limited = accumulator > catchup_cap_ns;
      if (catchup_limited) accumulator = catchup_cap_ns;
      const int pacing_source = HostDisplay_PacingSource();
      const bool native_sync = !(g_diorama_frame_active && g_settings.gpu_interp_enabled);
      const uint64_t sample_ns = HostDisplay_NativeFrameSampleTime(now_ns);
      if (catchup_limited) sync_reset = true;
      if (sync_reset || pacing_source != sync_pacing) {
        ++sync_epoch;
        sync_last_tick = 0;
        sync_reset = false;
      }
      sync_pacing = pacing_source;
      const uint64_t target_ns = now_ns;
      const int tick_before = snes_frame_counter;

      bool produced_frame = false;
      while (running && accumulator >= emulation_frame_interval_ns) {
        bool stop_requested = false;
        RunOneEmulatedTick(&stop_requested);
        if (stop_requested) running = false;
        accumulator -= emulation_frame_interval_ns;
        produced_frame = true;
      }
      if (produced_frame) sync_source_ns = now_ns - accumulator;
      if (DevAutomation_ShouldQuit()) running = false;
      // A replay/fatal stop can leave undrained catch-up ticks. They must not
      // execute after its final transaction or become an invalid alpha.
      if (!running) accumulator = 0;

      /* R17/C4: the sub-tick phase, taken AFTER the drain — whatever wall-clock
       * time has accrued toward the next tick but has not yet produced one.
       * This is the quantity present-time interpolation used to reconstruct
       * from its own clock divided by an EMA of the tick period; here it is
       * exact, and it cannot be corrupted by presents because presents do not
       * write the accumulator. The drain loop's own exit condition guarantees
       * the range. */
      SDL_assert(accumulator < emulation_frame_interval_ns);
      const float alpha =
          (float)accumulator /
          (float)emulation_frame_interval_ns;

      if (produced_frame) RunPostTickHousekeeping();

      /* R17/C5: the render rate is now independent of the tick rate.
       *
       * Presents used to fire ONLY when the drain produced a tick, which pinned
       * the present rate at (or below) 60.0988Hz no matter what the display or
       * the user's Refresh-rate setting said, and left every wall-clock-driven
       * present-side animation sampled at exactly the tick rate. For scroll
       * interpolation that was fatal rather than merely coarse: with one present
       * per capture, the phase was always ~0, so the feature could not do
       * anything at all.
       *
       * Between ticks the emulated state has not changed, so there is nothing
       * to re-capture. Re-compositing is still required at the selected host
       * cadence: presentation-owned camera/effect time may have advanced, and
       * the FPS counter promises completed host presents rather than emulation
       * updates. Frame interpolation is a separate optional transformation of
       * that retained tick; disabling it passes
       * kPresentationFrameGenerationPhaseNone and must never
       * collapse Vsync/Uncapped/Limit/Unlimited presentation back to ~60 Hz. */
      bool presented = false;
      if (!s_window_hidden) {
        if (produced_frame) {
          presented = DrawAndPresentFrame(emulated_frame_present_mode, alpha);
        } else if (HostDisplay_TryRepresentFrame(
                       alpha,
                       g_diorama_frame_active,
                       g_settings.gpu_interp_enabled,
                       HostInput_IsPausedRedrawPending())) {
          presented = true;
        }
      }
      /* Count the selected native source at every completed present, including
       * held ticks. Trace source schedule and completion separately; this is
       * software timeline age, not physical input/display latency. */
      if (presented && native_sync && sync_source_ns) {
        PerformanceMetrics_Add(kPerformanceCount_NativePresents, 1);
        if (sync_last_tick) {
          if (snes_frame_counter == sync_last_tick)
            PerformanceMetrics_Add(kPerformanceCount_SourceHolds, 1);
          else if (snes_frame_counter > sync_last_tick + 1)
            PerformanceMetrics_Add(kPerformanceCount_SourceSkips,
                                   snes_frame_counter - sync_last_tick - 1);
        }
        sync_last_tick = snes_frame_counter;
      }
      if (presented && sync_trace) {
        const FrameSyncTraceRow row = {
          .sample_ns = now_ns, .complete_ns = SDL_GetTicksNS(),
          .interval_ns = emulation_frame_interval_ns, .remainder_ns = accumulator,
          .alpha = alpha, .tick = snes_frame_counter, .produced = produced_frame,
          .interpolation = !native_sync, .source_ns = sync_source_ns, .epoch = sync_epoch,
          .tick_delta = snes_frame_counter - tick_before, .pacing_source = pacing_source,
          .target_ns = target_ns, .map_group = g_ram[kActRaiserWram_MapGroup],
          .map_number = g_ram[kActRaiserWram_CurrentMap], .presentation_sample_ns = sample_ns,
        };
        FrameTrace_Record(sync_trace, &row, sizeof(row));
      }
      /* INVARIANT: every iteration either presents (normally blocking on vsync
       * or a guaranteed-nonzero throttle; explicit Unlimited presentation is
       * the opt-in exception) or yields. One unconditional
       * line, not a property of the branch structure above — four independent
       * reviewers found this exact hole in an earlier draft where the sleep was
       * attached to the hidden-window arm, and "the code happens to fall through
       * to a sleep" is precisely the kind of structural invariant this codebase
       * has now lost five times. The no-present/no-sleep counter must stay 0. */
      HostDisplay_YieldIfNoPresent(
          presented, s_window_hidden, produced_frame);
    }
  }
  if (probe_thread) {
    int status = 0;
    SDL_SignalSemaphore(probe.stop);
    SDL_WaitThread(probe_thread, &status);
    if (status) RuntimeLog_Printf("[input-latency] synthetic probe could not queue an event\n");
  }
  SDL_DestroySemaphore(probe.stop);
  if (stream_pending) HostFrameQueue_RequestPause(stream.queue);
  HostFrameProducer_Shutdown();
  PresentActionEffects_StopSourceWorker();
  HostFrameQueue_Destroy(stream.queue);
  DioramaFrameGeneration_SetPrepareTrace(NULL);
  FrameTrace_SetInputLatency(NULL);
  FrameTrace *traces[] = {stream_trace, pacing_trace, sync_trace, gpu_prepare_trace, input_trace};
  FrameTrace_CloseAll(traces, sizeof(traces) / sizeof(traces[0]));
  const HostDisplayYieldTrace yield_trace = HostDisplay_EndPresentTrace();
  ArSdlRenderBackend_EnablePresentFencePolling(&g_render_device, false);
  if (metal_display_link) ArSdlMetalDisplayLink_SetEnabled(g_window, false);
  if (deferred_presents)
    RuntimeLog_Printf("[present-fence-poll] deferred-iterations=%" PRIu64 "\n", deferred_presents);
  if (deferred_window_images)
    RuntimeLog_Printf("[vulkan-acquire] no-image-iterations=%" PRIu64 "\n", deferred_window_images);
  if (yield_trace.slow_yields)
    RuntimeLog_Printf("[present-yield] slow-yields=%" PRIu64 " max-ms=%.3f\n",
                      yield_trace.slow_yields, (double)yield_trace.maximum_ns / 1e6);
  HostDisplay_SetProducerPacing(false);
  HostDisplay_InvalidatePresentHistory();
  ServiceRumble(false);
  InputMap_SetAngelControlsActive(false);
  InputMap_SetTwinStickActive(false);
}
