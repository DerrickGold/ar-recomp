/* SDL GPU handling for the generated shader blobs.
 *
 * Shaders are authored once as GLSL in src/shaders/ and cross-compiled by
 * tools/build_shaders.py into committed headers carrying SPIR-V (Vulkan),
 * MSL (Metal), and DXIL (D3D12). The checked-in blobs keep shader compilers
 * out of ordinary game builds.
 *
 * This header lives with the SDL adapters so the format-selection rule and
 * native GPU types cannot leak into portable rendering code. It is used by
 * SDL effect backends and mirrored by tests/shader_blob_test.c; the
 * entrypoint detail below is the kind that fails loudly but confusingly if a
 * copy drifts. */
#ifndef AR_GPU_SHADER_BLOB_H
#define AR_GPU_SHADER_BLOB_H

#include <SDL3/SDL.h>
#include "app/runtime_log.h"
#include <stdio.h>

#include "render/gpu_compile_log.h"

typedef struct {
  const unsigned char *msl;
  unsigned int msl_size;
  const unsigned char *spv;
  unsigned int spv_size;
  const unsigned char *dxil;
  unsigned int dxil_size;
} GpuShaderBlobs;

/* One driver build. During an observed preparation (the loading screen) it
 * runs on a worker thread while this render-owner thread keeps the observer
 * going: a driver can spend seconds on one pipeline, and the loading screen
 * would otherwise freeze for all of it. SDL GPU shader and pipeline creation
 * lock the device caches they share; the Voxel depth preparation already
 * builds on its own worker. A failed build's SDL error is carried back. */
typedef struct GpuShaderBlobBuild {
  void *(*create)(const struct GpuShaderBlobBuild *build);
  SDL_GPUDevice *device;
  const void *info;
  void *result;
  Uint64 elapsed_ns; /* the build alone, without the observer's frames */
  SDL_AtomicInt done;
  char error[256];
} GpuShaderBlobBuild;

static inline void GpuShaderBlob_TimedBuild(GpuShaderBlobBuild *build) {
  const Uint64 started = SDL_GetTicksNS();
  build->result = build->create(build);
  build->elapsed_ns = SDL_GetTicksNS() - started;
}

static inline int SDLCALL GpuShaderBlob_BuildWorker(void *data) {
  GpuShaderBlobBuild *build = data;
  GpuShaderBlob_TimedBuild(build);
  if (!build->result) SDL_strlcpy(build->error, SDL_GetError(), sizeof build->error);
  SDL_SetAtomicInt(&build->done, 1);
  return 0;
}

static inline void *GpuShaderBlob_RunBuild(GpuShaderBlobBuild *build) {
  SDL_Thread *thread = NULL;
  if (GpuCompileLog_HasObserver()) {
    SDL_SetAtomicInt(&build->done, 0);
    thread = SDL_CreateThread(GpuShaderBlob_BuildWorker, "gpu-build", build);
  }
  if (!thread) {
    GpuShaderBlob_TimedBuild(build);
    return build->result;
  }
  while (!SDL_GetAtomicInt(&build->done)) {
    GpuCompileLog_Heartbeat();
    SDL_Delay(4);
  }
  SDL_WaitThread(thread, NULL);
  if (!build->result) SDL_SetError("%s", build->error);
  return build->result;
}

static inline void *GpuShaderBlob_CreateShaderBuild(const GpuShaderBlobBuild *build) {
  return SDL_CreateGPUShader(build->device, build->info);
}

static inline void *GpuShaderBlob_CreateComputeBuild(const GpuShaderBlobBuild *build) {
  return SDL_CreateGPUComputePipeline(build->device, build->info);
}

static inline void *GpuShaderBlob_CreateGraphicsBuild(const GpuShaderBlobBuild *build) {
  return SDL_CreateGPUGraphicsPipeline(build->device, build->info);
}

static inline const char *GpuShaderBlob_FormatName(
    SDL_GPUShaderFormat format) {
  switch (format) {
    case SDL_GPU_SHADERFORMAT_SPIRV: return "SPIR-V";
    case SDL_GPU_SHADERFORMAT_DXIL: return "DXIL";
    case SDL_GPU_SHADERFORMAT_MSL: return "MSL";
    default: return "unknown";
  }
}

/* Pick the blob matching whatever the live GPU backend speaks.
 *
 * The entrypoint name differs by format and is NOT cosmetic: glslc emits
 * SPIR-V whose entry point keeps the GLSL name `main`, while spirv-cross
 * renames it to `main0` when it emits Metal. Passing the wrong one fails
 * shader creation outright — tests/shader_blob_test.c asserts exactly that,
 * so the rule stays load-bearing rather than accidental.
 *
 * Returns NULL on failure, having already reported it. The application decides
 * feature availability at boot; selected core paths must not silently change
 * the presentation if a later operation fails. */
