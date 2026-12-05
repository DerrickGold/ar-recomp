#include "platform/sdl/hd_mode7_sdl.h"

#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>

#include "app/performance_metrics.h"
#include "platform/sdl/presentation_geometry_sdl.h"
#include "platform/sdl/render_sdl_internal.h"
#include "shaders/hd_mode7_frag.h"

enum {
  kPacketTextureWidth = 256,
  kPacketTextureHeight = SR_MODE7_PACKET_WORDS / kPacketTextureWidth,
};
_Static_assert(SR_MODE7_PACKET_WORDS % kPacketTextureWidth == 0,
               "Packet texture must fit whole rows");
_Static_assert(SR_MODE7_PACKET_LINE_WORDS == 144 && SR_MODE7_PACKET_LINE_HEADER == 16 &&
               SR_MODE7_PACKET_VRAM_WORDS == 16384, "Update the HD Mode 7 shader layout");

typedef struct Mode7Uniforms {
  float extent[4], canvas[4], art[4];
} Mode7Uniforms;

static struct {
  SDL_Renderer *renderer;
  SDL_GPUDevice *gpu;
  SDL_GPUShader *shader;
  SDL_GPUSampler *sampler;
  SDL_GPURenderState *state;
  SDL_Texture *input, *art, *overlay;
  const uint32_t *art_pixels;
  int art_width, art_height;
  int width, height;
  unsigned reported_kinds;
  bool attempted, ready;
} s_mode7;

void ArSdlHdMode7_Reset(void) {
  SDL_DestroyGPURenderState(s_mode7.state);
  SDL_DestroyTexture(s_mode7.input);
  SDL_DestroyTexture(s_mode7.art);
  SDL_DestroyTexture(s_mode7.overlay);
  if (s_mode7.sampler) SDL_ReleaseGPUSampler(s_mode7.gpu, s_mode7.sampler);
  memset(&s_mode7, 0, sizeof(s_mode7));
}

static bool BindArt(const uint32_t *pixels, int width, int height) {
  if (s_mode7.state && s_mode7.art_pixels == pixels &&
      s_mode7.art_width == width && s_mode7.art_height == height) return true;
  if (s_mode7.state && !SDL_FlushRenderer(s_mode7.renderer)) return false;
  const uint32_t transparent = 0u;
  const int w = pixels ? width : 1, h = pixels ? height : 1;
  if (w <= 0 || h <= 0 || w > INT32_MAX / 4) return false;
  SDL_Texture *texture = SDL_CreateTexture(s_mode7.renderer, SDL_PIXELFORMAT_ARGB8888,
      SDL_TEXTUREACCESS_STATIC, w, h);
  if (!texture) return false;
  SDL_GPUTexture *gpu_texture = SDL_GetPointerProperty(SDL_GetTextureProperties(texture),
      SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, NULL);
  const SDL_GPUTextureSamplerBinding binding = {gpu_texture, s_mode7.sampler};
  const SDL_GPURenderStateCreateInfo info = {
    .fragment_shader = s_mode7.shader, .num_sampler_bindings = 1, .sampler_bindings = &binding,
  };
  SDL_GPURenderState *state = gpu_texture &&
      SDL_UpdateTexture(texture, NULL, pixels ? pixels : &transparent, w * 4)
      ? SDL_CreateGPURenderState(s_mode7.renderer, &info) : NULL;
  if (!state) {
    SDL_DestroyTexture(texture);
    return false;
  }
  SDL_DestroyGPURenderState(s_mode7.state);
  SDL_DestroyTexture(s_mode7.art);
  s_mode7.state = state;
  s_mode7.art = texture;
  s_mode7.art_pixels = pixels;
  s_mode7.art_width = width;
  s_mode7.art_height = height;
  return true;
}

bool ArSdlHdMode7_PreloadArt(const uint32_t *pixels, int width, int height) {
  return s_mode7.ready && BindArt(pixels, width, height);
}

