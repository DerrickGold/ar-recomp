#include "host/frame_queue.h"
#include "present/owned_bg_packet.h"
#include "action/action_voxel.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "diorama/diorama_planes.h"
#include "present/presentation_surface.h"
#include "sim/sim_frame_capture.h"
#include "sim/sim_render_atlas.h"

enum { kQueueCapacity = 3 };
struct HostFrameQueue {
  HostFramePacket packets[kQueueCapacity];
  atomic_uint_fast64_t published, consumed;
  atomic_bool pause;
};

HostFrameQueue *HostFrameQueue_Create(void) {
  HostFrameQueue *q = calloc(1, sizeof(*q));
  if (!q) return NULL;
  atomic_init(&q->published, 0);
  atomic_init(&q->consumed, 0);
  atomic_init(&q->pause, false);
  for (int i = 0; i < kQueueCapacity; ++i) {
    HostFramePacket *p = &q->packets[i];
    p->capacity = (size_t)SR_PPU_SURFACE_MAX_WIDTH * SR_PPU_SURFACE_MAX_HEIGHT *
        sizeof(uint32_t) * (kDioramaPlane_Count + 2);
    p->pixels = malloc(p->capacity);
    if (!p->pixels) {
      HostFrameQueue_Destroy(q);
      return NULL;
    }
  }
  return q;
}

void HostFrameQueue_Destroy(HostFrameQueue *q) {
  if (!q) return;
  for (int i = 0; i < kQueueCapacity; ++i) {
    ActionVoxel_Release(q->packets[i].voxel_storage);
    DioramaTerrainSource_Release(q->packets[i].terrain_storage);
    free(q->packets[i].pixels);
    OwnedBgPacket_Release(q->packets[i].background_storage);
    free(q->packets[i].trunk_guard_storage);
    free(q->packets[i].voxel_guard_storage);
    free(q->packets[i].sim_storage);
  }
  free(q);
}

HostFramePacket *HostFrameQueue_BeginWrite(HostFrameQueue *q) {
  const uint64_t w = atomic_load_explicit(&q->published, memory_order_relaxed);
  const uint64_t r = atomic_load_explicit(&q->consumed, memory_order_acquire);
  return w - r < kQueueCapacity ? &q->packets[w % kQueueCapacity] : NULL;
}

void HostFrameQueue_Publish(HostFrameQueue *q) {
  atomic_fetch_add_explicit(&q->published, 1, memory_order_release);
}

const HostFramePacket *HostFrameQueue_Read(HostFrameQueue *q) {
  return HostFrameQueue_Peek(q, 0);
}

const HostFramePacket *HostFrameQueue_Peek(HostFrameQueue *q, unsigned offset) {
  const uint64_t r = atomic_load_explicit(&q->consumed, memory_order_relaxed);
  const uint64_t w = atomic_load_explicit(&q->published, memory_order_acquire);
  return offset < w - r ? &q->packets[(r + offset) % kQueueCapacity] : NULL;
}

unsigned HostFrameQueue_ReadyCount(const HostFrameQueue *q) {
  const uint64_t r = atomic_load_explicit(&q->consumed, memory_order_relaxed);
  const uint64_t w = atomic_load_explicit(&q->published, memory_order_acquire);
  return (unsigned)(w - r);
}

void HostFrameQueue_Release(HostFrameQueue *q) {
  const uint64_t r = atomic_load_explicit(&q->consumed, memory_order_relaxed);
  HostFramePacket *packet = &q->packets[r % kQueueCapacity];
  ActionVoxel_Release(packet->voxel_storage);
  packet->voxel_storage = NULL;
  atomic_fetch_add_explicit(&q->consumed, 1, memory_order_release);
}

void HostFrameQueue_RequestPause(HostFrameQueue *q) {
  atomic_store_explicit(&q->pause, true, memory_order_release);
}

bool HostFrameQueue_PauseRequested(const HostFrameQueue *q) {
  return atomic_load_explicit(&q->pause, memory_order_acquire);
}

void HostFrameQueue_Resume(HostFrameQueue *q) {
  atomic_store_explicit(&q->pause, false, memory_order_release);
}

static bool CopyView(HostFramePacket *p, SrPpuSurfaceView *view, bool needed) {
  if (!needed || !view->data) {
    *view = (SrPpuSurfaceView){0};
    return true;
  }
  if (!PresentationSurface_Bound(view) || !view->width_pixels ||
      view->width_pixels > SR_PPU_SURFACE_MAX_WIDTH || !view->height_pixels ||
      view->height_pixels > kSimObjAtlasHeight ||
      !PresentationSurface_Holds(view, (int)view->width_pixels, (int)view->height_pixels))
    return false;
  const size_t pitch = (size_t)view->width_pixels * sizeof(uint32_t);
  const size_t bytes = pitch * view->height_pixels;
  if (p->copied_bytes > p->capacity || bytes > p->capacity - p->copied_bytes)
    return false;
  uint8_t *dst = p->pixels + p->copied_bytes;
  if (pitch == view->pitch_bytes) memcpy(dst, view->data, bytes);
  else for (unsigned y = 0; y < view->height_pixels; ++y)
    memcpy(dst + y * pitch, view->data + y * view->pitch_bytes, pitch);
  view->data = dst;
  view->pitch_bytes = pitch;
  view->byte_size = bytes;
  p->copied_bytes += bytes;
  return true;
}

