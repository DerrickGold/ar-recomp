#include "render_sdl_internal.h"
#include "app/performance_metrics.h"
#include "platform/sdl/gpu_texture_upload_layout.h"
#include "platform/sdl/metal_drawable_sdl.h"
#include "shaders/scene_resolve_frag.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct ArSdlFragmentShaderEntry {
  const GpuShaderBlobs *blobs;
  Uint32 samplers, uniform_buffers;
  SDL_GPUShader *shader;
  struct ArSdlFragmentShaderEntry *next;
} ArSdlFragmentShaderEntry;

_Static_assert(sizeof(int32_t) == sizeof(int),
               "SDL geometry indices require 32-bit int");
_Static_assert(sizeof(ArRenderVertex2D) == sizeof(SDL_Vertex),
               "portable and SDL vertex batches must stay layout-compatible");
_Static_assert(offsetof(ArRenderVertex2D, position) ==
                   offsetof(SDL_Vertex, position),
               "portable and SDL vertex positions must stay compatible");
_Static_assert(offsetof(ArRenderVertex2D, color) ==
                   offsetof(SDL_Vertex, color),
               "portable and SDL vertex colors must stay compatible");
_Static_assert(offsetof(ArRenderVertex2D, tex_coord) ==
                   offsetof(SDL_Vertex, tex_coord),
               "portable and SDL vertex UVs must stay compatible");

ArRenderTexture ArSdlRenderBackend_BorrowTexture(SDL_Texture *texture) {
  return (ArRenderTexture){(uintptr_t)texture};
}

SDL_Texture *ArSdlRenderBackend_UnwrapTexture(ArRenderTexture texture) {
  return (SDL_Texture *)texture.value;
}

static SDL_PixelFormat ToSdlPixelFormat(ArRenderPixelFormat format) {
  switch (format) {
    case kArRenderPixelFormat_Argb8888: return SDL_PIXELFORMAT_ARGB8888;
    case kArRenderPixelFormat_Abgr8888: return SDL_PIXELFORMAT_ABGR8888;
    case kArRenderPixelFormat_Rgba8888: return SDL_PIXELFORMAT_RGBA8888;
    case kArRenderPixelFormat_Rgb565: return SDL_PIXELFORMAT_RGB565;
    case kArRenderPixelFormat_Rgba4444: return SDL_PIXELFORMAT_RGBA4444;
    /* SDL_Renderer has no portable single-channel alpha texture format. */
    case kArRenderPixelFormat_A8: return SDL_PIXELFORMAT_UNKNOWN;
  }
  return SDL_PIXELFORMAT_UNKNOWN;
}

static SDL_TextureAccess ToSdlTextureAccess(ArRenderTextureUsage usage) {
  switch (usage) {
    case kArRenderTextureUsage_Static: return SDL_TEXTUREACCESS_STATIC;
    case kArRenderTextureUsage_Streaming: return SDL_TEXTUREACCESS_STREAMING;
    case kArRenderTextureUsage_Target: return SDL_TEXTUREACCESS_TARGET;
  }
  return SDL_TEXTUREACCESS_STATIC;
}

static SDL_ScaleMode ToSdlScaleMode(ArRenderFilter filter) {
  return filter == kArRenderFilter_Linear
      ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
}

