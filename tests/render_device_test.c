#include "render/render_device.h"
#include "render/render_output.h"
#include "present/presentation_upload_mirror.h"

#include "support/test_assert.h"
#include <stdio.h>
#include <string.h>

typedef struct FakeBackend {
  uintptr_t next_texture;
  int create_count;
  int destroy_count;
  int update_count;
  int draw_texture_count;
  int draw_geometry_count;
  int set_render_target_count;
  int set_viewport_count;
  int clear_count;
  int use_output_coordinates_count;
  int get_output_size_count;
  int capture_target_state_count;
  int restore_target_state_count;
  int present_count;
  ArRenderTextureDesc last_desc;
  ArRenderRectI last_update;
  ArRenderRectF last_source, last_destination;
  ArRenderTexture last_texture;
  ArRenderDrawState last_draw_state;
  bool last_draw_state_present;
  int last_vertex_count;
  int last_index_count;
  ArRenderVertex2D last_vertices[4];
  ArRenderTargetState target_state;
  ArRenderColorF last_clear_color;
  bool fail_capture_target_state;
  bool fail_set_viewport;
  bool fail_restore_target_state;
  bool fail_clear;
  bool fail_draw_geometry;
  int upload_begin_count, upload_end_count;
  bool upload_commit, fail_upload_begin, fail_upload_end;
  int output_width;
  int output_height;
} FakeBackend;

static bool CreateTexture(void *context, const ArRenderTextureDesc *desc,
                          ArRenderTexture *out_texture) {
  FakeBackend *backend = context;
  assert(desc->format == kArRenderPixelFormat_Argb8888);
  backend->create_count++;
  backend->last_desc = *desc;
  *out_texture = (ArRenderTexture){++backend->next_texture};
  return true;
}

static void DestroyTexture(void *context, ArRenderTexture texture) {
  FakeBackend *backend = context;
  assert(ArRenderTexture_IsValid(texture));
  backend->destroy_count++;
  backend->last_texture = texture;
}

static bool UpdateTexture(void *context, ArRenderTexture texture,
                          const ArRenderRectI *destination,
                          const void *pixels, int pitch_bytes) {
  FakeBackend *backend = context;
  assert(destination && pixels && pitch_bytes > 0);
  backend->update_count++;
  backend->last_texture = texture;
  backend->last_update = *destination;
  return true;
}

static bool SetRenderTarget(void *context, ArRenderTexture target) {
  FakeBackend *backend = context;
  backend->set_render_target_count++;
  backend->last_texture = target;
  backend->target_state.target = target;
  return true;
}

static bool UseOutputCoordinates(void *context) {
  FakeBackend *backend = context;
  backend->use_output_coordinates_count++;
  return true;
}

static bool GetOutputSize(void *context, int *width, int *height) {
  FakeBackend *backend = context;
  backend->get_output_size_count++;
  *width = backend->output_width;
  *height = backend->output_height;
  return true;
}

static bool SetViewport(void *context, const ArRenderRectI *viewport) {
  FakeBackend *backend = context;
  backend->set_viewport_count++;
  if (backend->fail_set_viewport) return false;
  backend->target_state.viewport_set = viewport != NULL;
  if (viewport) backend->target_state.viewport = *viewport;
  return true;
}

static bool SetClipRect(void *context, const ArRenderRectI *clip) {
  FakeBackend *backend = context;
  backend->target_state.clip_enabled = clip != NULL;
  if (clip) backend->target_state.clip = *clip;
  return true;
}

static bool CaptureRenderTargetState(void *context,
                                     ArRenderTargetState *state) {
  FakeBackend *backend = context;
  backend->capture_target_state_count++;
  if (backend->fail_capture_target_state) return false;
  *state = backend->target_state;
  state->valid = true;
  return true;
}

static bool RestoreRenderTargetState(
    void *context, const ArRenderTargetState *state) {
  FakeBackend *backend = context;
  backend->restore_target_state_count++;
  if (backend->fail_restore_target_state) return false;
  backend->target_state = *state;
  return true;
}

static bool Clear(void *context, ArRenderColorF color) {
  FakeBackend *backend = context;
  backend->clear_count++;
  backend->last_clear_color = color;
  return !backend->fail_clear;
}

