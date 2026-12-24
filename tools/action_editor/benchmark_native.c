/* Complete-room native GPU benchmark. No gameplay, swapchain presentation or
 * pixel readbacks in timed frames. Completion includes a deliberate GPU-idle
 * wait, so it measures serial work, not the game's overlapped frame pacing. */
#include <SDL3/SDL.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "benchmark_probe.h"
#include "room_preview_native.h"
#include "platform/sdl/action_effect_source_sdl.h"
#include "platform/sdl/render_sdl_interop.h"
#include "render/gpu_compile_log.h"
#include "host/frame_producer.h"

/* Room packets are small; authored scenery documents can exceed 1 MiB. */
static uint8_t s_input[8 * 1024 * 1024 + 1];
typedef struct ReceiverRoute {int mask,x[2],y[2];} ReceiverRoute;
static ReceiverRoute s_receiver_route[100000];
static char **s_object_sequence;
static unsigned s_object_sequence_count;
static ArRenderDevice s_device;
static ArGpuEffectSource s_source;
static SDL_GPUBuffer *s_motion;
static uint64_t s_capture, s_prepared;
static unsigned s_packet, s_primitives;
/* Optional diagnostics, sampled on the render owner. GPU completion remains a
 * wall-clock wait, not a GPU timestamp. Logging happens after that wait. */
static bool s_profile;
static uint64_t s_prepared_cpu;
static struct {
  uint64_t effects_ns, effects_cpu_ns, sky_ns, sky_cpu_ns;
  unsigned packets, light_jobs, shadow_rectangles, primitive_bytes;
} s_profile_frame;
static uint64_t CpuNow(void) { return s_profile ? HostFrameProducer_ThreadCpuTimeNs() : 0; }
uint8_t *DioramaPreview_Input(void) { return s_input; }
unsigned DioramaPreview_Capacity(void) { return sizeof(s_input); }
ArRenderDevice *DioramaPreview_Device(void) { return &s_device; }
void DioramaPreview_Reset(void) { Diorama_ResetCompositorResources(&s_device); }
bool DioramaPreview_Begin(int width, int height) {
  (void)width;
  (void)height;
  s_prepared = SDL_GetPerformanceCounter();
  s_prepared_cpu = CpuNow();
  return ArRenderDevice_SetRenderTarget(&s_device, ArRenderTexture_Invalid()) &&
         ArRenderDevice_SetViewport(&s_device, NULL) &&
         ArRenderDevice_SetClipRect(&s_device, NULL) &&
         ArRenderDevice_Clear(&s_device, (ArRenderColorF){0, 0, 0, 1});
}
static bool Effects(ArRenderDevice *device, const ActionEffectSourceBatch *batch,
                    const DioramaProjection *view, const ActionMoonlightOcclusion *scenery,
                    ArRenderBlendMode blend, float brightness) {
  s_primitives += batch->count;
  ActionEffectSourceBatch source = *batch;
  if (s_packet < kActionSourcePacketSlots) {
    source.packet_slot = s_packet;
    source.revision = s_capture * kActionSourcePacketSlots + s_packet + 1;
  }
  ++s_packet;
  const uint64_t cpu = CpuNow(), wall = s_profile ? SDL_GetTicksNS() : 0;
  const bool ok = ArGpuEffectSource_Draw(&s_source, device, s_motion, 0, 0, &source, view, scenery,
                                         blend, brightness);
  if (s_profile) {
    s_profile_frame.effects_ns += SDL_GetTicksNS() - wall;
    s_profile_frame.effects_cpu_ns += CpuNow() - cpu;
    s_profile_frame.packets += batch->count != 0;
    s_profile_frame.light_jobs += batch->light_count;
    s_profile_frame.primitive_bytes += batch->count * sizeof(*batch->primitives);
    for (unsigned i = 0; i < batch->count; ++i)
      if (batch->primitives[i].meta[3]) {
        s_profile_frame.shadow_rectangles += scenery && scenery->valid ? scenery->count : 0;
        break;
      }
  }
  return ok;
}
static bool Skybox(ArRenderDevice *device, ArRenderTexture texture,
                   const DioramaSkyboxSourceDraw *draw) {
  const uint64_t cpu = CpuNow(), wall = s_profile ? SDL_GetTicksNS() : 0;
  const bool ok = ArGpuEffectSource_Skybox(&s_source, device, s_motion, -1, 0, texture, draw);
  if (s_profile) {
    s_profile_frame.sky_ns += SDL_GetTicksNS() - wall;
    s_profile_frame.sky_cpu_ns += CpuNow() - cpu;
  }
  return ok;
}
static bool EffectBatch(ArRenderDevice *device, bool begin) {
  (void)device;
  return begin ? ArGpuEffectSource_BeginBatch(&s_source) : ArGpuEffectSource_EndBatch(&s_source);
}
static unsigned Read(const char *path) {
  size_t n = 0;
  void *data = SDL_LoadFile(path, &n);
  if (!data) return 0;
  if (!n || n >= sizeof(s_input)) {
    SDL_SetError("empty or oversized input: %s", path);
    SDL_free(data);
    return 0;
  }
  memcpy(s_input, data, n);
  s_input[n] = 0;
  SDL_free(data);
  return (unsigned)n;
}
/* Optional deterministic player/enemy paths for movement-response captures.
 * One CSV row per measured frame: mask,player-x,player-feet-y,enemy-x,enemy-feet-y.
 * Validate the entire route before opening a window; warmup follows it too. */
