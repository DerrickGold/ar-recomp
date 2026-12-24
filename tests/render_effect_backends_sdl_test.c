#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "render/crt_post.h"
#include "render/presentation_options.h"
#include "diorama/diorama_effect_backend.h"
#include "platform/sdl/hd_mode7_sdl.h"
#include "platform/sdl/render_sdl_internal.h"
#include "app/session_fatal.h"
#include "app/performance_metrics.h"
#include "sim/sim3d/sim_shadow_effect_backend.h"
#include "sim/sim3d/sim_cloud_effect_backend.h"

enum { kSkip = 77 };

static int s_failures;
#define CHECK(expression) do {                                             \
  if (!(expression)) {                                                     \
    fprintf(stderr, "%s:%d: check failed: %s (%s)\n",                   \
            __FILE__, __LINE__, #expression, SDL_GetError());              \
    s_failures++;                                                          \
  }                                                                        \
} while (0)

static SDL_Renderer *CreateGpuRenderer(SDL_Window *window) {
  SDL_PropertiesID properties = SDL_CreateProperties();
  if (!properties) return NULL;
  SDL_SetStringProperty(
      properties, SDL_PROP_RENDERER_CREATE_NAME_STRING, SDL_GPU_RENDERER);
  SDL_SetPointerProperty(
      properties, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, window);
  SDL_SetBooleanProperty(
      properties, SDL_PROP_RENDERER_CREATE_GPU_SHADERS_SPIRV_BOOLEAN, true);
  SDL_SetBooleanProperty(
      properties, SDL_PROP_RENDERER_CREATE_GPU_SHADERS_DXIL_BOOLEAN, true);
  SDL_SetBooleanProperty(
      properties, SDL_PROP_RENDERER_CREATE_GPU_SHADERS_MSL_BOOLEAN, true);
  SDL_Renderer *renderer = SDL_CreateRendererWithProperties(properties);
  SDL_DestroyProperties(properties);
  return renderer;
}

static void TestDioramaEffects(ArRenderDevice *device) {
  CHECK(DioramaEffectBackend_IsAvailable(
      device, kDioramaEffect_Blur));
  CHECK(DioramaEffectBackend_IsAvailable(
      device, kDioramaEffect_RimLight));
  CHECK(DioramaEffectBackend_IsAvailable(
      device, kDioramaEffect_DofEdge));

  const DioramaBlurEffectParams blur = {
    .texel_width = 1.0f / 256.0f,
    .texel_height = 1.0f / 224.0f,
    .radius = 2.0f,
  };
  const DioramaRimLightEffectParams rim = {
    .texel_width = 1.0f / 256.0f,
    .texel_height = 1.0f / 224.0f,
    .strength = 0.33f,
  };
  const DioramaDofEdgeEffectParams dof_edge = {
    .texel_width = 1.0f / 256.0f,
    .texel_height = 1.0f / 224.0f,
    .blur_radius = 1.5f,
    .u_min = 0.1f,
    .u_max = 0.9f,
    .v_min = 0.0f,
    .v_max = 0.875f,
    .edge_feather = 2.0f,
    .lower_content_v_max = 0.0f,
  };
  CHECK(DioramaEffectBackend_BindBlur(device, &blur));
  CHECK(DioramaEffectBackend_Unbind(device));
  CHECK(DioramaEffectBackend_BindRimLight(device, &rim));
  CHECK(DioramaEffectBackend_Unbind(device));
  CHECK(DioramaEffectBackend_BindDofEdge(device, &dof_edge));
  CHECK(DioramaEffectBackend_Unbind(device));

  DioramaEffectBackend_Reset(device);
  CHECK(DioramaEffectBackend_IsAvailable(
      device, kDioramaEffect_Blur));
  CHECK(DioramaEffectBackend_BindBlur(device, &blur));
  CHECK(DioramaEffectBackend_Unbind(device));
  DioramaEffectBackend_Reset(device);
}

/* Bloom must use native RGB, keep empty space dark and leave source texels
 * untouched when the grade is neutral. This executes the shipped GPU blob. */
static void TestNativeBloom(ArRenderDevice *device, SDL_Renderer *renderer) {
  ArRenderTexture texture={0};
  const ArRenderTextureDesc desc={8,8,kArRenderPixelFormat_Argb8888,
      kArRenderTextureUsage_Static,kArRenderFilter_Nearest,kArRenderBlendMode_Opaque};
  uint32_t pixels[64];
  for (unsigned i = 0; i < 64; ++i)
    pixels[i] = 0xff000000u;
  pixels[2 * 8 + 2] = 0xff102030u;
  pixels[4 * 8 + 4] = 0xff20a0ffu;
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&texture));
  CHECK(ArRenderDevice_UpdateTexture(device,texture,NULL,pixels,8*4));
  const ArRenderRectF dest={0,0,8,8};
  for(unsigned mode=0;mode<3;++mode) {
    const DioramaNativeBloomEffectParams p={.threshold=.5f,.mode=mode,.saturation=1,.contrast=1};
    CHECK(DioramaEffectBackend_BindNativeBloom(device,&p));
    CHECK(ArRenderDevice_DrawTexture(device,texture,NULL,&dest));
    CHECK(DioramaEffectBackend_Unbind(device));
    SDL_Surface *image = SDL_RenderReadPixels(renderer, NULL);
    CHECK(image != NULL);
    if(image) for(unsigned i=0;i<64;++i) {
        Uint8 r, g, b, a;
        CHECK(SDL_ReadSurfacePixel(image, i % 8, i / 8, &r, &g, &b, &a));
        const uint32_t expected = mode == 0 && i == 18 ? 0xff000000u : pixels[i];
        CHECK(abs((int)r - (int)((expected >> 16) & 255)) <= 1);
        CHECK(abs((int)g - (int)((expected >> 8) & 255)) <= 1);
        CHECK(abs((int)b - (int)(expected & 255)) <= 1);
    }
    SDL_DestroySurface(image);
  }
  /* Authored intensity is 0..3. Gain belongs in the shader, since the render
   * abstraction deliberately rejects vertex/texture tints above one. */
  for(unsigned gain=0;gain<=3;++gain) {
    const DioramaNativeBloomEffectParams p={.mode=3,.gain=(float)gain};
    CHECK(DioramaEffectBackend_BindNativeBloom(device,&p));
    CHECK(ArRenderDevice_DrawTexture(device,texture,NULL,&dest));
    CHECK(DioramaEffectBackend_Unbind(device));
    SDL_Surface *image = SDL_RenderReadPixels(renderer, NULL);
    CHECK(image != NULL);
    if(image) for(unsigned i=0;i<64;++i) {
        Uint8 r, g, b, a;
        CHECK(SDL_ReadSurfacePixel(image, i % 8, i / 8, &r, &g, &b, &a));
        const unsigned channels[3] = {(pixels[i] >> 16) & 255, (pixels[i] >> 8) & 255,
                                      pixels[i] & 255};
        const unsigned actual[3] = {r, g, b};
        for (unsigned c = 0; c < 3; ++c) {
          const unsigned expected = channels[c] * gain > 255 ? 255 : channels[c] * gain;
          CHECK(abs((int)actual[c] - (int)expected) <= 1);
        }
    }
    SDL_DestroySurface(image);
  }
  ArRenderDevice_DestroyTexture(device,texture);
}

/* Receiver lighting is baked into OBJ pixels before the rim shader. Dimming
 * those pixels must dim the whole result, including its edge; colored light
 * must not acquire an unrelated yellow/white outline. Check the real shader
 * against that relationship rather than duplicating its edge formula. */