static bool DrawTexture(void *context, ArRenderTexture texture,
                        const ArRenderRectF *source,
                        const ArRenderRectF *destination,
                        const ArRenderDrawState *state) {
  FakeBackend *backend = context;
  if (source) backend->last_source = *source;
  if (destination) backend->last_destination = *destination;
  backend->draw_texture_count++;
  backend->last_texture = texture;
  backend->last_draw_state_present = state != NULL;
  if (state) backend->last_draw_state = *state;
  return true;
}

static bool DrawGeometry(void *context, ArRenderTexture texture,
                         const ArRenderVertex2D *vertices, int vertex_count,
                         const int32_t *indices, int index_count,
                         const ArRenderDrawState *state) {
  FakeBackend *backend = context;
  assert(vertices && vertex_count > 0 && vertex_count <= 4);
  assert(indices && index_count > 0);
  if (backend->fail_draw_geometry) return false;
  backend->draw_geometry_count++;
  backend->last_texture = texture;
  backend->last_vertex_count = vertex_count;
  backend->last_index_count = index_count;
  memcpy(backend->last_vertices, vertices,
         (size_t)vertex_count * sizeof(vertices[0]));
  backend->last_draw_state_present = state != NULL;
  if (state) backend->last_draw_state = *state;
  return true;
}

static bool Present(void *context) {
  FakeBackend *backend = context;
  backend->present_count++;
  return true;
}

static const char *LastError(void *context) {
  (void)context;
  return "fake backend error";
}

static const ArRenderBackendOps kFakeOps = {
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
};

