#include "snesrecomp/support/utf8_fs.h"
#include "app/runtime_log.h"

#include "action/action_obj_apron.h"
#include "replacements/hd_replacement_host.h"

#include "actraiser_game.h"   /* kActRaiserAuthenticHeight */

#include <stdio.h>
#include <stdlib.h>

#include "replacements/hd_replacements.h"
#include "host/host_display.h"
#include "present/display_geometry.h"
#include "render/render_device.h"
#include "snesrecomp/runner.h"
#include "app/settings.h"

/* Decoded once when textures load; render/image_decode.c owns the decoder. */
#include "stb_image.h"
#include "host/host_video.h"
#include "host/host_ppu_output.h"
#include "platform/sdl/hd_mode7_sdl.h"
#include "present/present.h"
#include "replacements/present_hd_replacements.h"

enum {
  kRgbaChannelCount = 4,
  kArgbBytesPerPixel = 4,
};

/* Authentic pixels captured for a replacement are never presented. These
 * bindings exist because RemoveFromGame only engages for a bound source;
 * BG3 and OBJ reuse the dedicated HUD surfaces. */
static uint8_t *s_overlay_pixels[SR_PPU_OVERLAY_SOURCE_COUNT];

typedef struct ScaledSurface {
  uint8_t *pixels;
  int height;
  HdMode7Texture texture;
} ScaledSurface;

static ScaledSurface s_scaled;
static SrPpuMode7Packet *s_mode7_packet;

HdMode7Texture *HdReplacementHost_Mode7Texture(void) { return &s_scaled.texture; }

uint64_t HdReplacementHost_UploadMode7(const FrameSlot *slot) {
  HdMode7Texture *texture = &s_scaled.texture;
  texture->gpu_uploaded = (ArRenderRectI){0};
  if (slot->m7_active && s_mode7_packet && s_mode7_packet->enabled && s_mode7_packet->rows) {
    const int height = FrameSlot_CaptureHeight(slot);
    int scale;
    if (ArSdlHdMode7_Resolve(&g_render_device, s_mode7_packet,
            height, &texture->gpu_overlay, &scale)) {
      texture->gpu_uploaded = (ArRenderRectI){
        slot->visible_x0 * scale, 0, slot->visible_width * scale, height * scale,
      };
      if (!s_mode7_packet->cpu_rows) {
        texture->uploaded = (ArRenderRectI){0};
        return 0;
      }
    } else {
      s_mode7_packet->enabled = 0u;
      RuntimeLog_Printf("[hd-mode7] GPU resolve failed, restoring CPU sampling\n");
    }
  }
  return PresentHdReplacements_UploadMode7(&g_render_device, texture, slot);
}

static void DestroyScaledSurface(ScaledSurface *surface) {
  ArRenderDevice_DestroyTexture(&g_render_device, surface->texture.handle);
  free(surface->pixels);
  *surface = (ScaledSurface){0};
}

