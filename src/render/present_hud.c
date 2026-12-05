#include "render/present_hud.h"

#include <string.h>

#include "app/settings.h"  /* Pixel-aspect enum only; no live settings. */
#include "app/session_fatal.h"
#include "present/present.h"
#include "present/presentation_surface.h"
#include "present/presentation_upload_mirror.h"
#include "render/localized_text_presenter.h"
#include "render/text_cell_composite.h"
#include "sim/menu/present_sim_menu.h"

static ArRenderTexture s_background_texture, s_object_texture;
static PresentationUploadMirror s_background_mirror, s_object_mirror;
/* Inspection follows the last successful composite, including text fitting.
 * Coordinates are local to the viewport; native fallback clears the shift. */
static struct {
  int width, height, shift;
  HudPresentationChunk right;
} s_presented_alignment;

ArRenderTexture PresentHud_BackgroundTexture(void) { return s_background_texture; }
ArRenderTexture PresentHud_ObjectTexture(void) { return s_object_texture; }

void PresentHud_DestroySources(ArRenderDevice *device) {
  s_presented_alignment.shift = 0;
  ArRenderDevice_DestroyTexture(device, s_object_texture);
  ArRenderDevice_DestroyTexture(device, s_background_texture);
  s_object_texture = ArRenderTexture_Invalid();
  s_background_texture = ArRenderTexture_Invalid();
  PresentationUploadMirror_Reset(&s_background_mirror);
  PresentationUploadMirror_Reset(&s_object_mirror);
}

bool PresentHud_CreateSources(ArRenderDevice *device, int snes_height) {
  const ArRenderTextureDesc desc = {
    .width = SR_PPU_SURFACE_MAX_WIDTH,
    .height = snes_height,
    .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Streaming,
    .filter = kArRenderFilter_Nearest,
    .blend = kArRenderBlendMode_Alpha,
  };
  if (!ArRenderDevice_CreateTexture(device, &desc, &s_background_texture) ||
      !ArRenderDevice_CreateTexture(device, &desc, &s_object_texture)) {
    PresentHud_DestroySources(device);
    return false;
  }
  return true;
}

static uint64_t UploadSource(
    ArRenderDevice *device, ArRenderTexture texture, PresentationUploadMirror *mirror,
    const uint8_t *pixels, int width, int height, int pitch, int x, int y) {
  PresentationUploadResult result;
  return PresentationUploadMirror_UploadArgb8888(
      mirror, device, texture, pixels, width, height, pitch, x, y, &result)
      ? result.uploaded_bytes : 0;
}

PresentHudUploadResult PresentHud_Upload(ArRenderDevice *device, const FrameSlot *slot) {
  PresentHudUploadResult uploaded = {0};
  /* Refresh HUD textures for both presentation paths. Diorama anchors the HUD
   * through the same textures as flat mode; skipping this upload would combine
   * stale pixels with the current frame's split geometry. */
  const FrameSlotOverlayCapture *hud_bg_capture =
      &slot->overlay_captures[kFrameSlotOverlay_Bg3];
  const bool captured_bg3 =
      hud_bg_capture->y1 > hud_bg_capture->y0 &&
      (hud_bg_capture->flags & kFrameSlotOverlayFlag_RemoveFromGame) != 0u;
  if (slot->hud_split_height || captured_bg3) {
    int split_rows = slot->hud_split_height;
    if (ArRenderTexture_IsValid(s_background_texture)) {
      int rows = hud_bg_capture->y1;
      if (rows < split_rows) rows = split_rows;
      const ArRenderRectI hud = {0, 0, slot->snes_width, rows};
      const SrPpuSurfaceView *surface = PresentationSurface_Bound(
          &slot->sim3d_output_surfaces.hud_bg);
      if (!surface)
        surface = PresentationSurface_Bound(
            &slot->ppu_surfaces.overlays[SR_PPU_OVERLAY_BG3][0]);
      if (PresentationSurface_Holds(surface, hud.w, hud.h))
        uploaded.background_bytes = UploadSource(
            device, s_background_texture,
            &s_background_mirror,
            surface->data, hud.w, hud.h,
            (int)surface->pitch_bytes, hud.x, hud.y);
    }
    if (ArRenderTexture_IsValid(s_object_texture)) {
      const HudIconFrame *icon = &slot->hud_icon;
      const SrPpuSurfaceView *surface = PresentationSurface_Bound(&icon->surface);
      if (icon->scene_removed && icon->count &&
          PresentationSurface_Holds(surface, slot->snes_width, icon->y + icon->height)) {
        /* Only this frame's captured footprint can be sampled. */
        const int x = icon->x + surface->origin_x;
        const uint8_t *pixels = surface->data + icon->y * surface->pitch_bytes + x * 4;
        uploaded.object_bytes =
            UploadSource(device, s_object_texture, &s_object_mirror, pixels, icon->width,
                         icon->height, (int)surface->pitch_bytes, x, icon->y);
      }
    }
  }
  return uploaded;
}