static void TestDeviceDispatchAndCapabilities(void) {
  FakeBackend backend = {
    .output_width = 1280,
    .output_height = 720,
  };
  ArRenderDevice device = {0};
  const ArRenderCapabilities capabilities = {
    .flags = kArRenderCapability_StreamingTextures |
             kArRenderCapability_RenderTargets |
             kArRenderCapability_ScopedRenderTargets |
             kArRenderCapability_Geometry |
             kArRenderCapability_TextureWrap,
    .maximum_texture_width = 1024,
    .maximum_texture_height = 1024,
  };
  assert(ArRenderDevice_Init(
      &device, &kFakeOps, &backend, capabilities));
  assert(ArRenderCapabilities_Has(
      ArRenderDevice_Capabilities(&device),
      kArRenderCapability_StreamingTextures |
          kArRenderCapability_Geometry));

  const ArRenderTextureDesc desc = {
    .width = 256,
    .height = 224,
    .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Streaming,
    .filter = kArRenderFilter_Nearest,
    .blend = kArRenderBlendMode_Opaque,
  };
  ArRenderTexture texture = ArRenderTexture_Invalid();
  assert(ArRenderDevice_CreateTexture(&device, &desc, &texture));
  assert(texture.value == 1 && backend.create_count == 1);

  uint32_t pixels[4] = {0};
  const ArRenderRectI update = {4, 5, 2, 2};
  assert(ArRenderDevice_UpdateTexture(
      &device, texture, &update, pixels, 2 * (int)sizeof(uint32_t)));
  assert(backend.update_count == 1);
  assert(memcmp(&backend.last_update, &update, sizeof(update)) == 0);

  const ArRenderRectF source = {0, 0, 2, 2};
  assert(ArRenderDevice_DrawTexture(
      &device, texture, &source, NULL));
  assert(backend.draw_texture_count == 1);
  assert(!backend.last_draw_state_present);

  const ArRenderColorF tint = {0.25f, 0.5f, 0.75f, 1.0f};
  assert(ArRenderDevice_DrawTextureTinted(
      &device, texture, &source, NULL, tint));
  assert(backend.draw_texture_count == 2);
  assert(backend.last_draw_state_present);
  assert(backend.last_draw_state.flags == kArRenderDrawState_Tint);
  assert(memcmp(&backend.last_draw_state.tint, &tint, sizeof(tint)) == 0);

  const ArRenderDrawState blend_state = {
    .flags = kArRenderDrawState_Blend,
    .blend = kArRenderBlendMode_Add,
  };
  assert(ArRenderDevice_DrawTextureWithState(
      &device, texture, &source, NULL, &blend_state));
  assert(backend.draw_texture_count == 3);
  assert(backend.last_draw_state_present);
  assert(backend.last_draw_state.flags == kArRenderDrawState_Blend);
  assert(backend.last_draw_state.blend == kArRenderBlendMode_Add);

  const ArRenderDrawState address_state = {
    .flags = kArRenderDrawState_Address,
    .address_u = kArRenderTextureAddressMode_Wrap,
    .address_v = kArRenderTextureAddressMode_Clamp,
  };
  assert(ArRenderDevice_DrawTextureWithState(
      &device, texture, &source, NULL, &address_state));
  assert(backend.draw_texture_count == 4);
  assert(backend.last_draw_state.address_u ==
         kArRenderTextureAddressMode_Wrap);
  assert(backend.last_draw_state.address_v ==
         kArRenderTextureAddressMode_Clamp);

  ArRenderDrawState invalid_state = {
    .flags = kArRenderDrawState_Tint,
    .tint = {1.01f, 1.0f, 1.0f, 1.0f},
  };
  assert(!ArRenderDevice_DrawTextureWithState(
      &device, texture, &source, NULL, &invalid_state));
  invalid_state = (ArRenderDrawState){.flags = UINT32_C(1) << 31};
  assert(!ArRenderDevice_DrawTextureWithState(
      &device, texture, &source, NULL, &invalid_state));
  assert(backend.draw_texture_count == 4);

  const ArRenderTextureDesc target_desc = {
    .width = 640,
    .height = 480,
    .format = kArRenderPixelFormat_Argb8888,
    .usage = kArRenderTextureUsage_Target,
    .filter = kArRenderFilter_Nearest,
    .blend = kArRenderBlendMode_Alpha,
  };
  ArRenderTexture target = ArRenderTexture_Invalid();
  assert(ArRenderDevice_CreateTexture(&device, &target_desc, &target));
  assert(backend.last_desc.usage == kArRenderTextureUsage_Target);
  assert(ArRenderDevice_SetRenderTarget(&device, target));
  assert(backend.set_render_target_count == 1 &&
         ArRenderTexture_Equals(backend.last_texture, target));
  assert(ArRenderDevice_SetRenderTarget(
      &device, ArRenderTexture_Invalid()));
  assert(backend.set_render_target_count == 2 &&
         !ArRenderTexture_IsValid(backend.last_texture));

  assert(ArRenderDevice_UseOutputCoordinates(&device));
  assert(backend.use_output_coordinates_count == 1);
  int output_width = 0;
  int output_height = 0;
  assert(ArRenderDevice_GetOutputSize(
      &device, &output_width, &output_height));
  assert(output_width == 1280 && output_height == 720);
  assert(backend.get_output_size_count == 1);
  assert(!ArRenderDevice_GetOutputSize(&device, NULL, &output_height));
  backend.output_width = 0;
  assert(!ArRenderDevice_GetOutputSize(
      &device, &output_width, &output_height));
  assert(output_width == 0 && output_height == 0);
  backend.output_width = 1280;

  assert(!ArRenderDevice_Clear(
      &device, (ArRenderColorF){0.0f, 0.0f, 0.0f, 1.1f}));
  assert(backend.clear_count == 0);

  const ArRenderRectI viewport = {7, 8, 320, 240};
  const ArRenderRectI clip = {9, 10, 100, 80};
  assert(ArRenderDevice_SetViewport(&device, &viewport));
  assert(ArRenderDevice_SetClipRect(&device, &clip));
  ArRenderTargetState target_state = {0};
  assert(ArRenderDevice_BeginTarget(&device, target, &target_state) ==
         kArRenderTargetBegin_Ready);
  assert(target_state.valid);
  assert(backend.capture_target_state_count == 1);
  assert(ArRenderTexture_Equals(backend.target_state.target, target));
  assert(!backend.target_state.viewport_set);
  assert(!backend.target_state.clip_enabled);
  assert(ArRenderDevice_EndTarget(&device, &target_state));
  assert(backend.restore_target_state_count == 1);
  assert(!ArRenderTexture_IsValid(backend.target_state.target));
  assert(backend.target_state.viewport_set);
  assert(memcmp(&backend.target_state.viewport, &viewport,
                sizeof(viewport)) == 0);
  assert(backend.target_state.clip_enabled);
  assert(memcmp(&backend.target_state.clip, &clip, sizeof(clip)) == 0);

  backend.fail_capture_target_state = true;
  assert(ArRenderDevice_BeginTarget(&device, target, &target_state) ==
         kArRenderTargetBegin_Omitted);
  assert(!target_state.valid);
  backend.fail_capture_target_state = false;

  backend.fail_set_viewport = true;
  assert(ArRenderDevice_BeginTarget(&device, target, &target_state) ==
         kArRenderTargetBegin_Omitted);
  assert(!target_state.valid);
  assert(backend.restore_target_state_count == 2);
  backend.fail_restore_target_state = true;
  assert(ArRenderDevice_BeginTarget(&device, target, &target_state) ==
         kArRenderTargetBegin_StateLost);
  assert(!target_state.valid);
  backend.fail_set_viewport = false;
  backend.fail_restore_target_state = false;
  ArRenderDevice_DestroyTexture(&device, target);

  const ArRenderVertex2D vertices[3] = {0};
  const int32_t indices[3] = {0, 1, 2};
  assert(ArRenderDevice_DrawGeometry(
      &device, texture, vertices, 3, indices, 3));
  assert(backend.draw_geometry_count == 1);
  assert(!backend.last_draw_state_present);
  assert(ArRenderDevice_DrawGeometryWithState(
      &device, texture, vertices, 3, indices, 3, &blend_state));
  assert(backend.draw_geometry_count == 2);
  assert(backend.last_draw_state_present);
  assert(backend.last_draw_state.flags == kArRenderDrawState_Blend);
  invalid_state = (ArRenderDrawState){
    .flags = kArRenderDrawState_Tint,
    .tint = {1.0f, 1.0f, 1.0f, 1.0f},
  };
  assert(!ArRenderDevice_DrawGeometryWithState(
      &device, texture, vertices, 3, indices, 3, &invalid_state));
  assert(backend.draw_geometry_count == 2);
  assert(!ArRenderDevice_DrawGeometryWithState(
      &device, ArRenderTexture_Invalid(), vertices, 3, indices, 3,
      &address_state));
  assert(backend.draw_geometry_count == 2);

  const ArRenderRectF rectangle = {10.0f, 20.0f, 30.0f, 40.0f};
  const ArRenderColorF color = {0.25f, 0.5f, 0.75f, 0.8f};
  assert(ArRenderDevice_DrawSolidRect(
      &device, &rectangle, color, kArRenderBlendMode_Alpha));
  assert(backend.draw_geometry_count == 3);
  assert(!ArRenderTexture_IsValid(backend.last_texture));
  assert(backend.last_vertex_count == 4 && backend.last_index_count == 6);
  assert(backend.last_draw_state_present);
  assert(backend.last_draw_state.flags == kArRenderDrawState_Blend);
  assert(backend.last_draw_state.blend == kArRenderBlendMode_Alpha);
  assert(backend.last_vertices[0].position.x == 10.0f &&
         backend.last_vertices[0].position.y == 20.0f);
  assert(backend.last_vertices[2].position.x == 40.0f &&
         backend.last_vertices[2].position.y == 60.0f);
  assert(memcmp(&backend.last_vertices[0].color, &color, sizeof(color)) == 0);
  assert(!ArRenderDevice_DrawSolidRect(
      &device, &(ArRenderRectF){0.0f, 0.0f, 0.0f, 1.0f}, color,
      kArRenderBlendMode_Alpha));
  assert(!ArRenderDevice_DrawSolidRect(
      &device, &rectangle, (ArRenderColorF){1.0f, 1.0f, 1.0f, 1.1f},
      kArRenderBlendMode_Alpha));
  assert(backend.draw_geometry_count == 3);
  assert(ArRenderDevice_DrawLine(
      &device, (ArRenderPointF){2.0f, 4.0f},
      (ArRenderPointF){10.0f, 4.0f}, 2.0f, color,
      kArRenderBlendMode_Alpha));
  assert(backend.draw_geometry_count == 4);
  assert(backend.last_vertices[0].position.x == 2.0f &&
         backend.last_vertices[0].position.y == 5.0f);
  assert(backend.last_vertices[2].position.x == 10.0f &&
         backend.last_vertices[2].position.y == 3.0f);
  assert(!ArRenderDevice_DrawLine(
      &device, (ArRenderPointF){2.0f, 4.0f},
      (ArRenderPointF){2.0f, 4.0f}, 1.0f, color,
      kArRenderBlendMode_Alpha));
  assert(backend.draw_geometry_count == 4);
  assert(ArRenderDevice_Present(&device));
  assert(backend.present_count == 1);

  ArRenderDevice_DestroyTexture(&device, texture);
  assert(backend.destroy_count == 2);
  assert(strcmp(ArRenderDevice_LastError(&device), "fake backend error") == 0);
  ArRenderDevice_Reset(&device);
  assert(!ArRenderDevice_IsReady(&device));
}