static void TestRimExposure(ArRenderDevice *device, SDL_Renderer *renderer) {
  ArRenderTexture texture = ArRenderTexture_Invalid();
  const ArRenderTextureDesc desc = {
    .width = 8, .height = 8, .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Streaming,
    .filter = kArRenderFilter_Nearest, .blend = kArRenderBlendMode_Alpha,
  };
  CHECK(ArRenderDevice_CreateTexture(device, &desc, &texture));
  if (!ArRenderTexture_IsValid(texture)) return;
  const uint32_t colors[] = {0x806040, 0x204080, 0x008000, 0};
  const int locations[][2] = {{9, 13}, {13, 13}, {1, 1}}; // edge, body, outside
  const ArRenderRectF destination = {0, 0, 32, 32};
  for (unsigned color = 0; color < sizeof(colors)/sizeof(colors[0]); ++color)
  for (unsigned partial = 0; partial < 2; ++partial) {
    Uint8 samples[2][3][3][4] = {0};
    for (unsigned dim = 0; dim < 2; ++dim) {
      uint32_t pixels[64] = {0}, rgb = 0;
      for (unsigned channel = 0; channel < 3; ++channel) {
        const unsigned shift = channel * 8;
        rgb |= (((colors[color] >> shift) & 255) / (dim ? 4 : 1)) << shift;
      }
      for (int y = 2; y < 6; ++y) for (int x = 2; x < 6; ++x)
        pixels[y*8+x] = rgb | (partial ? 0x80000000u : 0xff000000u);
      CHECK(ArRenderDevice_UpdateTexture(device, texture, NULL, pixels, 8*sizeof(uint32_t)));
      for (unsigned mode = 0; mode < 3; ++mode) {
        CHECK(ArRenderDevice_Clear(device, (ArRenderColorF){0, 0, 0, 0}));
        if (mode) {
          const DioramaRimLightEffectParams rim = {1.0f/8, 1.0f/8, mode == 2 ? .33f : 0};
          CHECK(DioramaEffectBackend_BindRimLight(device, &rim));
        }
        const ArRenderDrawState state = {
          .flags = kArRenderDrawState_Blend | kArRenderDrawState_Tint,
          .blend = kArRenderBlendMode_Opaque,
          .tint = partial ? (ArRenderColorF){.75f, .5f, 1, .5f} : (ArRenderColorF){1, 1, 1, 1},
        };
        CHECK(ArRenderDevice_DrawTextureWithState(device, texture, NULL, &destination, &state));
        CHECK(DioramaEffectBackend_Unbind(device));
        SDL_Surface *image = SDL_RenderReadPixels(renderer, NULL);
        CHECK(image != NULL);
        if (image) for (unsigned point = 0; point < 3; ++point) {
          Uint8 *rgba = samples[dim][mode][point];
          CHECK(SDL_ReadSurfacePixel(image, locations[point][0], locations[point][1],
              rgba, rgba+1, rgba+2, rgba+3));
        }
        SDL_DestroySurface(image);
      }
      for (unsigned point = 0; point < 3; ++point)
        for (unsigned channel = 0; channel < 4; ++channel) {
          CHECK(samples[dim][0][point][channel] == samples[dim][1][point][channel]);
          if (point || channel == 3) // only edge RGB may change
            CHECK(samples[dim][0][point][channel] == samples[dim][2][point][channel]);
        }
      for (unsigned channel = 0; channel < 3; ++channel) {
        const int base = samples[dim][0][0][channel], rim = samples[dim][2][0][channel];
        CHECK(rim >= base);
        if (!base) CHECK(rim == 0); // no light added to black or absent tint channels
        if (!partial && !dim && base) CHECK(rim > base); // still visibly enhances a lit edge
      }
    }
    for (unsigned channel = 0; channel < 3; ++channel)
      CHECK(abs(4*samples[1][2][0][channel]-samples[0][2][0][channel]) <= 4);
  }
  ArRenderDevice_DestroyTexture(device, texture);
  DioramaEffectBackend_Reset(device);
  printf(
      "rim exposure: dimming, warm/cool tint, black, partial alpha and disabled parity checked\n");
}

/* Projected incoming light is sampled at the fragment, independent of the
 * object's hotpoint/UV. Move the same art through a thin diagonal light map. */
static void TestActorIllumination(ArRenderDevice *device,SDL_Renderer *renderer) {
  const ArRenderTextureDesc desc = {.width = 32,
                                    .height = 32,
                                    .format = kArRenderPixelFormat_Argb8888,
                                    .usage = kArRenderTextureUsage_Streaming,
                                    .filter = kArRenderFilter_Nearest,
                                    .blend = kArRenderBlendMode_Alpha};
  ArRenderTexture art={0},attributes={0},light={0},dark={0};
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&art));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&attributes));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&light));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&dark));
  uint32_t pixels[1024],roles[1024],rays[1024],black[1024];
  for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x) {
    const unsigned i=y*32+x;
    pixels[i] = 0xff806040;
    black[i] = 0xff000000;
    rays[i]=x+y>=26&&x+y<32?0xff302418:0xff000000;
  }
  CHECK(ArRenderDevice_UpdateTexture(device,art,NULL,pixels,128));
  CHECK(ArRenderDevice_UpdateTexture(device,light,NULL,rays,128));
  CHECK(ArRenderDevice_UpdateTexture(device,dark,NULL,black,128));
  for(unsigned role=0;role<3;++role) for(unsigned moved=0;moved<2;++moved) {
    for(unsigned i=0;i<1024;++i)roles[i]=0xff100000|(role==1?0xff00:role==2?0xff:0);
    CHECK(ArRenderDevice_UpdateTexture(device,attributes,NULL,roles,128));
    CHECK(ArRenderDevice_Clear(device,(ArRenderColorF){0,0,0,0}));
    const DioramaSceneryLightEffectParams p = {.attributes = attributes,
                                               .illumination = light,
                                               .enemy_illumination = dark,
                                               .attributes_uv = {0, 0, 1, 1},
                                               .texel_width = 1.f / 32,
                                               .texel_height = 1.f / 32};
    CHECK(DioramaEffectBackend_BindSceneryLight(device,&p));
    const ArRenderRectF dst={moved?8:0,0,moved?16:32,32};
    const ArRenderDrawState state={.flags=kArRenderDrawState_Blend,.blend=kArRenderBlendMode_Alpha};
    CHECK(ArRenderDevice_DrawTextureWithState(device,art,NULL,&dst,&state));
    CHECK(DioramaEffectBackend_Unbind(device));
    SDL_Surface *image = SDL_RenderReadPixels(renderer, NULL);
    CHECK(image != NULL);
    if(image)for(unsigned y=1;y<31;y+=3)for(unsigned x=9;x<23;x+=3) {
          Uint8 actual[4];
          CHECK(SDL_ReadSurfacePixel(image, x, y, actual, actual + 1, actual + 2, actual + 3));
          const uint32_t ray = role == 1 ? rays[y * 32 + x] : 0;
          for (unsigned c = 0; c < 3; ++c) {
            const unsigned shift = 16 - 8 * c;
            const int expected = (int)lroundf(((pixels[0] >> shift) & 255) *
                                              (.25f + 4 * ((ray >> shift) & 255) / 255.f));
            CHECK(abs(actual[c] - expected) <= 2);
          }
    }
    SDL_DestroySurface(image);
  }
  DioramaEffectBackend_Reset(device);
  ArRenderDevice_DestroyTexture(device, art);
  ArRenderDevice_DestroyTexture(device, attributes);
  ArRenderDevice_DestroyTexture(device, light);
  ArRenderDevice_DestroyTexture(device, dark);
  puts("actor illumination: diagonal per-pixel light, moving art, ambient and receiver isolation "
       "passed");
}

static void TestActorBlurExposure(ArRenderDevice *device, SDL_Renderer *renderer) {
  const ArRenderTextureDesc desc = {32,32,kArRenderPixelFormat_Argb8888,
      kArRenderTextureUsage_Streaming,kArRenderFilter_Nearest,kArRenderBlendMode_Alpha};
  ArRenderTexture art={0}, attributes={0}, dark={0};
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&art));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&attributes));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&dark));
  uint32_t pixels[1024]={0}, roles[1024]={0}, black[1024]={0};
  for(int y=8;y<24;++y)for(int x=14;x<18;++x)pixels[y*32+x]=0xff806040;
  CHECK(ArRenderDevice_UpdateTexture(device,art,NULL,pixels,128));
  CHECK(ArRenderDevice_UpdateTexture(device,dark,NULL,black,128));
  Uint8 samples[2][3][4]={0};
  for(unsigned dim=0;dim<2;++dim) {
    for(unsigned i=0;i<1024;++i)roles[i]=pixels[i]?(dim?0xff10ff00:0xff40ff00):0;
    CHECK(ArRenderDevice_UpdateTexture(device,attributes,NULL,roles,128));
    CHECK(ArRenderDevice_Clear(device,(ArRenderColorF){0,0,0,0}));
    const DioramaSceneryLightEffectParams p = {.attributes = attributes,
                                               .illumination = dark,
                                               .enemy_illumination = dark,
                                               .texel_width = 1.f / 32,
                                               .texel_height = 1.f / 32,
                                               .blur_radius = 2,
                                               .mode = 1};
    CHECK(DioramaEffectBackend_BindSceneryLight(device,&p));
    const ArRenderRectF dst={0,0,32,32};
    CHECK(ArRenderDevice_DrawTexture(device,art,NULL,&dst));
    CHECK(DioramaEffectBackend_Unbind(device));
    SDL_Surface *image = SDL_RenderReadPixels(renderer, NULL);
    CHECK(image);
    if(image)for(unsigned i=0;i<3;++i) {
      Uint8 *sample=samples[dim][i];
      CHECK(SDL_ReadSurfacePixel(image,12+3*i,16,sample,sample+1,sample+2,sample+3));
    }
    SDL_DestroySurface(image);
  }
  /* The blurred fringe lies outside the unfiltered owner mask. It must keep
   * the same exposure as the body, not revert to identity illumination. */
  for(unsigned i=0;i<3;++i)for(unsigned c=0;c<3;++c) {
    CHECK(samples[0][i][c]>0);
    CHECK(abs(samples[0][i][c]-4*samples[1][i][c])<=3);
  }
  DioramaEffectBackend_Reset(device);
  ArRenderDevice_DestroyTexture(device,art);
  ArRenderDevice_DestroyTexture(device,attributes);
  ArRenderDevice_DestroyTexture(device,dark);
  puts("actor blur: dimmed body and transparent fringes keep identical exposure");
}

