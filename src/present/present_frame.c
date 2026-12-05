/* One orchestration point for every rendered frame. Keeping this separate from
 * the large mode compositors makes the scene -> resolve -> host-UI order both
 * structural and independently testable with stubbed stages. */
#include "present/present.h"

#include "constants.h"
#include "render/crt_post.h"
#include "render/render_output.h"
#include "present/present_internal.h"
#include "sim/menu/present_sim_menu.h"
#include "present/render_comparison.h"
#include "app/session_fatal.h"
#include "app/settings.h"
#include "app/performance_metrics.h"
#include "host/host_video.h"
#include "host/host_comparison_window.h"


CrtPostConfig Present_CaptureCrtConfig(void) {
  const float scale = (float)kPercentScale;
  return (CrtPostConfig){
    .enabled = g_settings.crt_enabled,
    .resolution = g_settings.crt_resolution == kCrtResolution_MatchGame
        ? g_settings.render_resolution
        : g_settings.crt_resolution - kCrtResolution_Native,
    .curvature = (float)g_settings.crt_curvature_x100 / scale,
    .scanline_depth = (float)g_settings.crt_scanline_x100 / scale,
    .mask_strength = (float)g_settings.crt_mask_x100 / scale,
    .aberration = (float)g_settings.crt_aberration_x100 / scale,
    .bandwidth = (float)g_settings.crt_bandwidth_x100 / scale,
    .vignette = (float)g_settings.crt_vignette_x100 / scale,
    .brightness = (float)g_settings.crt_brightness_x100 / scale,
  };
}

static bool BeginCrtPost(void) {
  const CrtPostConfig config = Present_CaptureCrtConfig();
  const PerformanceScope performance = PerformanceMetrics_Begin(kPerformance_PostProcess);
  const bool result = CrtPost_Begin(&g_render_device, &config);
  PerformanceMetrics_End(performance);
  return result;
}

static ArRenderRectI EndCrtPost(int scan_columns, int scan_lines,
                                ArRenderRectI image) {
  const PerformanceScope performance = PerformanceMetrics_Begin(kPerformance_PostProcess);
  const ArRenderRectI result = CrtPost_End(
      &g_render_device, scan_columns, scan_lines, image);
  PerformanceMetrics_End(performance);
  return result;
}

static bool BeginSceneResolution(ArRenderRectI viewport, bool scene_3d) {
  const SceneAntiAliasing aa = scene_3d
      ? g_settings.scene_antialiasing : kSceneAntiAliasing_Off;
  if (g_settings.render_resolution == kRenderResolution_Native &&
      aa == kSceneAntiAliasing_Off) return true;
  const ArRenderTargetBeginResult result = ArRenderSceneScale_Begin(
      &g_render_device, viewport, g_settings.render_resolution,
      scene_3d && g_settings.scene_supersampling, aa);
  if (result != kArRenderTargetBegin_StateLost) return true;
  SessionFatal_Request("The renderer could not restore its output while setting up render resolution.");
  return false;
}

static void EndSceneResolution(void) {
  if ((g_settings.render_resolution != kRenderResolution_Native ||
       g_settings.scene_antialiasing != kSceneAntiAliasing_Off) &&
      !ArRenderSceneScale_Cancel(&g_render_device))
    SessionFatal_Request("The renderer could not restore its output after drawing the game scene (%s).",
                         ArRenderDevice_LastError(&g_render_device));
}

static bool AuthenticFrameSynchronized(const FrameSlot *slot) {
  return slot->authentic_frame_serial != 0 &&
      PresentAuthenticUploadedFrameSerial() == slot->authentic_frame_serial;
}

static void RequestComparisonDrawFailure(const char *stage) {
  const char *render_error = ArRenderDevice_LastError(&g_render_device);
  SessionFatal_Request(
      "Authentic comparison failed while drawing its %s (%s). Restart the "
      "game; if this repeats, update your graphics driver or select a "
      "different renderer.",
      stage, render_error && render_error[0]
          ? render_error : "renderer rejected the draw");
}