SrPpuBgPacket *HostFramePacket_BackgroundTarget(HostFramePacket *p) {
  if (!p) return NULL;
  OwnedBgPacket *owned = p->background_storage;
  if (owned && atomic_load_explicit(&owned->references, memory_order_acquire) == 1)
    return &owned->packet;
  OwnedBgPacket *next = malloc(sizeof(*next));
  if (!next) return NULL;
  atomic_init(&next->references, 1);
  OwnedBgPacket_Release(owned);
  p->background_storage = next;
  return &next->packet;
}

struct SimFrameInputs *HostFramePacket_SimTarget(HostFramePacket *p) {
  if (!p) return NULL;
  if (!p->sim_storage) p->sim_storage = calloc(1, sizeof(*p->sim_storage));
  return p->sim_storage;
}

static bool OwnSimPixels(HostFramePacket *p) {
  FrameSlot *f = &p->frame;
  if (!f->sim_inputs || f->sim_inputs != p->sim_storage) return false;
  p->copied_bytes = 0;
  Sim3DOutputSurfaceViews *sim = &f->sim3d_output_surfaces;
  const bool have_hud_bg = PresentationSurface_Bound(&sim->hud_bg) != NULL;
  if (!CopyView(p, &f->ppu_surfaces.main,
          !(f->sim.effective_features & kSimFeature_SeparatedComposite)) ||
      !CopyView(p, &f->hud_icon.surface, true)) return false;
  for (unsigned source = 0; source < SR_PPU_OVERLAY_SOURCE_COUNT; ++source) {
    const bool needed = (source == SR_PPU_OVERLAY_BG3 && !have_hud_bg) ||
        (source == SR_PPU_OVERLAY_BG1 && f->action_bg1_mask_valid) ||
        (source == SR_PPU_OVERLAY_BG2 && f->action_bg2_mask_valid);
    for (unsigned band = 0; band < SR_PPU_SURFACE_BAND_COUNT; ++band)
      if (!CopyView(p, &f->ppu_surfaces.overlays[source][band], needed && band == 0)) return false;
  }
  for (unsigned plane = 0; plane < kSim3DPlane_Count; ++plane)
    if (!CopyView(p, &sim->planes[plane],
        (sim->upload_plane_mask & (1u << plane)) != 0)) return false;
  if (!CopyView(p, &sim->atlas, f->sim.atlas_valid) ||
      !CopyView(p, &sim->flat, !(f->sim.effective_features & kSimFeature_GroundProjection)) ||
      !CopyView(p, &sim->hud_bg, true)) return false;
  f->ppu_surfaces.authentic = (SrPpuSurfaceView){0};
  f->ppu_surfaces.mode7 = (SrPpuSurfaceView){0};
  f->diorama_skybox_surface = (SrPpuSurfaceView){0};
  f->diorama_trunk_guard = (DioramaTrunkGuardSource){0};
  f->diorama_voxel_guard = (DioramaVoxelGuardSource){0};
  f->background_packet = NULL;
  f->authentic_frame_serial = 0;
  p->copied_bytes += sizeof(*p->sim_storage);
  return true;
}

static bool OwnTrunkGuard(HostFramePacket *packet) {
  DioramaTrunkGuardSource *guard = &packet->frame.diorama_trunk_guard;
  if (!guard->pixels) {
    *guard = (DioramaTrunkGuardSource){0};
    return true;
  }
  DioramaTrunkGuardLayout expected;
  if (guard->pitch_pixels != kDioramaTrunkGuardWidth ||
      guard->pixel_count < kDioramaTrunkGuardPixels ||
      !DioramaTrunkGuard_Resolve(guard->layout.strips[0].world_x,
          guard->layout.primary_y, guard->layout.strips[0].width,
          guard->layout.primary_height, guard->layout.source, &expected) ||
      memcmp(&expected, &guard->layout, sizeof(expected))) return false;
  const size_t bytes = kDioramaTrunkGuardPixels * sizeof(uint32_t);
  if (!packet->trunk_guard_storage) packet->trunk_guard_storage = malloc(bytes);
  if (!packet->trunk_guard_storage) return false;
  if (packet->trunk_guard_storage != guard->pixels)
    memcpy(packet->trunk_guard_storage, guard->pixels, bytes);
  guard->pixels = packet->trunk_guard_storage;
  guard->pixel_count = kDioramaTrunkGuardPixels;
  packet->copied_bytes += bytes;
  return true;
}

