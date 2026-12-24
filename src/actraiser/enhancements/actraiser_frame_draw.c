/* ActRaiser frame draw: the per-frame PPU draw transaction
 * (ActRaiserDrawPpuFrame): scanout callbacks, publishing the scanout and the
 * captures, and the order the enhancement passes run in.
 * Phase: game (frame transaction). */
#include "actraiser/enhancements/actraiser_enhancements_internal.h"
#include "funcs.h"
#include "app/runtime_log.h"
#include "host/host_ppu_output.h"
#include "host/host_frame_surfaces.h"
#include "diorama/diorama_gpu_policy.h"
#include "diorama/diorama_camera_policy.h"
#include "action/action_voxel.h"
#include <math.h>
#include "actraiser/actraiser_church_capture.h"

/* The diorama skybox view the last frame published; ActRaiser_LiveDioramaSkybox
 * hands out a copy. */
static SrPpuSurfaceView s_live_diorama_skybox;
static int32_t s_live_diorama_skybox_world_x;
/* Sub-texel remainder of the view's world origin. */
static float s_live_diorama_skybox_world_x_fraction;
static float s_pending_diorama_skybox_world_x_fraction;
static bool s_live_diorama_skybox_periodic;
static DioramaTrunkGuardSource s_live_diorama_trunk_guard;
static DioramaVoxelGuardSource s_live_diorama_voxel_guard;

void ActRaiser_LiveDioramaTrunkGuard(DioramaTrunkGuardSource *out) {
  if (out) *out = s_live_diorama_trunk_guard;
}
void ActRaiser_LiveDioramaVoxelGuard(DioramaVoxelGuardSource *out) {
  if (out) *out = s_live_diorama_voxel_guard;
}
#include "actraiser_diorama_terrain.inc"

static bool BulkObjClearEnabled(void) {
  static bool initialized, enabled;
  if (!initialized) {
    const char *setting = getenv("AR_PPU_BULK_OBJ_CLEAR");
    enabled = !setting || strcmp(setting, "0") != 0;
    initialized = true;
  }
  return enabled;
}

#if AR_STOCK_US
const SrPpuBgPacket *ActRaiser_LiveBackgroundPacket(void) { return NULL; }

void ActRaiser_SetBackgroundPacketTarget(SrPpuBgPacket *packet) {
  (void)packet;
}

static SrPpuBgPacket *ActiveBackgroundPacket(void) { return NULL; }
static void ClearBackgroundPacket(void) {}
static void FinishBackgroundPacket(void) {}
static SrPpuBgPacket *PrepareBackgroundPacket(bool profile_diorama) {
  (void)profile_diorama;
  return NULL;
}
#else
static SrPpuBgPacket s_default_background_packet;
static SrPpuBgPacket *s_background_packet = &s_default_background_packet;
static const SrPpuBgPacket *s_live_background_packet;

const SrPpuBgPacket *ActRaiser_LiveBackgroundPacket(void) {
  return s_live_background_packet;
}

void ActRaiser_SetBackgroundPacketTarget(SrPpuBgPacket *packet) {
  if (!packet && s_live_background_packet &&
      s_live_background_packet != &s_default_background_packet) {
    /* Paused redraws and diagnostics can recapture without another scanout.
     * Preserve that publication when the producer yields ownership, before
     * its queue can be recycled or destroyed. This copies once per handoff,
     * rather than once per produced frame. */
    memcpy(&s_default_background_packet, s_live_background_packet,
        SrPpuBgPacket_Size(s_live_background_packet));
    s_live_background_packet = &s_default_background_packet;
  }
  s_background_packet = packet ? packet : &s_default_background_packet;
}

/* The packet is per-scanout state; FrameQueue owns it across producer ticks. */
static DioramaGpuCaptureMode BackgroundPacketMode(void) {
  return DioramaGpuPolicy_ForRoom(g_ram[kActRaiserWram_MapGroup],
      g_ram[kActRaiserWram_CurrentMap]).capture;
}
static SrPpuBgPacket *ActiveBackgroundPacket(void) {
  return BackgroundPacketMode() != kDioramaGpuCapture_Off
      ? s_background_packet : NULL;
}

static void ClearBackgroundPacket(void) {
  s_live_background_packet = NULL;
  s_background_packet->words[2] = 0;
}