static void RenderHudChunk(ArRenderDevice *device, ArRenderTexture texture,
                           ArRenderRectI src, ArRenderRectI dst) {
  if (!ArRenderTexture_IsValid(texture) ||
      src.w <= 0 || src.h <= 0 || dst.w <= 0 || dst.h <= 0)
    return;
  const ArRenderRectF source = (ArRenderRectF){src.x, src.y, src.w, src.h};
  const ArRenderRectF destination = (ArRenderRectF){dst.x, dst.y, dst.w, dst.h};
  (void)ArRenderDevice_DrawTexture(
      device, texture, &source, &destination);
}

static HudProjectionInputs BuildProjectionInputs(const FrameSlot *slot) {
  HudProjectionInputs in = {0};
  in.hud_bg_texture = s_background_texture;
  in.hud_obj_texture = s_object_texture;
  in.hud_scale_percent = slot->hud_scale_percent;
  in.crt_pixel_aspect = slot->pixel_aspect == kPixelAspect_Crt43;
  in.snes_width = slot->snes_width;
  in.snes_height = FrameSlot_VisibleHeight(slot);
  in.authentic_y0 = slot->visible_top;
  in.visible_width = slot->visible_width;
  in.authentic_width = kFrameSlotAuthenticWidth;
  in.hud_split_height = slot->hud_split_height;
  in.hud_left_end = slot->hud_left_end;
  in.hud_right_start = slot->hud_right_start;
  in.hud_player_row_y = slot->hud_player_row_y;
  in.hud_left_only_y = slot->hud_left_only_y;
  in.extra_left_right = slot->extra_left_right;
  {
    const FrameSlotOverlayCapture *bg3 =
        &slot->overlay_captures[kFrameSlotOverlay_Bg3];
    if (!PresentSimMenu_Active(slot) &&
        bg3->y1 > (int16_t)slot->hud_split_height && bg3->y1 <= 240)
      in.hud_body_y1 = (uint8_t)bg3->y1;
  }

  if (slot->hud_icon.scene_removed && slot->hud_icon.count) {
    in.obj_icon_x = slot->hud_icon.x;
    in.obj_icon_y = slot->hud_icon.y;
    in.obj_icon_valid = true;
  }
  return in;
}

int PresentHud_BuildChunks(const FrameSlot *slot, ArRenderRectI viewport,
                           HudPresentationChunk chunks[kHudPresentationChunkCapacity]) {
  const HudProjectionInputs in = BuildProjectionInputs(slot);
  int count = ArHudLayout_BuildPresentationChunks(viewport, &in, chunks);
  /* Town notices survive modern-menu targeting and action handoffs, even
   * without enhanced text. Project the native composer's shared bounds so
   * the preserved BG3 strip and localized replacement always line up. */
  if (PresentSimMenu_Active(slot) && slot->bg3_state_valid &&
      slot->visible_width > 0 && slot->snes_height > 0) {
    ArRenderRectI regions[kArTextCellMaximumProjectedRegions];
    const size_t region_count = ArTextCellComposite_ProjectRegion(
        slot->sim_menu.preserved_bg3_region,
        slot->bg3_tilemap_width_tiles,
        slot->bg3_tilemap_height_tiles, slot->bg3_hscroll, slot->bg3_vscroll,
        256, slot->snes_height, regions);
    for (size_t i=0;i<region_count && count<kHudPresentationChunkCapacity;++i) {
      const ArRenderRectI source=regions[i];
      if (source.y < slot->hud_split_height || source.y+source.h >
          slot->overlay_captures[kFrameSlotOverlay_Bg3].y1) continue;
      const ArRenderRectF destination = FrameSlot_ProjectNativeRect(slot, viewport,
          (ArRenderRectF){source.x, source.y, source.w, source.h});
      chunks[count++]=(HudPresentationChunk){
        .texture=s_background_texture,
        .texture_source={source.x+(slot->snes_width-256)/2,source.y,source.w,source.h},
        .screen_source=source,
        .output_destination={destination.x, destination.y, destination.w, destination.h},
        .inspector_kind=kInspectorPresentation_HudBg,
      };
    }
  }
  return count;
}

