#include "render/crt_post.h"
#include "app/runtime_log.h"
#include "gpu_render_preparation.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "constants.h"
#include "gpu_shader_blob.h"
#include "platform/sdl/render_sdl_internal.h"
#include "app/session_fatal.h"
#include "render/presentation_layout.h"
#include "shaders/crt_frag.h"
#include "shaders/crt_upscale_frag.h"

/* Mirrors src/shaders/crt.frag.glsl field-for-field. All scalars on purpose:
 * packing a pair into a vec2 would shift every later GLSL member without a
 * compile error on either side. */
typedef struct CrtUniforms {
  float output_w, output_h;
  float image_x, image_y, image_w, image_h;
  float scan_lines;
  float scan_columns;
  float curvature;
  float scanline_depth;
  float mask_strength;
  float aberration;
  float bandwidth;
  float vignette;
  float brightness;
} CrtUniforms;

static const GpuShaderBlobs kCrtBlobs = {
  kCrtFragMSL, kCrtFragMSLSize, kCrtFragSPV, kCrtFragSPVSize,
  kCrtFragDXIL, kCrtFragDXILSize,
};
static const GpuShaderBlobs kCrtUpscaleBlobs = {
  kCrtUpscaleFragMSL, kCrtUpscaleFragMSLSize, kCrtUpscaleFragSPV, kCrtUpscaleFragSPVSize,
  kCrtUpscaleFragDXIL, kCrtUpscaleFragDXILSize,
};

/* AR_CRT_PASSTHROUGH is a byte-identity plumbing hook: it exercises the scene
 * target and resolve while deliberately bypassing the shader. Player policy
 * and all authored effect values arrive through CrtPostConfig. */
typedef enum CrtMode {
  kCrtMode_Off,
  kCrtMode_Passthrough,
  kCrtMode_Full,
} CrtMode;

static bool s_passthrough_checked;
static bool s_passthrough;
static bool s_engaged;
static CrtMode s_engaged_mode;
static CrtPostConfig s_engaged_config;
static SDL_Renderer *s_renderer;
static SDL_Texture *s_scene;
static SDL_Texture *s_processed;
static int s_scene_w, s_scene_h;
static int s_output_w, s_output_h;
static SDL_GPURenderState *s_state;
static bool s_shader_attempted;
static SDL_GPURenderState *s_upscale_state;
static bool s_upscale_attempted;

static const char *CrtSdlErrorOr(const char *fallback) {
  const char *error = SDL_GetError();
  return error && error[0] ? error : fallback;
}

static CrtMode Mode(const CrtPostConfig *config) {
  if (!s_passthrough_checked) {
    s_passthrough_checked = true;
    const char *value = getenv("AR_CRT_PASSTHROUGH");
    s_passthrough = value && value[0] && value[0] != '0';
    if (s_passthrough)
      RuntimeLog_Printf("[crt] passthrough - render target engaged, shader "
                      "bypassed (plumbing check)\n");
  }
  if (s_passthrough) return kCrtMode_Passthrough;
  return config && config->enabled ? kCrtMode_Full : kCrtMode_Off;
}

static void ReleaseScene(void) {
  if (s_scene) SDL_DestroyTexture(s_scene);
  if (s_processed) SDL_DestroyTexture(s_processed);
  s_scene = NULL;
  s_processed = NULL;
  s_scene_w = 0;
  s_scene_h = 0;
}

static bool AcceptRenderer(SDL_Renderer *renderer) {
  if (!renderer) return false;
  if (s_renderer && s_renderer != renderer) {
    SDL_SetError("CRT resources belong to another renderer");
    return false;
  }
  s_renderer = renderer;
  return true;
}

static SDL_Texture *CreateTarget(SDL_Renderer *renderer, int width, int height) {
  SDL_Texture *target = SDL_CreateTexture(
      renderer, ArSdlRenderBackend_PreferredTextureFormat(renderer),
      SDL_TEXTUREACCESS_TARGET, width, height);
  if (target && (!SDL_SetTextureScaleMode(target, SDL_SCALEMODE_LINEAR) ||
                 !SDL_SetTextureBlendMode(target, SDL_BLENDMODE_NONE))) {
    SDL_DestroyTexture(target);
    return NULL;
  }
  return target;
}