static SDL_BlendMode ToSdlBlendMode(ArRenderBlendMode blend) {
  switch (blend) {
    case kArRenderBlendMode_Opaque: return SDL_BLENDMODE_NONE;
    case kArRenderBlendMode_Alpha: return SDL_BLENDMODE_BLEND;
    case kArRenderBlendMode_AlphaPremultiplied:
      return SDL_BLENDMODE_BLEND_PREMULTIPLIED;
    case kArRenderBlendMode_Add: return SDL_BLENDMODE_ADD;
    case kArRenderBlendMode_AddPremultiplied:
      return SDL_BLENDMODE_ADD_PREMULTIPLIED;
    case kArRenderBlendMode_AlphaAccumulate:
      return SDL_ComposeCustomBlendMode(
          SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE,
          SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE,
          SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
    case kArRenderBlendMode_DestinationAlphaMask:
      return SDL_ComposeCustomBlendMode(
          SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE,
          SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO,
          SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
    case kArRenderBlendMode_Light:
      return SDL_ComposeCustomBlendMode(
          SDL_BLENDFACTOR_DST_COLOR, SDL_BLENDFACTOR_ONE,
          SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO,
          SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
    case kArRenderBlendMode_Modulate: return SDL_BLENDMODE_MOD;
    case kArRenderBlendMode_Multiply: return SDL_BLENDMODE_MUL;
  }
  return SDL_BLENDMODE_INVALID;
}

static SDL_TextureAddressMode ToSdlTextureAddressMode(
    ArRenderTextureAddressMode address) {
  switch (address) {
    case kArRenderTextureAddressMode_Auto: return SDL_TEXTURE_ADDRESS_AUTO;
    case kArRenderTextureAddressMode_Clamp: return SDL_TEXTURE_ADDRESS_CLAMP;
    case kArRenderTextureAddressMode_Wrap: return SDL_TEXTURE_ADDRESS_WRAP;
  }
  return SDL_TEXTURE_ADDRESS_INVALID;
}

static bool UploadBoundary(ArSdlRenderBackend *backend) {
  if (!backend || !backend->upload_open) return true;
  backend->upload_failed = true;
  return SDL_SetError("render operation inside texture upload scope");
}

static bool DrainExternal(ArSdlRenderBackend *backend, bool *sdl_idle) {
  if (sdl_idle) *sdl_idle = false;
  if (backend) backend->external_sdl_idle = false;
  if (!backend || !backend->external_flush) return true;
  if (backend->external_flushing)
    return SDL_SetError("recursive external GPU batch flush");
  backend->external_flushing = true;
  const bool ok = backend->external_flush(backend->external_userdata);
  backend->external_flushing = false;
  if (sdl_idle) *sdl_idle = ok && backend->external_sdl_idle;
  backend->external_sdl_idle = false;
  return ok;
}

static bool FlushExternal(ArSdlRenderBackend *backend) {
  return UploadBoundary(backend) && DrainExternal(backend, NULL);
}

static bool SubmitPendingSdl(ArSdlRenderBackend *backend) {
  bool sdl_idle = false;
  if (!UploadBoundary(backend) || !DrainExternal(backend, &sdl_idle)) return false;
  /* RenderPresent does not propagate recording failures from its own flush. */
  if (!SDL_FlushRenderer(backend->renderer)) return false;
  return !backend->output_window || sdl_idle || SDL_RenderPresent(backend->renderer);
}

static void ReleaseRegionStaging(ArSdlRenderBackend *backend) {
  if (backend->region_staging)
    SDL_ReleaseGPUTransferBuffer(backend->gpu_device, backend->region_staging);
  backend->region_staging = NULL;
  backend->region_staging_capacity = 0;
}

static bool CancelTextureUploads(ArSdlRenderBackend *backend) {
  if (backend->upload_copy) SDL_EndGPUCopyPass(backend->upload_copy);
  backend->upload_copy = NULL;
  SDL_GPUCommandBuffer *commands = backend->upload_commands;
  backend->upload_commands = NULL;
  return !commands || SDL_CancelGPUCommandBuffer(commands);
}

static bool BeginTextureUploads(void *context) {
  ArSdlRenderBackend *backend = context;
  /* Preserve SDL's normal upload/conversion path on legacy adapters. */
  if (!backend->reuse_texture_uploads) return true;
  if (!UploadBoundary(backend)) return false;
  backend->upload_open = true;
  backend->upload_failed = false;
  return true;
}

static bool EndTextureUploads(void *context, bool commit) {
  ArSdlRenderBackend *backend = context;
  if (!backend->reuse_texture_uploads) return true;
  if (!backend->upload_open) return SDL_SetError("no texture upload scope is open");
  const bool failed = backend->upload_failed;
  backend->upload_open = backend->upload_failed = false;
  if (!commit || failed) {
    const bool canceled = CancelTextureUploads(backend);
    return canceled && (!commit || !failed);
  }
  if (backend->upload_copy) SDL_EndGPUCopyPass(backend->upload_copy);
  backend->upload_copy = NULL;
  SDL_GPUCommandBuffer *commands = backend->upload_commands;
  backend->upload_commands = NULL;
  return !commands || SDL_SubmitGPUCommandBuffer(commands);
}

static bool CreateTexture(void *context, const ArRenderTextureDesc *desc,
                          ArRenderTexture *out_texture) {
  ArSdlRenderBackend *backend = context;
  if (!UploadBoundary(backend)) return false;
  SDL_PixelFormat format = ToSdlPixelFormat(desc->format);
  SDL_BlendMode blend = ToSdlBlendMode(desc->blend);
  if (!backend || !backend->renderer || format == SDL_PIXELFORMAT_UNKNOWN ||
      blend == SDL_BLENDMODE_INVALID) {
    SDL_SetError("invalid portable texture descriptor");
    return false;
  }
  SDL_Texture *texture = SDL_CreateTexture(
      backend->renderer, format, ToSdlTextureAccess(desc->usage),
      desc->width, desc->height);
  if (!texture) return false;
  if (!SDL_SetTextureScaleMode(texture, ToSdlScaleMode(desc->filter)) ||
      !SDL_SetTextureBlendMode(texture, blend)) {
    SDL_DestroyTexture(texture);
    return false;
  }
  *out_texture = ArSdlRenderBackend_BorrowTexture(texture);
  return true;
}

static void DestroyTexture(void *context, ArRenderTexture texture) {
  ArSdlRenderBackend *backend = context;
  /* This void operation is rejected during an upload scope. The owner must
   * close the failed scope before retrying destruction. */
  if (!UploadBoundary(backend)) return;
  /* A failed drain discards the batch; the texture can then be released. */
  (void)FlushExternal(context);
  SDL_DestroyTexture(ArSdlRenderBackend_UnwrapTexture(texture));
}

/* SDL's GPU renderer allocates and releases a transfer buffer per update.
 * Retain one per texture on D3D12/Vulkan: this avoids D3D12 row-realignment
 * allocations and repeated mapping faults on the Deck. SDL cycles staging
 * that is still in flight; mapped upload memory is only written, never read. */
#define AR_UPLOAD_PROPERTY "actraiser.texture.upload"
typedef struct TextureUpload {
  SDL_GPUDevice *device;
  SDL_GPUTransferBuffer *buffer;
  Uint32 capacity;
} TextureUpload;

static void SDLCALL DestroyTextureUpload(void *userdata, void *value) {
  (void)userdata;
  TextureUpload *upload = value;
  if (upload->buffer) SDL_ReleaseGPUTransferBuffer(upload->device, upload->buffer);
  free(upload);
}

static bool UpdateGpuTexture(ArSdlRenderBackend *backend, SDL_Texture *texture,
    const SDL_Rect *rect, const void *pixels, int pitch) {
  const SDL_PropertiesID props = SDL_GetTextureProperties(texture);
  const SDL_PixelFormat format = (SDL_PixelFormat)SDL_GetNumberProperty(
      props, SDL_PROP_TEXTURE_FORMAT_NUMBER, SDL_PIXELFORMAT_UNKNOWN);
  const int width = (int)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_WIDTH_NUMBER, 0);
  const int height = (int)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_HEIGHT_NUMBER, 0);
  const SDL_Rect region = rect ? *rect : (SDL_Rect){0, 0, width, height};
  SDL_GPUTexture *gpu_texture =
      SDL_GetPointerProperty(props, SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, NULL);
  /* Other SDL formats may have an internal converted texture. Let SDL own
   * that conversion, as well as its legacy clipping/error semantics. */
  if (!gpu_texture || (format != SDL_PIXELFORMAT_RGBA32 && format != SDL_PIXELFORMAT_BGRA32) ||
      region.w <= 0 || region.h <= 0 || region.x < 0 || region.y < 0 ||
      region.w > width || region.h > height || region.x > width - region.w ||
      region.y > height - region.h || region.w > INT_MAX / 4 || pitch < region.w * 4) {
    if (backend->upload_open)
      return SDL_SetError("texture upload scope requires an in-bounds 32-bit native texture");
    return SDL_UpdateTexture(texture, rect, pixels, pitch);
  }
  Uint32 size = 0;
  ArSdlTextureUploadLayout layout;
  const bool aligned = !strcmp(SDL_GetGPUDeviceDriver(backend->gpu_device), "direct3d12");
  if (!ArSdlTextureUploadLayout_Append(region.w, region.h, aligned, &size, &layout))
    return SDL_SetError("texture upload is too large");
  TextureUpload *upload = SDL_GetPointerProperty(props, AR_UPLOAD_PROPERTY, NULL);
  if (!upload) {
    upload = calloc(1, sizeof(*upload));
    if (!upload) return SDL_SetError("out of memory creating texture upload");
    upload->device = backend->gpu_device;
    /* SDL owns this cleanup even when the renderer destroys a live texture. */
    if (!SDL_SetPointerPropertyWithCleanup(props, AR_UPLOAD_PROPERTY, upload, DestroyTextureUpload,
                                           NULL))
      return false; /* SDL calls the cleanup callback on failure too. */
  }
  if (upload->capacity < size) {
    const SDL_GPUTransferBufferCreateInfo info = {
      .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = size,
    };
    SDL_GPUTransferBuffer *buffer = SDL_CreateGPUTransferBuffer(upload->device, &info);
    if (!buffer) return false;
    if (upload->buffer) SDL_ReleaseGPUTransferBuffer(upload->device, upload->buffer);
    upload->buffer = buffer;
    upload->capacity = size;
  }
  void *mapped = SDL_MapGPUTransferBuffer(upload->device, upload->buffer, true);
  if (!mapped) return false;
  const size_t row_bytes = (size_t)region.w * 4;
  if (row_bytes == layout.row_pitch && pitch == (int)row_bytes)
    memcpy(mapped, pixels, row_bytes * region.h);
  else
    for (int y = 0; y < region.h; ++y)
      memcpy((uint8_t *)mapped + (size_t)y * layout.row_pitch,
             (const uint8_t *)pixels + (size_t)y * pitch, row_bytes);
  SDL_UnmapGPUTransferBuffer(upload->device, upload->buffer);
  /* Publish all earlier SDL draws/uploads before writing the borrowed native
   * texture. The offscreen renderer's present submits without a window swap.
   * Keep the texture uncycled: SDL caches its native binding across draws. */
  SDL_GPUCommandBuffer *commands = backend->upload_commands;
  SDL_GPUCopyPass *copy = backend->upload_copy;
  if (!commands) {
    if ((backend->upload_open && !DrainExternal(backend, NULL)) ||
        !SDL_FlushRenderer(backend->renderer) || !SDL_RenderPresent(backend->renderer))
      return false;
    commands = SDL_AcquireGPUCommandBuffer(upload->device);
    if (!commands) return false;
    copy = SDL_BeginGPUCopyPass(commands);
    if (!copy) { SDL_CancelGPUCommandBuffer(commands); return false; }
    if (backend->upload_open) {
      backend->upload_commands = commands;
      backend->upload_copy = copy;
    }
  }
  const SDL_GPUTextureTransferInfo source = {
    .transfer_buffer = upload->buffer, .pixels_per_row = layout.row_pitch / 4,
    .rows_per_layer = (Uint32)region.h,
  };
  const SDL_GPUTextureRegion destination = {
    .texture = gpu_texture, .x = (Uint32)region.x, .y = (Uint32)region.y,
    .w = (Uint32)region.w, .h = (Uint32)region.h, .d = 1,
  };
  SDL_UploadToGPUTexture(copy, &source, &destination, false);
  if (backend->upload_open) return true;
  SDL_EndGPUCopyPass(copy);
  return SDL_SubmitGPUCommandBuffer(commands);
}

static bool UpdateTexture(void *context, ArRenderTexture texture,
                          const ArRenderRectI *destination,
                          const void *pixels, int pitch_bytes) {
  ArSdlRenderBackend *backend = context;
  if (backend->upload_open ? backend->upload_failed : !FlushExternal(backend)) return false;
  SDL_Rect converted;
  const SDL_Rect *rect = NULL;
  if (destination) {
    converted = (SDL_Rect){destination->x, destination->y,
                          destination->w, destination->h};
    rect = &converted;
  }
  SDL_Texture *native = ArSdlRenderBackend_UnwrapTexture(texture);
  if (PerformanceMetrics_Enabled()) {
    /* Resolve full uploads and pixel size here, where the texture is known.
     * Payload bytes exclude source padding and hidden driver staging. */
    const SDL_PropertiesID properties = SDL_GetTextureProperties(native);
    const int width = destination ? destination->w : (int)SDL_GetNumberProperty(
        properties, SDL_PROP_TEXTURE_WIDTH_NUMBER, 0);
    const int height = destination ? destination->h : (int)SDL_GetNumberProperty(
        properties, SDL_PROP_TEXTURE_HEIGHT_NUMBER, 0);
    const SDL_PixelFormat format = (SDL_PixelFormat)SDL_GetNumberProperty(
        properties, SDL_PROP_TEXTURE_FORMAT_NUMBER, SDL_PIXELFORMAT_UNKNOWN);
    PerformanceMetrics_AddTextureUpload(1, width > 0 && height > 0
        ? (uint64_t)width * height * SDL_BYTESPERPIXEL(format) : 0);
  }
  const PerformanceScope scope = PerformanceMetrics_Begin(kPerformance_TextureUpdate);
  const bool ok = backend->reuse_texture_uploads
      ? UpdateGpuTexture(backend, native, rect, pixels, pitch_bytes)
      : SDL_UpdateTexture(native, rect, pixels, pitch_bytes);
  PerformanceMetrics_End(scope);
  if (!ok && backend->upload_open) backend->upload_failed = true;
  return ok;
}

#include "render_texture_regions_sdl.inc"

/* Rows of a WIDTH x HEIGHT window left to the game. A portrait split gives
 * the game the top half and the chrome strip the bottom half. */
static int GameOutputHeight(const ArSdlRenderBackend *backend, int width, int height) {
  return backend->portrait_split && height > width ? height / 2 : height;
}

static SDL_Texture *CreateOutputTexture(ArSdlRenderBackend *backend, int width, int height) {
  const SDL_GPUTextureFormat format = SDL_GetGPUSwapchainTextureFormat(
      backend->gpu_device, backend->output_window);
  SDL_Texture *target = SDL_CreateTexture(backend->renderer,
      SDL_GetPixelFormatFromGPUTextureFormat(format), SDL_TEXTUREACCESS_TARGET, width, height);
  if (!target) return NULL;
  if (!SDL_SetTextureBlendMode(target, SDL_BLENDMODE_NONE) ||
      !SDL_SetTextureScaleMode(target, SDL_SCALEMODE_LINEAR)) {
    SDL_DestroyTexture(target);
    return NULL;
  }
  return target;
}

/* The chrome strip starts black so a frame that draws no chrome presents
 * nothing stale. Called with the output target bound. */
static bool EnsureChromeTarget(ArSdlRenderBackend *backend, int width, int height) {
  if (height <= 0) {
    if (backend->chrome_target) SDL_DestroyTexture(backend->chrome_target);
    backend->chrome_target = NULL;
    backend->chrome_height = 0;
    return true;
  }
  float current_width = 0.0f, current_height = 0.0f;
  if (backend->chrome_target &&
      SDL_GetTextureSize(backend->chrome_target, &current_width, &current_height) &&
      (int)current_width == width && (int)current_height == height)
    return true;
  SDL_Texture *chrome = CreateOutputTexture(backend, width, height);
  if (!chrome) return false;
  SDL_Texture *bound = SDL_GetRenderTarget(backend->renderer);
  const bool cleared = SDL_SetRenderTarget(backend->renderer, chrome) &&
      SDL_SetRenderDrawColor(backend->renderer, 0, 0, 0, 255) &&
      SDL_RenderClear(backend->renderer);
  if (!SDL_SetRenderTarget(backend->renderer, bound) || !cleared) {
    SDL_DestroyTexture(chrome);
    return false;
  }
  if (backend->chrome_target) SDL_DestroyTexture(backend->chrome_target);
  backend->chrome_target = chrome;
  backend->chrome_height = height;
  return true;
}

static bool EnsureOutputTarget(ArSdlRenderBackend *backend) {
  if (!backend->output_window) return true;
  int width = 0, window_height = 0;
  if (!SDL_GetWindowSizeInPixels(backend->output_window, &width, &window_height)) return false;
  /* Minimized windows can have no drawable extent. Keep their last complete
   * target; swapchain acquisition can skip the final blit until restored. */
  if (width <= 0 || window_height <= 0) return backend->output_target != NULL;
  const int height = GameOutputHeight(backend, width, window_height);
  if (backend->output_target && width == backend->output_width && height == backend->output_height)
    return EnsureChromeTarget(backend, width, window_height - height);
  if (!FlushExternal(backend)) return false;
  SDL_Texture *target = CreateOutputTexture(backend, width, height);
  if (!target) return false;
  /* Resize only when selecting/querying the logical default output. Its old
   * handle is never exported through a portable saved-target state. */
  SDL_Texture *old = backend->output_target;
  if (SDL_GetRenderTarget(backend->renderer) == old &&
      !SDL_SetRenderTarget(backend->renderer, target)) {
    SDL_DestroyTexture(target);
    return false;
  }
  backend->output_target = target;
  backend->output_width = width;
  backend->output_height = height;
  if (old) SDL_DestroyTexture(old);
  return EnsureChromeTarget(backend, width, window_height - height);
}

static bool SetRenderTarget(void *context, ArRenderTexture target) {
  ArSdlRenderBackend *backend = context;
  if (!FlushExternal(backend)) return false;
  if (!ArRenderTexture_IsValid(target) && backend->output_window) {
    if (!EnsureOutputTarget(backend)) return false;
    return SDL_SetRenderTarget(backend->renderer, backend->output_target);
  }
  return SDL_SetRenderTarget(
      backend->renderer, ArSdlRenderBackend_UnwrapTexture(target));
}

static bool UseOutputCoordinates(void *context) {
  ArSdlRenderBackend *backend = context;
  if (!UploadBoundary(backend)) return false;
  return SDL_SetRenderLogicalPresentation(
      backend->renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
}

static bool GetOutputSize(void *context, int *width, int *height) {
  ArSdlRenderBackend *backend = context;
  if (!UploadBoundary(backend)) return false;
  SDL_Texture *target = SDL_GetRenderTarget(backend->renderer);
  if (backend->output_window && target == backend->output_target) {
    if (!EnsureOutputTarget(backend)) return false;
    *width = backend->output_width;
    *height = backend->output_height;
    return true;
  }
  if (!target)
    return SDL_GetRenderOutputSize(backend->renderer, width, height);
  float target_width = 0.0f;
  float target_height = 0.0f;
  if (!SDL_GetTextureSize(target, &target_width, &target_height)) return false;
  *width = (int)target_width;
  *height = (int)target_height;
  return *width > 0 && *height > 0;
}

static bool SetViewport(void *context, const ArRenderRectI *viewport) {
  ArSdlRenderBackend *backend = context;
  if (!UploadBoundary(backend)) return false;
  SDL_Rect converted;
  const SDL_Rect *rect = NULL;
  if (viewport) {
    converted = (SDL_Rect){viewport->x, viewport->y,
                          viewport->w, viewport->h};
    rect = &converted;
  }
  return SDL_SetRenderViewport(backend->renderer, rect);
}

static bool SetClipRect(void *context, const ArRenderRectI *clip) {
  ArSdlRenderBackend *backend = context;
  if (!UploadBoundary(backend)) return false;
  SDL_Rect converted;
  const SDL_Rect *rect = NULL;
  if (clip) {
    converted = (SDL_Rect){clip->x, clip->y, clip->w, clip->h};
    rect = &converted;
  }
  return SDL_SetRenderClipRect(backend->renderer, rect);
}

static bool CaptureRenderTargetState(void *context,
                                     ArRenderTargetState *state) {
  ArSdlRenderBackend *backend = context;
  if (!backend || !backend->renderer || !state) return false;
  if (!UploadBoundary(backend)) return false;
  SDL_Rect viewport;
  if (!SDL_GetRenderViewport(backend->renderer, &viewport)) return false;
  SDL_Texture *target = SDL_GetRenderTarget(backend->renderer);
  *state = (ArRenderTargetState){
    .target = ArSdlRenderBackend_BorrowTexture(
        target == backend->output_target ? NULL : target),
    .viewport = {viewport.x, viewport.y, viewport.w, viewport.h},
    .viewport_set = SDL_RenderViewportSet(backend->renderer),
    .clip_enabled = SDL_RenderClipEnabled(backend->renderer),
    .valid = true,
  };
  if (state->clip_enabled) {
    SDL_Rect clip;
    if (!SDL_GetRenderClipRect(backend->renderer, &clip)) return false;
    state->clip = (ArRenderRectI){clip.x, clip.y, clip.w, clip.h};
  }
  return true;
}

static bool RestoreRenderTargetState(
    void *context, const ArRenderTargetState *state) {
  ArSdlRenderBackend *backend = context;
  if (!backend || !backend->renderer || !state || !state->valid) return false;
  if (!UploadBoundary(backend)) return false;
  const SDL_Rect viewport = {
    state->viewport.x, state->viewport.y,
    state->viewport.w, state->viewport.h,
  };
  const SDL_Rect clip = {
    state->clip.x, state->clip.y, state->clip.w, state->clip.h,
  };
  bool restored = SetRenderTarget(context, state->target);
  restored = SDL_SetRenderViewport(
      backend->renderer, state->viewport_set ? &viewport : NULL) && restored;
  restored = SDL_SetRenderClipRect(
      backend->renderer, state->clip_enabled ? &clip : NULL) && restored;
  return restored;
}

static uint8_t ColorChannel(float value) {
  if (value <= 0.0f) return 0;
  if (value >= 1.0f) return UINT8_MAX;
  return (uint8_t)(value * 255.0f + 0.5f);
}

static bool Clear(void *context, ArRenderColorF color) {
  ArSdlRenderBackend *backend = context;
  if (!FlushExternal(backend)) return false;
  Uint8 old_r = 0, old_g = 0, old_b = 0, old_a = 0;
  if (!SDL_GetRenderDrawColor(
          backend->renderer, &old_r, &old_g, &old_b, &old_a))
    return false;
  const bool cleared = SDL_SetRenderDrawColor(
                           backend->renderer,
                           ColorChannel(color.r), ColorChannel(color.g),
                           ColorChannel(color.b), ColorChannel(color.a)) &&
      SDL_RenderClear(backend->renderer);
  const bool restored = SDL_SetRenderDrawColor(
      backend->renderer, old_r, old_g, old_b, old_a);
  return cleared && restored;
}

typedef struct SavedTextureDrawState {
  SDL_BlendMode blend;
  float tint_r;
  float tint_g;
  float tint_b;
  float tint_a;
  SDL_ScaleMode scale;
  bool blend_saved;
  bool tint_saved;
  bool scale_saved;
} SavedTextureDrawState;

typedef struct SavedTextureAddressState {
  SDL_TextureAddressMode u;
  SDL_TextureAddressMode v;
  bool saved;
} SavedTextureAddressState;

static bool ApplyTextureAddressState(
    SDL_Renderer *renderer, const ArRenderDrawState *state,
    SavedTextureAddressState *saved) {
  if (!(state->flags & kArRenderDrawState_Address)) return true;
  if (!SDL_GetRenderTextureAddressMode(renderer, &saved->u, &saved->v))
    return false;
  const SDL_TextureAddressMode desired_u =
      ToSdlTextureAddressMode(state->address_u);
  const SDL_TextureAddressMode desired_v =
      ToSdlTextureAddressMode(state->address_v);
  if (saved->u == desired_u && saved->v == desired_v) return true;
  saved->saved = true;
  return SDL_SetRenderTextureAddressMode(renderer, desired_u, desired_v);
}

static bool RestoreTextureAddressState(
    SDL_Renderer *renderer, const SavedTextureAddressState *saved) {
  return !saved->saved ||
      SDL_SetRenderTextureAddressMode(renderer, saved->u, saved->v);
}

static bool ApplyTextureDrawState(SDL_Texture *texture,
                                  const ArRenderDrawState *state,
                                  SavedTextureDrawState *saved) {
  if (state->flags & kArRenderDrawState_Tint) {
    if (!SDL_GetTextureColorModFloat(
            texture, &saved->tint_r, &saved->tint_g, &saved->tint_b) ||
        !SDL_GetTextureAlphaModFloat(texture, &saved->tint_a))
      return false;
    if (saved->tint_r != state->tint.r ||
        saved->tint_g != state->tint.g ||
        saved->tint_b != state->tint.b ||
        saved->tint_a != state->tint.a)
      saved->tint_saved = true;
  }
  if (state->flags & kArRenderDrawState_Blend) {
    if (!SDL_GetTextureBlendMode(texture, &saved->blend)) return false;
    if (saved->blend != ToSdlBlendMode(state->blend))
      saved->blend_saved = true;
  }
  const SDL_ScaleMode desired_scale = state->filter == kArRenderFilter_Linear
      ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
  if (state->flags & kArRenderDrawState_Filter) {
    if (!SDL_GetTextureScaleMode(texture, &saved->scale)) return false;
    if (saved->scale != desired_scale) saved->scale_saved = true;
  }

  if (saved->tint_saved &&
      (!SDL_SetTextureColorModFloat(
          texture, state->tint.r, state->tint.g, state->tint.b) ||
       !SDL_SetTextureAlphaModFloat(texture, state->tint.a)))
    return false;
  if (saved->scale_saved && !SDL_SetTextureScaleMode(texture, desired_scale))
    return false;
  if (saved->blend_saved &&
      !SDL_SetTextureBlendMode(texture, ToSdlBlendMode(state->blend)))
    return false;
  return true;
}

static bool RestoreTextureDrawState(SDL_Texture *texture,
                                    const SavedTextureDrawState *saved) {
  bool success = true;
  if (saved->tint_saved) {
    if (!SDL_SetTextureColorModFloat(
            texture, saved->tint_r, saved->tint_g, saved->tint_b))
      success = false;
    if (!SDL_SetTextureAlphaModFloat(texture, saved->tint_a)) success = false;
  }
  if (saved->blend_saved &&
      !SDL_SetTextureBlendMode(texture, saved->blend))
    success = false;
  if (saved->scale_saved && !SDL_SetTextureScaleMode(texture, saved->scale))
    success = false;
  return success;
}

static bool BindSceneResolve(ArSdlRenderBackend *backend, SDL_Texture *texture,
    const SDL_FRect *source, const SDL_FRect *destination, ArRenderSceneResolve mode) {
  if (!backend->gpu_device || !source || !destination ||
      source->w < 1 || source->h < 1 || destination->w <= 0 || destination->h <= 0)
    return false;
  if (!backend->scene_resolve_attempted) {
    static const GpuShaderBlobs blobs = {
      kSceneResolveFragMSL, kSceneResolveFragMSLSize,
      kSceneResolveFragSPV, kSceneResolveFragSPVSize,
      kSceneResolveFragDXIL, kSceneResolveFragDXILSize,
    };
    backend->scene_resolve_attempted = true;
    SDL_GPUShader *shader = ArSdlRenderBackend_GetFragmentShader(
        backend, &blobs, "scene resolve", 1, 1);
    if (shader) {
      const SDL_GPURenderStateCreateInfo info = {.fragment_shader = shader};
      backend->scene_resolve = SDL_CreateGPURenderState(backend->renderer, &info);
    }
    if (!backend->scene_resolve)
      SDL_Log("[render] scene resolve shader unavailable (%s)", SDL_GetError());
  }
  float width, height;
  if (!backend->scene_resolve || !SDL_GetTextureSize(texture, &width, &height))
    return false;
  const struct {
    float uv_min[2], uv_max[2], texel[2], footprint[2];
    int32_t downsample;
    int32_t padding[3];
  } uniforms = {
    .uv_min = {(source->x + .5f) / width, (source->y + .5f) / height},
    .uv_max = {(source->x + source->w - .5f) / width,
               (source->y + source->h - .5f) / height},
    .texel = {1.f / width, 1.f / height},
    .footprint = {source->w / destination->w, source->h / destination->h},
    .downsample = mode == kArRenderSceneResolve_Downsample,
  };
  return SDL_SetGPURenderStateFragmentUniforms(
      backend->scene_resolve, 0, &uniforms, sizeof(uniforms)) &&
      SDL_SetGPURenderState(backend->renderer, backend->scene_resolve);
}

static bool DrawTexture(void *context, ArRenderTexture texture,
                        const ArRenderRectF *source,
                        const ArRenderRectF *destination,
                        const ArRenderDrawState *state) {
  ArSdlRenderBackend *backend = context;
  if (!FlushExternal(backend)) return false;
  SDL_Texture *native_texture = ArSdlRenderBackend_UnwrapTexture(texture);
  SDL_FRect converted_source;
  SDL_FRect converted_destination;
  const SDL_FRect *source_rect = NULL;
  const SDL_FRect *destination_rect = NULL;
  if (source) {
    converted_source = (SDL_FRect){source->x, source->y, source->w, source->h};
    source_rect = &converted_source;
  }
  if (destination) {
    converted_destination = (SDL_FRect){destination->x, destination->y,
                                       destination->w, destination->h};
    destination_rect = &converted_destination;
  }
  if (!state || state->flags == 0)
    return SDL_RenderTexture(
        backend->renderer, native_texture, source_rect, destination_rect);
  SavedTextureAddressState saved_address = {0};
  SavedTextureDrawState saved = {0};
  const bool address_applied = ApplyTextureAddressState(
      backend->renderer, state, &saved_address);
  const bool applied = address_applied &&
      ApplyTextureDrawState(native_texture, state, &saved);
  const bool resolve = applied && (state->flags & kArRenderDrawState_SceneResolve);
  ArRenderTargetBeginResult smaa = kArRenderTargetBegin_Omitted;
  if (resolve && state->scene_resolve == kArRenderSceneResolve_Smaa)
    smaa = ArSdlSmaa_Draw(backend, native_texture, source_rect, destination_rect);
  const bool fallback = applied && smaa == kArRenderTargetBegin_Omitted;
  const ArRenderSceneResolve single_pass = state->scene_resolve == kArRenderSceneResolve_Smaa
      ? kArRenderSceneResolve_Fxaa : state->scene_resolve;
  const bool resolve_bound = fallback && resolve &&
      BindSceneResolve(backend, native_texture, source_rect, destination_rect, single_pass);
  const bool rendered = smaa == kArRenderTargetBegin_Ready ||
                        (fallback && SDL_RenderTexture(backend->renderer, native_texture,
                                                       source_rect, destination_rect));
  const bool resolve_restored = !resolve_bound || SDL_SetGPURenderState(backend->renderer, NULL);
  const bool restored = RestoreTextureDrawState(native_texture, &saved);
  const bool address_restored = RestoreTextureAddressState(
      backend->renderer, &saved_address);
  return rendered && restored && address_restored && resolve_restored;
}

static bool DrawGeometry(void *context, ArRenderTexture texture,
                         const ArRenderVertex2D *vertices, int vertex_count,
                         const int32_t *indices, int index_count,
                         const ArRenderDrawState *state) {
  ArSdlRenderBackend *backend = context;
  if (!FlushExternal(backend)) return false;
  SDL_Texture *native_texture = ArSdlRenderBackend_UnwrapTexture(texture);
  if (!state || state->flags == 0)
    return SDL_RenderGeometry(
        backend->renderer, native_texture, (const SDL_Vertex *)vertices,
        vertex_count, (const int *)indices, index_count);

  /* SDL sources untextured-geometry blending from renderer draw state and
   * textured-geometry blending from the texture. Preserve the appropriate
   * native owner so the portable per-batch contract works for both forms. */
  if (!native_texture) {
    SDL_BlendMode saved_blend = SDL_BLENDMODE_INVALID;
    const bool saved = SDL_GetRenderDrawBlendMode(
        backend->renderer, &saved_blend);
    const SDL_BlendMode desired = ToSdlBlendMode(state->blend);
    const bool changed = saved && saved_blend != desired;
    const bool applied = saved && (!changed || SDL_SetRenderDrawBlendMode(
        backend->renderer, desired));
    const bool rendered = applied && SDL_RenderGeometry(
        backend->renderer, NULL, (const SDL_Vertex *)vertices,
        vertex_count, (const int *)indices, index_count);
    const bool restored = saved && (!changed || SDL_SetRenderDrawBlendMode(
        backend->renderer, saved_blend));
    return rendered && restored;
  }

  SavedTextureAddressState saved_address = {0};
  SavedTextureDrawState saved = {0};
  const bool address_applied = ApplyTextureAddressState(
      backend->renderer, state, &saved_address);
  const bool applied = address_applied &&
      ApplyTextureDrawState(native_texture, state, &saved);
  const bool rendered = applied && SDL_RenderGeometry(
      backend->renderer, native_texture, (const SDL_Vertex *)vertices,
      vertex_count, (const int *)indices, index_count);
  const bool restored = RestoreTextureDrawState(native_texture, &saved);
  const bool address_restored = RestoreTextureAddressState(
      backend->renderer, &saved_address);
  return rendered && restored && address_restored;
}

static void ConfigureMetalDrawables(ArSdlRenderBackend *backend) {
  if (!backend->metal_drawable_policy) return;
  /* This pool is independent of SDL's GPU frames-in-flight limit. Keep the
   * immediate-mode default: only VSync has demonstrated a cadence-safe win.
   * Re-resolve the current view before acquisition to cover layer replacement
   * during fullscreen/resize without retaining an unowned native pointer. */
  const unsigned count = backend->metal_drawable_override ? backend->metal_drawable_override :
      backend->output_present_mode == SDL_GPU_PRESENTMODE_VSYNC ? 2 : 3;
  const unsigned actual = ArSdlMetalDrawable_Configure(backend->output_window, count);
  if (actual != count) {
    if (!backend->metal_drawable_warning)
      SDL_Log("[render] Metal drawable policy unavailable; retaining platform defaults");
    backend->metal_drawable_warning = true;
  } else if (backend->reported_metal_drawables != actual) {
    backend->reported_metal_drawables = actual;
    SDL_Log("[render] Metal drawable pool=%u (%s)", actual,
        backend->metal_drawable_override ? "override" : "automatic");
  }
}

/* Android destroys a window's surface whenever the activity pauses. SDL's
 * Vulkan backend then creates its next surface from a null native window and
 * crashes inside vkCreateAndroidSurfaceKHR. That happens when the window is
 * claimed (a quick relaunch on a Galaxy S22) and when a swapchain image is
 * acquired after the surface was lost (Home during startup's loading screen,
 * reproduced on the emulator every time). SDL_CreateRenderer and the game loop
 * avoid it by pumping events, which blocks while paused
 * (SDL_HINT_ANDROID_BLOCK_ON_PAUSE, left at its default). SDL queues the pause
 * before it drops the surface and resumes only once a new one exists, so a
 * live surface is in place on return, unless the activity was destroyed.
 * Claiming and presenting call this first because the startup loading screen
 * presents without running the game loop. */
static bool WaitForActiveWindowSurface(void) {
#ifdef __ANDROID__
  SDL_PumpEvents();
  if (SDL_PeepEvents(NULL, 0, SDL_PEEKEVENT, SDL_EVENT_TERMINATING, SDL_EVENT_TERMINATING) > 0)
    return SDL_SetError("Android activity was destroyed; its window has no surface");
#endif
  return true;
}

static void ReleasePresentFences(ArSdlRenderBackend *backend) {
  for (unsigned i = 0; i < SDL_arraysize(backend->present_fences); ++i) {
    if (!backend->present_fences[i]) continue;
    SDL_ReleaseGPUFence(backend->gpu_device, backend->present_fences[i]);
    backend->present_fences[i] = NULL;
  }
  backend->next_present_fence = 0;
}

static bool SubmitWindowCommands(ArSdlRenderBackend *backend,
    SDL_GPUCommandBuffer *commands, bool has_drawable) {
  if (!backend->poll_present_fences || !has_drawable)
    return SDL_SubmitGPUCommandBuffer(commands);
  SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
  if (!fence) return false;
  SDL_GPUFence **slot = &backend->present_fences[backend->next_present_fence];
  if (*slot) SDL_ReleaseGPUFence(backend->gpu_device, *slot);
  *slot = fence;
  const unsigned limit = backend->frames_in_flight_applied
      ? backend->applied_frames_in_flight : 2;
  backend->next_present_fence = (backend->next_present_fence + 1) % limit;
  return true;
}

static void BlitWindowImage(ArSdlRenderBackend *backend, ArSdlWindowImage image,
                            SDL_GPUTexture *source) {
  SDL_GPUCommandBuffer *commands = image.commands;
  SDL_GPUTexture *swapchain = image.texture;
  const Uint32 width = image.width, height = image.height;
  SDL_GPUTexture *overlay = backend->window_overlay_drawn && backend->window_overlay
      ? SDL_GetPointerProperty(SDL_GetTextureProperties(backend->window_overlay),
                               SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, NULL) : NULL;
  backend->window_overlay_drawn = false;
  if (swapchain && overlay) {
    float overlay_width = 0.0f, overlay_height = 0.0f;
    SDL_GetTextureSize(backend->window_overlay, &overlay_width, &overlay_height);
    const SDL_GPUBlitInfo overlay_blit = {
      .source = {.texture = overlay, .w = (Uint32)overlay_width, .h = (Uint32)overlay_height},
      .destination = {.texture = swapchain, .w = width, .h = height},
      .load_op = SDL_GPU_LOADOP_DONT_CARE, .filter = SDL_GPU_FILTER_LINEAR,
    };
    SDL_BlitGPUTexture(commands, &overlay_blit);
  } else if (swapchain && source) {
    /* A portrait split stacks the game over the chrome strip; together they
     * cover the whole swapchain image. */
    SDL_GPUTexture *chrome = backend->chrome_target ? SDL_GetPointerProperty(
        SDL_GetTextureProperties(backend->chrome_target),
        SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, NULL) : NULL;
    const Uint32 total = (Uint32)(backend->output_height + backend->chrome_height);
    const Uint32 game_height = chrome && total
        ? (Uint32)((uint64_t)height * (Uint32)backend->output_height / total) : height;
    const SDL_GPUBlitInfo blit = {
      .source = {.texture = source, .w = (Uint32)backend->output_width,
          .h = (Uint32)backend->output_height},
      .destination = {.texture = swapchain, .w = width, .h = game_height},
      .load_op = SDL_GPU_LOADOP_DONT_CARE, .filter = SDL_GPU_FILTER_LINEAR,
    };
    SDL_BlitGPUTexture(commands, &blit);
    if (chrome && game_height < height) {
      const SDL_GPUBlitInfo chrome_blit = {
        .source = {.texture = chrome, .w = (Uint32)backend->output_width,
            .h = (Uint32)backend->chrome_height},
        .destination = {.texture = swapchain, .y = game_height, .w = width,
            .h = height - game_height},
        .load_op = SDL_GPU_LOADOP_LOAD, .filter = SDL_GPU_FILTER_LINEAR,
      };
      SDL_BlitGPUTexture(commands, &chrome_blit);
    }
  } else if (swapchain) {
    const SDL_GPUColorTargetInfo clear_target = {
      .texture = swapchain, .clear_color = {0, 0, 0, 1},
      .load_op = SDL_GPU_LOADOP_CLEAR, .store_op = SDL_GPU_STOREOP_STORE,
    };
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &clear_target, 1, NULL);
    if (pass) SDL_EndGPURenderPass(pass);
  }
}

static SDL_GPUTexture *WindowSourceTexture(ArSdlRenderBackend *backend) {
  if (!backend->output_target) return NULL;
  return SDL_GetPointerProperty(SDL_GetTextureProperties(backend->output_target),
      SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, NULL);
}

static bool PresentWindow(ArSdlRenderBackend *backend) {
  const bool trace = backend->present_trace_enabled;
  if (trace) backend->present_trace = (ArSdlPresentTrace){0};
  const uint64_t started = trace ? SDL_GetTicksNS() : 0;
  ConfigureMetalDrawables(backend);
  if (SDL_GetRenderTarget(backend->renderer) != backend->output_target)
    return SDL_SetError("ordered GPU present requires the default output target");
  /* RenderPresent itself does not propagate its internal flush failure. */
  if (!SDL_FlushRenderer(backend->renderer)) return false;
  if (!SDL_RenderPresent(backend->renderer)) return false;
  const uint64_t flushed = trace ? SDL_GetTicksNS() : 0;
  if (trace) backend->present_trace.flush_ns = flushed - started;
  SDL_GPUTexture *source = WindowSourceTexture(backend);
  if (!source) return SDL_SetError("ordered GPU output target has no native texture");
  ArSdlWindowImage image = backend->pending_window_image;
  backend->pending_window_image = (ArSdlWindowImage){0};
  if (!image.commands) {
    image.commands = SDL_AcquireGPUCommandBuffer(backend->gpu_device);
    if (!image.commands) return false;
    const uint64_t command_acquired = trace ? SDL_GetTicksNS() : 0;
    if (!WaitForActiveWindowSurface() ||
        !SDL_WaitAndAcquireGPUSwapchainTexture(image.commands, backend->output_window,
            &image.texture, &image.width, &image.height)) {
      SDL_CancelGPUCommandBuffer(image.commands);
      return false;
    }
    if (trace) {
      image.command_ns = command_acquired - flushed;
      image.swapchain_ns = SDL_GetTicksNS() - command_acquired;
    }
  }
  const uint64_t acquired = trace ? SDL_GetTicksNS() : 0;
  if (trace) {
    backend->present_trace.command_ns = image.command_ns;
    backend->present_trace.swapchain_ns = image.swapchain_ns;
    backend->present_trace.acquire_ns = image.command_ns + image.swapchain_ns;
  }
  /* Even without a drawable, submission retires the preceding offscreen work
   * in SDL's Vulkan backend. A successful acquire must always be submitted. */
  BlitWindowImage(backend, image, source);
  const uint64_t encoded = trace ? SDL_GetTicksNS() : 0;
  const bool submitted = SubmitWindowCommands(backend, image.commands, image.texture != NULL);
  if (trace) {
    const uint64_t completed = SDL_GetTicksNS();
    backend->present_trace.submit_ns = completed - acquired;
    backend->present_trace.blit_ns = encoded - acquired;
    backend->present_trace.queue_submit_ns = completed - encoded;
  }
  return submitted;
}

static bool Present(void *context) {
  ArSdlRenderBackend *backend = context;
  if (!FlushExternal(backend)) return false;
  if (!backend->output_window) return SDL_RenderPresent(backend->renderer);
  return PresentWindow(backend);
}

static const char *LastError(void *context) {
  (void)context;
  return SDL_GetError();
}

static bool FinishPreparation(void *context);

static void FlushPipelineCache(void *context) {
  (void)context;
#ifdef __ANDROID__
  /* The bundled Android backend snapshots its driver cache on this edge. */
  const char *hint = "AR_ANDROID_VULKAN_PIPELINE_CACHE_FLUSH";
  if (SDL_SetHint(hint, "1")) SDL_ResetHint(hint);
#endif
}

static const ArRenderBackendOps kSdlRenderOps = {
  .struct_size = sizeof(ArRenderBackendOps),
  .create_texture = CreateTexture,
  .destroy_texture = DestroyTexture,
  .update_texture = UpdateTexture,
  .set_render_target = SetRenderTarget,
  .use_output_coordinates = UseOutputCoordinates,
  .get_output_size = GetOutputSize,
  .set_viewport = SetViewport,
  .set_clip_rect = SetClipRect,
  .capture_render_target_state = CaptureRenderTargetState,
  .restore_render_target_state = RestoreRenderTargetState,
  .clear = Clear,
  .draw_texture = DrawTexture,
  .draw_geometry = DrawGeometry,
  .present = Present,
  .last_error = LastError,
  .finish_preparation = FinishPreparation,
  .flush_pipeline_cache = FlushPipelineCache,
  .begin_texture_uploads = BeginTextureUploads,
  .end_texture_uploads = EndTextureUploads,
  .transfer_texture_regions = TransferTextureRegions,
};

void ArSdlRenderBackend_EnablePresentTrace(const ArRenderDevice *device, bool enabled) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return;
  ArSdlRenderBackend *backend = device->context;
  backend->present_trace_enabled = enabled;
  backend->present_trace = (ArSdlPresentTrace){0};
}