static bool LoadReplacementArt(HdReplacement *entry) {
  if (entry->plane == kHdPlane_Tiles) return false;

  /* Missing images are the normal "hook available, art not provided"
   * state. A present file that cannot decode is a real error. */
  FILE *probe = sr_fopen(entry->image, "rb");
  if (!probe) return false;
  fclose(probe);

  int width = 0;
  int height = 0;
  int source_channel_count = 0;
  stbi_uc *rgba = stbi_load(
      entry->image, &width, &height, &source_channel_count,
      kRgbaChannelCount);
  if (!rgba) {
    RuntimeLog_Printf("[hd-manifest] [replace:%s] cannot decode %s (%s)\n",
            entry->name, entry->image, stbi_failure_reason());
    return false;
  }

  uint8_t *padded_rgba = NULL;
  if (!HdReplacements_PrepareTitleCoverage(
          entry, rgba, width, height, &padded_rgba, &width)) {
    RuntimeLog_Printf("[hd-manifest] [replace:%s] title coverage allocation failed\n",
            entry->name);
    stbi_image_free(rgba);
    return false;
  }
  const stbi_uc *image = padded_rgba ? padded_rgba : rgba;

  if (entry->plane == kHdPlane_Mode7) {
    /* The engine sampler consumes raw ARGB words, not an SDL texture. */
    uint32_t *argb = malloc(
        (size_t)width * (size_t)height * sizeof(*argb));
    if (argb) {
      for (size_t pixel = 0;
           pixel < (size_t)width * (size_t)height;
           pixel++) {
        const stbi_uc *source = image + pixel * kRgbaChannelCount;
        argb[pixel] = (uint32_t)source[3] << 24 |
                      (uint32_t)source[0] << 16 |
                      (uint32_t)source[1] << 8 |
                      source[2];
      }
      entry->pixels = argb;
      entry->pixels_width = width;
      entry->pixels_height = height;
      RuntimeLog_Printf("[hd-manifest] [replace:%s] %s (%dx%d, mode7)\n",
              entry->name, entry->image, width, height);
    }
    free(padded_rgba);
    stbi_image_free(rgba);
    return argb != NULL;
  }

  /* ABGR8888 matches stb's little-endian R,G,B,A byte order directly. */
  const ArRenderTextureDesc desc = {
    .width = width,
    .height = height,
    .format = kArRenderPixelFormat_Abgr8888,
    .usage = kArRenderTextureUsage_Static,
    .filter = kArRenderFilter_Nearest,
    .blend = kArRenderBlendMode_Alpha,
  };
  ArRenderTexture texture = ArRenderTexture_Invalid();
  if (ArRenderDevice_CreateTexture(&g_render_device, &desc, &texture) &&
      ArRenderDevice_UpdateTexture(
          &g_render_device, texture, NULL, image,
          width * kArgbBytesPerPixel)) {
    entry->texture = texture;
    RuntimeLog_Printf("[hd-manifest] [replace:%s] %s (%dx%d)\n",
            entry->name, entry->image, width, height);
  } else {
    ArRenderDevice_DestroyTexture(&g_render_device, texture);
    RuntimeLog_Printf("[hd-manifest] [replace:%s] texture upload failed: %s\n",
            entry->name, ArRenderDevice_LastError(&g_render_device));
  }
  free(padded_rgba);
  stbi_image_free(rgba);
  return ArRenderTexture_IsValid(entry->texture);
}

static void FreeReplacementArt(HdReplacement *entry) {
  if (ArRenderTexture_IsValid(entry->texture))
    ArRenderDevice_DestroyTexture(&g_render_device, entry->texture);
  entry->texture = ArRenderTexture_Invalid();
  free(entry->pixels);
  entry->pixels = NULL;
}

void HdReplacementHost_LoadTextures(void) {
  Settings_SetHdReplacementsAvailable(false);
  const char *manifest_path = getenv("AR_HD_MANIFEST");
  const int count = manifest_path && manifest_path[0]
      ? HdReplacements_Load(manifest_path)
      : HdReplacements_LoadWithOverlay("game-assets/manifest.ini",
                                       "game-assets/mods-active.ini");
  if (!count) return;

  int first_legacy = 0;
  int loaded_art_count = 0;
  bool title_pack_loaded = false;
  if (g_hd_replacements[0].from_title_pack) {
    first_legacy = kHdTitlePackEntries;
    title_pack_loaded = LoadReplacementArt(&g_hd_replacements[0]) &&
                        LoadReplacementArt(&g_hd_replacements[1]);
    if (title_pack_loaded) {
      loaded_art_count = kHdTitlePackEntries;
    } else {
      FreeReplacementArt(&g_hd_replacements[0]);
      FreeReplacementArt(&g_hd_replacements[1]);
    }
  }

  for (int i = first_legacy; i < count; i++) {
    HdReplacement *entry = &g_hd_replacements[i];
    if (title_pack_loaded && HdReplacements_IsTitleHook(entry)) continue;
    if (LoadReplacementArt(entry)) loaded_art_count++;
  }
  RuntimeLog_Printf("[hd-manifest] %d entries, %d with art\n", count, loaded_art_count);
  Settings_SetHdReplacementsAvailable(loaded_art_count > 0);
}

/* Native map enhancement shares the title art surface. Allocate only
 * when requested, including on a live settings change without an art pack. */