static bool EnsureScene(SDL_Renderer *renderer, int width, int height, bool scaled) {
  if (!AcceptRenderer(renderer)) return false;
  if (s_scene && s_scene_w == width && s_scene_h == height &&
      (s_processed != NULL) == scaled)
    return true;
  ReleaseScene();
  if (width <= 0 || height <= 0) return false;

  s_scene = CreateTarget(renderer, width, height);
  if (s_scene && scaled) s_processed = CreateTarget(renderer, width, height);
  if (!s_scene || (scaled && !s_processed)) {
    ReleaseScene();
    return false;
  }
  if (scaled)
    RuntimeLog_Printf("[crt] processing at %dx%d for %dx%d output\n",
                      width, height, s_output_w, s_output_h);
  s_scene_w = width;
  s_scene_h = height;
  return true;
}

static bool EnsureShader(ArRenderDevice *device, SDL_Renderer *renderer) {
  if (!ArRenderCapabilities_Has(
          ArRenderDevice_Capabilities(device),
          kArRenderCapability_CustomShaders)) {
    SDL_SetError("active render backend does not support custom shaders");
    return false;
  }
  if (!AcceptRenderer(renderer)) return false;
  if (s_shader_attempted) return s_state != NULL;
  s_shader_attempted = true;

  if (!SDL_GetGPURendererDevice(renderer)) {
    RuntimeLog_Printf("[crt] renderer has no GPU device - CRT disabled "
                    "(enable GPU shader effects in Graphics settings?)\n");
    return false;
  }

  SDL_GPUShader *shader = ArSdlRenderBackend_FragmentShader(
      device, &kCrtBlobs, "CRT", 1, 1);
  if (!shader) return false;

  SDL_GPURenderStateCreateInfo info;
  SDL_zero(info);
  info.fragment_shader = shader;
  s_state = SDL_CreateGPURenderState(renderer, &info);
  const CrtUniforms warm_uniforms = {
    .output_w = 8, .output_h = 8, .image_w = 8, .image_h = 8,
    .scan_lines = 224, .scan_columns = 256, .brightness = 1,
  };
  if (!s_state || !GpuRenderPreparation_Warm(device, s_state,
          &warm_uniforms, sizeof(warm_uniforms), false)) {
    SDL_DestroyGPURenderState(s_state);
    s_state = NULL;
    RuntimeLog_Printf("[crt] render state creation failed: %s\n", SDL_GetError());
    return false;
  }
  RuntimeLog_Printf("[crt] shader ready\n");
  return true;
}

static void PrepareUpscaleShader(ArRenderDevice *device, SDL_Renderer *renderer) {
  if (s_upscale_attempted) return;
  s_upscale_attempted = true;
  SDL_GPUShader *shader = ArSdlRenderBackend_FragmentShader(
      device, &kCrtUpscaleBlobs, "CRT upscale mask", 1, 1);
  if (shader) {
    const SDL_GPURenderStateCreateInfo info = {.fragment_shader = shader};
    s_upscale_state = SDL_CreateGPURenderState(renderer, &info);
  }
  const float warm[4] = {1.0f};
  if (!s_upscale_state ||
      !GpuRenderPreparation_WarmTargetForBlends(device, s_upscale_state,
          warm, sizeof(warm), false, kArRenderPixelFormat_Argb8888, kArRenderBlendMode_Opaque) ||
      !GpuRenderPreparation_WarmTargetForBlends(device, s_upscale_state,
          warm, sizeof(warm), false, kArRenderPixelFormat_Abgr8888, kArRenderBlendMode_Opaque)) {
    RuntimeLog_Printf("[crt] could not prepare the output-resolution mask: %s\n",
                      CrtSdlErrorOr("shader preparation failed"));
    if (s_upscale_state) SDL_DestroyGPURenderState(s_upscale_state);
    s_upscale_state = NULL;
  }
}