/* Alternate scenery/actor illumination in one queued batch, including cache
 * eviction, mutable light maps and texture recreation. Read the final pixels
 * so stale samplers or uniforms cannot pass merely by returning success. */
static void TestSceneryLightBindings(ArRenderDevice *device, SDL_Renderer *renderer) {
  SDL_Texture *previous_target = SDL_GetRenderTarget(renderer);
  SDL_Texture *target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
      SDL_TEXTUREACCESS_TARGET, 64, 64);
  CHECK(target && SDL_SetRenderTarget(renderer, target));
  if (!target) return;
  const ArRenderTextureDesc desc = {1, 1, kArRenderPixelFormat_Argb8888,
      kArRenderTextureUsage_Static, kArRenderFilter_Nearest, kArRenderBlendMode_Alpha};
  ArRenderTexture art = {0}, maps[12] = {0};
  const uint32_t white = 0xffffffffu;
  CHECK(ArRenderDevice_CreateTexture(device, &desc, &art));
  CHECK(ArRenderDevice_UpdateTexture(device, art, NULL, &white, 4));
  for (unsigned i = 0; i < 12; ++i)
    CHECK(ArRenderDevice_CreateTexture(device, &desc, &maps[i]));
  for (unsigned round = 0; round < 3; ++round) {
    if (round == 1) {
      ArRenderDevice_DestroyTexture(device, maps[0]);
      CHECK(ArRenderDevice_CreateTexture(device, &desc, &maps[0]));
    }
    if (round == 2) DioramaEffectBackend_Reset(device);
    uint32_t colors[12];
    for (unsigned i = 0; i < 12; ++i) {
      colors[i] = 0xff000000u | ((4 + i * 2 + round) << 16) |
          ((30 - i + round) << 8) | (6 + i + round * 2);
      CHECK(ArRenderDevice_UpdateTexture(device, maps[i], NULL, &colors[i], 4));
    }
    CHECK(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) && SDL_RenderClear(renderer));
    for (unsigned cell = 0; cell < 64; ++cell) {
      const unsigned index = cell < 12 ? cell : cell % 3 ? cell % 4 : (cell * 7) % 12;
      const float shade = cell % 2 ? .5f : 1.f;
      const float x = (cell % 8) * 8.f, y = (cell / 8) * 8.f;
      const ArRenderColorF ambient = {.125f, .125f, .125f, 1};
      const ArRenderVertex2D vertices[4] = {
        {{x,y},ambient,{0,0}}, {{x+8,y},ambient,{1,0}},
        {{x+8,y+8},ambient,{1,1}}, {{x,y+8},ambient,{0,1}},
      };
      const int32_t indices[6] = {0,1,2,0,2,3};
      const DioramaSceneryLightEffectParams params = {
        .illumination = maps[index], .shade = {shade,shade,shade,1},
      };
      CHECK(DioramaEffectBackend_BindSceneryLight(device, &params));
      CHECK(ArRenderDevice_DrawGeometry(device, art, vertices, 4, indices, 6));
      CHECK(DioramaEffectBackend_Unbind(device));
    }
    SDL_Surface *pixels = SDL_RenderReadPixels(renderer, NULL);
    SDL_Surface *rgba = pixels ? SDL_ConvertSurface(pixels, SDL_PIXELFORMAT_RGBA32) : NULL;
    CHECK(rgba != NULL);
    if (rgba) for (unsigned cell = 0; cell < 64; ++cell) {
      const unsigned index = cell < 12 ? cell : cell % 3 ? cell % 4 : (cell * 7) % 12;
      const float shade = cell % 2 ? .5f : 1.f;
      const uint8_t *pixel = (const uint8_t *)rgba->pixels +
          (cell / 8 * 8 + 4) * rgba->pitch + (cell % 8 * 8 + 4) * 4;
      for (unsigned channel = 0; channel < 3; ++channel) {
        const unsigned light = (colors[index] >> (16 - channel * 8)) & 255;
        CHECK(fabsf(pixel[channel] - (255.f * .125f + light * 4 * shade)) <= 2);
      }
      CHECK(pixel[3] == 255);
    }
    SDL_DestroySurface(rgba);
    SDL_DestroySurface(pixels);
  }
  DioramaEffectBackend_Reset(device);
  for (unsigned i = 0; i < 12; ++i) ArRenderDevice_DestroyTexture(device, maps[i]);
  ArRenderDevice_DestroyTexture(device, art);
  CHECK(SDL_SetRenderTarget(renderer, previous_target));
  SDL_DestroyTexture(target);
}

static void TestPreparedLightBindings(ArRenderDevice *device) {
  CHECK(DioramaEffectBackend_PrepareSceneryLight(device));
  const ArRenderTextureDesc desc={1,1,kArRenderPixelFormat_Argb8888,
      kArRenderTextureUsage_Static,kArRenderFilter_Nearest,kArRenderBlendMode_Alpha};
  ArRenderTexture textures[10]={0};
  const uint32_t pixel=0xff40ff00;
  for(unsigned i=0;i<10;++i) {
    CHECK(ArRenderDevice_CreateTexture(device,&desc,&textures[i]));
    CHECK(ArRenderDevice_UpdateTexture(device,textures[i],NULL,&pixel,4));
  }
  PerformanceMetrics_Configure(false,false);
  PerformanceMetrics_Configure(true,false);
  PerformanceMetrics_PresentCompleted(0);
  for(unsigned i=0;i<10;++i) {
    DioramaSceneryLightEffectParams p={.illumination=textures[i],.shade={1,1,1,1}};
    CHECK(DioramaEffectBackend_BindSceneryLight(device,&p));
    CHECK(DioramaEffectBackend_Unbind(device));
    p.attributes=p.enemy_illumination=textures[i];
    CHECK(DioramaEffectBackend_BindSceneryLight(device,&p));
    CHECK(DioramaEffectBackend_Unbind(device));
  }
  PerformanceMetrics_PresentCompleted(1000000000);
  PerformanceSnapshot snapshot;
  PerformanceMetrics_Snapshot(&snapshot);
  CHECK(snapshot.ready);
  /* Texture bindings change without changing the shader pipelines. Rebinding
   * must not allocate/upload scratch pixels or submit warm-up draws. */
  CHECK(snapshot.counts[kPerformanceCount_UploadCalls]==0);
  PerformanceMetrics_Configure(false,false);
  DioramaEffectBackend_Reset(device);
  for(unsigned i=0;i<10;++i)ArRenderDevice_DestroyTexture(device,textures[i]);
  puts("prepared lighting: changing material bindings performs no warm-up uploads");
}

/* Exercise the real material shader, including compact capture coordinates.
 * A color ramp gives an independent pixel oracle for the CPU UV reference;
 * pixels outside the plume must stay identical while the interior moves. */
static void TestSceneryHeat(ArRenderDevice *device, SDL_Renderer *renderer) {
  const ArRenderTextureDesc desc={32,32,kArRenderPixelFormat_Argb8888,
      kArRenderTextureUsage_Static,kArRenderFilter_Nearest,kArRenderBlendMode_Alpha};
  ArRenderTexture art=ArRenderTexture_Invalid(),light=ArRenderTexture_Invalid();
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&art));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&light));
  uint32_t pixels[32*32],black[32*32];
  for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x) {
    pixels[y*32+x]=0xff000032u|(x*7u<<16)|(y*7u<<8);
    black[y*32+x]=0xff000000u;
  }
  CHECK(ArRenderDevice_UpdateTexture(device,art,NULL,pixels,32*sizeof(uint32_t)));
  CHECK(ArRenderDevice_UpdateTexture(device,light,NULL,black,32*sizeof(uint32_t)));
  for(unsigned compact=0;compact<2;++compact)for(unsigned tick=0;tick<3;++tick) {
    const DioramaHeat reference={.source={1000,2000,32,32},
        .bounds={{1004,2004,1028,2028}},.motion={{2.2f,.4f+tick*.7f,0,0}}};
    DioramaSceneryLightEffectParams p={.illumination=light,.shade={1,1,1,1},
        .heat=reference,.attributes_uv={0,0,1,1}};
    if(compact) {
      p.attributes_uv=(ArRenderRectF){.125f,.25f,.5f,.5f};
      p.heat.source[0] = 992;
      p.heat.source[1] = 1984;
      p.heat.source[2]=p.heat.source[3]=64;
    }
    CHECK(ArRenderDevice_Clear(device,(ArRenderColorF){0,0,0,0}));
    CHECK(DioramaEffectBackend_BindSceneryLight(device,&p));
    const ArRenderRectF dst={0,0,32,32};
    CHECK(ArRenderDevice_DrawTexture(device,art,NULL,&dst));
    CHECK(DioramaEffectBackend_Unbind(device));
    SDL_Surface *image=SDL_RenderReadPixels(renderer,NULL);
    CHECK(image!=NULL);
    unsigned moved=0,unchanged=0;
    if(image)for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x) {
      const ArRenderPointF uv=DioramaHeat_Uv(&reference,(ArRenderPointF){(x+.5f)/32,(y+.5f)/32});
      const float sx=uv.x*32,sy=uv.y*32;
      Uint8 actual[4];
      CHECK(SDL_ReadSurfacePixel(image,x,y,actual,actual+1,actual+2,actual+3));
      if(x<4||x>=28||y<4||y>=28) {
        CHECK(actual[0]==x*7&&actual[1]==y*7&&actual[2]==50);
        ++unchanged;
      } else if(fabsf(sx-roundf(sx))>.01f&&fabsf(sy-roundf(sy))>.01f) {
        CHECK(abs(actual[0]-(int)sx*7)<=1&&abs(actual[1]-(int)sy*7)<=1);
        if(actual[0]!=x*7||actual[1]!=y*7)++moved;
      }
    }
    CHECK(moved>100&&unchanged>400);
    SDL_DestroySurface(image);
  }
  DioramaEffectBackend_Reset(device);
  ArRenderDevice_DestroyTexture(device,art);
  ArRenderDevice_DestroyTexture(device,light);
  puts("scenery heat: world coordinates, compact captures and bounded distortion passed");
}