static bool DrawOverlay(SDL_Texture *output, int width, int height, const Mode7Uniforms *uniform) {
  SDL_Renderer *renderer = s_mode7.renderer;
  SDL_Texture *target = SDL_GetRenderTarget(renderer);
  ArSdlPresentationOutputState state;
  if (!ArSdlPresentation_PushFullOutput(renderer, &state)) return false;
  const SDL_FRect destination = {0.0f, 0.0f, (float)width, (float)height};
  bool ok = SDL_SetRenderTarget(renderer, output) &&
      SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED) &&
      SDL_SetRenderViewport(renderer, NULL) && SDL_SetRenderClipRect(renderer, NULL) &&
      SDL_SetGPURenderStateFragmentUniforms(s_mode7.state, 0, uniform, sizeof(*uniform)) &&
      SDL_SetGPURenderState(renderer, s_mode7.state) &&
      SDL_RenderTexture(renderer, s_mode7.input, NULL, &destination);
  if (!SDL_SetGPURenderState(renderer, NULL)) ok = false;
  if (!SDL_SetRenderTarget(renderer, target)) ok = false;
  if (!ArSdlPresentation_PopFullOutput(renderer, &state)) ok = false;
  return ok;
}

bool ArSdlHdMode7_Prepare(ArRenderDevice *device) {
  if (s_mode7.attempted) return s_mode7.ready;
  s_mode7.attempted = true;
  const char *setting = getenv("AR_HD_MODE7_GPU");
  if (setting && !strcmp(setting, "0")) return false;
  s_mode7.renderer = ArSdlRenderBackend_Renderer(device);
  if (!s_mode7.renderer) return false;
  s_mode7.gpu = SDL_GetGPURendererDevice(s_mode7.renderer);
  if (!s_mode7.gpu) return false;
  static const GpuShaderBlobs blobs = {
    kHdMode7FragMSL, kHdMode7FragMSLSize, kHdMode7FragSPV, kHdMode7FragSPVSize,
    kHdMode7FragDXIL, kHdMode7FragDXILSize,
  };
  s_mode7.shader = ArSdlRenderBackend_FragmentShader(device, &blobs, "HD Mode 7", 2, 1);
  if (!s_mode7.shader) return false;
  const SDL_GPUSamplerCreateInfo sampler = {
    .min_filter = SDL_GPU_FILTER_NEAREST, .mag_filter = SDL_GPU_FILTER_NEAREST,
    .mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST,
    .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
    .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
    .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
  };
  s_mode7.sampler = SDL_CreateGPUSampler(s_mode7.gpu, &sampler);
  s_mode7.input = SDL_CreateTexture(s_mode7.renderer, SDL_PIXELFORMAT_RGBA32,
      SDL_TEXTUREACCESS_STREAMING, kPacketTextureWidth, kPacketTextureHeight);
  const Mode7Uniforms warm = {0};
  /* This shader only uses an opaque pass into RGBA. Warm that exact SDL
   * pipeline once instead of building variants for unrelated blend modes. */
  SDL_Texture *scratch = SDL_CreateTexture(s_mode7.renderer, SDL_PIXELFORMAT_RGBA32,
      SDL_TEXTUREACCESS_TARGET, 8, 8);
  s_mode7.ready = scratch && s_mode7.sampler && s_mode7.input && BindArt(NULL, 0, 0) &&
      SDL_SetTextureBlendMode(s_mode7.input, SDL_BLENDMODE_NONE) &&
      SDL_SetTextureScaleMode(s_mode7.input, SDL_SCALEMODE_NEAREST) &&
      DrawOverlay(scratch, 8, 8, &warm) && ArSdlRenderBackend_SubmitPending(device);
  SDL_DestroyTexture(scratch);
  if (!s_mode7.ready) {
    ArSdlHdMode7_Reset();
    s_mode7.attempted = true;
    return false;
  }
  SDL_Log("[hd-mode7] GPU renderer active");
  return true;
}