bool CrtPost_Prepare(ArRenderDevice *device, const CrtPostConfig *config) {
  SDL_Renderer *renderer = ArSdlRenderBackend_Renderer(device);
  if (!EnsureShader(device, renderer)) return false;
  ArRenderExtentI output;
  if (config && config->enabled && config->mask_strength > 0.0f &&
      ArSdlRenderBackend_WindowOutputSize(device, &output.width, &output.height) &&
      CrtPost_TargetExtent(config, output).height < output.height)
    PrepareUpscaleShader(device, renderer);
  return true;
}

bool CrtPost_RequiresTarget(const CrtPostConfig *config) {
  return Mode(config) != kCrtMode_Off;
}

ArRenderExtentI CrtPost_TargetExtent(const CrtPostConfig *config,
                                     ArRenderExtentI output) {
  if (Mode(config) != kCrtMode_Full || output.width <= 0 || output.height <= 0)
    return output;
  const int preset = ArPresentationLayout_RenderHeight(config->resolution);
  if (preset <= 0 || preset >= output.height) return output;
  const int height = preset;
  const int width = (int)(((int64_t)output.width * height + output.height / 2) /
                          output.height);
  return (ArRenderExtentI){width > 0 ? width : 1, height};
}

bool CrtPost_Begin(ArRenderDevice *device, const CrtPostConfig *config) {
  const CrtMode mode = Mode(config);
  if (mode == kCrtMode_Off) {
    /* Do not retain a full-window target while the feature is disabled. */
    ReleaseScene();
    s_engaged = false;
    return false;
  }

  SDL_Renderer *renderer = ArSdlRenderBackend_Renderer(device);
  if (mode == kCrtMode_Full && !EnsureShader(device, renderer)) {
    SessionFatal_Request(
        "CRT processing was enabled, but the renderer could not create its "
        "GPU shader (%s). Restart with GPU shader effects available, update "
        "your graphics driver, or disable CRT processing.",
        CrtSdlErrorOr("no compatible GPU device"));
    return false;
  }

  ArRenderExtentI output = {0};
  const bool have_output = renderer && ArSdlRenderBackend_WindowOutputSize(
      device, &output.width, &output.height);
  const ArRenderExtentI target = CrtPost_TargetExtent(config, output);
  s_output_w = output.width;
  s_output_h = output.height;
  const bool scaled = target.width != output.width || target.height != output.height;
  if (!have_output || !EnsureScene(renderer, target.width, target.height, scaled)) {
    SessionFatal_Request(
        "CRT processing was enabled, but its %dx%d render target could not "
        "be created (%s). Restart the game after checking graphics memory "
        "and driver availability, or disable CRT processing.",
        target.width, target.height, CrtSdlErrorOr("invalid output size"));
    return false;
  }
  if (scaled && mode == kCrtMode_Full && config->mask_strength > 0.0f)
    PrepareUpscaleShader(device, renderer);

  if (!ArRenderDevice_SetRenderTarget(
          device, ArSdlRenderBackend_BorrowTexture(s_scene))) {
    SessionFatal_Request(
        "CRT processing could not bind its render target (%s). Restart the "
        "game; if this repeats, update your graphics driver or disable CRT "
        "processing.",
        ArRenderDevice_LastError(device));
    return false;
  }
  /* Logical presentation belongs to the active SDL render target. Start the
   * scene target from a known state; individual compositors may then select
   * their established presentation modes. */
  if (!SDL_SetRenderLogicalPresentation(
          renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED) ||
      !SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) ||
      !SDL_RenderClear(renderer)) {
    char error[256];
    snprintf(error, sizeof(error), "%s",
             CrtSdlErrorOr("render-target setup failed"));
    (void)ArRenderDevice_SetRenderTarget(
        device, ArRenderTexture_Invalid());
    SessionFatal_Request(
        "CRT processing could not prepare its render target (%s). Restart "
        "the game; if this repeats, update your graphics driver or disable "
        "CRT processing.", error);
    return false;
  }

  s_engaged = true;
  s_engaged_mode = mode;
  s_engaged_config = config ? *config : (CrtPostConfig){0};
  return true;
}