static void TestIncompleteBackendIsRejected(void) {
  FakeBackend backend = {0};
  ArRenderDevice device = {0};
  ArRenderBackendOps incomplete = kFakeOps;
  incomplete.present = NULL;
  assert(!ArRenderDevice_Init(
      &device, &incomplete, &backend, (ArRenderCapabilities){0}));
  assert(!ArRenderDevice_IsReady(&device));
  incomplete = kFakeOps;
  incomplete.use_output_coordinates = NULL;
  assert(!ArRenderDevice_Init(
      &device, &incomplete, &backend, (ArRenderCapabilities){0}));
  assert(!ArRenderDevice_IsReady(&device));
}

static bool RejectPreparation(void *context) {
  assert(context);
  return false;
}

static void TestPreparationBoundary(void) {
  FakeBackend backend = {0};
  ArRenderDevice device = {0};
  assert(!ArRenderDevice_FinishPreparation(&device));
  assert(ArRenderDevice_Init(&device, &kFakeOps, &backend, (ArRenderCapabilities){0}));
  assert(ArRenderDevice_FinishPreparation(&device)); /* synchronous backend */
  ArRenderBackendOps ops = kFakeOps;
  ops.finish_preparation = RejectPreparation;
  device.ops = &ops;
  assert(!ArRenderDevice_FinishPreparation(&device)); /* cannot advertise readiness */
  assert(backend.present_count == 0);
}