ArSdlPresentTrace ArSdlRenderBackend_LastPresentTrace(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context)
    return (ArSdlPresentTrace){0};
  return ((const ArSdlRenderBackend *)device->context)->present_trace;
}

void ArSdlRenderBackend_EnablePresentFencePolling(const ArRenderDevice *device, bool enabled) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return;
  ArSdlRenderBackend *backend = device->context;
  enabled = enabled && backend->output_window;
  if (backend->poll_present_fences == enabled) return;
  if (!enabled) ReleasePresentFences(backend);
  backend->poll_present_fences = enabled;
}

bool ArSdlRenderBackend_PresentFenceReady(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return true;
  const ArSdlRenderBackend *backend = device->context;
  SDL_GPUFence *fence = backend->present_fences[backend->next_present_fence];
  return !fence || SDL_QueryGPUFence(backend->gpu_device, fence);
}

bool ArSdlRenderBackend_SupportsNonblockingAcquire(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return false;
  const ArSdlRenderBackend *backend = device->context;
  return backend->output_window && SDL_GetBooleanProperty(
      SDL_GetWindowProperties(backend->output_window),
      "actraiser.vulkan.nonblocking_acquire.v1", false);
}

bool ArSdlRenderBackend_TryAcquireWindowImage(const ArRenderDevice *device, bool *ready) {
  *ready = false;
  if (!ArSdlRenderBackend_SupportsNonblockingAcquire(device))
    return SDL_SetError("true nonblocking Vulkan acquire is unavailable");
  ArSdlRenderBackend *backend = device->context;
  SDL_assert(!backend->pending_window_image.commands);
  const bool trace = backend->present_trace_enabled;
  const uint64_t start = trace ? SDL_GetTicksNS() : 0;
  ArSdlWindowImage image = {.commands = SDL_AcquireGPUCommandBuffer(backend->gpu_device)};
  if (!image.commands) return false;
  const uint64_t command_acquired = trace ? SDL_GetTicksNS() : 0;
  const bool acquired = SDL_AcquireGPUSwapchainTexture(image.commands, backend->output_window,
      &image.texture, &image.width, &image.height);
  if (!acquired || !image.texture) {
    /* No image or offscreen work has been recorded on this buffer. */
    return SDL_CancelGPUCommandBuffer(image.commands) && acquired;
  }
  if (trace) {
    image.command_ns = command_acquired - start;
    image.swapchain_ns = SDL_GetTicksNS() - command_acquired;
  }
  backend->pending_window_image = image;
  *ready = true;
  return true;
}

