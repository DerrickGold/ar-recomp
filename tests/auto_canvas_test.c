/* ROM-free geometry and real software-renderer upload/readback. */
#include <SDL3/SDL.h>
#include <limits.h>
#include <stdio.h>
#include "support/test_assert.h"
#include "actraiser_game.h"
#include "present/display_geometry.h"
#include "present/present.h"
#include "render/presentation_layout.h"

static void TestGeometry(void) {
  static const struct {
    int width, height;
    bool crt;
    int columns, rows;
  } cases[] = {
    {1080,1200,false,0,30}, {1080,1200,true,0,54},
    {1080,1080,true,0,37}, {1240,1080,true,0,18},
    {1080,1080,false,0,16}, {1240,1080,false,1,0},
    {1920,1080,true,43,0}, {1920,1080,false,72,0},
    {1920,1200,true,26,0}, {1920,1200,false,52,0},
    {4,3,true,0,0}, {256,224,false,0,0},
    {10000,100,true,120,0}, {100,10000,true,0,64},
    {INT_MAX,1,false,120,0}, {1,INT_MAX,true,0,64},
  };
  for (unsigned i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
    ActRaiserAutoCanvas canvas = {-1,-1};
    assert(DisplayGeometry_ResolveAutoCanvas(
        cases[i].width,cases[i].height,cases[i].crt,&canvas));
    assert(canvas.extra_columns == cases[i].columns);
    assert(canvas.extra_rows == cases[i].rows);
    assert(!canvas.extra_columns || !canvas.extra_rows);
  }
  /* A vertical-only resize can enter and leave extended scanout without
   * changing the horizontal budget. */
  DisplayGeometry_SetHorizontal(0, 0);
  DisplayGeometry_SetAutoVerticalBudget(30);
  assert(g_ws_active);
  DisplayGeometry_SetAutoVerticalBudget(0);
  assert(!g_ws_active);
  ActRaiserAutoCanvas kept = {43,0};
  assert(!DisplayGeometry_ResolveAutoCanvas(0,1080,true,&kept));
  assert(!DisplayGeometry_ResolveAutoCanvas(1240,-1,true,&kept));
  assert(kept.extra_columns == 43 && kept.extra_rows == 0);
  assert(!DisplayGeometry_ResolveAutoCanvas(1,1,true,NULL));
  /* Minimized/unavailable drawables must not replace the producer's last
   * usable projection dimensions with a zero-sized viewport. */
  DisplayGeometry_SetOutputSize(1080, 1200, false);
  assert(DisplayGeometry_UsesAutoCanvas(kScreenAspect_Stretch));
  assert(!DisplayGeometry_UsesAutoCanvas(kScreenAspect_169));
  DisplayGeometry_SetOutputSize(1080, 960, true);
  assert(DisplayGeometry_UsesAutoCanvas(kScreenAspect_Stretch));
  DisplayGeometry_SetOutputSize(1920, 1080, false);
  assert(!DisplayGeometry_UsesAutoCanvas(kScreenAspect_Stretch));
  assert(DisplayGeometry_UsesAutoCanvas(kScreenAspect_Auto));
  DisplayGeometry_SetOutputSize(0,0, false);
  assert(g_actraiser_display_geometry->output_width==1920);
  assert(g_actraiser_display_geometry->output_height==1080);
}

static void TestSceneCanvasLimits(void) {
  const ActRaiserAutoCanvas requests[] = {{43,0}, {0,37}, {0,64}, {0,0}};
  for (unsigned i=0; i<sizeof(requests)/sizeof(requests[0]); ++i) {
    const ActRaiserAutoCanvas requested = requests[i];
    /* Every action region and town shares the same capability contract. */
    for (int group=kActRaiserActionMapGroup_First;
         group<=kActRaiserActionMapGroup_Last; ++group) {
      const ActRaiserAutoCanvas result = DisplayGeometry_ConstrainAutoCanvas(
          requested,group,1,1,false);
      assert(result.extra_columns==requested.extra_columns);
      assert(result.extra_rows==requested.extra_rows);
    }
    for (int map=kActRaiserNonActionMap_Title;
         map<=kActRaiserNonActionMap_WorldMap+1; ++map) {
      const ActRaiserAutoCanvas flat = DisplayGeometry_ConstrainAutoCanvas(
          requested,kActRaiserMapGroup_NonAction,map,1,false);
      assert(flat.extra_rows == (ActRaiser_IsSimulationTown(kActRaiserMapGroup_NonAction, map)
          ? requested.extra_rows : 0));
      for (int projected=0; projected<=1; ++projected) {
        const ActRaiserAutoCanvas result = DisplayGeometry_ConstrainAutoCanvas(
            requested,kActRaiserMapGroup_NonAction,map,7,projected);
        const bool town_or_world =
            (map>=kActRaiserSimulationTown_First && map<=kActRaiserSimulationTown_Last) ||
            map==kActRaiserNonActionMap_WorldMap;
        const bool wide = town_or_world || map==kActRaiserNonActionMap_SkyPalace ||
            map==kActRaiserNonActionMap_Temple;
        assert(result.extra_columns==(wide ? requested.extra_columns : 0));
        assert(result.extra_rows==(town_or_world && projected ? requested.extra_rows : 0));
      }
    }
    const int unavailable_modes[] = {-1,7};
    for (unsigned mode=0; mode<2; ++mode) {
      const ActRaiserAutoCanvas result = DisplayGeometry_ConstrainAutoCanvas(
          requested,kActRaiserMapGroup_Fillmore,1,unavailable_modes[mode],false);
      assert(!result.extra_columns && !result.extra_rows);
    }
    const ActRaiserAutoCanvas ending = DisplayGeometry_ConstrainAutoCanvas(
        requested,kActRaiserMapGroup_Ending,1,1,true);
    assert(!ending.extra_columns && !ending.extra_rows);
  }
}