static bool BeginUploads(void *context) {
  FakeBackend *backend = context;
  ++backend->upload_begin_count;
  return !backend->fail_upload_begin;
}

static bool EndUploads(void *context, bool commit) {
  FakeBackend *backend = context;
  ++backend->upload_end_count;
  backend->upload_commit = commit;
  return !backend->fail_upload_end;
}

static void TestUploadBoundaries(void) {
  FakeBackend backend = {0};
  ArRenderDevice device = {0};
  assert(!ArRenderDevice_BeginTextureUploads(&device));
  assert(!ArRenderDevice_EndTextureUploads(&device, true));
  assert(ArRenderDevice_Init(&device, &kFakeOps, &backend, (ArRenderCapabilities){0}));
  /* The mandatory baseline remains usable without any transaction support. */
  const uint32_t pixel = 0x12345678;
  const ArRenderRectI rect = {0,0,1,1};
  assert(ArRenderDevice_BeginTextureUploads(&device));
  assert(ArRenderDevice_UpdateTexture(&device, (ArRenderTexture){1}, &rect, &pixel, 4));
  assert(ArRenderDevice_EndTextureUploads(&device, false));
  assert(backend.update_count == 1 && backend.upload_begin_count == 0 &&
         backend.upload_end_count == 0);

  ArRenderBackendOps ops = kFakeOps;
  ops.begin_texture_uploads = BeginUploads;
  ArRenderDevice_Reset(&device);
  assert(!ArRenderDevice_Init(&device, &ops, &backend, (ArRenderCapabilities){0}));
  ops.end_texture_uploads = EndUploads;
  assert(ArRenderDevice_Init(&device, &ops, &backend, (ArRenderCapabilities){0}));
  assert(ArRenderDevice_BeginTextureUploads(&device));
  assert(ArRenderDevice_EndTextureUploads(&device, true));
  assert(backend.upload_begin_count == 1 && backend.upload_end_count == 1 && backend.upload_commit);
  assert(ArRenderDevice_BeginTextureUploads(&device));
  assert(ArRenderDevice_EndTextureUploads(&device, false));
  assert(!backend.upload_commit);
  backend.fail_upload_begin = true;
  assert(!ArRenderDevice_BeginTextureUploads(&device));
  assert(backend.upload_end_count == 2); /* A failed Begin does not require End. */
  backend.fail_upload_begin = false;
  backend.fail_upload_end = true;
  assert(ArRenderDevice_BeginTextureUploads(&device));
  assert(!ArRenderDevice_EndTextureUploads(&device, true));
  assert(backend.upload_end_count == 3 && backend.upload_commit);
  ops.begin_texture_uploads = NULL;
  ArRenderDevice_Reset(&device);
  assert(!ArRenderDevice_Init(&device, &ops, &backend, (ArRenderCapabilities){0}));
}