static void FinishBackgroundPacket(void) {
  s_live_background_packet = NULL;
  SrPpuBgPacket *p = s_background_packet;
  if (!ActiveBackgroundPacket() || !g_diorama_frame_active) return;
  static bool reported;
  if (!reported) {
    reported = true;
    RuntimeLog_Printf("[gpu-bg-capture] first packet=%ux%u mask=%u\n", p->words[0], p->words[1],
                      p->words[2]);
  }
  if (!p->words[2]) return;
  const DioramaGpuCaptureMode mode = BackgroundPacketMode();
  const bool validate = mode == kDioramaGpuCapture_Validate ||
      mode == kDioramaGpuCapture_TilesValidate;
  static unsigned frames, rejected, mismatch_frames;
  unsigned mismatches = 0;
  const int planes[2][3] = {{SR_PPU_OVERLAY_BG1, kDioramaPlane_Bg1Hi, kDioramaPlane_Bg1Far},
      {SR_PPU_OVERLAY_BG2, kDioramaPlane_Bg2Hi, kDioramaPlane_Bg2Far}};
  for (unsigned bg = 0; bg < 2; ++bg) {
    bool ready = (p->words[2] & (1u << bg)) != 0;
    for (unsigned y = 0; ready && y < p->words[1]; ++y)
      ready = p->words[SR_PPU_BG_PACKET_HEADER_WORDS +
          SrPpuBgPacket_Row(bg, y) * SR_PPU_BG_PACKET_ROW_WORDS] != 0;
    if (ready && validate) for (unsigned band = 0; band < 3; ++band) {
      const uint32_t *pixels = (const uint32_t *)g_diorama_layer_pixels[planes[bg][band]];
      for (unsigned y = 0; y < p->words[1]; ++y) for (unsigned x = 0; x < p->words[0]; ++x) {
        const uint32_t got = SrPpuBgPacket_Color(p, bg, band, x, y);
        const uint32_t expected = pixels ? pixels[y * p->words[0] + x] : 0;
        if (got != expected) {
          if (mismatches++ == 0)
            RuntimeLog_Printf(
                "[gpu-bg-capture] mismatch bg=%u band=%u x=%u y=%u got=%08x expected=%08x\n", bg,
                band, x, y, got, expected);
          ready = false;
        }
      }
    }
    /* The hub promotes statue faces after scanout; it remains CPU-owned. */
    if (bg == 1 && ActRaiser_DioramaDeathHeimHubFacesPromoted()) ready = false;
    if (!ready) {
      /* Mixed supported/unsupported frames still have complete CPU fallback
       * surfaces. Materialize only the rows that scanout actually omitted. */
      if (p->owned_sources & (1u << bg)) {
        for (unsigned y = 0; y < p->words[1]; ++y) {
          const unsigned row = SrPpuBgPacket_Row(bg, y);
          if (p->words[SR_PPU_BG_PACKET_HEADER_WORDS + row * SR_PPU_BG_PACKET_ROW_WORDS] < 2)
            continue;
          for (unsigned band = 0; band < 3; ++band) {
            uint32_t *dst = (uint32_t *)g_diorama_layer_pixels[planes[bg][band]];
            if (dst) for (unsigned x = 0; x < p->words[0]; ++x)
              dst[y * p->words[0] + x] = SrPpuBgPacket_Color(p, bg, band, x, y);
          }
        }
      }
      p->owned_sources &= ~(1u << bg);
      p->words[2] &= ~(1u << bg);
      ++rejected;
    }
  }
  if ((p->words[2] & 4u) && validate && s_live_diorama_skybox.data) {
    for (unsigned y = 0; y < p->words[5]; ++y) {
      const uint32_t *expected = (const uint32_t *)(s_live_diorama_skybox.data +
          y * s_live_diorama_skybox.pitch_bytes);
      for (unsigned x = 0; x < p->words[4]; ++x) {
        const uint32_t got = SrPpuBgPacket_Color(p, 2, 0, x, y);
        if (got != expected[x] && mismatches++ == 0)
          RuntimeLog_Printf("[gpu-bg-capture] skybox mismatch x=%u y=%u got=%08x expected=%08x\n",
              x, y, got, expected[x]);
      }
    }
    if (mismatches) { p->words[2] &= ~4u; p->owned_sources &= ~4u; }
  }
  if (mismatches) ++mismatch_frames;
  if (++frames % 300 == 0) {
    unsigned full_add_rows = 0;
    if (p->words[7]) for (unsigned y = 0; y < p->words[1]; ++y)
      full_add_rows += p->words[p->words[7] + y] != 0;
    RuntimeLog_Printf("[gpu-bg-capture] frames=%u rejected-sources=%u mismatch-frames=%u mask=%u "
                      "owned=%u full-add-rows=%u\n",
                      frames, rejected, mismatch_frames, p->words[2], p->owned_sources,
                      full_add_rows);
  }
  if (p->words[2]) s_live_background_packet = p;
}

static SrPpuBgPacket *PrepareBackgroundPacket(bool profile_diorama) {
  const DioramaGpuCaptureMode bg_packet_mode = BackgroundPacketMode();
  s_background_packet->request_flags = DioramaGpuPolicy_CaptureFlags(
      bg_packet_mode, getenv("AR_GPU_BG_FULL_ADD"));
  /* This native-only room promotes statue sprites into BG2 after scanout. */
  if (g_ram[kActRaiserWram_MapGroup] == kActRaiserMapGroup_DeathHeim &&
      g_ram[kActRaiserWram_CurrentMap] == kActRaiserDeathHeimMap_Hub)
    s_background_packet->request_flags = 0;
  return profile_diorama ? ActiveBackgroundPacket() : NULL;
}
#endif

void ActRaiser_LiveDioramaSkybox(SrPpuSurfaceView *out, int32_t *world_x,
                               float *world_x_fraction, bool *periodic) {
  if (out) *out = s_live_diorama_skybox;
  if (world_x) *world_x = s_live_diorama_skybox_world_x;
  if (world_x_fraction) *world_x_fraction = s_live_diorama_skybox_world_x_fraction;
  if (periodic) *periodic = s_live_diorama_skybox_periodic;
}

/* Sim3D reports renderer-local contract state; this host seam owns the policy
 * decision to end the session. Keeping that conversion beside the capture
 * orchestration prevents the low-level renderer from depending on app state. */