static void TestCloudLighting(ArRenderDevice *device,SDL_Renderer *renderer) {
  const ArRenderTextureDesc desc={32,32,kArRenderPixelFormat_Argb8888,
      kArRenderTextureUsage_Static,kArRenderFilter_Nearest,kArRenderBlendMode_Alpha};
  ArRenderTexture art=ArRenderTexture_Invalid(),black=ArRenderTexture_Invalid();
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&art));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&black));
  uint32_t pixels[1024],dark[1024];
  for(unsigned i=0;i<1024;++i)dark[i]=0xff000000;
  CHECK(ArRenderDevice_UpdateTexture(device,black,NULL,dark,128));
  /* Grey clouds exercise every component; isolated rays must also scatter
   * over the warm horizon and dark gaps that rejected the old material mask. */
  const uint32_t backgrounds[]={0xff808080,0xff905025,0xff121c32};
  for(unsigned background=0;background<3;++background) {
    for(unsigned i=0;i<1024;++i)pixels[i]=backgrounds[background];
    CHECK(ArRenderDevice_UpdateTexture(device,art,NULL,pixels,128));
    float original[3];
    for(unsigned c=0;c<3;++c)original[c]=((pixels[0]>>(16-c*8))&255)/255.f;
    const float luma=original[0]*.2126f+original[1]*.7152f+original[2]*.0722f;
    const float grey=1-CloudLightSmooth(.05f,.18f,original[0]-original[2]);
    const float grain=.05f+.95f*CloudLightSmooth(.06f,.34f,luma);
    unsigned changed=0;
    for(unsigned compact=0;compact<2;++compact)for(unsigned phase=0;phase<3;++phase)
        for(unsigned dim_mode=0;dim_mode<5;++dim_mode) {
      DioramaCloudLight field={.source={1000,2000,32,32},.meta={1},.regions={{
        .bounds={1004,2004,24,24},.core={9,1.3f,1.7f,.55f},
        .shape={.65f,.55f,.15f,.8f},
        .motion={-.62f,phase*.7f,DioramaCloudLight_Seed(512),4},
        .color={1,.82f,.56f,1.35f},.spill={.93f,.54f,.24f,.5f}}}};
      if(dim_mode) {
        field.meta[1]=field.background_dim[0]=.28f;
        if(dim_mode==2) {
          field.meta[0]=2;
          field.meta[1]=field.background_dim[1]=.5f;
          field.regions[1]=field.regions[0];
          field.regions[1].bounds[0]=1012;
          field.regions[1].bounds[2]=12;
          memset(field.regions[1].core,0,sizeof(field.regions[1].core));
        }
      }
      if(background) {
        field.regions[0].core[0]=0;
        field.regions[0].core[1]=0;
        field.regions[0].core[3]=0;
      }
      /* Zero light still dims the original artwork. Keep the independent
       * reference calculation below, including its full opening evaluation. */
      if(dim_mode==3)memset(field.regions[0].core,0,sizeof(field.regions[0].core));
      if(dim_mode==4)field.regions[0].color[3]=0;
      DioramaSceneryLightEffectParams p={
          .illumination=black,.shade={1,1,1,1},.cloud_light=field};
      if(compact) {
        p.attributes_uv=(ArRenderRectF){.125f,.25f,.5f,.5f};
        p.cloud_light.source[0]=992;
        p.cloud_light.source[1]=1984;
        p.cloud_light.source[2]=p.cloud_light.source[3]=64;
      }
      CHECK(DioramaEffectBackend_BindSceneryLight(device,&p));
      const ArRenderRectF dst={0,0,32,32};
      CHECK(ArRenderDevice_DrawTexture(device,art,NULL,&dst));
      CHECK(DioramaEffectBackend_Unbind(device));
      SDL_Surface *image=SDL_RenderReadPixels(renderer,NULL);
      CHECK(image);
      if(image)for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x) {
        const DioramaCloudLightRegion *r=&field.regions[0];
        const CloudLightSample sample=DioramaCloudLight_Sample(r,1000+x+.5f,2000+y+.5f);
        const float halo=1-expf(-sample.halo*r->core[1]*(.62f+.38f*grain)*grey*r->color[3]);
        const float streak=1-expf(-sample.streak*r->core[2]*r->color[3]);
        const float rim=1-expf(-sample.edge*r->core[0]*grain*grey*r->color[3]);
        const float echo=1-expf(-sample.echo*r->core[3]*
            CloudLightSmooth(.34f,.70f,luma)*r->color[3]);
        Uint8 actual[4];
        CHECK(SDL_ReadSurfacePixel(image,x,y,actual,actual+1,actual+2,actual+3));
        for(unsigned c=0;c<3;++c) {
          float dim=0;
          for(unsigned j=0;j<(unsigned)field.meta[0];++j) {
            const float *bounds=field.regions[j].bounds;
            dim=fmaxf(dim,CloudLightDimming((1000+x+.5f-bounds[0])/bounds[2],
                (2000+y+.5f-bounds[1])/bounds[3],field.background_dim[j]));
          }
          float expected=original[c]*(1-dim);
          expected+=(r->spill[c]-expected)*halo;
          expected+=(r->spill[c]*.2f+r->color[c]*.8f-expected)*streak;
          expected+=(r->color[c]-expected)*rim;
          expected+=(r->spill[c]*.35f+r->color[c]*.65f-expected)*echo;
          CHECK(abs((int)actual[c]-(int)lroundf(expected*255))<=1);
        }
        if(actual[0]>original[0]*255+12)++changed;
        CHECK(actual[3]==255);
      }
      SDL_DestroySurface(image);
    }
    CHECK(changed>20);
  }
  DioramaEffectBackend_Reset(device);
  ArRenderDevice_DestroyTexture(device,art);
  ArRenderDevice_DestroyTexture(device,black);
  puts("Cloud material: GPU/C parity, dim-before-light, dimming-only/zero intensity, feathered "
       "overlap, warm/dark scattering, compact mapping and alpha passed.");
}