static bool ContainsRect(ArRenderRectI outer, ArRenderRectI inner) {
  return inner.w > 0 && inner.h > 0 && inner.x >= outer.x && inner.y >= outer.y &&
         inner.x + inner.w <= outer.x + outer.w && inner.y + inner.h <= outer.y + outer.h;
}

static int FindRightChunk(const HudPresentationChunk *chunks, int count, ArRenderRectI source) {
  for (int i = 0; i < count; i++) {
    const ArRenderRectI candidate = chunks[i].screen_source;
    if (chunks[i].inspector_kind == kInspectorPresentation_HudBg && candidate.x == source.x &&
        candidate.y == source.y && candidate.w == source.w && candidate.h == source.h)
      return i;
  }
  return -1;
}

static void ShiftRightChunks(HudPresentationChunk *chunks, int count, int right, int shift) {
  const ArRenderRectI group = chunks[right].screen_source;
  chunks[right].output_destination.x += shift;
  for (int i = 0; i < count; i++) {
    if (chunks[i].inspector_kind == kInspectorPresentation_HudObj &&
        chunks[i].screen_source.y >= group.y &&
        chunks[i].screen_source.y + chunks[i].screen_source.h <= group.y + group.h)
      chunks[i].output_destination.x += shift;
  }
}

void PresentHud_ApplyPresentedAlignment(ArRenderRectI viewport, HudPresentationChunk *chunks,
                                        int count) {
  if (!s_presented_alignment.shift || viewport.w != s_presented_alignment.width ||
      viewport.h != s_presented_alignment.height)
    return;
  const int right = FindRightChunk(chunks, count, s_presented_alignment.right.screen_source);
  if (right < 0) return;
  const HudPresentationChunk *previous = &s_presented_alignment.right;
  const ArRenderRectI destination = chunks[right].output_destination;
  if (chunks[right].texture.value != previous->texture.value ||
      chunks[right].texture_source.x != previous->texture_source.x ||
      destination.x - viewport.x != previous->output_destination.x ||
      destination.y - viewport.y != previous->output_destination.y ||
      destination.w != previous->output_destination.w ||
      destination.h != previous->output_destination.h)
    return;
  ShiftRightChunks(chunks, count, right, s_presented_alignment.shift);
}

/* Measure the pixels actually uploaded, subtracting only successful enhanced
 * replacements. A failed field still contributes its native right edge. */
static int NativeRightEdge(const HudPresentationChunk *chunk, const ArRenderRectI *masks,
                           size_t mask_count) {
  const PresentationUploadMirror *mirror = &s_background_mirror;
  const ArRenderRectI source = chunk->texture_source;
  const ArRenderRectI uploaded = {
      mirror->destination_x,
      mirror->destination_y,
      mirror->width,
      mirror->height,
  };
  if (!mirror->valid || mirror->texture.value != chunk->texture.value ||
      !ContainsRect(uploaded, source))
    return 0;
  for (int x = source.w - 1; x >= 0; x--) {
    for (int y = 0; y < source.h; y++) {
      uint32_t pixel;
      const size_t offset =
          (size_t)(source.y + y - uploaded.y) * mirror->width + source.x + x - uploaded.x;
      memcpy(&pixel, mirror->pixels + offset * sizeof(pixel), sizeof(pixel));
      if (!(pixel >> 24)) continue;
      const ArRenderRectI sample = {
          chunk->screen_source.x + x,
          chunk->screen_source.y + y,
          1,
          1,
      };
      bool masked = false;
      for (size_t i = 0; i < mask_count && !masked; i++)
        masked = ContainsRect(masks[i], sample);
      ArRenderRectI output;
      if (!masked && ArTextCellComposite_ProjectToOutput(chunk, sample, &output))
        return output.x + output.w;
    }
  }
  return chunk->output_destination.x;
}