static bool ReadReceiverRoute(const char *path,unsigned frames) {
  if(!Read(path))return false;
  char *p=(char *)s_input;
  for(unsigned row=0;row<frames;++row) {
    int values[5];
    for(unsigned col=0;col<5;++col) {
      char *end = NULL;
      errno = 0;
      const long value = strtol(p, &end, 10);
      if(end==p||errno||value<(col?-2048:0)||value>(col?16384:3))return false;
      values[col] = (int)value;
      p = end;
      if(col<4) {if(*p++!=',')return false;}
      else {if(*p=='\r')++p;if(*p=='\n')++p;else if(*p||row+1<frames)return false;}
    }
    s_receiver_route[row]=(ReceiverRoute){values[0],{values[1],values[3]},{values[2],values[4]}};
  }
  return !*p;
}
static bool Integer(const char *name, const char *text, int low, int high, int *out) {
  char *end = NULL;
  errno = 0;
  const long value = strtol(text, &end, 10);
  if (errno == ERANGE || end == text || *end || value < low || value > high) {
    fprintf(stderr, "[benchmark] %s must be an integer in [%d, %d], got '%s'\n", name, low, high,
            text);
    return false;
  }
  *out = (int)value;
  return true;
}
static bool EnvInt(const char *key, int fallback, int low, int high, int *out) {
  const char *value = getenv(key);
  if (value) return Integer(key, value, low, high, out);
  *out = fallback;
  return fallback >= low && fallback <= high;
}
static const char *EnvPath(const char *key) {
  const char *value = getenv(key);
  return value && *value ? value : NULL;
}
static bool Load(const char *path, int (*load)(unsigned)) {
  const unsigned size = Read(path);
  if (!size) return false;
  if (load(size)) return true;
  return SDL_SetError("could not decode/configure '%s'", path);
}
static bool SavePng(const char *path) {
  SDL_Surface *image = SDL_RenderReadPixels(ArSdlRenderBackend_Renderer(&s_device), NULL);
  if (!image) return false;
  const bool ok = SDL_SavePNG(image, path);
  SDL_DestroySurface(image);
  return ok;
}
/* Capture-only transport: the same completed SDL target as SavePng, converted
 * to byte-order RGBA with no row padding or frame headers. A FIFO reader may
 * encode while rendering continues; ordinary benchmark timing is untouched. */