static inline SDL_GPUShader *GpuShaderBlob_CreateWithStorage(
    SDL_GPUDevice *device, const GpuShaderBlobs *blobs, const char *label,
    SDL_GPUShaderStage stage, Uint32 num_samplers,
    Uint32 num_uniform_buffers, Uint32 num_storage_buffers) {
  const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(device);

  SDL_GPUShaderCreateInfo info;
  SDL_zero(info);
  if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
    info.code = blobs->spv;
    info.code_size = blobs->spv_size;
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    info.entrypoint = "main";
  } else if (formats & SDL_GPU_SHADERFORMAT_DXIL) {
    info.code = blobs->dxil;
    info.code_size = blobs->dxil_size;
    info.format = SDL_GPU_SHADERFORMAT_DXIL;
    info.entrypoint = "main";
  } else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
    info.code = blobs->msl;
    info.code_size = blobs->msl_size;
    info.format = SDL_GPU_SHADERFORMAT_MSL;
    info.entrypoint = "main0";
  } else {
    RuntimeLog_Printf("[gpu-fx] no shader format in common with this backend "
                    "(it offers 0x%x, we ship SPIR-V + DXIL + MSL) — %s disabled\n",
            (unsigned)formats, label);
    return NULL;
  }
  info.stage = stage;
  info.num_samplers = num_samplers;
  info.num_uniform_buffers = num_uniform_buffers;
  info.num_storage_buffers = num_storage_buffers;

  GpuShaderBlobBuild build = {
      .create = GpuShaderBlob_CreateShaderBuild, .device = device, .info = &info};
  SDL_GPUShader *shader = GpuShaderBlob_RunBuild(&build);
  GpuCompileLog_Record(label, "shader", build.elapsed_ns, shader != NULL);
  if (!shader)
    RuntimeLog_Printf("[gpu-fx] %s shader compile failed (%s): %s\n", label,
            GpuShaderBlob_FormatName(info.format), SDL_GetError());
  return shader;
}

static inline SDL_GPUShader *GpuShaderBlob_Create(
    SDL_GPUDevice *device, const GpuShaderBlobs *blobs, const char *label,
    SDL_GPUShaderStage stage, Uint32 num_samplers, Uint32 num_uniform_buffers) {
  return GpuShaderBlob_CreateWithStorage(device, blobs, label, stage,
      num_samplers, num_uniform_buffers, 0);
}

static inline SDL_GPUShader *GpuShaderBlob_CreateFragment(
    SDL_GPUDevice *device, const GpuShaderBlobs *blobs, const char *label,
    Uint32 num_samplers, Uint32 num_uniform_buffers) {
  return GpuShaderBlob_Create(
      device, blobs, label, SDL_GPU_SHADERSTAGE_FRAGMENT,
      num_samplers, num_uniform_buffers);
}

static inline SDL_GPUComputePipeline *GpuShaderBlob_CreateCompute(SDL_GPUDevice *device,
    const GpuShaderBlobs *blobs, const char *label, unsigned samplers, unsigned read_buffers,
    unsigned write_buffers, unsigned write_textures, unsigned uniforms,
    unsigned threads_x, unsigned threads_y) {
  SDL_GPUComputePipelineCreateInfo info = {.num_samplers = samplers,
    .num_readonly_storage_buffers = read_buffers,
    .num_readwrite_storage_buffers = write_buffers,
    .num_readwrite_storage_textures = write_textures, .num_uniform_buffers = uniforms,
    .threadcount_x = threads_x, .threadcount_y = threads_y, .threadcount_z = 1};
  const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(device);
  if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
    info.code = blobs->spv;
    info.code_size = blobs->spv_size;
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    info.entrypoint = "main";
  } else if (formats & SDL_GPU_SHADERFORMAT_DXIL) {
    info.code = blobs->dxil;
    info.code_size = blobs->dxil_size;
    info.format = SDL_GPU_SHADERFORMAT_DXIL;
    info.entrypoint = "main";
  } else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
    info.code = blobs->msl;
    info.code_size = blobs->msl_size;
    info.format = SDL_GPU_SHADERFORMAT_MSL;
    info.entrypoint = "main0";
  } else return NULL;
  GpuShaderBlobBuild build = {
      .create = GpuShaderBlob_CreateComputeBuild, .device = device, .info = &info};
  SDL_GPUComputePipeline *pipeline = GpuShaderBlob_RunBuild(&build);
  GpuCompileLog_Record(label, "compute", build.elapsed_ns, pipeline != NULL);
  return pipeline;
}

/* Every graphics pipeline goes through here so its driver compile is timed
 * (see render/gpu_compile_log.h). */
static inline SDL_GPUGraphicsPipeline *GpuShaderBlob_CreateGraphicsPipeline(
    SDL_GPUDevice *device, const SDL_GPUGraphicsPipelineCreateInfo *info,
    const char *label) {
  GpuShaderBlobBuild build = {
      .create = GpuShaderBlob_CreateGraphicsBuild, .device = device, .info = info};
  SDL_GPUGraphicsPipeline *pipeline = GpuShaderBlob_RunBuild(&build);
  GpuCompileLog_Record(label, "graphics", build.elapsed_ns, pipeline != NULL);
  return pipeline;
}

#endif /* AR_GPU_SHADER_BLOB_H */