static void TestRenderPresetsAndActionCap(void) {
  const ArRenderRectI images[] = {{0,0,1920,1440}, {0,0,2560,1440}, {0,0,2304,1440}};
  const int widths[] = {960, 1280, 1152};
  for (unsigned i = 0; i < sizeof(images) / sizeof(images[0]); ++i) {
    const ArRenderExtentI extent =
        ArPresentationLayout_RenderExtent(images[i], kRenderResolution_720p, false);
    assert(extent.width == widths[i] && extent.height == 720);
  }
  FrameSlot slot = {.visible_width = 342, .snes_height = 224,
      .pixel_aspect = kPixelAspect_Crt43, .extended_aspect = kScreenAspect_169};
  ArRenderExtentI aspect = FrameSlot_Aspect(&slot);
  assert(aspect.width == 16 && aspect.height == 9);
  slot.extended_aspect = kScreenAspect_1610;
  aspect = FrameSlot_Aspect(&slot);
  assert(aspect.width == 16 && aspect.height == 10);
  slot.visible_width = 256;
  aspect = FrameSlot_Aspect(&slot);
  assert(aspect.width == 256 * 7 && aspect.height == 224 * 6);
  const ArRenderExtentI smaller = ArPresentationLayout_RenderExtent(
      (ArRenderRectI){0,0,640,480}, kRenderResolution_720p, false);
  assert(smaller.width == 640 && smaller.height == 480);
  const ArRenderRectI deck = {0,0,1280,800};
  const ArRenderExtentI supersampled =
      ArPresentationLayout_RenderExtent(deck, kRenderResolution_1080p, true);
  assert(supersampled.width == 1728 && supersampled.height == 1080);
  const ArRenderExtentI native =
      ArPresentationLayout_RenderExtent(deck, kRenderResolution_Native, true);
  assert(native.width == 1280 && native.height == 800);
  for (int crt = 0; crt <= 1; ++crt) {
    ActRaiserAutoCanvas wide;
    assert(DisplayGeometry_ResolveAutoCanvas(3440, 1440, crt, &wide));
    ActRaiserAutoCanvas action = wide;
    assert(DisplayGeometry_CapActionAutoCanvas(&action, crt));
    assert(action.extra_columns == (crt ? 43 : 72) && action.extra_rows == 0);
    assert(wide.extra_columns > action.extra_columns);
    assert(!DisplayGeometry_CapActionAutoCanvas(&action, crt));
  }
}

static void TestNativeOverlayPlacement(void) {
  FrameSlot frame = {.snes_width=496,.snes_height=224,
      .visible_width=256,.visible_x0=120};
  const int rows[] = {0,16,37,64,0};
  for (unsigned i=0; i<sizeof(rows)/sizeof(rows[0]); ++i) {
    frame.visible_top=rows[i];
    frame.visible_height=224+2*rows[i];
    const ArRenderRectI view={11,17,896,frame.visible_height*3};
    const ArRenderRectF rect=FrameSlot_ProjectNativeRect(
        &frame,view,(ArRenderRectF){32,40,128,24});
    assert(rect.x==123 && rect.y==137+rows[i]*3);
    assert(rect.w==448 && rect.h==72);
  }
  /* Crop offsets, rather than an assumed centred viewport, own placement. */
  frame.visible_x0+=8;
  const ArRenderRectF shifted=FrameSlot_ProjectNativeRect(
      &frame,(ArRenderRectI){11,17,896,672},(ArRenderRectF){32,40,128,24});
  assert(shifted.x==95 && shifted.y==137);
}