static ArRenderRectI DrawFrame(const FrameSlot *slot, float alpha,
                           double presentation_fps) {
  ArRenderRectI image = {0};
  if (!slot || !ArRenderDevice_IsReady(&g_render_device)) return image;

  ArRenderExtentI output_size = {0};
  const RenderComparisonView view = RenderComparison_PresentView();
  const bool separate_window = HostComparisonWindow_Prepare(
      view == kRenderComparison_SideBySide);
  const bool blank = (slot->inidisp & 0x80) || !(slot->inidisp & 0x0f);
  /* Room loading can retire the exact camera while INIDISP holds black.
   * Black needs no native texture; never sample the preceding room's capture. */
  if (!blank && view != kRenderComparison_Enhanced &&
      !AuthenticFrameSynchronized(slot)) {
    SessionFatal_Request(
        "Authentic comparison tried to present a frame that was not current "
        "for this geometry. Restart the game; if this repeats, report the "
        "current room and graphics settings.");
    return image;
  }
  (void)BeginCrtPost();
  if (SessionFatal_Requested()) return image;
  if (view == kRenderComparison_Authentic) {
    /* Authentic comparison fixes both geometry choices to the native signal:
     * 256x224 content with the SNES 4:3 pixel aspect. User window size and
     * independent output treatments and non-visual host UI remain intact. */
    image = ComputePresentationViewportWithOutput(
        &g_render_device, false, kPixelAspect_Crt43,
        kFrameSlotAuthenticWidth, kFrameSlotAuthenticHeight, NULL);
    const bool scene_drawn = blank ? PresentBlankScene() :
        BeginSceneResolution(image, false) && PresentAuthenticScene(slot, image);
    EndSceneResolution();
    if (!scene_drawn || SessionFatal_Requested()) {
      if (!SessionFatal_Requested()) RequestComparisonDrawFailure("native view");
      (void)EndCrtPost(
          kFrameSlotAuthenticWidth, kFrameSlotAuthenticHeight, image);
      return image;
    }
    if (!blank) PresentSimMenu_Draw(slot, image);
    image = EndCrtPost(
        kFrameSlotAuthenticWidth, kFrameSlotAuthenticHeight, image);
  } else {
    const ArRenderExtentI aspect = FrameSlot_FixedAspect(slot);
    image = ComputePresentationViewportWithOutput(
        &g_render_device, slot->ignore_aspect_ratio,
        aspect.width ? kPixelAspect_Square : slot->pixel_aspect,
        aspect.width ? aspect.width : slot->visible_width,
        aspect.height ? aspect.height : FrameSlot_VisibleHeight(slot), NULL);
    const bool scene_3d = !blank &&
        (g_settings.scene_supersampling || g_settings.scene_antialiasing) &&
        PresentSceneUses3D(slot);
    if (blank || BeginSceneResolution(image, scene_3d)) PresentCompositeScene(slot, alpha);
    EndSceneResolution();
    if (!blank && !SessionFatal_Requested()) PresentSimMenu_Draw(slot, image);
    if (SessionFatal_Requested()) {
      (void)EndCrtPost(
          slot->visible_width, FrameSlot_VisibleHeight(slot), image);
      return image;
    }
    if (!blank && view == kRenderComparison_SideBySide && !separate_window &&
        !PresentAuthenticPictureInPicture(slot, image,
            (PictureInPictureCorner)g_settings.picture_in_picture_corner)) {
      RequestComparisonDrawFailure("picture-in-picture view");
      (void)EndCrtPost(
          slot->visible_width, FrameSlot_VisibleHeight(slot), image);
      return image;
    }
    image = EndCrtPost(
        slot->visible_width, FrameSlot_VisibleHeight(slot), image);
  }
  if (SessionFatal_Requested()) return image;
  (void)ArRenderDevice_GetOutputSize(
      &g_render_device, &output_size.width, &output_size.height);
  if (separate_window && !HostComparisonWindow_Draw(slot, blank)) {
    RequestComparisonDrawFailure("separate window");
    return image;
  }
  const uint8_t fade = RenderComparison_TransitionFadeAlpha();
  if (fade && !PresentComparisonTransitionOverlay(
                  fade, RenderComparison_ViewName(
                            RenderComparison_TransitionTargetView()))) {
    RequestComparisonDrawFailure("transition overlay");
    return image;
  }
  const PerformanceScope ui = PerformanceMetrics_Begin(kPerformance_HostUi);
  PresentHostUi(slot, image, output_size, presentation_fps);
  PerformanceMetrics_End(ui);
  return image;
}

ArRenderRectI PresentFrame(const FrameSlot *slot, float alpha,
                           double presentation_fps) {
  /* Navigation replaces the preceding dialogue just as a handoff hides an
   * answered question. Native cleanup can retain its
   * old ticket; only phases that actually present that dialogue must report
   * to its scheduler. Hardware blanking/fades are also intentional. */
  const bool menu_hides_dialogue = slot && slot->sim_menu.valid &&
      (slot->sim_menu.model.phase == kSimMenu_Handoff ||
       slot->sim_menu.model.phase == kSimMenu_Opening ||
       slot->sim_menu.model.phase == kSimMenu_Browse ||
       slot->sim_menu.model.phase == kSimMenu_Inventory);
  const bool visible =
      slot && !(slot->inidisp & 0x80) && (slot->inidisp & 0x0f) &&
      !menu_hides_dialogue;
  ArTextPresentation_BeginFrame(visible ? slot->localization.dialogue_ticket
                                        : 0);
  const ArRenderRectI image = DrawFrame(slot, alpha, presentation_fps);
  ArTextPresentation_EndFrame();
  return image;
}