static int IncludeRightEdge(ArRenderRectI group, ArRenderRectI part, int right) {
  return ContainsRect(group, part) && part.x + part.w > right ? part.x + part.w : right;
}

static void ShiftGroupRect(ArRenderRectI group, ArRenderRectI *part, int shift) {
  if (ContainsRect(group, *part)) part->x += shift;
}

static int AlignRightGroup(HudPresentationChunk *chunks, int count, int right,
                           ArLocalizedPreparedFrame *localized) {
  if (right < 0 || !localized->mask_count || !localized->text_count) return 0;
  const HudPresentationChunk *chunk = &chunks[right];
  const ArRenderRectI group = chunk->output_destination;
  const int native_edge = NativeRightEdge(chunk, NULL, 0);
  int edge = NativeRightEdge(chunk, localized->masks, localized->mask_count);
  if (native_edge <= group.x || edge < group.x) return 0;
  for (unsigned i = 0; i < localized->text_count; i++)
    edge = IncludeRightEdge(group, localized->texts[i].destination, edge);
  for (unsigned i = 0; i < localized->inline_object_count; i++)
    edge = IncludeRightEdge(group, localized->inline_objects[i].destination, edge);
  for (unsigned i = 0; i < localized->indicator_count; i++)
    edge = IncludeRightEdge(group, localized->indicators[i].destination, edge);
  for (unsigned i = 0; i < localized->decoration_count; i++)
    edge = IncludeRightEdge(group, localized->decorations[i].destination, edge);
  const int shift = native_edge - edge;
  if (shift <= 0) return 0;

  /* Proportional text leaves unused space inside the native fields.
   * Move the complete status group by that space, keeping
   * its internal gaps, HUD scale and native edge inset. Body/menu coordinates
   * and the left status group retain their independent projections. */
  ShiftRightChunks(chunks, count, right, shift);
  for (unsigned i = 0; i < localized->text_count; i++) {
    ShiftGroupRect(group, &localized->texts[i].destination, shift);
    ShiftGroupRect(group, &localized->texts[i].viewport, shift);
  }
  for (unsigned i = 0; i < localized->inline_object_count; i++) {
    ShiftGroupRect(group, &localized->inline_objects[i].destination, shift);
    ShiftGroupRect(group, &localized->inline_objects[i].viewport, shift);
  }
  for (unsigned i = 0; i < localized->indicator_count; i++)
    ShiftGroupRect(group, &localized->indicators[i].destination, shift);
  for (unsigned i = 0; i < localized->decoration_count; i++)
    ShiftGroupRect(group, &localized->decorations[i].destination, shift);
  return shift;
}

static void PresentHudChunksDirect(ArRenderDevice *device, const FrameSlot *slot,
                                   ArRenderRectI viewport) {
  s_presented_alignment.shift = 0;
  HudPresentationChunk chunks[kHudPresentationChunkCapacity];
  int count = PresentHud_BuildChunks(slot, viewport, chunks);
  for (int i = 0; i < count; i++)
    RenderHudChunk(device, chunks[i].texture, chunks[i].texture_source,
                   chunks[i].output_destination);
}

void PresentHud_Draw(ArRenderDevice *device, const FrameSlot *slot, ArRenderRectI viewport) {
  const FrameSlotOverlayCapture *bg3 =
      &slot->overlay_captures[kFrameSlotOverlay_Bg3];
  /* The unsplit native body is a single pixel-aligned chunk. Sky Palace
   * uses this path for its original text with no localized masks to compose. */
  const bool native_body = !slot->localization.struct_size &&
      !slot->hud_split_height && !PresentSimMenu_Active(slot);
  if (!native_body && bg3->y1 > (int16_t)slot->hud_split_height)
    PresentHud_DrawComposited(device, slot, viewport);
  else
    PresentHudChunksDirect(device, slot, viewport);
}

/* Assemble HUD chunks into a single screen-space texture. This keeps their
 * rounding and localized replacement masks inside one composite, so seams
 * cannot expose the tilted scene behind them. Recreate it when the viewport
 * changes size, and release it with the localized-text cache on device reset. */