static bool SaveRaw(FILE *file, int width, int height) {
  SDL_Surface *image = SDL_RenderReadPixels(ArSdlRenderBackend_Renderer(&s_device), NULL);
  if (!image) return false;
  if (image->format != SDL_PIXELFORMAT_RGBA32) {
    SDL_Surface *rgba = SDL_ConvertSurface(image, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(image);
    image = rgba;
    if (!image) return false;
  }
  bool ok = image->w == width && image->h == height && image->pitch >= width * 4;
  if (!ok)
    SDL_SetError("raw capture extent is %dx%d, expected %dx%d", image->w, image->h, width, height);
  if (ok && image->pitch == width * 4) {
    const size_t bytes = (size_t)width * height * 4;
    ok = fwrite(image->pixels, 1, bytes, file) == bytes;
  } else if (ok) {
    const size_t bytes = (size_t)width * 4;
    for (int y = 0; y < height && ok; ++y)
      ok = fwrite((const uint8_t *)image->pixels + (size_t)y * image->pitch, 1, bytes, file) ==
           bytes;
  }
  if (!ok && ferror(file)) SDL_SetError("raw capture write failed: %s", strerror(errno));
  SDL_DestroySurface(image);
  return ok;
}
static bool CloseOutput(FILE **file, const char *path) {
  bool ok = !ferror(*file);
  if (fclose(*file) != 0) ok = false;
  *file = NULL;
  if (ok) return true;
  return SDL_SetError("could not write '%s'", path);
}
static int Coordinate(int from, int to, float t) {
  /* Preserve the sweep's float interpolation without overflowing signed
   * subtraction/addition for an extreme CLI coordinate. */
  int64_t value = (int64_t)from + (int64_t)((float)((int64_t)to - from) * t);
  const int low = from < to ? from : to, high = from > to ? from : to;
  if (value < low) value = low;
  if (value > high) value = high;
  return (int)value;
}
static bool Sibling(char *out, size_t capacity, const char *path, const char *name) {
  const char *slash = strrchr(path, '/'), *backslash = strrchr(path, '\\');
  if (backslash && (!slash || backslash > slash)) slash = backslash;
  int n = snprintf(out, capacity, "%.*s%s", slash ? (int)(slash - path + 1) : 0, path, name);
  if (n >= 0 && (size_t)n < capacity) return true;
  return SDL_SetError("asset path too long: %s", path);
}
/* Exactly one native packet per output frame. Relative names are resolved
 * beside this manifest; native camera/clock metadata drives the capture.
 * This is a recorded object sequence, not a simulated editor actor route. */
static bool ReadObjectSequence(const char *path,unsigned frames) {
  size_t size = 0;
  char *text = SDL_LoadFile(path, &size);
  if(!text || !size || size>32*1024*1024 || memchr(text,0,size)) {
    SDL_free(text);
    return SDL_SetError("invalid native object manifest: %s", path);
  }
  s_object_sequence=calloc(frames,sizeof(*s_object_sequence));
  if (!s_object_sequence) {
    SDL_free(text);
    return SDL_SetError("native object manifest allocation failed");
  }
  char *cursor=text,*end=text+size;
  bool ok=true;
  while(cursor<end && s_object_sequence_count<frames) {
    char *newline=memchr(cursor,'\n',(size_t)(end-cursor));
    char *last=newline?newline:end;
    if(last>cursor && last[-1]=='\r')--last;
    if(last==cursor){ok=false;break;}
    *last=0;
    char resolved[4096];
    if(cursor[0]=='/' || cursor[0]=='\\' || (cursor[0] && cursor[1]==':')) {
      if(strlen(cursor)>=sizeof(resolved)){ok=false;break;}
      strcpy(resolved,cursor);
    } else if(!Sibling(resolved,sizeof(resolved),path,cursor)){ok=false;break;}
    FILE *input=fopen(resolved,"rb");
    if(!input){SDL_SetError("missing native object packet: %s",resolved);ok=false;break;}
    const int first = fgetc(input);
    fclose(input);
    if(first==EOF){SDL_SetError("empty native object packet: %s",resolved);ok=false;break;}
    size_t length=strlen(resolved)+1;
    char *copy=malloc(length);
    if(!copy){ok=false;break;}
    memcpy(copy, resolved, length);
    s_object_sequence[s_object_sequence_count++] = copy;
    cursor=newline?newline+1:end;
  }
  if(cursor!=end || s_object_sequence_count!=frames)ok=false;
  SDL_free(text);
  return ok ? true
            : SDL_SetError(
                  "native object manifest requires exactly %u nonempty existing packet paths",
                  frames);
}
static bool InitMotion(SDL_GPUDevice *gpu) {
  const SDL_GPUBufferCreateInfo info = {.size = 256,
                                        .usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ |
                                                 SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
  s_motion = SDL_CreateGPUBuffer(gpu, &info);
  if (!s_motion) return false;
  const SDL_GPUTransferBufferCreateInfo upload_info = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                       .size = 256};
  SDL_GPUTransferBuffer *upload = SDL_CreateGPUTransferBuffer(gpu, &upload_info);
  void *mapped = upload ? SDL_MapGPUTransferBuffer(gpu, upload, false) : NULL;
  if (!mapped) {
    if (upload) SDL_ReleaseGPUTransferBuffer(gpu, upload);
    return false;
  }
  memset(mapped, 0, 256);
  SDL_UnmapGPUTransferBuffer(gpu, upload);
  SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(gpu);
  SDL_GPUCopyPass *copy = cmd ? SDL_BeginGPUCopyPass(cmd) : NULL;
  if (!copy) {
    if (cmd) SDL_CancelGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(gpu, upload);
    return false;
  }
  const SDL_GPUTransferBufferLocation from = {.transfer_buffer = upload};
  const SDL_GPUBufferRegion to = {.buffer = s_motion, .size = 256};
  SDL_UploadToGPUBuffer(copy, &from, &to, false);
  SDL_EndGPUCopyPass(copy);
  bool ok = SDL_SubmitGPUCommandBuffer(cmd);
  SDL_ReleaseGPUTransferBuffer(gpu, upload);
  return ok;
}
int TerrainUploadBenchmark_Main(int argc, char **argv);

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "--terrain-uploads"))
    return TerrainUploadBenchmark_Main(argc, argv);
  if (argc != 12) {
    fprintf(stderr,
            "usage: %s output.csv layers.ini effects.ini room.arscene x y end-x end-y player-x "
            "player-y frames\n"
            "       %s --terrain-uploads output.csv layers.ini room.arscene windows.csv repeats\n"
            "AR_BENCH_WIDTH/HEIGHT (1280/800), AR_BENCH_EFFECTS (1), AR_BENCH_SKY (1),\n"
            "AR_BENCH_WARMUP (one full route), AR_BENCH_CLOCK (0), AR_BENCH_STEP (2).\n"
            "AR_BENCH_SHOT saves a PNG after the last measured frame.\n"
            "AR_BENCH_EXTENDED_TERRAIN=1 enables the variable BG1 capture prototype.\n"
            "AR_BENCH_REUSE_TERRAIN=0 disables its cross-scroll cache for A/B testing.\n"
            "AR_BENCH_FREE_CAMERA=1 uses the gameplay free-camera fit, including for baseline "
            "captures.\n"
            "AR_BENCH_PROFILE=path.csv adds owner-thread CPU and submission diagnostics.\n"
            "AR_BENCH_FRAME_PROBE=library enables the optional Vulkan timestamp probe.\n"
            "AR_BENCH_CAPTURE=directory captures every frame instead of timing.\n"
            "AR_BENCH_CAPTURE_RAW=file-or-FIFO writes tightly packed RGBA8 frames instead;\n"
            "'-' writes binary stdout, with diagnostics on stderr. No PNG/profiling options.\n"
            "AR_BENCH_RECEIVER_ROUTE=path.csv supplies mask,player-x,player-y,enemy-x,enemy-y per "
            "frame.\n"
            "AR_BENCH_OBJECT_FRAME=frame.arobj adds a finite frozen native object capture.\n"
            "AR_BENCH_OBJECT_SEQUENCE=paths.txt supplies one native packet per output frame;\n"
            "its recorded camera and native clock drive the route (requires player-x=-1).\n"
            "AR_BENCH_FLAT=1 selects standard widescreen (requires effects=0, player-x=-1);\n"
            "flat mode ignores the Diorama layer/effect INIs.\n",
            argv[0], argv[0]);
    return 2;
  }
  int width, height, frames, warmup, clock, step, sky, enabled, flat, x, y, ex, ey, px, py;
  if (!Integer("frames", argv[11], 2, 100000, &frames) ||
      !EnvInt("AR_BENCH_WIDTH", 1280, 1, 2048, &width) ||
      !EnvInt("AR_BENCH_HEIGHT", 800, 1, 2048, &height) ||
      !EnvInt("AR_BENCH_WARMUP", frames, 0, 100000, &warmup) ||
      !EnvInt("AR_BENCH_CLOCK", 0, 0, INT_MAX, &clock) ||
      !EnvInt("AR_BENCH_STEP", 2, 0, 60, &step) || !EnvInt("AR_BENCH_SKY", 1, 0, 2, &sky) ||
      !EnvInt("AR_BENCH_EFFECTS", 1, 0, 1, &enabled) ||
      !EnvInt("AR_BENCH_FLAT", 0, 0, 1, &flat) ||
      !Integer("x", argv[5], INT_MIN, INT_MAX, &x) ||
      !Integer("y", argv[6], INT_MIN, INT_MAX, &y) ||
      !Integer("end-x", argv[7], INT_MIN, INT_MAX, &ex) ||
      !Integer("end-y", argv[8], INT_MIN, INT_MAX, &ey) ||
      !Integer("player-x", argv[9], INT_MIN, INT_MAX, &px) ||
      !Integer("player-y", argv[10], INT_MIN, INT_MAX, &py))
    return 2;
  if (flat && (enabled || px >= 0)) {
    fprintf(stderr, "[benchmark] AR_BENCH_FLAT=1 requires AR_BENCH_EFFECTS=0 and player-x=-1\n");
    return 2;
  }
  if (px >= 0 && ((int64_t)px + ex - x < INT_MIN || (int64_t)px + ex - x > INT_MAX ||
                  (int64_t)py + ey - y < INT_MIN || (int64_t)py + ey - y > INT_MAX)) {
    fprintf(stderr, "[benchmark] player route exceeds integer coordinates\n");
    return 2;
  }
  const char *capture_dir = EnvPath("AR_BENCH_CAPTURE");
  const char *raw_path = EnvPath("AR_BENCH_CAPTURE_RAW");
  const bool capture_only = capture_dir || raw_path;
  const char *profile_path = EnvPath("AR_BENCH_PROFILE");
  const char *probe_path = EnvPath("AR_BENCH_FRAME_PROBE");
  const char *shot = EnvPath("AR_BENCH_SHOT");
  const char *receiver_route=EnvPath("AR_BENCH_RECEIVER_ROUTE");
  const char *object_frame=EnvPath("AR_BENCH_OBJECT_FRAME");
  const char *object_sequence=EnvPath("AR_BENCH_OBJECT_SEQUENCE");
  const bool objects=object_frame||object_sequence;
  if(objects && (flat || px>=0 || receiver_route || (object_frame&&object_sequence))) {
    fprintf(stderr, "[benchmark] native object packets require Diorama/Voxel mode, player-x=-1, "
                    "and no stand-in route; choose frame or sequence\n");
    return 2;
  }
  const char *yaw_env=EnvPath("AR_BENCH_YAW"), *pitch_env=EnvPath("AR_BENCH_PITCH");
  const float yaw=yaw_env ? strtof(yaw_env,NULL) : 0;
  const float pitch=pitch_env ? strtof(pitch_env,NULL) : 0;
  if(receiver_route&&(flat||!ReadReceiverRoute(receiver_route,(unsigned)frames))) {
    fprintf(stderr,"[benchmark] invalid receiver route: expected %d rows of mask,x,y,x,y\n",frames);
    return 2;
  }
  if ((capture_only && (probe_path || profile_path)) ||
      (raw_path && (capture_dir || shot || !strcmp(raw_path, argv[1]))) ||
      (profile_path && !strcmp(profile_path, argv[1])) ||
      (shot && (!strcmp(shot, argv[1]) || (profile_path && !strcmp(shot, profile_path))))) {
    fprintf(stderr, "[benchmark] capture cannot be profiled; output paths must be distinct\n");
    return 2;
  }
  int result = 4;
  const char *operation = "load frame probe";
  SDL_Window *window = NULL;
  SDL_GPUDevice *gpu = NULL;
  FILE *trace = NULL, *profile = NULL;
  FILE *raw = NULL;
  bool preparing = false, probe_open = false;
  /* Diagnostic probes can tag existing work without linking a native GPU API
   * into the shared renderer. The optional library owns its measurements. */
  SDL_SharedObject *probe = NULL;
  ArRoomBenchmarkFrameProbe probe_frame = NULL;
  if(object_sequence && !ReadObjectSequence(object_sequence,(unsigned)frames))goto cleanup;
  if (probe_path) {
    probe = SDL_LoadObject(probe_path);
    if (!probe ||
        !(probe_frame = (ArRoomBenchmarkFrameProbe)SDL_LoadFunction(probe, "ArVkProfileFrame")))
      goto cleanup;
  }
  GpuCompileLog_BeginPreparation(NULL, NULL);
  preparing = true;
  result = 77;
  operation = "initialize display/backend";
  if (!SDL_Init(SDL_INIT_VIDEO)) goto cleanup;
  window = SDL_CreateWindow("Action room renderer benchmark", width, height, SDL_WINDOW_HIDDEN);
  if (!window || !ArSdlRenderBackend_CreateForWindow(&s_device, window, getenv("SDL_GPU_DRIVER")))
    goto cleanup;
  gpu = ArSdlRenderBackend_GpuDevice(&s_device);
  result = 1;
  operation = "initialize GPU sources";
  if (!gpu || !ArGpuEffectSource_Init(&s_source, gpu) || !InitMotion(gpu)) goto cleanup;
  RoomPreview_SetSourceEffectBatch(EffectBatch);
  result = 3;
  operation = "load room/layers/effects";
  if (!Load(argv[4], RoomPreview_Load) || (!flat &&
      (!Load(argv[2], RoomPreview_Configure) || !Load(argv[3], RoomPreview_ConfigureEffects))))
    goto cleanup;
  unsigned named = flat ? 0 : RoomPreview_SkyboxRoom();
  char path[1024], name[32];
  if (named) {
    snprintf(name, sizeof(name), "%02x%02x.arscene", named >> 16, (named >> 8) & 255);
    if (!Sibling(path, sizeof(path), argv[4], name) || !Load(path, RoomPreview_LoadSkybox))
      goto cleanup;
  }
  if (px >= 0 || receiver_route) {
    if (!Sibling(path, sizeof(path), argv[4], "player.bin") ||
        !Load(path, RoomPreview_LoadPlayer) || !RoomPreview_ReceiverStyle(1, 1))
      goto cleanup;
  }
  if (getenv("AR_BENCH_ACTION_3D") && !RoomPreview_Set3DMode(atoi(getenv("AR_BENCH_ACTION_3D"))))
    goto cleanup;
  if(object_frame && !Load(object_frame,RoomPreview_LoadObjects))goto cleanup;
  RoomPreview_EnableEffects(enabled);
  fprintf(stderr, "[benchmark] presentation=%s\n", flat ? "flat-widescreen" : "diorama");
  RoomPreview_SetSourceProjection(Effects, Skybox);
  const bool free_camera = getenv("AR_BENCH_FREE_CAMERA") != NULL;
  RoomPreview_EnableFreeCameraFit(free_camera);
  RoomPreview_EnableExtendedTerrain(getenv("AR_BENCH_EXTENDED_TERRAIN") != NULL);
  const char *terrain_reuse = getenv("AR_BENCH_REUSE_TERRAIN");
  RoomPreview_ReuseTerrainAcrossScroll(!terrain_reuse || strcmp(terrain_reuse, "0") != 0);
  RoomPreview_EnableVoxelFaceObservation(false);
  if (!RoomPreview_SetView(3.25f, 0, 0, 1, !free_camera)) goto cleanup;
  result = 4;
  operation = "open output trace";
  trace = fopen(argv[1], "w");
  if (!trace) {
    SDL_SetError("%s: %s", argv[1], strerror(errno));
    goto cleanup;
  }
  if (raw_path) {
    operation = "open raw capture output";
    raw = !strcmp(raw_path, "-") ? stdout : fopen(raw_path, "wb");
    if (!raw) {
      SDL_SetError("%s: %s", raw_path, strerror(errno));
      goto cleanup;
    }
#ifdef _WIN32
    if (raw == stdout && _setmode(_fileno(stdout), _O_BINARY) == -1) {
      SDL_SetError("could not select binary stdout: %s", strerror(errno));
      goto cleanup;
    }
#else
    /* A failed encoder must produce a checked write error, not terminate the
     * process before the trace and renderer can be closed. */
    signal(SIGPIPE, SIG_IGN);
#endif
  }
  if (profile_path) {
    profile = fopen(profile_path, "w");
    if (!profile) {
      SDL_SetError("%s: %s", profile_path, strerror(errno));
      goto cleanup;
    }
    s_profile = true;
    if (!CpuNow()) {
      SDL_SetError("owner-thread CPU clock unavailable");
      goto cleanup;
    }
    fprintf(
        profile,
        "frame,prepare_cpu_ms,compose_cpu_ms,wait_cpu_ms,effects_wall_ms,effects_cpu_ms,sky_wall_"
        "ms,sky_cpu_ms,packets,light_jobs,shadow_rectangles,primitive_bytes,draws,submissions\n");
  }
  fprintf(trace, capture_only ? "frame,requested_x,requested_y,clock"
                             : "frame,requested_x,requested_y,clock,primitives,vertices,prepare_ms,"
                               "compose_submit_ms,submit_elapsed_ms,gpu_wait_ms,complete_ms");
  if (objects)
    fprintf(trace, ",object_frame,object_source_x,object_source_y,object_props,object_actors");
  fputc('\n',trace);
  const double scale = 1000.0 / SDL_GetPerformanceFrequency();
  double total = 0, prepare = 0, compose = 0, wait = 0;
  unsigned late_builds_at_start = 0;
  for (int i = -warmup; i < frames; ++i) {
    if (probe_frame) {
      probe_frame(i);
      probe_open = true;
    }
    if (i == 0) {
      GpuCompileLog_EndPreparation();
      preparing = false;
      late_builds_at_start = GpuCompileLog_LateBuildCount();
      fprintf(stderr, "[benchmark] %s\n", capture_only ? "capture-only" : "timed-begin");
      fflush(stderr);
    }
    /* Warm the whole route and animation interval, then seek back. This
     * reaches pipelines hidden at the entrance before the timed traversal. */
    float t =
        i < 0 ? (warmup > 1 ? (i + warmup) / (float)(warmup - 1) : 0) : i / (float)(frames - 1);
    int cx = Coordinate(x, ex, t), cy = Coordinate(y, ey, t);
    /* Keep animation and receiver routes on the same integer frame. Float
     * round-tripping can turn frame 46 into 45, moving a body at zero elapsed
     * time and clearing its wake before jumping four ticks on the next frame. */
    const unsigned route_frame=i>=0?(unsigned)i:warmup>1?
        (unsigned)(((uint64_t)(i+warmup)*(frames-1)+(warmup-1)/2)/(warmup-1)):0;
    uint32_t tick = (uint32_t)clock + route_frame * (uint32_t)step;
    int32_t object_info[14]={0};
    if(objects) {
      operation="load native object packet";
      if (object_sequence && !Load(s_object_sequence[route_frame], RoomPreview_LoadObjects))
        goto cleanup;
      if(RoomPreview_ObjectInfo()!=14)goto cleanup;
      memcpy(object_info,s_input,sizeof(object_info));
      if(object_sequence) {cx=object_info[4];cy=object_info[5];tick=(uint32_t)object_info[3];}
    }
    result = 5;
    operation = "render frame";
    if(receiver_route) {
      const ReceiverRoute *r=&s_receiver_route[route_frame];
      if(!RoomPreview_SetReceivers(r->mask,r->x[0],r->y[0],r->x[1],r->y[1]))goto cleanup;
    } else if (px >= 0) {
      const int actor_x = (int)((int64_t)px + cx - x);
      const int actor_y = (int)((int64_t)py + cy - y);
      if (!RoomPreview_SetReceivers(1, actor_x, actor_y, 0, 0)) {
        SDL_SetError("player receiver position (%d, %d) is outside preview limits", actor_x,
                     actor_y);
        goto cleanup;
      }
    }
    s_primitives = 0;
    s_packet = 0;
    ++s_capture;
    memset(&s_profile_frame, 0, sizeof(s_profile_frame));
    const uint64_t draws = s_source.draws, submissions = s_source.submissions, cpu_start = CpuNow();
    const uint64_t start = SDL_GetPerformanceCounter();
    const bool rendered = flat ? RoomPreview_RenderFlat(cx, cy, tick, width, height, 0) :
        RoomPreview_Render(cx, cy, tick, objects?object_info[12]:120, 64, width, height, 1,
            yaw, pitch, sky, 0);
    if (!rendered ||
        !ArSdlRenderBackend_SubmitPending(&s_device))
      goto cleanup;
    const uint64_t submitted = SDL_GetPerformanceCounter();
    const uint64_t cpu_submitted = CpuNow();
    if (!SDL_WaitForGPUIdle(gpu)) goto cleanup;
    const uint64_t end = SDL_GetPerformanceCounter();
    const uint64_t cpu_end = CpuNow();
    if (i < 0) continue;
    if (capture_only) {
      result = 6;
      operation = raw ? "write raw capture" : "write PNG capture";
      if (raw) {
        if (!SaveRaw(raw, width, height)) goto cleanup;
      } else {
        char filename[2048];
        int length = snprintf(filename, sizeof(filename), "%s/frame-%06d.png", capture_dir, i);
        if (length < 0 || (size_t)length >= sizeof(filename)) {
          SDL_SetError("capture path too long");
          goto cleanup;
        }
        if (!SavePng(filename)) goto cleanup;
      }
      fprintf(trace, "%d,%d,%d,%u", i, cx, cy, tick);
      if (objects)
        fprintf(trace, ",%u,%d,%d,%d,%d", (uint32_t)object_info[3], object_info[4], object_info[5],
                object_info[10], object_info[11]);
      fputc('\n',trace);
      continue;
    }
    double p = (s_prepared - start) * scale, c = (submitted - s_prepared) * scale;
    double w = (end - submitted) * scale, e = (end - start) * scale;
    prepare += p;
    compose += c;
    wait += w;
    total += e;
    fprintf(trace, "%d,%d,%d,%u,%u,%u,%.6f,%.6f,%.6f,%.6f,%.6f", i, cx, cy, tick, s_primitives,
            RoomPreview_EffectVertices(), p, c, p + c, w, e);
    if (objects)
      fprintf(trace, ",%u,%d,%d,%d,%d", (uint32_t)object_info[3], object_info[4], object_info[5],
              object_info[10], object_info[11]);
    fputc('\n',trace);
    if (profile)
      fprintf(profile, "%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%u,%u,%u,%u,%llu,%llu\n", i,
              (s_prepared_cpu - cpu_start) * 1e-6, (cpu_submitted - s_prepared_cpu) * 1e-6,
              (cpu_end - cpu_submitted) * 1e-6, s_profile_frame.effects_ns * 1e-6,
              s_profile_frame.effects_cpu_ns * 1e-6, s_profile_frame.sky_ns * 1e-6,
              s_profile_frame.sky_cpu_ns * 1e-6, s_profile_frame.packets,
              s_profile_frame.light_jobs, s_profile_frame.shadow_rectangles,
              s_profile_frame.primitive_bytes, (unsigned long long)(s_source.draws - draws),
              (unsigned long long)(s_source.submissions - submissions));
  }
  fprintf(stderr, "[benchmark] late-builds=%u\n",
          GpuCompileLog_LateBuildCount() - late_builds_at_start);
  /* The last frame has completed and its query results have been collected.
   * Capture readback and teardown can use other fence paths; neither belongs
   * to the frame trace. */
  if (probe_frame) {
    probe_frame(kArRoomBenchmarkProbeClosed);
    probe_open = false;
  }
  result = 4;
  operation = "write output trace";
  if (!CloseOutput(&trace, argv[1]) || (profile && !CloseOutput(&profile, profile_path)))
    goto cleanup;
  result = 6;
  operation = "write final PNG";
  if (shot && !SavePng(shot)) goto cleanup;
  operation = "close raw capture output";
  if (raw && !CloseOutput(&raw, raw_path)) goto cleanup;
  if (capture_only)
    fprintf(raw_path ? stderr : stdout, "capture-only: %d frames; timings intentionally omitted\n",
            frames);
  else
    printf("backend=%s size=%dx%d frames=%d effects=%u enabled=%d prepare_ms=%.4f "
           "compose_submit_ms=%.4f gpu_wait_ms=%.4f complete_ms=%.4f\n",
           SDL_GetGPUDeviceDriver(gpu), width, height, frames, RoomPreview_EffectCount(), enabled,
           prepare / frames, compose / frames, wait / frames, total / frames);
  result = 0;
cleanup:
  if (result) fprintf(stderr, "[benchmark] %s: %s\n", operation, SDL_GetError());
  if (preparing) GpuCompileLog_EndPreparation();
  /* An error can leave submitted work before the ordinary frame idle. Collect
   * it before closing the optional probe; unsubmitted source work is cancelled
   * by its owner during destruction. No extra wait is added to timed frames. */
  if (probe_open && gpu && SDL_WaitForGPUIdle(gpu)) probe_frame(kArRoomBenchmarkProbeClosed);
  if (trace) fclose(trace);
  if (profile) fclose(profile);
  if (raw) fclose(raw);
  if (ArRenderDevice_IsReady(&s_device)) RoomPreview_Reset();
  ArGpuEffectSource_Destroy(&s_source);
  if (s_motion) SDL_ReleaseGPUBuffer(gpu, s_motion);
  ArSdlRenderBackend_Destroy(&s_device);
  if (window) SDL_DestroyWindow(window);
  SDL_Quit();
  if (probe) SDL_UnloadObject(probe);
  for(unsigned i=0;i<s_object_sequence_count;++i)free(s_object_sequence[i]);
  free(s_object_sequence);
  return result;
}