void ActRaiser_ReportSim3DCaptureContractFailure(void) {
  switch (Sim3D_GetCaptureContractFailure()) {
    case kSim3DCaptureContract_RendererUnavailable:
      SessionFatal_Request(
          "Simulation town 3D is active, but its core renderer is unavailable. "
          "Restart after checking graphics memory and driver stability, or "
          "disable Simulation town 3D in settings.ini.");
      break;
    case kSim3DCaptureContract_SurfaceAllocation:
      SessionFatal_Request(
          "Simulation town 3D could not allocate or bind its core capture "
          "surfaces. Close other graphics-heavy applications and restart, or "
          "disable Simulation town 3D in settings.ini.");
      break;
    case kSim3DCaptureContract_ObjectSourcesUnavailable:
      SessionFatal_Request(
          "Simulation town 3D lost both of its object-rendering sources. "
          "Restart the game. If this repeats, disable Simulation object "
          "billboards in settings.ini and report the affected town/frame.");
      break;
    case kSim3DCaptureContract_Ok:
    default:
      break;
  }
}

typedef struct ActRaiserPpuScanoutContext {
  unsigned shape_game_frame;
  bool shape_trace;
  ActRaiserPpuShapeRegisters shape_before;
} ActRaiserPpuScanoutContext;

static void ActRaiser_PpuScanoutLineCallback(
    void *user_data, const SrPpuScanoutLineContext *context) {
  ActRaiserPpuScanoutContext *scanout = user_data;
  if (!scanout || !context) return;
  if ((context->flags & SR_PPU_SCANOUT_LINE_BEFORE) != 0u) {
    if (context->line > 0u)
      ActRaiserActionBg_ObserveRoomSceneFrameLine(
          &context->state, context->line - 1u);
    if (ActRaiser_DioramaBoundsTrackingActive()) {
      if (context->line > 0u)
        ActRaiser_DioramaSampleBg2Bounds(&context->state, (int)context->line - 1);
      else for (int y = -g_ws_extra_top; y < 0; y++)
        ActRaiser_DioramaSampleBg2Bounds(&context->state, y);
    }
    if (scanout->shape_trace)
      ActRaiser_PpuShapeCaptureRegisters(
          &context->state, &scanout->shape_before);
  } else if ((context->flags & SR_PPU_SCANOUT_LINE_AFTER_HDMA) != 0u) {
    if (context->line == SR_PPU_NATIVE_HEIGHT &&
        ActRaiser_DioramaBoundsTrackingActive())
      for (int y = SR_PPU_NATIVE_HEIGHT;
           y < (int)SR_PPU_NATIVE_HEIGHT + g_ws_extra_bottom; y++)
        ActRaiser_DioramaSampleBg2Bounds(&context->state, y);
    if (scanout->shape_trace)
      ActRaiser_PpuShapeTraceLine(
        scanout->shape_game_frame, (int)context->line,
        &scanout->shape_before, context);
  }
}

static void ActRaiser_PpuScanoutIrqCallback(
    void *user_data, uint32_t line) {
  CpuRegSnapshot snap;
  const bool observe_interrupt =
      RtlGameEventEnabled(SR_EVENT_MASK_INTERRUPT);
  const uint32 interrupt_pc =
      observe_interrupt ? ActRaiser_LastBlockPc() : 0u;
  const uint16 interrupt_vector =
      g_cpu.emulation ? 0xfffeu : 0xffeeu;
  (void)user_data;
  ActRaiser_SaveRegs(&g_cpu, &snap);
  if (observe_interrupt) {
    ActRaiser_EmitInterrupt(
        SR_INTERRUPT_IRQ, SR_EVENT_INTERRUPT_ENTER, interrupt_pc,
        interrupt_vector, (int32_t)line, "irq");
  }
  cpu_push_interrupt_frame(&g_cpu);
  g_sr_in_interrupt = 1;
  IrqHandler_M1X1(&g_cpu);
  g_sr_in_interrupt = 0;
  ActRaiser_RestoreRegs(&g_cpu, &snap);
  if (observe_interrupt) {
    ActRaiser_EmitInterrupt(
        SR_INTERRUPT_IRQ, SR_EVENT_INTERRUPT_EXIT, interrupt_pc,
        interrupt_vector, (int32_t)line, "irq");
  }
}