static ArRenderTexture s_hud_composite_texture;
static int s_hud_composite_w, s_hud_composite_h;

static ArRenderTexture EnsureHudCompositeTexture(ArRenderDevice *device, int w, int h) {
  if (!ArRenderDevice_IsReady(device) || w <= 0 || h <= 0)
    return ArRenderTexture_Invalid();
  if (ArRenderTexture_IsValid(s_hud_composite_texture) &&
      s_hud_composite_w == w &&
      s_hud_composite_h == h)
    return s_hud_composite_texture;
  ArRenderDevice_DestroyTexture(device, s_hud_composite_texture);
  s_hud_composite_texture = ArRenderTexture_Invalid();
  s_hud_composite_w = w;
  s_hud_composite_h = h;
  const ArRenderTextureDesc desc = {
    .width = w,
    .height = h,
    .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Target,
    .filter = kArRenderFilter_Nearest,
    .blend = kArRenderBlendMode_Alpha,
  };
  (void)ArRenderDevice_CreateTexture(
      device, &desc, &s_hud_composite_texture);
  return s_hud_composite_texture;
}

static void DrawBackdrop(ArRenderDevice *device, const FrameSlot *slot, ArRenderRectI viewport,
                         ArRenderTexture texture) {
  if (!ArRenderTexture_IsValid(texture)) return;
  HudProjectionInputs in = BuildProjectionInputs(slot);
  in.hud_bg_texture = texture;
  in.hud_obj_texture = ArRenderTexture_Invalid();
  in.snes_width = kFrameSlotAuthenticWidth;
  in.hud_body_y1 = kFrameSlotAuthenticHeight;
  HudPresentationChunk chunks[kHudPresentationChunkCapacity];
  const int count = ArHudLayout_BuildPresentationChunks(viewport, &in, chunks);
  for (int i = 0; i < count; i++)
    RenderHudChunk(device, texture, chunks[i].texture_source, chunks[i].output_destination);
}

void PresentHud_DrawComposited(ArRenderDevice *device, const FrameSlot *slot,
                               ArRenderRectI viewport) {
  PresentHud_DrawCompositedWithBackdrop(device, slot, viewport, ArRenderTexture_Invalid());
}