bool ArSdlRenderBackend_FinishUnusedWindowImage(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return false;
  ArSdlRenderBackend *backend = device->context;
  const ArSdlWindowImage image = backend->pending_window_image;
  if (!image.commands) return false;
  backend->pending_window_image = (ArSdlWindowImage){0};
  /* SDL requires submission once it has handed out an image. Use the retained
   * output if the ordinary draw bailed out before consuming the image. */
  BlitWindowImage(backend, image, WindowSourceTexture(backend));
  if (!SubmitWindowCommands(backend, image.commands, true))
    SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Couldn't retire a reserved Vulkan image: %s",
                 SDL_GetError());
  return true;
}

SDL_Renderer *ArSdlRenderBackend_Renderer(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context)
    return NULL;
  return ((ArSdlRenderBackend *)device->context)->renderer;
}

SDL_GPUDevice *ArSdlRenderBackend_GpuDevice(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context)
    return NULL;
  return ((const ArSdlRenderBackend *)device->context)->gpu_device;
}

bool ArSdlRenderBackend_SubmitPending(const ArRenderDevice *device) {
  return ArSdlRenderBackend_Renderer(device) && SubmitPendingSdl(device->context);
}

void ArSdlRenderBackend_ResetTextureTransfers(const ArRenderDevice *device) {
  if (ArSdlRenderBackend_Renderer(device)) ReleaseRegionStaging(device->context);
}