static void ActRaiser_ReportVerticalCaptureRows(void) {
  if (ActRaiser_DeveloperFlagEnabled(
          kActRaiserDeveloperFlag_VerticalExtensionLog)) {
    /* Where each destination's content actually LANDED, which is the check that
     * catches the row-origin class of bug: the HUD surfaces are consumed in
     * AUTHENTIC screen space and must not move when the vertical margin
     * changes, while the diorama planes are consumed in CAPTURE space and must
     * move by exactly the margin. Both on one line so a regression in either
     * is one diff apart. */
    int width = kActRaiserAuthenticWidth + 2 * g_ws_extra;
    size_t pitch = (size_t)width * 4;
    int hud0 = -1, hud1 = -1, plane0 = -1, plane1 = -1;
    for (int y = 0; y < kHostDisplayFramebufferHeight; y++) {
      const uint32_t *r =
          (const uint32_t *)(g_hud_bg_pixels + (size_t)y * pitch);
      for (int x = 0; x < width; x++)
        if (r[x]) {
          if (hud0 < 0)
            hud0 = y;
          hud1 = y;
          break;
        }
    }
    const uint8_t *bg2 = g_diorama_layer_pixels[SR_PPU_OVERLAY_BG2];
    /* The plane's own pitch, not the HUD's: the diorama planes are bound
     * apron-wide. A diagnostic that exists to catch origin bugs must not carry
     * one, and the wrong stride would slide its reported rows a little further
     * every row it walked. */
    const size_t plane_pitch =
        ActionApron_SurfacePitch(width, SR_PPU_OBJ_APRON);
    const SrPpuBgPacket *packet = ActRaiser_LiveBackgroundPacket();
    const bool gpu_bg2 = packet && (packet->owned_sources & 2u);
    if (bg2)
      for (int y = 0; y < kHostDisplayFramebufferHeight; y++) {
        const uint32_t *r = (const uint32_t *)(bg2 + (size_t)y * plane_pitch);
        for (int x = 0; x < width + (int)SR_PPU_OBJ_APRON * 2; x++)
          /* Owned captures deliberately leave CPU pixels untouched. Keep this
           * opt-in diagnostic about the current frame, not the last CPU one. */
          if (gpu_bg2 ? ((unsigned)y < packet->words[1] &&
                        (unsigned)x < packet->words[0] &&
                        SrPpuBgPacket_Color(packet, 1, 0, (unsigned)x, (unsigned)y))
                      : r[x]) {
            if (plane0 < 0)
              plane0 = y;
            plane1 = y;
            break;
          }
      }
    int margin_top, margin_bottom;
    ActRaiser_LiveVerticalMargins(&margin_top, &margin_bottom);
    RuntimeLog_Printf("[vext-rows] gf=%u top=%d bottom=%d hudbg=[%d..%d] "
            "bg2plane=[%d..%d] "
            "objs_unlocked=%u\n",
            ActRaiser_ReadWram16(kActRaiserWram_GameFrame), margin_top,
            margin_bottom, hud0, hud1, plane0, plane1,
            ActRaiser_TakeVextUnlockedObjects());
  }
}

static void ActRaiser_ReportTitleScanout(const SnesRunnerApi *scanout_api,
                                         SrRunnerHandle *scanout_runner,
                                         bool scanout_ready,
                                         uint8_t hdma_active_mask) {
  /* AR_TITLELOG=1: per-frame title-screen PPU probe (map bytes, BG mode,
   * HDMAEN, Mode-7 matrix, INIDISP) for deriving/validating the settled-logo
   * gate above. Diagnostic only. */
  if (ActRaiser_DeveloperFlagEnabled(kActRaiserDeveloperFlag_TitleLog)) {
    static int last_gf = -1;
    int gf = (int)ActRaiser_ReadWram16(kActRaiserWram_GameFrame);
    if (gf != last_gf) {
      SrPpuStateSnapshot scanout_initial = {
          .struct_size = sizeof(scanout_initial),
      };
      if (scanout_ready &&
          scanout_api->query_ppu_state(scanout_runner, &scanout_initial) ==
              SR_RESULT_OK) {
        last_gf = gf;
        RuntimeLog_Printf("[titlelog] gf=%d $18=%02x $19=%02x bgmode=%02x "
                "hdmaen=%02x m7=[%04x %04x %04x %04x] inidisp=%02x\n",
                gf, g_ram[kActRaiserWram_MapGroup],
                g_ram[kActRaiserWram_CurrentMap],
                scanout_initial.bg_mode_control, hdma_active_mask,
                (uint16)scanout_initial.mode7_matrix[0],
                (uint16)scanout_initial.mode7_matrix[1],
                (uint16)scanout_initial.mode7_matrix[2],
                (uint16)scanout_initial.mode7_matrix[3],
                scanout_initial.display_control);
      }
    }
  }
}