static bool EnsureOverlay(int width, int height) {
  if (s_mode7.overlay && s_mode7.width == width && s_mode7.height == height) return true;
  SDL_DestroyTexture(s_mode7.overlay);
  s_mode7.overlay = SDL_CreateTexture(s_mode7.renderer, SDL_PIXELFORMAT_RGBA32,
      SDL_TEXTUREACCESS_TARGET, width, height);
  if (!s_mode7.overlay || !SDL_SetTextureBlendMode(s_mode7.overlay, SDL_BLENDMODE_BLEND) ||
      !SDL_SetTextureScaleMode(s_mode7.overlay, SDL_SCALEMODE_NEAREST)) {
    SDL_DestroyTexture(s_mode7.overlay);
    s_mode7.overlay = NULL;
    return false;
  }
  s_mode7.width = width;
  s_mode7.height = height;
  return true;
}

bool ArSdlHdMode7_Resolve(ArRenderDevice *device, const SrPpuMode7Packet *packet,
                         int capture_height, ArRenderTexture *overlay, int *output_scale) {
  if (!s_mode7.ready || s_mode7.renderer != ArSdlRenderBackend_Renderer(device) ||
      !packet->width || packet->width > SR_PPU_SURFACE_MAX_WIDTH ||
      !packet->rows || packet->rows > SR_PPU_SURFACE_MAX_HEIGHT ||
      packet->cell_words > SR_MODE7_PACKET_CELL_WORDS ||
      !packet->scale || packet->scale > 4u || (!packet->art && packet->scale != 4u) ||
      capture_height <= 0 || capture_height > (int)SR_PPU_SURFACE_MAX_HEIGHT) return false;
  /* The native filter emits four distinct quadrant colours. Back the target
   * with the same proportional pitch as the CPU overlay so the next nearest
   * draw uses identical normalized texture coordinates. */
  const int scale = packet->art ? (int)packet->scale : 2;
  const int width = (int)packet->width * scale;
  const int height = capture_height * scale;
  if ((packet->art && !BindArt(packet->art, packet->art_width, packet->art_height)) ||
      !EnsureOverlay(SR_PPU_SURFACE_MAX_WIDTH * scale, height)) return false;
  const unsigned words = SR_MODE7_PACKET_CELLS + packet->cell_words;
  const SDL_Rect rect = {0, 0, kPacketTextureWidth,
      (int)((words + kPacketTextureWidth - 1u) / kPacketTextureWidth)};
  const int pitch = kPacketTextureWidth * 4;
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
  if (!SDL_UpdateTexture(s_mode7.input, &rect, packet->words, pitch)) return false;
#else
  void *data;
  int output_pitch;
  if (!SDL_LockTexture(s_mode7.input, &rect, &data, &output_pitch)) return false;
  for (int y = 0; y < rect.h; ++y) {
    uint32_t *row = (uint32_t *)((uint8_t *)data + y * output_pitch);
    for (int x = 0; x < kPacketTextureWidth; ++x)
      row[x] = SDL_Swap32LE(packet->words[y * kPacketTextureWidth + x]);
  }
  SDL_UnlockTexture(s_mode7.input);
#endif
  PerformanceMetrics_AddTextureUpload(1, (uint64_t)pitch * (unsigned)rect.h);
  const Mode7Uniforms uniform = {
    .extent = {(float)width, (float)height, (float)packet->scale, (float)packet->rows},
    .canvas = {(float)(packet->art_x0 * 256), (float)(packet->art_y0 * 256),
        (float)((packet->art_x1 - packet->art_x0) * 256),
        (float)((packet->art_y1 - packet->art_y0) * 256)},
    .art = {(float)packet->art_width, (float)packet->art_height,
        packet->art ? 1.0f : 0.0f, (float)packet->art_wrap},
  };
  if (DrawOverlay(s_mode7.overlay, width, height, &uniform)) {
    *overlay = ArSdlRenderBackend_BorrowTexture(s_mode7.overlay);
    *output_scale = scale;
    const unsigned kind = packet->art ? (packet->scale == 1u ? 1u : 2u) : 4u;
    if (!(s_mode7.reported_kinds & kind)) {
      SDL_Log("[hd-mode7] rendered %s at %ux on the GPU",
          packet->art ? "replacement artwork" : "native artwork", packet->scale);
      s_mode7.reported_kinds |= kind;
    }
    return true;
  }
  return false;
}