static void TestOutputFrameScope(void) {
  const ArRenderColorF black = {0.0f, 0.0f, 0.0f, 1.0f};
  const ArRenderColorF navy = {0.1f, 0.1f, 0.2f, 1.0f};

  FakeBackend full_backend = {
    .output_width = 640,
    .output_height = 480,
  };
  ArRenderDevice full_device = {0};
  assert(ArRenderDevice_Init(
      &full_device, &kFakeOps, &full_backend,
      (ArRenderCapabilities){0}));
  ArRenderOutputFrame frame = {0};
  assert(ArRenderOutputFrame_Begin(
      &full_device, (ArRenderRectI){0, 0, 640, 480},
      black, navy, &frame));
  assert(frame.active && frame.viewport_is_output);
  assert(frame.output_width == 640 && frame.output_height == 480);
  assert(full_backend.use_output_coordinates_count == 1);
  assert(full_backend.get_output_size_count == 1);
  assert(full_backend.clear_count == 1);
  assert(!memcmp(&full_backend.last_clear_color, &navy, sizeof(navy)));
  assert(full_backend.set_viewport_count == 1);
  assert(full_backend.draw_geometry_count == 0);
  assert(ArRenderOutputFrame_EnterFullOutput(&frame));
  assert(ArRenderOutputFrame_RestoreViewport(&frame));
  assert(ArRenderOutputFrame_Finish(&frame));
  assert(!frame.active && full_backend.set_viewport_count == 1);

  FakeBackend inset_backend = {
    .output_width = 640,
    .output_height = 480,
  };
  ArRenderDevice inset_device = {0};
  assert(ArRenderDevice_Init(
      &inset_device, &kFakeOps, &inset_backend,
      (ArRenderCapabilities){0}));
  const ArRenderRectI viewport = {80, 0, 480, 480};
  assert(ArRenderOutputFrame_Begin(
      &inset_device, viewport, black, navy, &frame));
  assert(frame.active && !frame.viewport_is_output);
  assert(inset_backend.clear_count == 1);
  assert(!memcmp(&inset_backend.last_clear_color, &black, sizeof(black)));
  assert(inset_backend.set_viewport_count == 2);
  assert(inset_backend.target_state.viewport_set);
  assert(!memcmp(
      &inset_backend.target_state.viewport, &viewport, sizeof(viewport)));
  assert(inset_backend.draw_geometry_count == 1);
  assert(inset_backend.last_draw_state.blend == kArRenderBlendMode_Opaque);
  assert(!memcmp(&inset_backend.last_vertices[0].color,
                 &navy, sizeof(navy)));
  assert(inset_backend.last_vertices[2].position.x == 480.0f);
  assert(inset_backend.last_vertices[2].position.y == 480.0f);
  assert(ArRenderOutputFrame_EnterFullOutput(&frame));
  assert(!inset_backend.target_state.viewport_set);
  assert(ArRenderOutputFrame_RestoreViewport(&frame));
  assert(inset_backend.target_state.viewport_set);
  assert(ArRenderOutputFrame_Finish(&frame));
  assert(!inset_backend.target_state.viewport_set);
  assert(inset_backend.set_viewport_count == 5);

  assert(!ArRenderOutputFrame_Begin(
      &inset_device, (ArRenderRectI){600, 0, 80, 480},
      black, navy, &frame));
  assert(!frame.active);
  assert(inset_backend.clear_count == 1);

  inset_backend.fail_draw_geometry = true;
  const int viewport_calls_before_failure = inset_backend.set_viewport_count;
  assert(!ArRenderOutputFrame_Begin(
      &inset_device, viewport, black, navy, &frame));
  assert(!frame.active);
  assert(!inset_backend.target_state.viewport_set);
  assert(inset_backend.set_viewport_count ==
         viewport_calls_before_failure + 3);

  inset_backend.fail_draw_geometry = false;
  assert(ArRenderOutputFrame_BeginAspectFit(
      &inset_device, false, 4, 3, black, navy, &frame));
  assert(frame.viewport.x == 0 && frame.viewport.y == 0);
  assert(frame.viewport.w == 640 && frame.viewport.h == 480);
  assert(frame.viewport_is_output);
  assert(ArRenderOutputFrame_Finish(&frame));

  inset_backend.output_width = 1280;
  inset_backend.output_height = 720;
  inset_backend.target_state.viewport_set = true;
  inset_backend.target_state.clip_enabled = true;
  int full_width = 0;
  int full_height = 0;
  assert(ArRenderOutput_UseFull(
      &inset_device, &full_width, &full_height));
  assert(full_width == 1280 && full_height == 720);
  assert(!inset_backend.target_state.viewport_set);
  assert(!inset_backend.target_state.clip_enabled);

  ArRenderRectI resolved_viewport = {0};
  int resolved_width = 0;
  int resolved_height = 0;
  assert(ArRenderOutput_ResolveAspectFit(
      &inset_device, false, 4, 3, &resolved_viewport,
      &resolved_width, &resolved_height));
  assert(resolved_viewport.x == 160 && resolved_viewport.y == 0);
  assert(resolved_viewport.w == 960 && resolved_viewport.h == 720);
  assert(resolved_width == 1280 && resolved_height == 720);
  assert(ArRenderOutput_ResolveAspectFit(
      &inset_device, true, 4, 3, &resolved_viewport, NULL, NULL));
  assert(resolved_viewport.x == 0 && resolved_viewport.y == 0);
  assert(resolved_viewport.w == 1280 && resolved_viewport.h == 720);
  assert(!ArRenderOutput_ResolveAspectFit(
      &inset_device, false, 0, 3, &resolved_viewport, NULL, NULL));

  assert(ArRenderOutputFrame_BeginAspectFit(
      &inset_device, false, 4, 3, black, navy, &frame));
  assert(frame.viewport.x == 160 && frame.viewport.y == 0);
  assert(frame.viewport.w == 960 && frame.viewport.h == 720);
  assert(!frame.viewport_is_output);
  assert(ArRenderOutputFrame_Finish(&frame));

  assert(ArRenderOutputFrame_BeginAspectFit(
      &inset_device, true, 4, 3, black, navy, &frame));
  assert(frame.viewport.x == 0 && frame.viewport.y == 0);
  assert(frame.viewport.w == 1280 && frame.viewport.h == 720);
  assert(frame.viewport_is_output);
  assert(ArRenderOutputFrame_Finish(&frame));
  assert(!ArRenderOutputFrame_BeginAspectFit(
      &inset_device, false, 0, 3, black, navy, &frame));
  assert(!frame.active);
}