static void BindScaledSurface(const HostPpuOutputControl *output) {
  if (!output || !ArRenderDevice_IsReady(&g_render_device)) return;
  /* Replacement art can use the original Mode 7 sampling grid. The shared
   * surface needs four samples per axis only for the HD or town filters. */
  const int scale = g_settings.hd_mode7 || g_settings.hd_town_filter ? kHdMode7Scale : 1;
  /* Reserve tall storage only for filtered towns with vertical coverage.
   * Keep the normal texture dimensions (and nearest sampling) otherwise. */
  const int height = (g_settings.hd_town_filter &&
      g_actraiser_display_geometry->auto_vertical_budget > 0
      ? kHostDisplayFramebufferHeight : kActRaiserAuthenticHeight) * scale;
  const size_t bytes = (size_t)SR_PPU_SURFACE_MAX_WIDTH * scale *
      kArgbBytesPerPixel * height;
  const size_t pitch = (size_t)g_snes_width * scale * kArgbBytesPerPixel;
  const bool resize = height != s_scaled.height;
  s_scaled.texture.uploaded = (ArRenderRectI){0};
  s_scaled.texture.gpu_uploaded = (ArRenderRectI){0};
  ScaledSurface next = s_scaled;
  if (resize) {
    next = (ScaledSurface){.pixels = calloc(1, bytes), .height = height};
    if (!next.pixels) {
      RuntimeLog_Printf("[hd-manifest] could not allocate the mode7 host surface\n");
      return;
    }
  }
  const bool create_texture = !ArRenderTexture_IsValid(next.texture.handle);
  if (create_texture) {
    const ArRenderTextureDesc desc = {
      .width = SR_PPU_SURFACE_MAX_WIDTH * scale,
      .height = height,
      .format = kArRenderPixelFormat_Argb8888,
      .usage = kArRenderTextureUsage_Streaming,
      .filter = kArRenderFilter_Nearest,
      .blend = kArRenderBlendMode_Alpha,
    };
    if (!ArRenderDevice_CreateTexture(&g_render_device, &desc, &next.texture.handle)) {
      if (resize) free(next.pixels);
      RuntimeLog_Printf("[hd-manifest] could not create the mode7 overlay texture: %s\n",
                        ArRenderDevice_LastError(&g_render_device));
      return;
    }
  }
  const SrResult result = HostPpuOutputControl_Bind(output, SR_PPU_OUTPUT_MODE7,
      0u, 0u, scale, next.pixels, bytes, pitch, height, 0u);
  if (result != SR_RESULT_OK) {
    if (create_texture) ArRenderDevice_DestroyTexture(&g_render_device, next.texture.handle);
    if (resize) free(next.pixels);
    RuntimeLog_Printf("[hd-manifest] mode7 surface bind failed (error %u)\n", (unsigned)result);
    return;
  }
  /* Only retire the old storage once the runner has accepted its replacement. */
  if (resize) DestroyScaledSurface(&s_scaled);
  s_scaled = next;
  if (!s_mode7_packet && ArSdlHdMode7_Prepare(&g_render_device)) {
    s_mode7_packet = calloc(1, sizeof(*s_mode7_packet));
    if (s_mode7_packet) s_mode7_packet->enabled = 1u;
  }
  if (s_mode7_packet && HostPpuOutputControl_Bind(
          output, SR_PPU_OUTPUT_MODE7_PACKET, 0u, 0u, 0u,
          (uint8_t *)s_mode7_packet, sizeof(*s_mode7_packet), 0u, 0u, 0u) != SR_RESULT_OK)
    s_mode7_packet->enabled = 0u;
  if (s_mode7_packet && s_mode7_packet->enabled && g_settings.hd_replacements) {
    for (int i = 0; i < g_hd_replacement_count; ++i) {
      const HdReplacement *entry = &g_hd_replacements[i];
      if (entry->plane == kHdPlane_Mode7 && entry->pixels && HdReplacements_IsTitleHook(entry)) {
        (void)ArSdlHdMode7_PreloadArt(entry->pixels, entry->pixels_width, entry->pixels_height);
        break;
      }
    }
  }
}