void PresentHud_DrawCompositedWithBackdrop(ArRenderDevice *device, const FrameSlot *slot,
                                           ArRenderRectI viewport, ArRenderTexture backdrop) {
  s_presented_alignment.shift = 0;
  ArRenderTexture composite = EnsureHudCompositeTexture(
      device, viewport.w, viewport.h);
  HudPresentationChunk chunks[kHudPresentationChunkCapacity];
  if (!ArRenderTexture_IsValid(composite)) {
    DrawBackdrop(device, slot, viewport, backdrop);
    PresentHudChunksDirect(device, slot, viewport);
    return;
  }

  ArRenderRectI local_viewport = {0, 0, viewport.w, viewport.h};
  int count = PresentHud_BuildChunks(slot, local_viewport, chunks);
  if (count <= 0) return;
  ArLocalizedPreparedFrame localized;
  ArLocalizedTextPresenter_Prepare(
      device, &slot->localization,
      slot->bg3_state_valid, slot->bg3_tilemap_base_words,
      slot->bg3_tilemap_width_tiles, slot->bg3_tilemap_height_tiles,
      slot->bg3_hscroll, slot->bg3_vscroll,
      kFrameSlotAuthenticWidth, kFrameSlotAuthenticHeight,
      chunks, (size_t)count, &localized);
  const ArRenderRectI right_source = {
      slot->hud_right_start,
      0,
      kFrameSlotAuthenticWidth - slot->hud_right_start,
      slot->hud_split_height,
  };
  const int right =
      slot->hud_right_align_content ? FindRightChunk(chunks, count, right_source) : -1;
  const HudPresentationChunk original_right =
      right >= 0 ? chunks[right] : (HudPresentationChunk){0};
  const int right_shift = AlignRightGroup(chunks, count, right, &localized);

  ArRenderTargetState target_state;
  const ArRenderTargetBeginResult begin = ArRenderDevice_BeginTarget(
      device, composite, &target_state);
  if (begin != kArRenderTargetBegin_Ready) {
    if (begin == kArRenderTargetBegin_StateLost)
      SessionFatal_Request(
          "The renderer lost its scene target while beginning HUD composition "
          "(%s). Restart the game; if this repeats, update your graphics "
          "driver.", ArRenderDevice_LastError(device));
    else {
      DrawBackdrop(device, slot, viewport, backdrop);
      PresentHudChunksDirect(device, slot, viewport);
    }
    return;
  }
  bool target_ready =
      ArRenderDevice_UseOutputCoordinates(device) &&
      ArRenderDevice_Clear(
          device,
          (ArRenderColorF){0.0f, 0.0f, 0.0f, 0.0f});
  bool localized_drawn = false;
  if (target_ready) {
    DrawBackdrop(device, slot, local_viewport, backdrop);
    bool masks_valid = true;
    for (int i = 0; i < count; i++) {
      if (!localized.mask_count) {
        RenderHudChunk(device, chunks[i].texture, chunks[i].texture_source,
                       chunks[i].output_destination);
        continue;
      }
      HudPresentationChunk pieces[kArTextCellMaximumChunkPieces];
      const size_t piece_count = ArTextCellComposite_SubtractMasks(
          &chunks[i], localized.masks, localized.mask_count,
          pieces, kArTextCellMaximumChunkPieces);
      if (piece_count == SIZE_MAX) {
        masks_valid = false;
        break;
      }
      for (size_t piece = 0; piece < piece_count; ++piece)
        RenderHudChunk(device, pieces[piece].texture, pieces[piece].texture_source,
                       pieces[piece].output_destination);
    }
    /* Discard a failed partial composite. Painting transparent native chunks
     * over it cannot erase already-drawn enhanced ink. After restoring the
     * output target below, draw only the untouched native chunks instead. */
    const float text_brightness = slot->inidisp & 0x80 ? 0.0f : (slot->inidisp & 15) / 15.0f;
    if (!masks_valid || !ArLocalizedTextPresenter_DrawWithBrightness(
            device, &localized, text_brightness)) {
      target_ready = false;
    } else {
      localized_drawn = true;
    }
  }
  if (!ArRenderDevice_EndTarget(device, &target_state)) {
    SessionFatal_Request(
        "The renderer could not restore its scene target after composing the "
        "HUD (%s). Restart the game; if this repeats, update your graphics "
        "driver.", ArRenderDevice_LastError(device));
    return;
  }
  if (!target_ready) {
    DrawBackdrop(device, slot, viewport, backdrop);
    PresentHudChunksDirect(device, slot, viewport);
    return;
  }

  const ArRenderRectF destination = {
    viewport.x, viewport.y, viewport.w, viewport.h,
  };
  /* Ordinary alpha draws into a transparent target leave premultiplied RGB.
   * Use the matching over operation when flattening that group, otherwise its
   * alpha is applied twice and transparent texels can replace the scene with
   * the target's clear colour on some GPU backends. */
  const ArRenderDrawState over = {
    .flags = kArRenderDrawState_Blend,
    .blend = kArRenderBlendMode_AlphaPremultiplied,
  };
  if (ArRenderDevice_DrawTextureWithState(
          device, composite, NULL, &destination, &over)) {
    s_presented_alignment.width = viewport.w;
    s_presented_alignment.height = viewport.h;
    s_presented_alignment.right = original_right;
    s_presented_alignment.shift = right_shift;
    if (localized_drawn) {
      ArTextPresentation_ReportPage(localized.ready_dialogue_ticket,
          localized.dialogue_page_start,localized.dialogue_page_end);
      ArTextPresentation_MarkReady(localized.ready_dialogue_ticket);
    }
  } else {
    DrawBackdrop(device, slot, viewport, backdrop);
    PresentHudChunksDirect(device, slot, viewport);
  }
}

void PresentHud_Reset(ArRenderDevice *device) {
  s_presented_alignment.shift = 0;
  PresentationUploadMirror_Reset(&s_background_mirror);
  PresentationUploadMirror_Reset(&s_object_mirror);
  ArRenderDevice_DestroyTexture(device, s_hud_composite_texture);
  s_hud_composite_texture = ArRenderTexture_Invalid();
  s_hud_composite_w = s_hud_composite_h = 0;
  ArLocalizedTextPresenter_Reset(device);
}