/* Must run while the scene target is bound because SDL logical presentation
 * state is target-local. Flat mode lets SDL letterbox; 3D callers supply the
 * fallback after disabling logical presentation and calculating a viewport. */
static ArRenderRectI ResolveImageRect(SDL_Renderer *renderer,
                                      ArRenderRectI fallback) {
  int logical_w = 0, logical_h = 0;
  SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
  SDL_FRect rectangle;
  if (SDL_GetRenderLogicalPresentation(
          renderer, &logical_w, &logical_h, &mode) &&
      mode != SDL_LOGICAL_PRESENTATION_DISABLED &&
      SDL_GetRenderLogicalPresentationRect(renderer, &rectangle) &&
      rectangle.w > 0.0f && rectangle.h > 0.0f) {
    return (ArRenderRectI){
      (int)rectangle.x, (int)rectangle.y,
      (int)rectangle.w, (int)rectangle.h,
    };
  }
  return fallback;
}

static int ScaleCoordinate(int value, int input, int output) {
  return (int)(((int64_t)value * output + input / 2) / input);
}

static ArRenderRectI WindowImageRect(ArRenderRectI image) {
  const int x = ScaleCoordinate(image.x, s_scene_w, s_output_w);
  const int y = ScaleCoordinate(image.y, s_scene_h, s_output_h);
  return (ArRenderRectI){
    x, y,
    ScaleCoordinate(image.x + image.w, s_scene_w, s_output_w) - x,
    ScaleCoordinate(image.y + image.h, s_scene_h, s_output_h) - y,
  };
}

static bool DrawCrtTexture(ArRenderDevice *device, SDL_Renderer *renderer,
                           SDL_Texture *texture, SDL_GPURenderState *state,
                           const void *uniforms, Uint32 uniform_bytes) {
  const bool drawn = SDL_SetGPURenderStateFragmentUniforms(
          state, 0, uniforms, uniform_bytes) &&
      SDL_SetGPURenderState(renderer, state) &&
      ArRenderDevice_DrawTexture(
          device, ArSdlRenderBackend_BorrowTexture(texture), NULL, NULL);
  return SDL_SetGPURenderState(renderer, NULL) && drawn;
}