bool ArSdlRenderBackend_CertifyExternalSdlIdle(const ArRenderDevice *device, void *userdata) {
  if (!ArSdlRenderBackend_Renderer(device)) return false;
  ArSdlRenderBackend *backend = device->context;
  if (!backend->output_window || !backend->external_flushing ||
      !backend->external_flush || backend->external_userdata != userdata) return false;
  backend->external_sdl_idle = true;
  return true;
}

bool ArSdlRenderBackend_SetExternalFlush(ArRenderDevice *device,
    bool (*flush)(void *), void *userdata) {
  if (!ArSdlRenderBackend_Renderer(device)) return false;
  ArSdlRenderBackend *backend = device->context;
  if (backend->external_flushing ||
      (backend->external_flush && backend->external_userdata != userdata))
    return SDL_SetError("external GPU batch already owned");
  const bool ok = FlushExternal(backend);
  if (ok || !flush) {
    backend->external_flush = flush;
    backend->external_userdata = flush ? userdata : NULL;
  }
  return ok;
}

bool ArSdlRenderBackend_WindowOutputSize(const ArRenderDevice *device,
    int *width, int *height) {
  SDL_Renderer *renderer = ArSdlRenderBackend_Renderer(device);
  if (!renderer || !width || !height) return false;
  const ArSdlRenderBackend *backend = device->context;
  if (!backend->output_window) return SDL_GetRenderOutputSize(renderer, width, height);
  if (!SDL_GetWindowSizeInPixels(backend->output_window, width, height)) return false;
  *height = GameOutputHeight(backend, *width, *height);
  return true;
}