static void TestSceneResolution(void) {
  FakeBackend backend = {.output_width = 3440, .output_height = 1440};
  ArRenderDevice device = {0};
  assert(ArRenderDevice_Init(&device, &kFakeOps, &backend,
      (ArRenderCapabilities){.flags = kArRenderCapability_RenderTargets |
                                      kArRenderCapability_ScopedRenderTargets |
                                      kArRenderCapability_CustomShaders}));
  const ArRenderRectI image = {440, 0, 2560, 1440};
  const ArRenderTexture parent = {41};
  backend.target_state.target = parent;
  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_Native,
                                false, kSceneAntiAliasing_Off) ==
         kArRenderTargetBegin_Omitted);
  assert(backend.create_count == 0);
  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_720p,
                                false, kSceneAntiAliasing_Off) ==
         kArRenderTargetBegin_Ready);
  assert(backend.last_desc.width == 1280 && backend.last_desc.height == 720);
  assert(backend.target_state.target.value != parent.value);
  ArRenderRectI scene = {0, 0, 1280, 720};
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Nearest));
  assert(!memcmp(&scene, &image, sizeof(image)));
  assert(backend.target_state.target.value == parent.value);
  assert(!backend.target_state.viewport_set && backend.clear_count == 1);
  assert(backend.last_source.w == 1280 && backend.last_source.h == 720);
  assert(backend.last_destination.w == 2560 && backend.last_destination.h == 1440);
  assert(backend.last_destination.x == 440);
  assert(backend.last_draw_state.filter == kArRenderFilter_Nearest);
  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_720p,
                                false, kSceneAntiAliasing_Off) ==
         kArRenderTargetBegin_Ready);
  assert(backend.create_count == 1);
  assert(ArRenderSceneScale_Cancel(&device));
  assert(backend.target_state.target.value == parent.value && backend.draw_texture_count == 1);
  ArRenderSceneScale_Reset(&device);
  assert(backend.destroy_count == 1);
  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_2160p,
                                true, kSceneAntiAliasing_Smaa) == kArRenderTargetBegin_Ready);
  assert(backend.last_desc.width == 3840 && backend.last_desc.height == 2160);
  assert(ArRenderSceneScale_Viewport(&device, &scene));
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Linear));
  assert(backend.last_draw_state.flags & kArRenderDrawState_SceneResolve);
  assert(backend.last_draw_state.scene_resolve == kArRenderSceneResolve_Downsample);
  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_Native,
                                false, kSceneAntiAliasing_Fxaa) == kArRenderTargetBegin_Ready);
  assert(ArRenderSceneScale_Viewport(&device, &scene));
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Linear));
  assert(backend.last_draw_state.flags & kArRenderDrawState_SceneResolve);
  assert(backend.last_draw_state.scene_resolve == kArRenderSceneResolve_Fxaa);
  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_Native,
                                false, kSceneAntiAliasing_Smaa) == kArRenderTargetBegin_Ready);
  assert(ArRenderSceneScale_Viewport(&device, &scene));
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Linear));
  assert(backend.last_draw_state.scene_resolve == kArRenderSceneResolve_Smaa);
  assert(backend.target_state.target.value == parent.value);

  const int draws = backend.draw_texture_count;
  const int creates = backend.create_count;
  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_Native,
                                false, kSceneAntiAliasing_Off) ==
         kArRenderTargetBegin_Omitted);
  assert(!ArRenderSceneScale_Viewport(&device, &scene));
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Linear));
  assert(backend.draw_texture_count == draws && backend.create_count == creates);
  assert(backend.target_state.target.value == parent.value);

  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_2160p,
                                false, kSceneAntiAliasing_Off) ==
         kArRenderTargetBegin_Omitted);
  assert(!ArRenderSceneScale_Viewport(&device, &scene));
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Linear));
  assert(backend.draw_texture_count == draws && backend.create_count == creates);
  assert(backend.target_state.target.value == parent.value);

  assert(ArRenderSceneScale_Begin(&device, image, kRenderResolution_720p,
                                false, kSceneAntiAliasing_Off) ==
         kArRenderTargetBegin_Ready);
  assert(ArRenderSceneScale_Viewport(&device, &scene));
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Linear));
  assert(!(backend.last_draw_state.flags & kArRenderDrawState_SceneResolve));

  const int clears = backend.clear_count;
  const ArRenderRectI full = {0, 0, 3440, 1440};
  assert(ArRenderSceneScale_Begin(&device, full, kRenderResolution_Native,
                                false, kSceneAntiAliasing_Smaa) == kArRenderTargetBegin_Ready);
  assert(ArRenderSceneScale_Viewport(&device, &scene));
  assert(ArRenderSceneScale_Resolve(&device, &scene, kArRenderFilter_Linear));
  assert(backend.clear_count == clears);
  assert(backend.last_draw_state.blend == kArRenderBlendMode_Opaque);
  ArRenderSceneScale_Reset(&device);
}

