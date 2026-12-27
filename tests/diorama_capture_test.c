#include "diorama/diorama_capture.h"

#include "support/test_assert.h"
#include <stdio.h>
#include <string.h>
#include "actraiser/actraiser_rtl.h"
#include "app/settings.h"
#include "present/present.h"

Settings g_settings;
bool g_diorama_frame_active;
static FrameSlot slot;
static SrPpuFrameSnapshot ppu;
uint8_t *g_diorama_layer_pixels[kDioramaPlane_Count];
static bool receiver_attributes,prop_attributes;
bool ActRaiser_DioramaReceiverAttributes(void) {return receiver_attributes;}
bool ActRaiser_DioramaPropAttributes(void) {return prop_attributes;}
static bool faces_promoted;
static int promotion_queries;
bool ActRaiser_DioramaDeathHeimHubFacesPromoted(void) {
  promotion_queries++;
  return faces_promoted;
}
static uint32_t Bit(int plane) { return 1u << plane; }
static void Capture(const SrPpuFrameSnapshot *snapshot) {
  slot.timestamp_ns = 123;
  DioramaCapture_CaptureFrame(&slot, snapshot);
  assert(slot.timestamp_ns == 123);
}

int main(void) {
  /* Independent ABI-to-plane contract. -1 means no diorama surface. */
  const int expected[5][4] = {
    {SR_PPU_OVERLAY_BG1, kDioramaPlane_Bg1Hi, kDioramaPlane_Bg1Far, -1},
    {SR_PPU_OVERLAY_BG2, kDioramaPlane_Bg2Hi, kDioramaPlane_Bg2Far, -1},
    {SR_PPU_OVERLAY_BG3, -1, -1, -1},
    {-1, -1, -1, -1},
    {SR_PPU_OVERLAY_OBJ, kDioramaPlane_Obj1, kDioramaPlane_Obj2, kDioramaPlane_Obj3},
  };
  size_t count;
  const DioramaPriorityBand *bands = DioramaPlanes_PriorityBands(&count);
  assert(count == 7);
  uint32_t seen = 0;
  for (size_t i = 0; i < count; i++) {
    assert(bands[i].source < 5 && bands[i].band > 0 && bands[i].band < 4);
    assert(expected[bands[i].source][bands[i].band] == bands[i].plane);
    assert(!(seen & Bit(bands[i].plane)));
    seen |= Bit(bands[i].plane);
  }
  slot.diorama_plane_request_mask = slot.diorama_plane_content_mask = UINT32_MAX;
  slot.diorama_plane_additive_mask = UINT32_MAX;
  Capture(&ppu);
  assert(!slot.diorama_active && !slot.diorama_plane_request_mask);
  assert(!slot.diorama_plane_content_mask && !slot.diorama_plane_additive_mask);
  assert(!promotion_queries);
  g_diorama_frame_active = true;
  g_settings.show_debug_settings = true;
  g_settings.diorama_skybox = kDioramaSky_Off;
  Capture(NULL);
  assert(slot.diorama_plane_request_mask == Bit(kDioramaPlane_Backdrop));
  assert(!slot.diorama_plane_content_mask && !slot.diorama_plane_additive_mask);
  assert(!promotion_queries);

  for (unsigned source = 0; source < 5; source++) {
    uint32_t family = 0;
    for (unsigned band = 0; band < 8; band++) {
      memset(&ppu, 0, sizeof(ppu));
      ppu.overlays[source].content_band_mask = 1u << band;
      Capture(&ppu);
      const uint32_t plane = band < 4 && expected[source][band] >= 0
          ? Bit(expected[source][band]) : 0;
      assert(slot.diorama_plane_content_mask == (Bit(kDioramaPlane_Backdrop) | plane));
      family |= plane;
    }
    ppu.overlays[source].flags = SR_PPU_OVERLAY_MARK_FULL_ADD_SUBSCREEN;
    Capture(&ppu);
    assert(slot.diorama_plane_additive_mask == family);
  }
  memset(&ppu, 0, sizeof(ppu));
  faces_promoted = true;
  Capture(&ppu);
  assert(slot.diorama_plane_content_mask ==
         (Bit(kDioramaPlane_Backdrop) | Bit(kDioramaPlane_Bg2Far)));
  assert(!slot.diorama_plane_additive_mask);
  faces_promoted = false;

  ppu.overlays[SR_PPU_OVERLAY_BG1].content_band_mask = 2;
  Capture(&ppu);
  assert(slot.diorama_plane_content_mask ==
         (Bit(kDioramaPlane_Backdrop) | Bit(kDioramaPlane_Bg1Hi)));
  ppu.overlays[SR_PPU_OVERLAY_BG1].content_band_mask = 0;

  g_settings.diorama_skybox = kDioramaSky_Only;
  Capture(NULL);
  const uint32_t sky_sources = Bit(SR_PPU_OVERLAY_BG2) |
      Bit(kDioramaPlane_Bg2Hi) | Bit(kDioramaPlane_Bg2Far);
  assert(slot.diorama_plane_request_mask == sky_sources);
  g_settings.diorama_skybox = kDioramaSky_Both;
  Capture(NULL);
  assert(slot.diorama_plane_request_mask ==
         (Bit(kDioramaPlane_Backdrop) | sky_sources));
  g_settings.diorama_layer_bg1 = g_settings.diorama_layer_bg2 = true;
  g_settings.diorama_layer_bg3 = g_settings.diorama_layer_obj = true;
  Capture(NULL);
  const uint32_t all = ((1u << kDioramaPlane_ObjAttributes0) - 1u) & ~Bit(SR_PPU_OVERLAY_BG4);
  assert(slot.diorama_plane_request_mask == all);
  g_settings.diorama_hud_flat = true;
  Capture(NULL);
  assert(slot.diorama_plane_request_mask == (all & ~Bit(SR_PPU_OVERLAY_BG3)));
  receiver_attributes=true;
  g_settings.diorama_layer_obj=true;
  ppu.overlays[SR_PPU_OVERLAY_OBJ].content_band_mask=4;
  uint8_t attribute=1;
  g_diorama_layer_pixels[kDioramaPlane_ObjAttributes2]=&attribute;
  slot.ppu_surfaces.overlays[SR_PPU_OVERLAY_OBJ][2] =
      (SrPpuSurfaceView){.pitch_bytes = 2560, .height_pixels = 352};
  Capture(&ppu);
  assert(slot.diorama_plane_content_mask & Bit(kDioramaPlane_ObjAttributes2));
  assert(slot.diorama_plane_request_mask & Bit(kDioramaPlane_ObjAttributes2));
  assert(slot.diorama_obj_attributes[2].data==&attribute);
  assert(slot.diorama_obj_attributes[2].pitch_bytes==2560);
  assert(!slot.diorama_obj_owner_tags);
  prop_attributes = true;
  Capture(&ppu);
  assert(slot.diorama_obj_owner_tags);
  Capture(NULL);
  assert(!slot.diorama_obj_owner_tags);
  Capture(&ppu);
  assert(slot.diorama_obj_owner_tags);
  prop_attributes = false;
  Capture(&ppu);
  assert(!slot.diorama_obj_owner_tags);
  g_settings.diorama_layer_obj = false;
  Capture(&ppu);
  assert(!slot.diorama_obj_attributes[2].data);
  g_settings.show_debug_settings = false;
  Capture(&ppu);
  assert(slot.diorama_obj_attributes[2].data == &attribute);
  assert(!g_settings.diorama_layer_obj);
  g_settings.show_debug_settings = true;
  /* Independent capture has no winner flags, but retains the complete native
   * TS membership, including every BG1 virtual and OBJ priority band. */
  memset(&ppu,0,sizeof(ppu));
  slot.diorama_voxel=(const struct ActionVoxelGeometry *)(uintptr_t)1;
  DioramaCapture_SetIndependentSubscreenSources((1u<<SR_PPU_OVERLAY_BG1)|(1u<<SR_PPU_OVERLAY_OBJ));
  Capture(&ppu);
  const uint32_t independent = Bit(SR_PPU_OVERLAY_BG1) | Bit(kDioramaPlane_Bg1Hi) |
                               Bit(kDioramaPlane_Bg1Far) | Bit(SR_PPU_OVERLAY_OBJ) |
                               Bit(kDioramaPlane_Obj1) | Bit(kDioramaPlane_Obj2) |
                               Bit(kDioramaPlane_Obj3);
  assert(slot.diorama_independent_subscreen && slot.diorama_plane_additive_mask==independent);
  const bool captured_mode=slot.diorama_independent_subscreen;
  const uint32_t captured_membership=slot.diorama_plane_additive_mask;
  DioramaCapture_SetIndependentSubscreenSources(0);
  Capture(&ppu);
  assert(!slot.diorama_independent_subscreen && !slot.diorama_plane_additive_mask);
  assert(captured_mode && captured_membership==independent);
  DioramaCapture_SetIndependentSubscreenSources(0x11);
  slot.diorama_voxel = NULL;
  Capture(&ppu);
  assert(!slot.diorama_independent_subscreen && !slot.diorama_plane_additive_mask);
  slot.diorama_voxel=(const struct ActionVoxelGeometry *)(uintptr_t)1;
  Capture(NULL);
  assert(!slot.diorama_independent_subscreen && !slot.diorama_plane_additive_mask);
  g_diorama_frame_active = false;
  Capture(&ppu);
  assert(!slot.diorama_independent_subscreen && !slot.diorama_plane_additive_mask);
  DioramaCapture_SetIndependentSubscreenSources(0);
  slot.diorama_voxel = NULL;
  puts("Diorama capture: shared band mapping, source masks and missing-view gates passed");
  return 0;
}