ArRenderRectI CrtPost_End(ArRenderDevice *device,
                          int scan_columns, int scan_lines,
                          ArRenderRectI image) {
  if (!s_engaged) return image;
  s_engaged = false;

  SDL_Renderer *renderer = ArSdlRenderBackend_Renderer(device);
  if (!renderer || renderer != s_renderer) {
    SessionFatal_Request(
        "CRT processing lost its owning render device. Restart the game; if "
        "this repeats, report the graphics backend in use.");
    return image;
  }

  image = ResolveImageRect(renderer, image);
  const bool scaled = s_processed != NULL;
  const bool apply_crt = s_engaged_mode == kCrtMode_Full && s_state;
  const bool mask_on_upscale = scaled && apply_crt && s_upscale_state &&
      s_engaged_config.mask_strength > 0.0f;
  if (scaled && (!ArRenderDevice_SetRenderTarget(
                     device, ArSdlRenderBackend_BorrowTexture(s_processed)) ||
                 !SDL_SetRenderLogicalPresentation(
                     renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED))) {
    SessionFatal_Request("CRT processing could not bind its scaled resolve target (%s).",
                         CrtSdlErrorOr("render-target setup failed"));
    (void)ArRenderDevice_SetRenderTarget(device, ArRenderTexture_Invalid());
    return WindowImageRect(image);
  }
  int logical_w = 0, logical_h = 0;
  SDL_RendererLogicalPresentation logical_mode =
      SDL_LOGICAL_PRESENTATION_DISABLED;
  bool resolved = true;
  if (!scaled) {
    if (!ArRenderDevice_SetRenderTarget(device, ArRenderTexture_Invalid())) {
      SessionFatal_Request(
          "CRT processing could not restore the window render target (%s). "
          "Restart the game; if this repeats, update your graphics driver or "
          "disable CRT processing.", ArRenderDevice_LastError(device));
      return image;
    }
    resolved = SDL_GetRenderLogicalPresentation(
        renderer, &logical_w, &logical_h, &logical_mode) &&
        SDL_SetRenderLogicalPresentation(
            renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED) &&
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) &&
        SDL_RenderClear(renderer);
  }

  if (apply_crt) {
    if (image.w <= 0 || image.h <= 0) {
      image = (ArRenderRectI){0, 0, s_scene_w, s_scene_h};
    }
    const CrtUniforms uniforms = {
      .output_w = (float)s_scene_w,
      .output_h = (float)s_scene_h,
      .image_x = (float)image.x,
      .image_y = (float)image.y,
      .image_w = (float)image.w,
      .image_h = (float)image.h,
      .scan_lines = (float)(scan_lines > 0
          ? scan_lines : kActRaiserAuthenticHeight),
      .scan_columns = (float)(scan_columns > 0
          ? scan_columns : kActRaiserAuthenticWidth),
      .curvature = s_engaged_config.curvature,
      .scanline_depth = s_engaged_config.scanline_depth,
      .mask_strength = mask_on_upscale ? 0.0f : s_engaged_config.mask_strength,
      .aberration = s_engaged_config.aberration,
      .bandwidth = s_engaged_config.bandwidth,
      .vignette = s_engaged_config.vignette,
      .brightness = s_engaged_config.brightness,
    };
    resolved = resolved && DrawCrtTexture(
        device, renderer, s_scene, s_state, &uniforms, sizeof(uniforms));
  } else {
    resolved = resolved && ArRenderDevice_DrawTexture(
        device, ArSdlRenderBackend_BorrowTexture(s_scene), NULL, NULL);
  }
  if (scaled) {
    const bool restored = ArRenderDevice_SetRenderTarget(device, ArRenderTexture_Invalid());
    const bool have_logical = restored && SDL_GetRenderLogicalPresentation(
        renderer, &logical_w, &logical_h, &logical_mode);
    resolved = have_logical && resolved && SDL_SetRenderLogicalPresentation(
        renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    if (mask_on_upscale) {
      /* The native CRT shader uses 0.4 linear gain on the off-stripe
       * channels at full strength. Keep the same gain on the output grid. */
      const float mask[4] = {sqrtf(1.0f - 0.6f * s_engaged_config.mask_strength)};
      resolved = resolved && DrawCrtTexture(
          device, renderer, s_processed, s_upscale_state, mask, sizeof(mask));
    } else {
      resolved = resolved && ArRenderDevice_DrawTexture(
          device, ArSdlRenderBackend_BorrowTexture(s_processed), NULL, NULL);
    }
    if (have_logical)
      resolved = SDL_SetRenderLogicalPresentation(
          renderer, logical_w, logical_h, logical_mode) && resolved;
    image = WindowImageRect(image);
  } else {
    resolved = SDL_SetRenderLogicalPresentation(
        renderer, logical_w, logical_h, logical_mode) && resolved;
  }
  if (!resolved) {
    SessionFatal_Request(
        "CRT processing could not resolve the completed frame (%s). Restart "
        "the game; if this repeats, update your graphics driver or disable "
        "CRT processing.", CrtSdlErrorOr("frame resolve failed"));
  }
  return image;
}

ArRenderTexture CrtPost_BaseTarget(void) {
  return s_engaged && s_scene
      ? ArSdlRenderBackend_BorrowTexture(s_scene)
      : ArRenderTexture_Invalid();
}

void CrtPost_Shutdown(ArRenderDevice *device) {
  SDL_Renderer *renderer = ArSdlRenderBackend_Renderer(device);
  if (s_renderer && renderer != s_renderer) return;
  if (s_state) {
    SDL_DestroyGPURenderState(s_state);
    s_state = NULL;
  }
  if (s_upscale_state) SDL_DestroyGPURenderState(s_upscale_state);
  s_upscale_state = NULL;
  s_upscale_attempted = false;
  ReleaseScene();
  s_renderer = NULL;
  s_engaged = false;
  s_engaged_mode = kCrtMode_Off;
  s_engaged_config = (CrtPostConfig){0};
  s_shader_attempted = false;
}