static void TestPictureInPictureCorners(void) {
  const ArRenderRectI viewport = {40, 70, 1280, 720};
  static const struct {
    PictureInPictureCorner corner;
    int x, y;
  } cases[] = {
    {kPictureInPicture_BottomRight, 912, 478},
    {kPictureInPicture_BottomLeft, 64, 478},
    {kPictureInPicture_TopRight, 912, 94},
    {kPictureInPicture_TopLeft, 64, 94},
    {(PictureInPictureCorner)-1, 912, 478},
    {kPictureInPictureCorner_Count, 912, 478},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    const ArRenderRectF destination =
        ArPresentationLayout_PictureInPictureDestination(
            viewport, 384, 288, 24, cases[i].corner);
    assert(destination.x == cases[i].x && destination.y == cases[i].y);
    assert(destination.w == 384 && destination.h == 288);
    /* All four corners leave the frame within the letterboxed game image. */
    assert(destination.x - 16 >= viewport.x);
    assert(destination.y - 16 >= viewport.y);
    assert(destination.x + destination.w + 16 <= viewport.x + viewport.w);
    assert(destination.y + destination.h + 16 <= viewport.y + viewport.h);
  }
}

static uint32_t Pixel(SDL_Surface *surface, int x, int y) {
  return *(const uint32_t *)((const uint8_t *)surface->pixels +
      (size_t)y * surface->pitch + x * 4);
}

static void TestCapturePlacement(void) {
  /* Requested 256-row square canvas. Top/bottom world bounds shrink capture,
   * not the canvas or the authentic 256x224 band. Source colours include
   * alpha=0, matching the opaque main PPU texture. */
  SDL_Surface *target = SDL_CreateSurface(256,256,SDL_PIXELFORMAT_ARGB8888);
  assert(target);
  SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(target);
  assert(renderer);
  SDL_Texture *texture = SDL_CreateTexture(renderer,SDL_PIXELFORMAT_ARGB8888,
      SDL_TEXTUREACCESS_STREAMING,256,352);
  assert(texture);
  assert(SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_NONE));
  assert(SDL_SetTextureScaleMode(texture,SDL_SCALEMODE_NEAREST));
  static uint32_t pixels[256*352];
  static const int margins[][2] = {{16,16},{0,16},{16,0},{3,7},{0,0}};
  for (unsigned i=0;i<sizeof(margins)/sizeof(margins[0]);++i) {
    FrameSlot frame = {.snes_width=256,.snes_height=224,.visible_width=256,
        .visible_height=256,.visible_top=16,
        .ws_extra_top=margins[i][0],.ws_extra_bottom=margins[i][1]};
    const int rows = FrameSlot_CaptureHeight(&frame);
    for (int y=0;y<rows;++y) {
      const int screen_y=y-frame.ws_extra_top;
      const uint32_t colour=screen_y<0 ? 0x00ff0000u :
          screen_y>=224 ? 0x000000ffu : 0x0000ff00u;
      for (int x=0;x<256;++x) pixels[y*256+x]=colour;
    }
    const SDL_Rect upload={0,0,256,rows};
    assert(SDL_UpdateTexture(texture,&upload,pixels,256*4));
    assert(SDL_SetRenderDrawColor(renderer,0,0,0,255));
    assert(SDL_RenderClear(renderer));
    const ArRenderRectF placed=ArPresentationLayout_CaptureDestination(
        (ArRenderRectI){0,0,256,256},FrameSlot_VisibleHeight(&frame),
        frame.visible_top,rows,frame.ws_extra_top);
    assert(placed.y==16-frame.ws_extra_top && placed.h==rows);
    const SDL_FRect source={0,0,256,rows};
    const SDL_FRect destination={placed.x,placed.y,placed.w,placed.h};
    assert(SDL_RenderTexture(renderer,texture,&source,&destination));
    SDL_Surface *readback=SDL_RenderReadPixels(renderer,NULL);
    assert(readback);
    SDL_Surface *argb=SDL_ConvertSurface(readback,SDL_PIXELFORMAT_ARGB8888);
    assert(argb);
    for (int y=0;y<256;++y) {
      const uint32_t expected=y<16-frame.ws_extra_top ||
          y>=240+frame.ws_extra_bottom ? 0xff000000u :
          y<16 ? 0xffff0000u : y>=240 ? 0xff0000ffu : 0xff00ff00u;
      assert((Pixel(argb,128,y) & 0xffffffu)==(expected & 0xffffffu));
    }
    /* The independent native comparison crop retains all 224 authentic rows. */
    assert(frame.snes_height==224);
    assert((Pixel(argb,128,16) & 0xffffffu)==0x00ff00u);
    assert((Pixel(argb,128,239) & 0xffffffu)==0x00ff00u);
    SDL_DestroySurface(argb);
    SDL_DestroySurface(readback);
  }
  SDL_DestroyTexture(texture);
  SDL_DestroyRenderer(renderer);
  SDL_DestroySurface(target);
}

int main(void) {
  TestGeometry();
  TestSceneCanvasLimits();
  TestRenderPresetsAndActionCap();
  TestNativeOverlayPlacement();
  TestPictureInPictureCorners();
  assert(SDL_Init(0));
  TestCapturePlacement();
  SDL_Quit();
  puts("auto_canvas_test: PASS");
  return 0;
}