void HdReplacementHost_BindSurfaces(void) {
  HostPpuOutputControl output;
  const bool output_available = HostPpuOutputControl_Begin(&output);
  bool scaled = g_settings.hd_mode7 || g_settings.hd_town_filter;
  for (int i = 0; i < g_hd_replacement_count; i++) {
    const HdReplacement *entry = &g_hd_replacements[i];
    if (entry->plane == kHdPlane_Mode7 && entry->pixels) scaled = true;
    if (entry->plane != kHdPlane_Screen ||
        !ArRenderTexture_IsValid(entry->texture))
      continue;

    const int source = entry->source;
    if (source < 0 || source >= SR_PPU_OVERLAY_SOURCE_COUNT) continue;
    if (source == SR_PPU_OVERLAY_BG3 ||
        source == SR_PPU_OVERLAY_OBJ ||
        s_overlay_pixels[source])
      continue;
    s_overlay_pixels[source] = calloc(
        1, (size_t)SR_PPU_SURFACE_MAX_WIDTH * kArgbBytesPerPixel *
            kHostDisplayFramebufferHeight);
    if (s_overlay_pixels[source] && output_available)
      (void)HostPpuOutputControl_Bind(
          &output, SR_PPU_OUTPUT_OVERLAY, (uint32_t)source, 0u, 0u,
          s_overlay_pixels[source],
          (uint64_t)SR_PPU_SURFACE_MAX_WIDTH * kArgbBytesPerPixel *
              kHostDisplayFramebufferHeight,
          (size_t)g_snes_width * kArgbBytesPerPixel,
          kHostDisplayFramebufferHeight, 0u);
  }
  if (scaled && output_available) BindScaledSurface(&output);
}

void HdReplacementHost_RebindSurfaces(const HostPpuOutputControl *output) {
  const size_t pitch = (size_t)g_snes_width * kArgbBytesPerPixel;
  for (int source = 0; source < SR_PPU_OVERLAY_SOURCE_COUNT; source++) {
    if (source == SR_PPU_OVERLAY_BG3 ||
        source == SR_PPU_OVERLAY_OBJ ||
        !s_overlay_pixels[source])
      continue;
    (void)HostPpuOutputControl_Bind(
        output, SR_PPU_OUTPUT_OVERLAY, (uint32_t)source, 0u, 0u,
        s_overlay_pixels[source],
        (uint64_t)SR_PPU_SURFACE_MAX_WIDTH * kArgbBytesPerPixel *
            kHostDisplayFramebufferHeight,
        pitch, kHostDisplayFramebufferHeight, 0u);
  }
  if (s_scaled.pixels) BindScaledSurface(output);
}

void HdReplacementHost_ReloadTextures(void) {
  /* A replacement pack can reuse the same allocation address after reload. */
  ArSdlHdMode7_Reset();
  ArRenderDevice_DestroyTexture(&g_render_device, s_scaled.texture.handle);
  s_scaled.texture = (HdMode7Texture){0};
  if (s_mode7_packet) s_mode7_packet->enabled = ArSdlHdMode7_Prepare(&g_render_device);
  for (int i = 0; i < g_hd_replacement_count; i++)
    FreeReplacementArt(&g_hd_replacements[i]);
  HdReplacementHost_LoadTextures();
  HdReplacementHost_BindSurfaces();
}

void HdReplacementHost_Shutdown(void) {
  HostPpuOutputControl output;
  if (s_mode7_packet && HostPpuOutputControl_Begin(&output))
    (void)HostPpuOutputControl_Bind(&output, SR_PPU_OUTPUT_MODE7_PACKET,
        0u, 0u, 0u, NULL, 0u, 0u, 0u, 0u);
  ArSdlHdMode7_Reset();
  free(s_mode7_packet);
  s_mode7_packet = NULL;
  Settings_SetHdReplacementsAvailable(false);
  for (int i = 0; i < g_hd_replacement_count; i++)
    FreeReplacementArt(&g_hd_replacements[i]);
  DestroyScaledSurface(&s_scaled);
  for (int source = 0; source < SR_PPU_OVERLAY_SOURCE_COUNT; source++) {
    free(s_overlay_pixels[source]);
    s_overlay_pixels[source] = NULL;
  }
}