static void OwnVoxelGuard(HostFramePacket *packet) {
  DioramaVoxelGuardSource *source = &packet->frame.diorama_voxel_guard;
  if (!DioramaVoxelGuard_Valid(source)) {
    *source = (DioramaVoxelGuardSource){0};
    return;
  }
  const size_t band_bytes = kDioramaVoxelGuardPixels * sizeof(uint32_t);
  if (!packet->voxel_guard_storage) packet->voxel_guard_storage = malloc(3 * band_bytes);
  if (!packet->voxel_guard_storage) {
    *source = (DioramaVoxelGuardSource){0};
    return; /* Optional source failure must not drop the primary frame. */
  }
  for (unsigned band = 0; band < 3; ++band) {
    uint32_t *owned = packet->voxel_guard_storage + band * kDioramaVoxelGuardPixels;
    if (owned != source->pixels[band]) memcpy(owned, source->pixels[band], band_bytes);
    source->pixels[band] = owned;
  }
  source->pixel_count = kDioramaVoxelGuardPixels;
  packet->copied_bytes += 3 * band_bytes;
}

bool HostFramePacket_OwnPixels(HostFramePacket *p) {
  FrameSlot *f = &p->frame;
  const ActionVoxelGeometry *castle = ActionVoxel_Retain(f->diorama_voxel);
  ActionVoxel_Release(p->voxel_storage);
  p->voxel_storage = castle;
  const DioramaTerrainSource *terrain = DioramaTerrainSource_Retain(f->diorama_terrain);
  DioramaTerrainSource_Release(p->terrain_storage);
  p->terrain_storage = terrain;
  if (!HostFramePacket_Supports(f)) return false;
  if (f->sim.view == kSimView_Enhanced) return OwnSimPixels(p);
  const uint32_t mask = f->diorama_plane_request_mask & f->diorama_plane_content_mask &
      ~DioramaPlanes_GpuOwnedMask(f->background_packet);
  bool needed[SR_PPU_OVERLAY_SOURCE_COUNT][SR_PPU_SURFACE_BAND_COUNT] = {{false}};
  for (unsigned source = 0; source < SR_PPU_OVERLAY_SOURCE_COUNT; ++source)
    needed[source][0] = (mask & (1u << source)) != 0;
  size_t count;
  const DioramaPriorityBand *bands = DioramaPlanes_PriorityBands(&count);
  for (size_t i = 0; i < count; ++i)
    needed[bands[i].source][bands[i].band] = (mask & (1u << bands[i].plane)) != 0;
  /* HUD sources coexist with the game plane mask, including flat HUD mode. */
  needed[SR_PPU_OVERLAY_BG3][0] = true;
  needed[SR_PPU_OVERLAY_OBJ][0] = true;
  p->copied_bytes = 0;
  size_t background_copied = 0;
  if (f->background_packet) {
    SrPpuBgPacket *target = HostFramePacket_BackgroundTarget(p);
    if (!target) return false;
    if (f->background_packet != target) {
      background_copied = SrPpuBgPacket_Size(f->background_packet);
      memcpy(target, f->background_packet, background_copied);
    }
    f->background_packet = target;
    f->background_owner = p->background_storage;
  }
  if (!CopyView(p, &f->ppu_surfaces.main, (mask & (1u << kDioramaPlane_Backdrop)) != 0) ||
      !CopyView(p, &f->hud_icon.surface, true))
    return false;
  if (f->background_packet && (f->background_packet->owned_sources & 4u))
    f->diorama_skybox_surface.data = NULL;
  else if (!CopyView(p, &f->diorama_skybox_surface, true)) return false;
  for (unsigned source = 0; source < SR_PPU_OVERLAY_SOURCE_COUNT; ++source)
    for (unsigned band = 0; band < SR_PPU_SURFACE_BAND_COUNT; ++band)
      if (!CopyView(p, &f->ppu_surfaces.overlays[source][band], needed[source][band]))
        return false;
  for(unsigned band=0;band<4;++band)
    if(!CopyView(p,&f->diorama_obj_attributes[band],
        (mask & (1u<<(kDioramaPlane_ObjAttributes0+band)))!=0))return false;
  if (!CopyView(p, &f->voxel_sprite_atlas, f->voxel_sprites.count != 0)) return false;
  f->ppu_surfaces.authentic = (SrPpuSurfaceView){0};
  f->ppu_surfaces.mode7 = (SrPpuSurfaceView){0};
  f->authentic_frame_serial = 0;
  memset(&f->sim3d_output_surfaces, 0, sizeof(f->sim3d_output_surfaces));
  p->copied_bytes += background_copied;
  if (!OwnTrunkGuard(p)) return false;
  OwnVoxelGuard(p);
  return true;
}