static void ActRaiser_PublishScanout(SrResult scanout_status,
                                     const SrPpuScanoutResult *result,
                                     const SrPpuBackgroundViewRequest *skybox,
                                     bool action) {
  if (skybox->pixels && scanout_status == SR_RESULT_OK &&
      (result->flags & SR_PPU_SCANOUT_BACKGROUND_VIEW_READY)) {
    s_live_diorama_skybox_periodic =
        (skybox->flags & SR_PPU_BACKGROUND_VIEW_NATIVE_PAGE) != 0;
    /* Publish the actual request's mapping with its pixels. Presentation must
     * not reconstruct margins or finite-world policy from another snapshot. */
    s_live_diorama_skybox_world_x = (int32_t)SrPpuBackgroundView_WorldLeft(
        skybox, (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg2CameraX));
    s_live_diorama_skybox_world_x_fraction =
        s_pending_diorama_skybox_world_x_fraction;
    s_live_diorama_skybox = (SrPpuSurfaceView){
        .flags = SR_PPU_SURFACE_BOUND | SR_PPU_SURFACE_HAS_CONTENT,
        .pixel_format = SR_PPU_PIXEL_FORMAT_ARGB8888_U32,
        .data = (const uint8_t *)skybox->pixels,
        .byte_size = skybox->pitch_bytes * skybox->height,
        .pitch_bytes = skybox->pitch_bytes,
        .width_pixels = skybox->width,
        .height_pixels = skybox->height,
        .origin_x = 0,
        .origin_y = -skybox->screen_y0,
        .scale = 1,
    };
  }
  if (scanout_status != SR_RESULT_OK) {
    RuntimeLog_Printf("[ppu-scanout] status=%d gf=%u map=%02x/%02x "
        "skybox=%ux%u world=%ux%u origin=%d,%d flags=%u\n",
        (int)scanout_status,
        ActRaiser_ReadWram16(kActRaiserWram_GameFrame),
        g_ram[kActRaiserWram_MapGroup], g_ram[kActRaiserWram_CurrentMap],
        skybox->width, skybox->height, skybox->world_width,
        skybox->world_height, skybox->screen_x0, skybox->screen_y0,
        skybox->flags);
    SessionFatal_Request(
        "The runner could not render the current PPU frame. Restart the game. "
        "If this repeats, report the room and the [ppu-scanout] diagnostic.");
  }
  const uint32_t authentic_camera_flags =
      SR_PPU_SCANOUT_AUTHENTIC_CAMERA_BG1 | SR_PPU_SCANOUT_AUTHENTIC_CAMERA_BG2;
  const bool authentic_frame_valid =
      scanout_status == SR_RESULT_OK &&
      (result->flags & SR_PPU_SCANOUT_AUTHENTIC_SURFACE_READY) != 0u &&
      (!action ||
       (result->final_state.flags & SR_PPU_STATE_FORCED_BLANK) != 0u ||
       result->final_state.bg_mode != 1u ||
       (result->flags & authentic_camera_flags) == authentic_camera_flags);
  const uint64_t previous_authentic_serial = HostPpuOutput_AuthenticFrameSerial();
  HostPpuOutput_AuthenticFrameCompleted(authentic_frame_valid);
  if (HostPpuOutput_AuthenticEnabled() && !authentic_frame_valid &&
      !(result->final_state.display_control & 0x80u) &&
      (result->final_state.display_control & 0x0fu)) {
    SrDmaStateSnapshot dma = {.struct_size = sizeof(dma)};
    const SnesRunnerApi *api = ActRaiser_RunnerApi();
    const SrResult dma_status = api && ActRaiser_Runner()
        ? api->query_dma_state(ActRaiser_Runner(), &dma)
        : SR_RESULT_UNAVAILABLE;
    const SrDmaChannelState *channel = &dma.channels[2];
    RuntimeLog_Printf("[authentic-invalid] gf=%u scene=%02x/%02x scanout=%d flags=%08x "
        "inidisp=%02x mode=%u serial=%llu->%llu dma=%d "
        "ch2={flags:%x mode:%u target:%02x source:%02x:%04x} "
        "hdma-shadow=%02x camera=%u,%u margins=%u,%u,%u,%u\n",
        ActRaiser_ReadWram16(kActRaiserWram_GameFrame),
        g_ram[kActRaiserWram_MapGroup], g_ram[kActRaiserWram_CurrentMap],
        (int)scanout_status, result->flags, result->final_state.display_control,
        result->final_state.bg_mode,
        (unsigned long long)previous_authentic_serial,
        (unsigned long long)HostPpuOutput_AuthenticFrameSerial(),
        (int)dma_status, channel->flags, channel->mode, channel->b_address,
        channel->a_bank, channel->a_address, g_ram[kActRaiserWram_HdmaEnableShadow],
        ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraX),
        ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraY),
        result->final_state.margin_left, result->final_state.margin_right,
        result->final_state.margin_top, result->final_state.margin_bottom);
  }
}

static void ActRaiser_FinishSceneCapture(void) {
  int width = kActRaiserAuthenticWidth + 2 * g_ws_extra;
  /* g_pixels is bound apron-wide; the authentic frame starts kPpuObjApron
   * columns in. Offset the base and pass the real pitch. */
  Sim3D_FinishCapture(g_pixels + ActionApron_DisplayOffset(SR_PPU_OBJ_APRON),
                      ActionApron_SurfacePitch(width, SR_PPU_OBJ_APRON),
                      ActRaiser_ReadWram16(kActRaiserWram_GameFrame));
  ActRaiser_ReportSim3DCaptureContractFailure();
  /* Promote captured sprites before publishing the frame's planes. */
  ActRaiser_DioramaDeathHeimHubStatuesFinish(width);
  /* Expand scene sprites after scanout and Death Heim promotion, so the
   * apron's claimed-set test sees the completed scene planes. */
  const ActionApronGeometry apron_geom = ActRaiser_ObjApronGeometry();
  ActRaiser_DioramaApronFinish(&apron_geom);
  /* Isolated apron sprites must join the same subscreen winner resolve as
   * scanout before additive planes are published (notably Marahna's water). */
  if (apron_geom.apron > 0 && ActRaiser_DioramaBgApronMask() &&
      !ActRaiser_ResolvePpuCaptureAprons(ActiveBackgroundPacket())) {
    static bool reported;
    if (!reported) RuntimeLog_Printf("[ppu-capture] could not resolve additive capture aprons\n");
    reported = true;
  }
  FinishBackgroundPacket();
}

static void ActRaiser_PublishFrameCapture(SrResult scanout_status,
                                          const SrPpuScanoutResult *result) {
  /* Latch the margin state the frame was ACTUALLY
   * rendered with, here, rather than letting FrameSlot_Capture read live g_ppu.
   * Between this function and the frame slot capture, the application loop may call
   * HostPpuOutput_Rebind(), whose public margin configuration
   * zeroes both live margins — reading g_ppu later would silently describe a
   * different frame than the pixels came from. The non-diorama rebind gate
   * normally prevents this mismatch; latching at the producer boundary makes
   * that safety independent of the gate. */
  const bool scanned = scanout_status == SR_RESULT_OK;
  ActRaiser_CommitFramePlan(scanned ? (int)result->final_state.margin_left : 0,
                            scanned ? (int)result->final_state.margin_right : 0,
                            scanned ? (int)result->final_state.margin_top : 0,
                            scanned ? (int)result->final_state.margin_bottom : 0);
  ActRaiser_ReportVerticalCaptureRows();
}