static void TestSceneryIllumination(ArRenderDevice *device, SDL_Renderer *renderer) {
  CHECK(DioramaEffectBackend_PrepareSceneryLight(device));
  const ArRenderTextureDesc desc = {.width = 2,
                                    .height = 2,
                                    .format = kArRenderPixelFormat_Argb8888,
                                    .usage = kArRenderTextureUsage_Streaming,
                                    .filter = kArRenderFilter_Nearest,
                                    .blend = kArRenderBlendMode_Alpha};
  ArRenderTexture art=ArRenderTexture_Invalid(),light=ArRenderTexture_Invalid();
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&art));
  CHECK(ArRenderDevice_CreateTexture(device,&desc,&light));
  const uint32_t pixels[]={0xff805020,0xff000000,0x80805020,0x00805020};
  CHECK(ArRenderDevice_UpdateTexture(device,art,NULL,pixels,8));
  const uint32_t lights[]={0xff000000,0xff303030,0xff30180c,0xffc06030,0xffffffff};
  const float ambient[]={.25f,0,1};
  for(unsigned source=0;source<sizeof(lights)/sizeof(lights[0]);++source) {
    const uint32_t map[]={lights[source],lights[source],lights[source],lights[source]};
    CHECK(ArRenderDevice_UpdateTexture(device,light,NULL,map,8));
    for(unsigned dim=0;dim<3;++dim) for(unsigned mode=0;mode<2;++mode) {
      CHECK(ArRenderDevice_Clear(device,(ArRenderColorF){0,0,0,0}));
      const DioramaSceneryLightEffectParams params={.illumination=light,.texel_width=.5f,
          .texel_height=.5f,.shade={1,1,1,1},.mode=mode};
      CHECK(DioramaEffectBackend_BindSceneryLight(device,&params));
      const ArRenderRectF dst={0,0,32,32};
      const ArRenderDrawState state={.flags=kArRenderDrawState_Blend|kArRenderDrawState_Tint,
          .blend=kArRenderBlendMode_Alpha,.tint={ambient[dim],ambient[dim],ambient[dim],1}};
      CHECK(ArRenderDevice_DrawTextureWithState(device,art,NULL,&dst,&state));
      CHECK(DioramaEffectBackend_Unbind(device));
      SDL_Surface *image=SDL_RenderReadPixels(renderer,NULL);
      CHECK(image!=NULL);
      if(image) for(unsigned p=0;p<4;++p) {
        Uint8 actual[4];
        CHECK(SDL_ReadSurfacePixel(image,(p%2)*16+8,(p/2)*16+8,actual,actual+1,actual+2,actual+3));
        for(unsigned c=0;c<3;++c) {
          const unsigned shift=16-8*c;
          const float illumination=fminf(4,ambient[dim]+4*((lights[source]>>shift)&255)/255.0f);
          const float alpha=(pixels[p]>>24)/255.0f;
          const int expected=(int)lroundf(fminf(255,((pixels[p]>>shift)&255)*illumination)*alpha);
          CHECK(abs(actual[c]-expected)<=2);
        }
      }
      SDL_DestroySurface(image);
    }
  }
  /* A nonuniform map catches axis flips and cropped intermediate targets.
   * The right/bottom quadrant is unlit even when its draw fills the target. */
  const uint32_t gray[]={0xff808080,0xff808080,0xff808080,0xff808080};
  const uint32_t spatial[]={0xff300000,0xff003000,0xff000030,0xff000000};
  CHECK(ArRenderDevice_UpdateTexture(device,art,NULL,gray,8));
  CHECK(ArRenderDevice_UpdateTexture(device,light,NULL,spatial,8));
  for (unsigned crop=0;crop<2;++crop) {
    CHECK(ArRenderDevice_Clear(device,(ArRenderColorF){0,0,0,0}));
    const DioramaSceneryLightEffectParams p={.illumination=light,.shade={1,1,1,1},
        .light_uv=crop?(ArRenderRectF){.75f,.75f,.25f,.25f}:(ArRenderRectF){0,0,1,1}};
    CHECK(DioramaEffectBackend_BindSceneryLight(device,&p));
    const ArRenderRectF dst={0,0,32,32};
    const ArRenderDrawState state={.flags=kArRenderDrawState_Tint|kArRenderDrawState_Blend,
        .tint={0,0,0,1},.blend=kArRenderBlendMode_Alpha};
    CHECK(ArRenderDevice_DrawTextureWithState(device,art,NULL,&dst,&state));
    CHECK(DioramaEffectBackend_Unbind(device));
    SDL_Surface *image=SDL_RenderReadPixels(renderer,NULL);
    CHECK(image!=NULL);
    if(image) for(unsigned point=0;point<4;++point) {
      Uint8 rgb[4];
      CHECK(SDL_ReadSurfacePixel(image,point%2?30:1,point/2?30:1,rgb,rgb+1,rgb+2,rgb+3));
      for(unsigned c=0;c<3;++c) CHECK(abs(rgb[c]-(!crop&&point==c?96:0))<=1);
    }
    SDL_DestroySurface(image);
  }
  DioramaEffectBackend_Reset(device);
  ArRenderDevice_DestroyTexture(device,light);
  ArRenderDevice_DestroyTexture(device,art);
  puts("scenery illumination: original palette restoration, colored light, zero ambient, "
       "saturation and transparency checked");
}

/* Compare filtered priority bands with a native per-pixel priority resolve.
 * The low and high submissions surround a solid sprite, just like OBJ2 in
 * Kassandora. In particular, identical opaque terrain on opposite sides of a
 * priority boundary must stay opaque; two independently filtered .5 alphas
 * leave .25 background showing through. */
static void TestPrioritySurface(ArRenderDevice *device, SDL_Renderer *renderer, bool illumination) {
  CHECK(DioramaEffectBackend_IsAvailable(device, kDioramaEffect_PrioritySurface));
  ArRenderTexture atlas = ArRenderTexture_Invalid();
  const ArRenderTextureDesc desc = {
    .width = 2, .height = 4, .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Streaming,
    .filter = kArRenderFilter_Nearest, .blend = kArRenderBlendMode_Alpha,
  };
  CHECK(ArRenderDevice_CreateTexture(device, &desc, &atlas));
  ArRenderTexture light=ArRenderTexture_Invalid();
  if (illumination) {
    CHECK(ArRenderDevice_CreateTexture(device,&desc,&light));
    const uint32_t black[8]={0};
    CHECK(ArRenderDevice_UpdateTexture(device,light,NULL,black,8));
  }
  const uint32_t patterns[][8] = {
    // Red terrain split vertically; the reported dark seam.
    {0xffff0000, 0, 0xffff0000, 0, 0, 0xffff0000, 0, 0xffff0000},
    // Different colors and a diagonal priority junction.
    {0xffff0000, 0, 0, 0xffff0000, 0, 0xff00ff00, 0xff00ff00, 0},
    // A real transparent corner must continue to expose the blue backdrop.
    {0xffff0000, 0, 0, 0, 0, 0xff00ff00, 0xff00ff00, 0},
    // An authored opaque backing underneath high-band pixels.
    {0xffff0000, 0xff000000, 0xff000000, 0xffff0000,
      0, 0xff00ff00, 0xff00ff00, 0},
    // Capture color math can carry partial alpha despite opaque layer knobs.
    {0xffff0000, 0, 0, 0xffff0000, 0, 0x8000ff00, 0x8000ff00, 0},
    // Bloodpool: low-priority water tops above high-priority lower water.
    {0xff702850, 0xff702850, 0, 0, 0, 0, 0xff702850, 0xff702850},
    // The priority boundary can also join different shades of the water art.
    {0xffa84870, 0xffa84870, 0, 0, 0, 0, 0xff702850, 0xff702850},
  };
  const int32_t indices[] = {0, 1, 2, 0, 2, 3};
  const ArRenderDrawState blend = {
    .flags = kArRenderDrawState_Blend, .blend = kArRenderBlendMode_Alpha,
  };
  int maximum_error = 0;
  for (unsigned pattern = 0; pattern < sizeof(patterns)/sizeof(patterns[0]); pattern++) {
    CHECK(ArRenderDevice_UpdateTexture(device, atlas, NULL, patterns[pattern], 8));
    for (int sprite = 0; sprite < 6; sprite++) {
      const float sa = sprite == 3 ? 0 : sprite >= 4 ? 0.5f : (float)sprite / 2;
      const float coverage = sprite == 3 ? 0.375f : 1;
      const bool mist = sprite >= 4, reflection = sprite == 5;
      for (int phase = 0; phase <= 4; phase++) {
        const bool water = pattern >= 5;
        const float fx = water ? 0.375f : phase * 0.25f;
        const float fy = water ? phase * 0.25f : 0.375f;
        const float u = (3.5f + fx) / 8, v = (3.5f + fy) / 8;
        ArRenderVertex2D verts[4] = {
          {{0, 0}, {1, 1, 1, 1}, {u, v}},
          {{32, 0}, {1, 1, 1, 1}, {u, v}},
          {{32, 32}, {1, 1, 1, 1}, {u, v}},
          {{0, 32}, {1, 1, 1, 1}, {u, v}},
        };
        for (int i = 0; i < 4; i++) verts[i].color.a = coverage;
        CHECK(ArRenderDevice_Clear(device, (ArRenderColorF){0, 0, 1, 1}));
        for (int band = 0; band < 2; band++) {
          const DioramaPrioritySurfaceEffectParams params = {2, 2, band != 0};
          if (illumination) {
            const DioramaSceneryLightEffectParams lit={.illumination=light,
                .priority=params,.mode=2,.shade={1,1,1,1}};
            CHECK(DioramaEffectBackend_BindSceneryLight(device,&lit));
          } else CHECK(DioramaEffectBackend_BindPrioritySurface(device, &params));
          CHECK(ArRenderDevice_DrawGeometryWithState(
              device, atlas, verts, 4, indices, 6, &blend));
          CHECK(DioramaEffectBackend_Unbind(device));
          if (!band && sa > 0) {
            ArRenderVertex2D actor[4];
            memcpy(actor, verts, sizeof(actor));
            for (int i = 0; i < 4; i++) actor[i].color = (ArRenderColorF){1, 1, 1, sa};
            CHECK(ArRenderDevice_DrawGeometryWithState(device,
                ArRenderTexture_Invalid(), actor, 4, indices, 6, &blend));
          }
          if ((!band && mist) || (band && reflection)) {
            // Ordinary callbacks after Unbind: mist before high water,
            // additive reflections after it. Neither is shaded as terrain.
            const ArRenderRectF rect = {0, 0, 32, 32};
            CHECK(ArRenderDevice_DrawSolidRect(device, &rect,
                band ? (ArRenderColorF){0.04f, 0.06f, 0.08f, 1}
                     : (ArRenderColorF){0.12f, 0.20f, 0.28f, 0.25f},
                band ? kArRenderBlendMode_Add : kArRenderBlendMode_Alpha));
          }
        }
        SDL_Surface *surface = SDL_RenderReadPixels(renderer, NULL);
        CHECK(surface != NULL);
        Uint8 r = 0, g = 0, b = 0, a = 0;
        if (surface) CHECK(SDL_ReadSurfacePixel(surface, 16, 16, &r, &g, &b, &a));
        float expected[3] = {0};
        for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) {
          const int p = y * 2 + x;
          const uint32_t l = patterns[pattern][p], h = patterns[pattern][p+4];
          const float la = (float)(l >> 24) / 255, ha = (float)(h >> 24) / 255;
          const float weight = (x ? fx : 1-fx) * (y ? fy : 1-fy);
          for (int channel = 0; channel < 3; channel++) {
            const int shift = 16 - channel * 8;
            float c = channel == 2 ? 1 : 0;
            c = ((l >> shift) & 255) / 255.0f * la + c * (1-la);
            c = sa + c * (1-sa); // white sprite between the two priorities
            if (mist) c = (0.12f + channel * 0.08f) * 0.25f + c * 0.75f;
            c = ((h >> shift) & 255) / 255.0f * ha + c * (1-ha);
            // The outer geometry AA fringe fades the joined surface once.
            c = c * coverage + (channel == 2 ? 1-coverage : 0);
            expected[channel] += c * weight;
          }
        }
        const int actual[] = {r, g, b};
        for (int channel = 0; channel < 3; channel++) {
          if (reflection)
            expected[channel] = fminf(1, expected[channel] + 0.04f + channel * 0.02f);
          const int delta = abs(actual[channel] - (int)lroundf(expected[channel] * 255));
          if (delta > maximum_error) maximum_error = delta;
          CHECK(delta <= 2);
        }
        CHECK(a == 255);
        SDL_DestroySurface(surface);
      }
    }
  }
  printf("priority surface (illumination=%d) max-channel-delta=%d\n", illumination, maximum_error);
  ArRenderDevice_DestroyTexture(device, atlas);
  DioramaEffectBackend_Reset(device);
  if (illumination) ArRenderDevice_DestroyTexture(device,light);
}