static void TestDirtyUploadWorksWithoutANativeRenderer(void) {
  FakeBackend backend = {0};
  ArRenderDevice device = {0};
  assert(ArRenderDevice_Init(
      &device, &kFakeOps, &backend, (ArRenderCapabilities){0}));

  PresentationUploadMirror mirror = {0};
  PresentationUploadResult result = {0};
  ArRenderTexture texture = {42};
  uint32_t pixels[4] = {1, 2, 3, 4};
  assert(PresentationUploadMirror_UploadArgb8888(
      &mirror, &device, texture, (const uint8_t *)pixels,
      2, 2, 2 * (int)sizeof(uint32_t), 10, 20, &result));
  assert(result.changed && result.uploaded_bytes == sizeof(pixels));
  assert(backend.update_count == 1);
  assert(backend.last_update.x == 10 && backend.last_update.y == 20 &&
         backend.last_update.w == 2 && backend.last_update.h == 2);

  memset(&result, 0xff, sizeof(result));
  assert(PresentationUploadMirror_UploadArgb8888(
      &mirror, &device, texture, (const uint8_t *)pixels,
      2, 2, 2 * (int)sizeof(uint32_t), 10, 20, &result));
  assert(!result.changed && result.uploaded_bytes == 0);
  assert(backend.update_count == 1);

  pixels[3] = 5;
  assert(PresentationUploadMirror_UploadArgb8888(
      &mirror, &device, texture, (const uint8_t *)pixels,
      2, 2, 2 * (int)sizeof(uint32_t), 10, 20, &result));
  assert(result.changed && result.uploaded_bytes == sizeof(uint32_t));
  assert(backend.update_count == 2);
  assert(backend.last_update.x == 11 && backend.last_update.y == 21 &&
         backend.last_update.w == 1 && backend.last_update.h == 1);
  PresentationUploadMirror_Reset(&mirror);
}

int main(void) {
  TestUploadBoundaries();
  TestPreparationBoundary();
  TestDeviceDispatchAndCapabilities();
  TestIncompleteBackendIsRejected();
  TestOutputFrameScope();
  TestSceneResolution();
  TestDirtyUploadWorksWithoutANativeRenderer();
  puts("render_device_test: ok");
  return 0;
}