static SrResult ActRaiser_DrawPpuFrameTransaction(
    void *user_data, SrRunnerHandle *runner,
    const SrPpuFrameTransactionContext *context);

void ActRaiserDrawPpuFrame(void) {
  ActRaiserChurchCapture_BeginFrame();
  ClearLiveTerrain();
  ClearBackgroundPacket();
  ActRaiserSimMenu_ObserveScene(ActRaiser_ReadWram16(kActRaiserWram_MapGroup));
  const PerformanceScope pipeline = PerformanceMetrics_Begin(kPerformance_Ppu);
  const uint8_t map_group = g_ram[kActRaiserWram_MapGroup];
  const uint8_t map_number = g_ram[kActRaiserWram_CurrentMap];
  const bool action = ActRaiser_IsActionMapGroup(map_group);
  const bool sim_town = ActRaiser_IsSimulationTown(map_group, map_number);

  /* Overlay bindings are host-owned and persistent; capture policy is
   * game-owned and rebuilt every frame so no prior mode can leak a region. */
  if (Sim3D_BeginFrame())
    HostPpuOutput_Rebind();
  if (!ActRaiser_ResetPpuFrameCaptures()) {
    SessionFatal_Request(
        "The runner could not reset frame capture policy. Restart after "
        "rebuilding the game and runner together.");
  }
  /* Exact-position overrides have two owners. Action rebuilds them during
   * its object scan and deliberately keeps them over pause/freeze redraws.
   * A sim town rebuilds its own sideband during the composition pass and must
   * likewise keep it over a redraw where the emulated game did not advance.
   * Any other scene clears the prior owner's positions: a stale action value
   * can resurrect a parked sim slot, while a stale sim value can displace the
   * next non-town scene (ledger §34). */
  const ActRaiserExactPositionOwner expected_owner = action
      ? kActRaiserExactPositionOwner_Action
      : sim_town ? kActRaiserExactPositionOwner_Sim
                 : kActRaiserExactPositionOwner_None;
  if (expected_owner == kActRaiserExactPositionOwner_None ||
      ActRaiser_GetExactPositionOwner() != expected_owner) {
    if (!ActRaiser_ClearPpuObjMetadata()) {
      SessionFatal_Request(
          "The runner could not clear stale object metadata. Restart after "
          "rebuilding the game and runner together.");
    }
    ActRaiser_MarkExactPositionOwner(kActRaiserExactPositionOwner_None);
  }
  ActRaiser_ApplyWidescreenPolicy();
  /* Stage D reconnaissance: read-only classification of objects that intersect
   * a live side margin but remain outside the authentic activation window. */
  ActRaiser_WidescreenSpriteActivationProbe();
  /* SPEC-bg-hle BH2 differential observer. Default-off and read-only: even
   * when enabled it compares the pure WRAM world against the native ring but
   * never supplies a tile to scanout. */
  ActRaiserActionBg_ObserveFrame(g_ram, kActRaiserWramSize);
  /* Sky Palace: synthesize only BG2's offscreen margin columns from its ROM
   * source page. The paired restore after scanout preserves UI staging. */
  ActRaiser_WidescreenSkyPalacePrepare(ActRaiser_Runner());
  ActRaiser_HudIconBeginFrame();
  /* Manifest-driven HD substitutions (game-assets/manifest.ini) — e.g. the
   * settled title logo. Runs after the HUD/OAM capture policies so a busy
   * source is detected rather than clobbered; entries without host-loaded
   * art never request captures, keeping headless/oracle output authentic. */
  HdReplacements_EvaluateFrame();

  if (!ActRaiser_Runner() || !ActRaiser_RunnerApi() ||
      ActRaiser_RunnerApi()->struct_size <
          SNES_RUNNER_API_PPU_FRAME_TRANSACTION_SIZE ||
      !ActRaiser_RunnerApi()->visit_ppu_frame_transaction) {
    SessionFatal_Request(
        "The runner does not provide coherent PPU frame access. Restart "
        "after rebuilding the game and runner together.");
    goto finish;
  }
  const SrPpuFrameTransactionRequest request = {
    .struct_size = sizeof(request),
    .callback = ActRaiser_DrawPpuFrameTransaction,
  };
  if (ActRaiser_RunnerApi()->visit_ppu_frame_transaction(
          ActRaiser_Runner(), &request) != SR_RESULT_OK) {
    SessionFatal_Request(
        "The runner rejected ActRaiser's PPU frame transaction. Restart "
        "after rebuilding the game and runner together.");
  }
finish:
  /* This function owns the temporary VRAM patch, including rejection before
   * the callback starts. No runner outcome may leave it for the next frame. */
  ActRaiser_WidescreenSkyPalaceRestore(ActRaiser_Runner());
  PerformanceMetrics_End(pipeline);
}