/* Full-add scenes resolve the subscreen winner before splitting its captures.
 * Compare their filtered sum over a main-screen color with that native resolve,
 * including a sprite behind high-priority water and in front of low terrain. */
static void TestPrioritySurfaceAdditive(ArRenderDevice *device, SDL_Renderer *renderer) {
  ArRenderTexture atlas = ArRenderTexture_Invalid();
  const ArRenderTextureDesc desc = {
    .width = 2, .height = 4, .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Streaming,
    .filter = kArRenderFilter_Nearest, .blend = kArRenderBlendMode_Add,
  };
  CHECK(ArRenderDevice_CreateTexture(device, &desc, &atlas));
  const uint32_t patterns[][8] = {
    // Continuous Marahna water, crossing a horizontal priority boundary.
    {0xff607030, 0xff607030, 0, 0, 0, 0, 0xff607030, 0xff607030},
    // Different colors, including a low-plane backing below high pixels.
    {0xff607030, 0xff607030, 0xff204060, 0xff204060,
      0, 0, 0xff304080, 0xff304080},
    // Real transparent space and captured partial coverage remain intact.
    {0xff607030, 0xff607030, 0, 0, 0, 0, 0, 0x80304080},
  };
  const float tint[3] = {0.9f, 0.8f, 0.7f};
  const float actor_color[3] = {0.25f, 0.4f, 0.6f};
  const int32_t indices[] = {0, 1, 2, 0, 2, 3};
  const ArRenderDrawState blend = {
    .flags = kArRenderDrawState_Blend, .blend = kArRenderBlendMode_Add,
  };
  int maximum_error = 0;
  for (unsigned pattern = 0; pattern < sizeof(patterns)/sizeof(patterns[0]); pattern++)
  for (int actor = 0; actor < 2; actor++)
  for (int fringe = 0; fringe < 2; fringe++)
  for (int bright = 0; bright < 2; bright++)
  for (int phase = 0; phase <= 4; phase++) {
    uint32_t captures[8];
    memcpy(captures, patterns[pattern], sizeof(captures));
    // The actor occupies the right column. The high band hides its lower
    // portion; low scenery behind the actor is absent from the capture.
    if (actor) captures[1] = captures[3] = 0;
    CHECK(ArRenderDevice_UpdateTexture(device, atlas, NULL, captures, 8));
    const float coverage = fringe ? 0.375f : 1;
    const float fx = 0.375f, fy = phase * 0.25f;
    const float u = (3.5f + fx) / 8, v = (3.5f + fy) / 8;
    const float main_color[3] = {bright ? 0.8f : 0.08f,
                               bright ? 0.65f : 0.12f,
                               bright ? 0.7f : 0.16f};
    float expected[3] = {main_color[0], main_color[1], main_color[2]};
    float actor_coverage = 0;
    for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) {
      const int p = y * 2 + x;
      const uint32_t l = captures[p], h = captures[p+4];
      const float la = (l >> 24) / 255.0f, ha = (h >> 24) / 255.0f;
      const float weight = (x ? fx : 1-fx) * (y ? fy : 1-fy);
      const float visible_actor = actor && x ? 1-ha : 0;
      actor_coverage += visible_actor * weight * coverage;
      for (int channel = 0; channel < 3; channel++) {
        const int shift = 16-channel*8;
        const float sub = tint[channel] *
            (((l >> shift) & 255) / 255.0f * la * (1-ha) +
             ((h >> shift) & 255) / 255.0f * ha) +
            actor_color[channel] * visible_actor;
        expected[channel] += sub * weight * coverage;
      }
    }
    ArRenderVertex2D verts[4] = {
      {{0, 0}, {tint[0], tint[1], tint[2], coverage}, {u, v}},
      {{32, 0}, {tint[0], tint[1], tint[2], coverage}, {u, v}},
      {{32, 32}, {tint[0], tint[1], tint[2], coverage}, {u, v}},
      {{0, 32}, {tint[0], tint[1], tint[2], coverage}, {u, v}},
    };
    CHECK(ArRenderDevice_Clear(device,
        (ArRenderColorF){main_color[0], main_color[1], main_color[2], 1}));
    for (int band = 0; band < 2; band++) {
      const DioramaPrioritySurfaceEffectParams params = {2, 2, band != 0, true};
      CHECK(DioramaEffectBackend_BindPrioritySurface(device, &params));
      CHECK(ArRenderDevice_DrawGeometryWithState(
          device, atlas, verts, 4, indices, 6, &blend));
      CHECK(DioramaEffectBackend_Unbind(device));
      if (!band && actor) {
        const ArRenderRectF rect = {0, 0, 32, 32};
        CHECK(ArRenderDevice_DrawSolidRect(device, &rect,
            (ArRenderColorF){actor_color[0], actor_color[1], actor_color[2],
                             actor_coverage}, kArRenderBlendMode_Add));
      }
    }
    SDL_Surface *surface = SDL_RenderReadPixels(renderer, NULL);
    CHECK(surface != NULL);
    Uint8 r = 0, g = 0, b = 0, a = 0;
    if (surface) CHECK(SDL_ReadSurfacePixel(surface, 16, 16, &r, &g, &b, &a));
    const int actual[] = {r, g, b};
    for (int channel = 0; channel < 3; channel++) {
      const int delta = abs(actual[channel] -
          (int)lroundf(fminf(1, expected[channel])*255));
      if (delta > maximum_error) maximum_error = delta;
      CHECK(delta <= 2);
    }
    CHECK(a == 255);
    SDL_DestroySurface(surface);
  }
  printf("additive priority surface max-channel-delta=%d\n", maximum_error);
  ArRenderDevice_DestroyTexture(device, atlas);
  DioramaEffectBackend_Reset(device);
}

static void TestSimShadowEffect(ArRenderDevice *device) {
  const SimShadowBlurEffectParams horizontal = {
    .texel_x = 1.0f / 320.0f,
    .texel_y = 0.0f,
    .radius = 5.0f,
  };
  const SimShadowBlurEffectParams vertical = {
    .texel_x = 0.0f,
    .texel_y = 1.0f / 240.0f,
    .radius = 5.0f,
  };
  CHECK(SimShadowEffectBackend_IsAvailable(device));
  CHECK(SimShadowEffectBackend_BindBlur(device, &horizontal));
  CHECK(SimShadowEffectBackend_Unbind(device));
  CHECK(SimShadowEffectBackend_BindBlur(device, &vertical));
  CHECK(SimShadowEffectBackend_Unbind(device));

  SimShadowEffectBackend_Reset(device);
  CHECK(SimShadowEffectBackend_IsAvailable(device));
  CHECK(SimShadowEffectBackend_BindBlur(device, &horizontal));
  CHECK(SimShadowEffectBackend_Unbind(device));
  SimShadowEffectBackend_Reset(device);
}