void ArSdlRenderBackend_SetPortraitSplit(ArRenderDevice *device, bool enabled) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return;
  ArSdlRenderBackend *backend = device->context;
  backend->portrait_split = enabled;
}

bool ArSdlRenderBackend_ChromeRect(const ArRenderDevice *device, ArRenderRectI *rect) {
  if (!device || device->ops != &kSdlRenderOps || !device->context || !rect) return false;
  const ArSdlRenderBackend *backend = device->context;
  if (!backend->output_window || !backend->portrait_split) return false;
  int width = 0, height = 0;
  if (!SDL_GetWindowSizeInPixels(backend->output_window, &width, &height)) return false;
  const int game_height = GameOutputHeight(backend, width, height);
  if (game_height >= height) return false;
  *rect = (ArRenderRectI){0, game_height, width, height - game_height};
  return true;
}

bool ArSdlRenderBackend_BeginChrome(ArRenderDevice *device, ArRenderExtentI *size) {
  if (!device || device->ops != &kSdlRenderOps || !device->context || !size) return false;
  ArSdlRenderBackend *backend = device->context;
  if (!backend->output_window || backend->chrome_parent || !FlushExternal(backend) ||
      !EnsureOutputTarget(backend) || !backend->chrome_target)
    return false;
  SDL_Texture *parent = SDL_GetRenderTarget(backend->renderer);
  if (!SDL_SetRenderTarget(backend->renderer, backend->chrome_target) ||
      !SDL_SetRenderLogicalPresentation(backend->renderer, 0, 0,
          SDL_LOGICAL_PRESENTATION_DISABLED) ||
      !SDL_SetRenderViewport(backend->renderer, NULL) ||
      !SDL_SetRenderClipRect(backend->renderer, NULL) ||
      !SDL_SetRenderDrawColor(backend->renderer, 0, 0, 0, 255) ||
      !SDL_RenderClear(backend->renderer)) {
    (void)SDL_SetRenderTarget(backend->renderer, parent);
    return false;
  }
  backend->chrome_parent = parent ? parent : backend->output_target;
  *size = (ArRenderExtentI){backend->output_width, backend->chrome_height};
  return true;
}

bool ArSdlRenderBackend_EndChrome(ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return false;
  ArSdlRenderBackend *backend = device->context;
  SDL_Texture *parent = backend->chrome_parent;
  backend->chrome_parent = NULL;
  return parent && FlushExternal(backend) && SDL_SetRenderTarget(backend->renderer, parent);
}

bool ArSdlRenderBackend_BeginWindowOverlay(ArRenderDevice *device, ArRenderExtentI *size) {
  if (!device || device->ops != &kSdlRenderOps || !device->context || !size) return false;
  ArSdlRenderBackend *backend = device->context;
  int width = 0, height = 0;
  if (!backend->output_window || backend->window_overlay_parent || backend->chrome_parent ||
      !FlushExternal(backend) || !EnsureOutputTarget(backend) ||
      !SDL_GetWindowSizeInPixels(backend->output_window, &width, &height) ||
      width <= 0 || height <= 0)
    return false;
  float current_width = 0.0f, current_height = 0.0f;
  if (!backend->window_overlay ||
      !SDL_GetTextureSize(backend->window_overlay, &current_width, &current_height) ||
      (int)current_width != width || (int)current_height != height) {
    SDL_Texture *layer = CreateOutputTexture(backend, width, height);
    if (!layer) return false;
    if (backend->window_overlay) SDL_DestroyTexture(backend->window_overlay);
    backend->window_overlay = layer;
  }
  SDL_Texture *parent = SDL_GetRenderTarget(backend->renderer);
  if (!SDL_SetRenderTarget(backend->renderer, backend->window_overlay) ||
      !SDL_SetRenderLogicalPresentation(backend->renderer, 0, 0,
          SDL_LOGICAL_PRESENTATION_DISABLED) ||
      !SDL_SetRenderViewport(backend->renderer, NULL) ||
      !SDL_SetRenderClipRect(backend->renderer, NULL) ||
      !SDL_SetRenderDrawColor(backend->renderer, 0, 0, 0, 255) ||
      !SDL_RenderClear(backend->renderer)) {
    (void)SDL_SetRenderTarget(backend->renderer, parent);
    return false;
  }
  backend->window_overlay_parent = parent ? parent : backend->output_target;
  *size = (ArRenderExtentI){width, height};
  return true;
}

bool ArSdlRenderBackend_EndWindowOverlay(ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return false;
  ArSdlRenderBackend *backend = device->context;
  SDL_Texture *parent = backend->window_overlay_parent;
  backend->window_overlay_parent = NULL;
  if (!parent) return false;
  backend->window_overlay_drawn = true;
  return FlushExternal(backend) && SDL_SetRenderTarget(backend->renderer, parent);
}

SDL_GPUShader *ArSdlRenderBackend_FragmentShader(ArRenderDevice *device,
    const GpuShaderBlobs *blobs, const char *label,
    Uint32 samplers, Uint32 uniform_buffers) {
  if (!device || device->ops != &kSdlRenderOps || !device->context || !blobs)
    return NULL;
  return ArSdlRenderBackend_GetFragmentShader(device->context, blobs, label, samplers,
                                              uniform_buffers);
}

SDL_GPUShader *ArSdlRenderBackend_GetFragmentShader(ArSdlRenderBackend *backend,
    const GpuShaderBlobs *blobs, const char *label,
    Uint32 samplers, Uint32 uniform_buffers) {
  if (!backend->gpu_device) return NULL;
  for (ArSdlFragmentShaderEntry *entry = backend->fragment_shaders; entry; entry = entry->next)
    if (entry->blobs == blobs && entry->samplers == samplers &&
        entry->uniform_buffers == uniform_buffers) return entry->shader;
  ArSdlFragmentShaderEntry *entry = calloc(1, sizeof(*entry));
  if (!entry) { SDL_OutOfMemory(); return NULL; }
  entry->shader = GpuShaderBlob_CreateFragment(backend->gpu_device, blobs, label,
      samplers, uniform_buffers);
  if (!entry->shader) { free(entry); return NULL; }
  entry->blobs = blobs;
  entry->samplers = samplers;
  entry->uniform_buffers = uniform_buffers;
  entry->next = backend->fragment_shaders;
  backend->fragment_shaders = entry;
  return entry->shader;
}