static SrResult ActRaiser_DrawPpuFrameTransaction(
    void *user_data, SrRunnerHandle *runner,
    const SrPpuFrameTransactionContext *context) {
  const uint8_t map_group = g_ram[kActRaiserWram_MapGroup];
  const uint8_t map_number = g_ram[kActRaiserWram_CurrentMap];
  const bool action = ActRaiser_IsActionMapGroup(map_group);
  const SrPpuStateSnapshot *ppu;
  extern bool Diorama_IsActiveThisFrame(void);
  const bool profile_diorama = action && Diorama_IsActiveThisFrame();
  DioramaPerformanceScope producer_setup_performance = {0};
  ActRaiserPpuFrameAccess frame_access = {
    .context = context,
  };
  (void)user_data;
  (void)runner;
  if (!context) return SR_RESULT_INVALID_ARGUMENT;
  s_live_diorama_skybox = (SrPpuSurfaceView){0};
  s_live_diorama_skybox_world_x = 0;
  s_live_diorama_skybox_world_x_fraction = 0.0f;
  s_live_diorama_skybox_periodic = false;
  s_live_diorama_trunk_guard = (DioramaTrunkGuardSource){0};
  s_live_diorama_voxel_guard = (DioramaVoxelGuardSource){0};
  PerformanceScope pipeline = PerformanceMetrics_Begin(kPerformance_PpuSetup);
  ppu = &context->state;
  for (uint32_t source = 0; source < SR_PPU_OVERLAY_SOURCE_COUNT; source++)
    frame_access.captures[source] =
        ActRaiser_OverlayCaptureState(&context->frame.overlays[source]);
  ActRaiser_BeginPpuFrameAccess(&frame_access);
  /* Complete the church scene capture with all actor/menu sprites. HUD
   * transfer is independent and excludes its semantic range during scanout. */
  if (Sim3D_ChurchIsOn() && map_group == kActRaiserMapGroup_NonAction &&
      map_number == kActRaiserNonActionMap_Temple)
    ActRaiser_SetPpuOverlayOamRange(0, 128);
  if (profile_diorama)
    producer_setup_performance =
        DioramaPerformance_Begin(kDioramaPerformance_ProducerSetup);
  ActRaiser_ClearWidescreenMarginGaps(
      ActRaiser_PendingActionBgPlan()->bound_canvas_to_world, context);

  ActRaiser_PrepareDioramaCapture(ppu);
  ActRaiser_PrepareSceneMasks(map_group, map_number);
  ActRaiser_PrepareTownCapture();

  /* AR_TILE_CENSUS=1: read-only HD tile-pack sizing survey (hd_tile_census.c). */
  HdTileCensus_Frame(ActRaiser_Runner());
  const SnesRunnerApi *scanout_api =
      sr_runner_get_api(SR_RUNNER_ABI_VERSION);
  SrRunnerHandle *scanout_runner = ActRaiser_Runner();
  SrGenerationSnapshot scanout_generations = {
      .struct_size = sizeof(scanout_generations),
  };
  SrPpuScanoutResult scanout_result = {
      .struct_size = sizeof(scanout_result),
  };
  SrResult scanout_status = SR_RESULT_UNAVAILABLE;
  const bool scanout_ready =
      scanout_runner != NULL && scanout_api != NULL &&
      scanout_api->struct_size >= SNES_RUNNER_API_PPU_SCANOUT_SIZE &&
      (scanout_api->capabilities & SR_RUNNER_CAP_PPU_SCANOUT) != 0u &&
      scanout_api->query_generations(
          scanout_runner, &scanout_generations) == SR_RESULT_OK;
  const uint8_t hdma_active_mask = ActRaiser_QueryHdmaActiveMask();
  ActRaiser_ReportTitleScanout(scanout_api, scanout_runner, scanout_ready,
                               hdma_active_mask);
  /* The immutable action-room authority resolves the same persistent raster
   * state from ROM + camera + frame clock. Its default-off shadow is prepared
   * once here, then samples the live registers immediately before each visible
   * line so HDMA timing remains part of the comparison. */
  ActRaiserActionBg_BeginRoomSceneFrame(
      g_ram, kActRaiserWramSize);
  ActRaiserPpuScanoutContext scanout_context = {
      .shape_game_frame =
          (unsigned)ActRaiser_ReadWram16(kActRaiserWram_GameFrame),
  };
  scanout_context.shape_trace =
      ActRaiser_PpuShapeTraceActive(scanout_context.shape_game_frame);
#if AR_STOCK_US
  const bool observe_lines = false;
#else
  const bool observe_lines =
      ActRaiser_DioramaBoundsTrackingActive() || scanout_context.shape_trace ||
      ActRaiserActionBg_RoomSceneFrameObserverActive();
#endif
  SrPpuScanoutRequest scanout_request = {
      .struct_size = sizeof(scanout_request),
      /* These dedicated, disjoint planes belong to scanout until it returns.
       * Host sprite synthesis writes them only afterward. Normal line observers
       * read registers, not OBJ pixels; shape tracing retains per-line clears. */
      .flags = profile_diorama && !scanout_context.shape_trace && BulkObjClearEnabled() &&
                       scanout_api && (scanout_api->capabilities & SR_RUNNER_CAP_PPU_BULK_OBJ_CLEAR)
                   ? SR_PPU_SCANOUT_BULK_OBJ_CLEAR
                   : 0u,
      .lifetime_generation = scanout_generations.lifetime_generation,
      .hdma_suppress_mask = 0u,
      .line_callback = observe_lines ? ActRaiser_PpuScanoutLineCallback : NULL,
      .irq_callback = ActRaiser_PpuScanoutIrqCallback,
      .user_data = &scanout_context,
      .background_packet = PrepareBackgroundPacket(profile_diorama),
  };

  /* Resolve the stable OAM footprint before scanout; the live sprite evaluator
   * writes the selected range to the HUD surface while each line is fetched. */
  ActRaiser_HudIconPrepare();
  ActRaiser_DioramaDeathHeimEyesPrepare();
  if (Sim3D_ChurchIsOn() && map_group == kActRaiserMapGroup_NonAction &&
      map_number == kActRaiserNonActionMap_Temple) {
    const ActRaiserSpriteOwnership ownership =
        ActRaiserSpriteOwnership_Presented(map_group, map_number);
    ActRaiserChurchCapture_Prepare(scanout_api, scanout_runner, context, &ownership);
  }

  SrPpuBackgroundViewRequest skybox_view = ActRaiser_PrepareSkyboxView(
      context, scanout_api, scanout_ready, profile_diorama,
      &s_pending_diorama_skybox_world_x_fraction);
  SrPpuBackgroundGuardRequest trunk_guards[2];
  DioramaTrunkGuardSource trunk_source;
  const unsigned trunk_guard_count = ActRaiser_PrepareTrunkGuard(scanout_api,
      scanout_ready, profile_diorama, trunk_guards, &trunk_source);
  scanout_request.background_guards = trunk_guard_count ? trunk_guards : NULL;
  scanout_request.background_guard_count = trunk_guard_count;
  SrPpuBackgroundGuardRequest voxel_guard;
  SrPpuBackgroundGuardBands voxel_guard_bands;
  DioramaVoxelGuardSource voxel_source;
  const unsigned voxel_guard_count = trunk_guard_count ? 0 :
      ActRaiser_PrepareVoxelGuard(scanout_api, scanout_ready, profile_diorama,
          &voxel_guard, &voxel_guard_bands, &voxel_source);
  if (voxel_guard_count) {
    scanout_request.background_guards = &voxel_guard;
    scanout_request.background_guard_count = 1;
    scanout_request.background_guard_bands[0] = &voxel_guard_bands;
  }

  SrPpuBackgroundGuardRequest terrain_request;
  SrPpuBackgroundGuardBands terrain_bands;
  DioramaTerrainSource *terrain = NULL;
  if (scanout_ready && profile_diorama && !trunk_guard_count && !voxel_guard_count &&
      (scanout_api->capabilities & SR_RUNNER_CAP_PPU_WORLD_TERRAIN)) {
    terrain = PrepareLiveTerrain(context, ActRaiserActionBg_TerrainWorldSerial(),
        &terrain_request, &terrain_bands);
    if (terrain) {
      scanout_request.world_terrain = &terrain_request;
      scanout_request.world_terrain_bands = &terrain_bands;
    }
  }
  DioramaPerformance_End(producer_setup_performance);
  PerformanceMetrics_End(pipeline);
  pipeline = PerformanceMetrics_Begin(kPerformance_PpuScanout);
  DioramaPerformanceScope scanout_performance = {0};
  if (profile_diorama)
    scanout_performance = DioramaPerformance_Begin(kDioramaPerformance_Scanout);
  if (scanout_ready) {
    scanout_status = skybox_view.pixels
        ? scanout_api->run_ppu_scanout_with_background_view(
            scanout_runner, &scanout_request, &skybox_view, &scanout_result)
        : scanout_api->run_ppu_scanout(
            scanout_runner, &scanout_request, &scanout_result);
  }
  DioramaPerformance_End(scanout_performance);
  PerformanceMetrics_End(pipeline);
  ActRaiser_HudIconComplete(scanout_status, &scanout_result);
  ActRaiserChurchCapture_Complete(scanout_status, &scanout_result);
  ActRaiser_PublishScanout(scanout_status, &scanout_result, &skybox_view,
                           action);
  if (trunk_guard_count && scanout_status == SR_RESULT_OK &&
      (scanout_result.flags & SR_PPU_SCANOUT_BACKGROUND_GUARDS_READY))
    s_live_diorama_trunk_guard = trunk_source;
  if (voxel_guard_count && scanout_status == SR_RESULT_OK &&
      (scanout_result.flags & SR_PPU_SCANOUT_BACKGROUND_GUARDS_READY))
    s_live_diorama_voxel_guard = voxel_source;
  pipeline = PerformanceMetrics_Begin(kPerformance_PpuFinish);
  DioramaPerformanceScope producer_finish_performance = {0};
  if (profile_diorama)
    producer_finish_performance =
        DioramaPerformance_Begin(kDioramaPerformance_ProducerFinish);
  FinishLiveTerrain(context, terrain, scanout_status, &scanout_result);
  ActRaiser_FinishSceneCapture();
  ActRaiser_PublishFrameCapture(scanout_status, &scanout_result);

  /* Borrowed frame access ends here on every scanout outcome. The caller
   * restores its temporary Sky Palace patch even if this callback is rejected.
   */
  DioramaPerformance_End(producer_finish_performance);
  PerformanceMetrics_End(pipeline);
  ActRaiser_EndPpuFrameAccess();
  return SR_RESULT_OK;
}