static void TestCrtPost(ArRenderDevice *device) {
  CrtPostConfig config = {
    .enabled = true,
    .curvature = 0.12f,
    .scanline_depth = 0.30f,
    .mask_strength = 0.18f,
    .aberration = 0.10f,
    .bandwidth = 0.25f,
    .vignette = 0.20f,
    .brightness = 1.10f,
  };
  const ArRenderRectI image = {0, 0, 32, 32};
  const ArRenderExtentI output = {1920, 1200};
  ArRenderExtentI target = CrtPost_TargetExtent(&config, output);
  CHECK(target.width == 1920 && target.height == 1200);
  config.resolution = kRenderResolution_480p;
  target = CrtPost_TargetExtent(&config, output);
  CHECK(target.width == 768 && target.height == 480);
  target = CrtPost_TargetExtent(&config, (ArRenderExtentI){800, 400});
  CHECK(target.width == 800 && target.height == 400);
  config.resolution = kRenderResolution_Native;

  CHECK(CrtPost_Begin(device, &config));
  CHECK(ArRenderTexture_IsValid(CrtPost_BaseTarget()));
  CHECK(ArRenderDevice_Clear(
      device, (ArRenderColorF){0.1f, 0.2f, 0.3f, 1.0f}));
  ArRenderRectI resolved = CrtPost_End(device, 256, 224, image);
  CHECK(resolved.x == image.x && resolved.y == image.y &&
        resolved.w == image.w && resolved.h == image.h);
  CHECK(!ArRenderTexture_IsValid(CrtPost_BaseTarget()));
  CHECK(!SessionFatal_Requested());

  CrtPost_Shutdown(device);
  CHECK(CrtPost_Begin(device, &config));
  (void)CrtPost_End(device, 256, 224, image);
  CHECK(!SessionFatal_Requested());
  CrtPost_Shutdown(device);
}

static SDL_Surface *CloudImage(ArRenderDevice *device, SDL_Renderer *renderer,
    ArRenderTexture texture, const SimCloudEffectParams *params, bool gpu, float coverage) {
  const int32_t indices[6] = {0, 1, 2, 0, 2, 3};
  const ArRenderDrawState state = {
    .flags = kArRenderDrawState_Address,
    .address_u = kArRenderTextureAddressMode_Wrap,
    .address_v = kArRenderTextureAddressMode_Wrap,
  };
  const ArRenderVertex2D base[4] = {
    {{0, 0}, {1, 1, 1, coverage}, {-0.12f, 0.04f}},
    {{32, 0}, {1, 1, 1, 0}, {0.87f, 0.17f}},
    {{32, 32}, {1, 1, 1, 0.73f * coverage}, {0.94f, 0.91f}},
    {{0, 32}, {1, 1, 1, coverage}, {-0.06f, 0.85f}},
  };
  CHECK(ArRenderDevice_Clear(device, (ArRenderColorF){0.05f, 0.34f, 0.7f, 1}));
  if (gpu) {
    CHECK(SimCloudEffectBackend_Bind(device, params));
    CHECK(ArRenderDevice_DrawGeometryWithState(device, texture, base, 4, indices, 6, &state));
    CHECK(SimCloudEffectBackend_Unbind(device));
  } else {
    for (int layer = 0; layer < kSimCloudEffectSamples; layer++) {
      ArRenderVertex2D vertices[4];
      memcpy(vertices, base, sizeof(vertices));
      for (int p = 0; p < 4; p++) {
        vertices[p].tex_coord.x = base[p].tex_coord.x * params->samples[layer].scale +
            params->samples[layer].offset_x;
        vertices[p].tex_coord.y = base[p].tex_coord.y * params->samples[layer].scale +
            params->samples[layer].offset_y;
        vertices[p].color.a *= params->samples[layer].opacity;
      }
      CHECK(ArRenderDevice_DrawGeometryWithState(device, texture, vertices, 4, indices, 6, &state));
    }
  }
  SDL_Surface *raw = SDL_RenderReadPixels(renderer, NULL);
  SDL_Surface *rgba = raw ? SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32) : NULL;
  SDL_DestroySurface(raw);
  CHECK(rgba != NULL);
  return rgba;
}

static void TestSimCloudEffect(ArRenderDevice *device, SDL_Renderer *renderer) {
  SimCloudEffectParams params = {.samples = {
    {4, 0.17f, 0.32f, 1}, {2.7f, 0.68f, 0.81f, 0.85f}, {6.3f, 0.74f, 0.29f, 0.7f},
  }};
  CHECK(SimCloudEffectBackend_IsAvailable(device));
  CHECK(SimCloudEffectBackend_Bind(device, &params));
  CHECK(SimCloudEffectBackend_Unbind(device));
  CHECK(!SimCloudEffectBackend_Bind(device, NULL));
  SimCloudEffectParams invalid = params;
  invalid.samples[2].scale = NAN;
  CHECK(!SimCloudEffectBackend_Bind(device, &invalid));
  CHECK(SimCloudEffectBackend_Unbind(device));
  invalid = params;
  invalid.samples[0].opacity = -1;
  CHECK(!SimCloudEffectBackend_Bind(device, &invalid));
  invalid.samples[0].opacity = 2;
  CHECK(!SimCloudEffectBackend_Bind(device, &invalid));
  invalid = params;
  invalid.samples[1].offset_y = INFINITY;
  CHECK(!SimCloudEffectBackend_Bind(device, &invalid));
  CHECK(SimCloudEffectBackend_Unbind(device));
  ArRenderDevice unsupported = {0};
  CHECK(!SimCloudEffectBackend_IsAvailable(&unsupported));
  CHECK(!SimCloudEffectBackend_Unbind(&unsupported));
  SimCloudEffectBackend_Reset(&unsupported);
  CHECK(SimCloudEffectBackend_IsAvailable(device));
  SimCloudEffectBackend_Reset(device);
  CHECK(SimCloudEffectBackend_IsAvailable(device));

  uint32_t pixels[16 * 16];
  for (int i = 0; i < 16 * 16; i++)
    pixels[i] = ((uint32_t)(i * 43 % 256) << 24) | 0x00f0f5ffu;
  const ArRenderTextureDesc desc = {
    .width = 16, .height = 16, .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Static, .filter = kArRenderFilter_Linear,
    .blend = kArRenderBlendMode_Alpha,
  };
  ArRenderTexture texture = ArRenderTexture_Invalid();
  CHECK(ArRenderDevice_CreateTexture(device, &desc, &texture));
  CHECK(ArRenderDevice_UpdateTexture(device, texture, NULL, pixels, 16 * sizeof(uint32_t)));
  for (int phase = 0; phase < 6; phase++) {
    params.samples[0].offset_x += 0.173f;
    params.samples[1].offset_y -= 0.247f;
    const float coverage = (float)phase / 5.0f;
    SDL_Surface *a = CloudImage(device, renderer, texture, &params, false, coverage);
    SDL_Surface *b = CloudImage(device, renderer, texture, &params, true, coverage);
    int maximum = 0;
    if (a && b) {
      for (int y = 0; y < a->h; y++)
        for (int x = 0; x < a->w * 4; x++) {
          int difference = abs(((uint8_t *)a->pixels)[y * a->pitch + x] -
              ((uint8_t *)b->pixels)[y * b->pitch + x]);
          if (difference > maximum) maximum = difference;
        }
      /* Three 8-bit target writes round between banks; one shader rounds
       * once. Allow that bounded difference, never a changed bank/coverage. */
      CHECK(maximum <= 3);
      if (!phase) CHECK(maximum == 0);
    }
    printf("cloud composition phase=%d max-channel-delta=%d\n", phase, maximum);
    SDL_DestroySurface(a);
    SDL_DestroySurface(b);
  }
  ArRenderDevice_DestroyTexture(device, texture);
  SimCloudEffectBackend_Reset(device);
  CHECK(SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "AR_SIM3D_CLOUD_GPU", "0", true));
  CHECK(!SimCloudEffectBackend_IsAvailable(device));
  SimCloudEffectBackend_Reset(device);
  CHECK(SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), "AR_SIM3D_CLOUD_GPU"));
  CHECK(SimCloudEffectBackend_IsAvailable(device));
  SimCloudEffectBackend_Reset(device);
}