static bool FinishPreparation(void *context) {
  ArSdlRenderBackend *backend = context;
  if (!FlushExternal(backend)) return false;
  SDL_Renderer *renderer = backend->renderer;
  if (!backend->gpu_device) return SDL_FlushRenderer(renderer);
  /* This adapter always provides scoped render targets (also advertised by
   * Bind). Reuse the portable save/restore helpers for the scratch draws. */
  ArRenderDevice device = {.ops = &kSdlRenderOps,
                           .context = backend,
                           .capabilities = {.flags = kArRenderCapability_RenderTargets |
                                                     kArRenderCapability_ScopedRenderTargets}};
  const Uint64 started = SDL_GetTicksNS();
  const SDL_PixelFormat sources[] = {SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_XRGB8888};
  const SDL_PixelFormat targets[] = {SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_ABGR8888};
  const ArRenderVertex2D vertices[] = {
    {{0,0}, {1,1,1,1}, {0,0}}, {{8,0}, {1,1,1,1}, {1,0}}, {{0,8}, {1,1,1,1}, {0,1}},
  };
  const int32_t indices[] = {0,1,2};
  const uint32_t white = UINT32_C(0xffffffff);
  SDL_Texture *sample[2] = {NULL, NULL};
  bool ok = SDL_SetGPURenderState(renderer, NULL);
  for (unsigned i = 0; ok && i < 2; ++i) {
    sample[i] = SDL_CreateTexture(renderer, sources[i], SDL_TEXTUREACCESS_STATIC, 1, 1);
    ok = sample[i] && SDL_UpdateTexture(sample[i], NULL, &white, sizeof(white));
  }
  for (unsigned f = 0; ok && f < 2; ++f) {
    SDL_Texture *target = SDL_CreateTexture(renderer, targets[f], SDL_TEXTUREACCESS_TARGET, 8, 8);
    ArRenderTargetState saved = {0};
    ArRenderTargetBeginResult begin = target ? ArRenderDevice_BeginTarget(
        &device, ArSdlRenderBackend_BorrowTexture(target), &saved) : kArRenderTargetBegin_Omitted;
    ok = begin == kArRenderTargetBegin_Ready &&
         ArRenderDevice_Clear(&device, (ArRenderColorF){0, 0, 0, 0});
    /* Both RGB and RGBA sampling, plus untextured triangle geometry. The
     * portable line/rectangle helpers also use triangles, not native lines. */
    for (int blend = kArRenderBlendMode_Opaque; ok && blend <= kArRenderBlendMode_Multiply;
         ++blend) {
      const ArRenderDrawState state = {.flags = kArRenderDrawState_Blend,
                                       .blend = (ArRenderBlendMode)blend};
      for (unsigned s = 0; ok && s < 3; ++s)
        ok = ArRenderDevice_DrawGeometryWithState(
            &device, ArSdlRenderBackend_BorrowTexture(s < 2 ? sample[s] : NULL), vertices, 3,
            indices, 3, &state);
    }
    if (ok && SDL_SetTextureBlendMode(sample[0], SDL_BLENDMODE_NONE) &&
        SDL_SetTextureScaleMode(sample[0], SDL_SCALEMODE_LINEAR)) {
      // Compile all three passes with scratch targets before a player enables SMAA.
      const SDL_FRect rect = {0, 0, 1, 1};
      ok = ArSdlSmaa_Draw(backend, sample[0], &rect, &rect) != kArRenderTargetBegin_StateLost;
    }
    if (ok) ok = ArSdlRenderBackend_SubmitPending(&device);
    /* GPU blits have their own SDL-owned pipeline cache, separate from the
     * 2D renderer. Warm both supported output formats without showing scratch
     * pixels or relying on a visible swapchain image during startup. */
    if (ok) {
      SDL_GPUTexture *source = SDL_GetPointerProperty(SDL_GetTextureProperties(sample[0]),
          SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, NULL);
      SDL_GPUTexture *destination = SDL_GetPointerProperty(SDL_GetTextureProperties(target),
          SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, NULL);
      SDL_GPUCommandBuffer *commands =
          source && destination ? SDL_AcquireGPUCommandBuffer(backend->gpu_device) : NULL;
      ok = commands != NULL;
      if (ok) {
        const SDL_GPUBlitInfo blit = {
          .source = {.texture=source, .w=1, .h=1},
          .destination = {.texture=destination, .w=8, .h=8},
          .load_op=SDL_GPU_LOADOP_DONT_CARE, .filter=SDL_GPU_FILTER_LINEAR,
        };
        SDL_BlitGPUTexture(commands, &blit);
        ok = SDL_SubmitGPUCommandBuffer(commands);
      }
    }
    if (begin == kArRenderTargetBegin_Ready && !ArRenderDevice_EndTarget(&device, &saved))
      ok = false;
    SDL_DestroyTexture(target);
  }
  for (unsigned i = 0; i < 2; ++i) SDL_DestroyTexture(sample[i]);
  if (ok) ok = ArSdlRenderBackend_SubmitPending(&device) && SDL_WaitForGPUIdle(backend->gpu_device);
  GpuCompileLog_Record("SDL built-in drawing and blits", "preparation", SDL_GetTicksNS() - started,
                       ok);
  if (!ok) SDL_Log("[graphics-prepare] built-in pipeline preparation failed: %s", SDL_GetError());
  return ok;
}

bool ArSdlRenderBackend_Bind(ArRenderDevice *device,
                             ArSdlRenderBackend *backend,
                             SDL_Renderer *renderer) {
  if (!device || !backend || !renderer) return false;
  if (ArRenderDevice_IsReady(device)) {
    SDL_SetError("render device already has a backend");
    return false;
  }
  memset(backend, 0, sizeof(*backend));
  backend->renderer = renderer;

  SDL_PropertiesID properties = SDL_GetRendererProperties(renderer);
  Sint64 maximum_texture_size = properties
      ? SDL_GetNumberProperty(
            properties, SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, 0)
      : 0;
  if (maximum_texture_size < 0 || maximum_texture_size > INT_MAX)
    maximum_texture_size = 0;
  ArRenderCapabilities capabilities = {
    .flags = kArRenderCapability_StreamingTextures |
             kArRenderCapability_RenderTargets |
             kArRenderCapability_ScopedRenderTargets |
             kArRenderCapability_Geometry |
             kArRenderCapability_BlendAdd |
             kArRenderCapability_BlendModulate |
             kArRenderCapability_BlendMultiply,
    .maximum_texture_width = (int)maximum_texture_size,
    .maximum_texture_height = (int)maximum_texture_size,
    .maximum_render_target_width = (int)maximum_texture_size,
    .maximum_render_target_height = (int)maximum_texture_size,
  };
  if (properties && SDL_GetBooleanProperty(
          properties, SDL_PROP_RENDERER_TEXTURE_WRAPPING_BOOLEAN, false))
    capabilities.flags |= kArRenderCapability_TextureWrap;

  SDL_GPUDevice *gpu = properties ? SDL_GetPointerProperty(
      properties, SDL_PROP_RENDERER_GPU_DEVICE_POINTER, NULL) : NULL;
  backend->gpu_device = gpu;
  if (gpu) {
    const SDL_PropertiesID gpu_properties = SDL_GetGPUDeviceProperties(gpu);
    SDL_Log(
        "[graphics-capabilities] backend=%s device=%s driver=%s version=%s shader-formats=$%x",
        SDL_GetGPUDeviceDriver(gpu),
        SDL_GetStringProperty(gpu_properties, SDL_PROP_GPU_DEVICE_NAME_STRING, "unreported"),
        SDL_GetStringProperty(gpu_properties, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, "unreported"),
        SDL_GetStringProperty(gpu_properties, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING,
                              "unreported"),
        (unsigned)SDL_GetGPUShaderFormats(gpu));
    capabilities.flags |= kArRenderCapability_CustomShaders;
    if (SDL_GPUTextureSupportsFormat(
            gpu, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
      capabilities.flags |= kArRenderCapability_Depth;
  }
  return ArRenderDevice_Init(
      device, &kSdlRenderOps, backend, capabilities);
}

static SDL_GPUDevice *CreateOutputGpuDevice(SDL_Window *window,
                                            const char *gpu_driver) {
  /* Match the SDL GPU renderer's compatibility baseline. Taking ownership of
   * submission must not silently require unused clip-distance, anisotropic
   * sampling or indirect-draw features on lower-end Vulkan/D3D12 devices.
   * Hardware frustum clipping does not require shader clip-distance outputs. */
  SDL_PropertiesID props = SDL_CreateProperties();
  if (!props) return NULL;
  bool configured =
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN,
                             SDL_GetHintBoolean(SDL_HINT_RENDER_GPU_DEBUG, false)) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN,
                             SDL_GetHintBoolean(SDL_HINT_RENDER_GPU_LOW_POWER, false)) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true) &&
      SDL_SetBooleanProperty(
          props, SDL_PROP_GPU_DEVICE_CREATE_D3D12_ALLOW_FEWER_RESOURCE_SLOTS_BOOLEAN, true) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN,
                             false) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN,
                             false) &&
      SDL_SetBooleanProperty(
          props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, false) &&
      SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_METAL_ALLOW_MACFAMILY1_BOOLEAN,
                             false);
  if (!gpu_driver && (SDL_GetWindowFlags(window) & SDL_WINDOW_VULKAN))
    gpu_driver = "vulkan";
  /* The SDL_GPU_DRIVER hint still outranks this property inside SDL. */
  if (configured && gpu_driver)
    configured = SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, gpu_driver);
  SDL_GPUDevice *gpu = configured ? SDL_CreateGPUDeviceWithProperties(props) : NULL;
  SDL_DestroyProperties(props);
  return gpu;
}

bool ArSdlRenderBackend_HasGpuDriver(const char *name) {
  if (!name) return false;
  const int count = SDL_GetNumGPUDrivers();
  for (int i = 0; i < count; ++i) {
    const char *driver = SDL_GetGPUDriver(i);
    if (driver && !SDL_strcasecmp(driver, name)) return true;
  }
  return false;
}