static void TestSceneResolve(ArRenderDevice *device, SDL_Renderer *renderer) {
  const ArRenderTextureDesc desc = {
    .width = 32, .height = 32, .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Streaming, .filter = kArRenderFilter_Linear,
    .blend = kArRenderBlendMode_Opaque,
  };
  ArRenderTexture texture;
  const bool created = ArRenderDevice_CreateTexture(device, &desc, &texture);
  CHECK(created);
  if (!created) return;
  uint32_t pixels[32 * 32];
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 32; ++x)
      pixels[y * 32 + x] = x >= y ? UINT32_MAX : 0xff000000;
  CHECK(ArRenderDevice_UpdateTexture(device, texture, NULL, pixels, 32 * 4));
  const ArRenderRectF source = {0, 0, 32, 32};
  unsigned fxaa_diagonal = 0;
  const struct {
    ArRenderSceneResolve mode;
    ArRenderRectF source;
    ArRenderRectF destination;
  } cases[] = {
    {kArRenderSceneResolve_Fxaa, {0, 0, 32, 32}, {0, 0, 32, 32}},
    {kArRenderSceneResolve_Downsample, {0, 0, 32, 32}, {0, 0, 8, 8}},
    {kArRenderSceneResolve_Smaa, {0, 0, 32, 32}, {0, 0, 32, 32}},
    {kArRenderSceneResolve_Smaa, {8, 8, 16, 16}, {0, 0, 32, 32}},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    const int size = (int)cases[i].destination.w;
    const ArRenderDrawState state = {
      .flags = kArRenderDrawState_Filter | kArRenderDrawState_SceneResolve,
      .filter = kArRenderFilter_Linear, .scene_resolve = cases[i].mode,
    };
    CHECK(ArRenderDevice_DrawTextureWithState(
        device, texture, &cases[i].source, &cases[i].destination, &state));
    SDL_Surface *result = SDL_RenderReadPixels(renderer, NULL);
    CHECK(result);
    if (result) {
      Uint8 r, g, b, a;
      CHECK(SDL_ReadSurfacePixel(result, size / 2, size / 2, &r, &g, &b, &a) &&
            r > 128 && r < 248 && r == g && r == b && a == 255);
      if (cases[i].mode == kArRenderSceneResolve_Fxaa) fxaa_diagonal = r;
      if (cases[i].mode == kArRenderSceneResolve_Smaa) {
        const ArSdlRenderBackend *backend = device->context;
        CHECK(backend->smaa.width == (int)cases[i].source.w && backend->smaa.blend_pass);
        if (cases[i].source.w == 32) CHECK(r != fxaa_diagonal);
      }
      CHECK(SDL_ReadSurfacePixel(result, size - 1, 0, &r, &g, &b, &a) && r == 255);
      SDL_DestroySurface(result);
    }
  }
  const ArRenderRectF destination = {0, 0, 32, 32};
  ArSdlRenderBackend *backend = device->context;
  const bool smaa_unavailable = backend->smaa.unavailable;
  backend->smaa.unavailable = true;
  const ArRenderDrawState fallback = {
    .flags = kArRenderDrawState_Filter | kArRenderDrawState_SceneResolve,
    .filter = kArRenderFilter_Linear, .scene_resolve = kArRenderSceneResolve_Smaa,
  };
  CHECK(ArRenderDevice_DrawTextureWithState(device, texture, &source, &destination, &fallback));
  backend->smaa.unavailable = smaa_unavailable;
  SDL_Surface *filtered = SDL_RenderReadPixels(renderer, NULL);
  CHECK(filtered);
  if (filtered) {
    Uint8 r, g, b, a;
    CHECK(SDL_ReadSurfacePixel(filtered, 16, 16, &r, &g, &b, &a) && r == fxaa_diagonal);
    SDL_DestroySurface(filtered);
  }
  CHECK(ArRenderDevice_DrawTexture(device, texture, &source, &destination));
  SDL_Surface *plain = SDL_RenderReadPixels(renderer, NULL);
  CHECK(plain);
  if (plain) {
    Uint8 r, g, b, a;
    CHECK(SDL_ReadSurfacePixel(plain, 16, 16, &r, &g, &b, &a) && r == 255 && a == 255);
    SDL_DestroySurface(plain);
  }
  ArRenderDevice_DestroyTexture(device, texture);
}

static void TestHdMode7Reset(ArRenderDevice *device) {
  static SrPpuMode7Packet packet;
  packet.width = 8;
  packet.scale = 4;
  packet.rows = 1;
  ArRenderTexture overlay = ArRenderTexture_Invalid();
  int scale = 0;
  CHECK(ArSdlHdMode7_Prepare(device));
  CHECK(ArSdlHdMode7_Resolve(device, &packet, 8, &overlay, &scale));
  CHECK(ArRenderTexture_IsValid(overlay) && scale == 2);
  ArSdlHdMode7_Reset();
  CHECK(!ArSdlHdMode7_Resolve(device, &packet, 8, &overlay, &scale));
  CHECK(ArSdlHdMode7_Prepare(device));
  packet.scale = 1;
  CHECK(!ArSdlHdMode7_Resolve(device, &packet, 8, &overlay, &scale));
  packet.scale = 4;
  CHECK(ArSdlHdMode7_Resolve(device, &packet, 8, &overlay, &scale));
  ArSdlHdMode7_Reset();
}

int main(void) {
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    fprintf(stderr, "render_effect_backends_sdl_test: SKIP - %s\n",
            SDL_GetError());
    return kSkip;
  }
  SDL_Window *window = SDL_CreateWindow(
      "render effect backends test", 32, 32, SDL_WINDOW_HIDDEN);
  SDL_Renderer *renderer = window ? CreateGpuRenderer(window) : NULL;
  if (!window || !renderer) {
    fprintf(stderr,
            "render_effect_backends_sdl_test: SKIP - no GPU renderer (%s)\n",
            SDL_GetError());
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return kSkip;
  }

  ArRenderDevice device = {0};
  ArSdlRenderBackend backend = {0};
  CHECK(ArSdlRenderBackend_Bind(&device, &backend, renderer));
  TestSceneResolve(&device, renderer);
  TestDioramaEffects(&device);
  TestNativeBloom(&device,renderer);
  TestRimExposure(&device, renderer);
  TestActorIllumination(&device,renderer);
  TestActorBlurExposure(&device,renderer);
  TestPreparedLightBindings(&device);
    TestSceneryLightBindings(&device, renderer);
  TestSceneryIllumination(&device, renderer);
  TestCloudLighting(&device,renderer);
    TestSceneryHeat(&device, renderer);
  TestPrioritySurface(&device, renderer, false);
  TestPrioritySurface(&device, renderer, true);
  TestPrioritySurfaceAdditive(&device, renderer);
  TestSimShadowEffect(&device);
  TestSimCloudEffect(&device, renderer);
  TestCrtPost(&device);
  /* Reset/recreate other effects first: shader pointer reuse must never select
   * a stale pipeline for the cloud composite. Repeat to cover both orders. */
  TestSimCloudEffect(&device, renderer);

  ArSdlRenderBackend_Destroy(&device);
  SDL_DestroyRenderer(renderer);
  /* The shipping adapter submits through an offscreen renderer, unlike the
   * externally owned renderer above. Exercise warm-up and pixel parity there
   * too, including restoration of its adapter-owned default target. */
  CHECK(ArSdlRenderBackend_CreateForWindow(&device, window, NULL));
  if (ArRenderDevice_IsReady(&device)) {
    renderer = ArSdlRenderBackend_Renderer(&device);
    TestSceneResolve(&device, renderer);
    TestDioramaEffects(&device);
  TestNativeBloom(&device,renderer);
    TestRimExposure(&device, renderer);
    TestActorIllumination(&device,renderer);
    TestActorBlurExposure(&device,renderer);
    TestPreparedLightBindings(&device);
    TestSceneryLightBindings(&device, renderer);
    TestSceneryIllumination(&device, renderer);
  TestCloudLighting(&device,renderer);
    TestSceneryHeat(&device, renderer);
    TestPrioritySurface(&device, renderer, false);
    TestPrioritySurface(&device, renderer, true);
    TestPrioritySurfaceAdditive(&device, renderer);
    TestSimShadowEffect(&device);
    TestSimCloudEffect(&device, renderer);
    TestCrtPost(&device);
    TestHdMode7Reset(&device);
    TestSimCloudEffect(&device, renderer);
    const char *driver = ArSdlRenderBackend_GpuDriver(&device);
    CHECK(driver && ArSdlRenderBackend_HasGpuDriver(driver));
    ArSdlRenderBackend_Destroy(&device);
  }
  CHECK(!ArSdlRenderBackend_HasGpuDriver(NULL));
  CHECK(!ArSdlRenderBackend_HasGpuDriver("not-a-gpu-driver"));
  CHECK(ArSdlRenderBackend_GpuDriver(&device) == NULL);
  /* A Graphics API choice that cannot start must still produce a working
   * output through SDL's own order, on the same window. */
  CHECK(ArSdlRenderBackend_CreateForWindow(&device, window, "not-a-gpu-driver"));
  if (ArRenderDevice_IsReady(&device)) {
    const char *driver = ArSdlRenderBackend_GpuDriver(&device);
    CHECK(driver && ArSdlRenderBackend_HasGpuDriver(driver));
    TestCrtPost(&device);
    ArSdlRenderBackend_Destroy(&device);
  }
  SDL_DestroyWindow(window);
  SDL_Quit();

  if (s_failures) {
    fprintf(stderr, "render_effect_backends_sdl_test: %d failure(s)\n",
            s_failures);
    return 1;
  }
  printf("render_effect_backends_sdl_test: OK\n");
  return 0;
}