static bool CreateForWindowWithDriver(ArRenderDevice *device,
                                      SDL_Window *window,
                                      const char *gpu_driver) {
  ArSdlRenderBackend *backend = calloc(1, sizeof(*backend));
  if (!backend) {
    SDL_SetError("out of memory creating SDL render backend");
    return false;
  }

  const char *ordered = getenv("AR_SDL_GPU_ORDERED");
  if (!ordered || strcmp(ordered, "0") != 0) {
    SDL_GPUDevice *gpu = CreateOutputGpuDevice(window, gpu_driver);
    if (!gpu) { free(backend); return false; }
    /* After device creation, the slow part, so the surface is checked last. */
    if (!WaitForActiveWindowSurface() || !SDL_ClaimWindowForGPUDevice(gpu, window)) {
      SDL_DestroyGPUDevice(gpu);
      free(backend);
      return false;
    }
    if (!SDL_SetGPUSwapchainParameters(gpu, window,
            SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_PRESENTMODE_VSYNC)) {
      SDL_ReleaseWindowFromGPUDevice(gpu, window);
      SDL_DestroyGPUDevice(gpu);
      free(backend);
      return false;
    }
    SDL_Renderer *renderer = SDL_CreateGPURenderer(gpu, NULL);
    if (!renderer || !ArSdlRenderBackend_Bind(device, backend, renderer)) {
      if (renderer) SDL_DestroyRenderer(renderer);
      SDL_ReleaseWindowFromGPUDevice(gpu, window);
      SDL_DestroyGPUDevice(gpu);
      free(backend);
      return false;
    }
    backend->output_window = window;
    device->capabilities.flags |= kArRenderCapability_TextureRegionTransfer;
    backend->reuse_texture_uploads = SDL_GetHintBoolean("AR_SDL_GPU_UPLOAD_REUSE",
        !strcmp(SDL_GetGPUDeviceDriver(gpu), "direct3d12") ||
        !strcmp(SDL_GetGPUDeviceDriver(gpu), "vulkan"));
    backend->output_present_mode = SDL_GPU_PRESENTMODE_VSYNC;
    backend->metal_drawable_policy = !strcmp(SDL_GetGPUDeviceDriver(gpu), "metal");
    if (backend->metal_drawable_policy) {
      const char *count = getenv("AR_METAL_DRAWABLE_COUNT");
      if (count && (!strcmp(count, "2") || !strcmp(count, "3")))
        backend->metal_drawable_override = (unsigned)(count[0] - '0');
      else if (count && *count && strcmp(count, "auto"))
        SDL_Log("[render] invalid AR_METAL_DRAWABLE_COUNT; using automatic policy");
      ConfigureMetalDrawables(backend);
    }
    backend->owns_renderer = backend->owns_context = backend->owns_gpu_device = true;
    if (!EnsureOutputTarget(backend) || !SetRenderTarget(backend, ArRenderTexture_Invalid())) {
      ArSdlRenderBackend_Destroy(device);
      return false;
    }
    SDL_Log("[render] ordered GPU interop enabled (offscreen SDL + one swapchain present)");
    return true;
  }

  SDL_PropertiesID properties = SDL_CreateProperties();
  if (!properties) {
    free(backend);
    return false;
  }
  bool configured =
      SDL_SetStringProperty(properties,
          SDL_PROP_RENDERER_CREATE_NAME_STRING, SDL_GPU_RENDERER) &&
      SDL_SetPointerProperty(properties,
          SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, window) &&
      SDL_SetBooleanProperty(properties,
          SDL_PROP_RENDERER_CREATE_GPU_SHADERS_SPIRV_BOOLEAN, true) &&
      SDL_SetBooleanProperty(properties,
          SDL_PROP_RENDERER_CREATE_GPU_SHADERS_DXIL_BOOLEAN, true) &&
      SDL_SetBooleanProperty(properties,
          SDL_PROP_RENDERER_CREATE_GPU_SHADERS_MSL_BOOLEAN, true);
  /* SDL's GPU renderer forwards its creation properties to the device. */
  if (configured && gpu_driver)
    configured = SDL_SetStringProperty(properties,
        SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, gpu_driver);
  SDL_Renderer *renderer =
      configured ? SDL_CreateRendererWithProperties(properties) : NULL;
  SDL_DestroyProperties(properties);
  if (!renderer) {
    free(backend);
    return false;
  }

  if (!ArSdlRenderBackend_Bind(device, backend, renderer)) {
    SDL_DestroyRenderer(renderer);
    free(backend);
    return false;
  }
  backend->owns_renderer = true;
  backend->owns_context = true;
  return true;
}

bool ArSdlRenderBackend_CreateForWindow(ArRenderDevice *device,
                                        SDL_Window *window,
                                        const char *gpu_driver) {
  if (!device || !window) {
    SDL_SetError("invalid SDL render backend creation request");
    return false;
  }
  if (ArRenderDevice_IsReady(device)) {
    SDL_SetError("render device already has a backend");
    return false;
  }
  if (CreateForWindowWithDriver(device, window, gpu_driver)) return true;
  if (!gpu_driver) return false;
  /* A chosen API that cannot start must not make the game unlaunchable, which
   * would also put the menu that undoes the choice out of reach. SDL's own
   * order is a complete renderer; the capability log names what it picked. */
  SDL_Log("[render] %s graphics API unavailable (%s); using automatic selection",
          gpu_driver, SDL_GetError());
  return CreateForWindowWithDriver(device, window, NULL);
}

const char *ArSdlRenderBackend_GpuDriver(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return NULL;
  const ArSdlRenderBackend *backend = device->context;
  return backend->gpu_device ? SDL_GetGPUDeviceDriver(backend->gpu_device) : NULL;
}

const char *ArSdlRenderBackend_GpuName(const ArRenderDevice *device) {
  if (!device || device->ops != &kSdlRenderOps || !device->context) return NULL;
  const ArSdlRenderBackend *backend = device->context;
  return backend->gpu_device ? SDL_GetStringProperty(
      SDL_GetGPUDeviceProperties(backend->gpu_device),
      SDL_PROP_GPU_DEVICE_NAME_STRING, NULL) : NULL;
}

void ArSdlRenderBackend_Destroy(ArRenderDevice *device) {
  if (!device) return;
  if (device->ops != &kSdlRenderOps || !device->context) {
    if (ArRenderDevice_IsReady(device))
      SDL_SetError("render device is not owned by the SDL backend");
    return;
  }
  ArSdlRenderBackend *backend = device->context;
  (void)CancelTextureUploads(backend);
  backend->upload_open = backend->upload_failed = false;
  (void)FlushExternal(backend);
  backend->external_flush = NULL;
  backend->external_userdata = NULL;
  (void)ArSdlRenderBackend_FinishUnusedWindowImage(device);
  SDL_Renderer *renderer = backend->renderer;
  const bool owns_renderer = backend->owns_renderer;
  const bool owns_context = backend->owns_context;
  SDL_GPUDevice *gpu = backend->owns_gpu_device ? backend->gpu_device : NULL;
  SDL_Window *window = backend->output_window;
  if (backend->output_target) SDL_DestroyTexture(backend->output_target);
  if (backend->chrome_target) SDL_DestroyTexture(backend->chrome_target);
  if (backend->window_overlay) SDL_DestroyTexture(backend->window_overlay);
  if (backend->scene_resolve) SDL_DestroyGPURenderState(backend->scene_resolve);
  ReleasePresentFences(backend);
  ReleaseRegionStaging(backend);
  ArSdlSmaa_Reset(backend);
  /* No more draw states may be used after backend teardown. */
  while (backend->fragment_shaders) {
    ArSdlFragmentShaderEntry *entry = backend->fragment_shaders;
    backend->fragment_shaders = entry->next;
    SDL_ReleaseGPUShader(backend->gpu_device, entry->shader);
    free(entry);
  }
  ArRenderDevice_Reset(device);
  memset(backend, 0, sizeof(*backend));
  if (owns_renderer) SDL_DestroyRenderer(renderer);
  if (gpu) {
    SDL_ReleaseWindowFromGPUDevice(gpu, window);
    SDL_DestroyGPUDevice(gpu);
  }
  if (owns_context) free(backend);
}

bool ArSdlRenderBackend_SetVSync(ArRenderDevice *device, int requested,
                                 bool *active) {
  SDL_Renderer *renderer = ArSdlRenderBackend_Renderer(device);
  if (active) *active = false;
  if (!renderer) {
    SDL_SetError("SDL render backend is not ready");
    return false;
  }
  ArSdlRenderBackend *backend = device->context;
  if (backend->output_window) {
    if (requested != 0 && requested != 1)
      return SDL_SetError("ordered GPU output supports vsync 0 or 1");
    SDL_GPUPresentMode mode = requested ? SDL_GPU_PRESENTMODE_VSYNC : SDL_GPU_PRESENTMODE_IMMEDIATE;
    if (!requested &&
        !SDL_WindowSupportsGPUPresentMode(backend->gpu_device, backend->output_window, mode))
      mode = SDL_GPU_PRESENTMODE_MAILBOX;
    const bool applied = SDL_SetGPUSwapchainParameters(backend->gpu_device, backend->output_window,
        SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode);
    if (applied) {
      ReleasePresentFences(backend);
      backend->output_present_mode = mode;
      ConfigureMetalDrawables(backend);
    }
    if (active) *active = backend->output_present_mode == SDL_GPU_PRESENTMODE_VSYNC;
    return applied;
  }
  const bool applied = SDL_SetRenderVSync(renderer, requested);
  int actual = 0;
  const bool queried = SDL_GetRenderVSync(renderer, &actual);
  if (active) *active = queried && actual != 0;
  return applied && queried;
}

bool ArSdlRenderBackend_SetAllowedFramesInFlight(ArRenderDevice *device,
                                                 uint32_t requested,
                                                 bool *changed) {
  if (changed) *changed = false;
  if (!device || device->ops != &kSdlRenderOps || !device->context) {
    SDL_SetError("SDL render backend is not ready");
    return false;
  }
  ArSdlRenderBackend *backend = device->context;
  if (!backend->gpu_device) {
    SDL_SetError("SDL GPU renderer did not expose its device");
    return false;
  }
  if (backend->frames_in_flight_applied &&
      backend->applied_frames_in_flight == requested)
    return true;
  if (!SDL_SetGPUAllowedFramesInFlight(backend->gpu_device, requested))
    return false;
  ReleasePresentFences(backend);
  backend->applied_frames_in_flight = requested;
  backend->frames_in_flight_applied = true;
  if (changed) *changed = true;
  return true;
}
