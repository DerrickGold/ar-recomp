#ifndef AR_RENDER_DEVICE_H
#define AR_RENDER_DEVICE_H

/* Render device resources, capabilities and commands shared by backends. */

#include "render_types.h"

typedef struct ArRenderTextureRegionCopy {
  ArRenderTexture source, destination;
  ArRenderRectI source_rect;
  int destination_x, destination_y;
} ArRenderTextureRegionCopy;

typedef struct ArRenderTextureRegionUpload {
  ArRenderTexture texture;
  ArRenderRectI rect;
  const void *pixels;
  int pitch_bytes;
} ArRenderTextureRegionUpload;

/* One dispatch occurs per resource operation or draw batch, never per pixel or
 * per vertex. Backends own resource storage; portable code sees only typed
 * opaque handles. */

typedef struct ArRenderBackendOps {
  size_t struct_size;

  bool (*create_texture)(void *context, const ArRenderTextureDesc *desc,
                         ArRenderTexture *out_texture);
  void (*destroy_texture)(void *context, ArRenderTexture texture);
  bool (*update_texture)(void *context, ArRenderTexture texture,
                         const ArRenderRectI *destination,
                         const void *pixels, int pitch_bytes);

  bool (*set_render_target)(void *context, ArRenderTexture target);
  /* Select one render unit per physical pixel of the current output/target,
   * bypassing any host-side logical scaling left by an earlier path. */
  bool (*use_output_coordinates)(void *context);
  /* Physical extent of the bound target, or the platform backbuffer when no
   * target is bound. Logical presentation and viewport state do not affect it. */
  bool (*get_output_size)(void *context, int *width, int *height);
  bool (*set_viewport)(void *context, const ArRenderRectI *viewport);
  bool (*set_clip_rect)(void *context, const ArRenderRectI *clip);
  bool (*capture_render_target_state)(void *context,
                                      ArRenderTargetState *state);
  bool (*restore_render_target_state)(void *context,
                                      const ArRenderTargetState *state);
  bool (*clear)(void *context, ArRenderColorF color);
  bool (*draw_texture)(void *context, ArRenderTexture texture,
                       const ArRenderRectF *source,
                       const ArRenderRectF *destination,
                       const ArRenderDrawState *state);
  bool (*draw_geometry)(void *context, ArRenderTexture texture,
                        const ArRenderVertex2D *vertices, int vertex_count,
                        const int32_t *indices, int index_count,
                        const ArRenderDrawState *state);
  bool (*present)(void *context);
  const char *(*last_error)(void *context);
  /* Optional boot/reset boundary: materialize backend-owned drawing variants
   * and finish queued preparation before gameplay can use the device. */
  bool (*finish_preparation)(void *context);
  /* Optional pair; see BeginTextureUploads/EndTextureUploads below. */
  bool (*begin_texture_uploads)(void *context);
  bool (*end_texture_uploads)(void *context, bool commit);
  /* Ordered owner-thread transfer of compatible native 32-bit textures. */
  bool (*transfer_texture_regions)(void *context, const ArRenderTextureRegionCopy *copies,
      unsigned copy_count, const ArRenderTextureRegionUpload *uploads, unsigned upload_count);
  void (*flush_pipeline_cache)(void *context);
} ArRenderBackendOps;

typedef struct ArRenderDevice {
  const ArRenderBackendOps *ops;
  void *context;
  ArRenderCapabilities capabilities;
} ArRenderDevice;

/* Bind a backend-owned context and immutable operation table. All operations
 * needed by the portable baseline renderer are mandatory; optional enhanced
 * behavior is advertised through capabilities. */
bool ArRenderDevice_Init(ArRenderDevice *device,
                         const ArRenderBackendOps *ops,
                         void *context,
                         ArRenderCapabilities capabilities);
void ArRenderDevice_Reset(ArRenderDevice *device);
bool ArRenderDevice_IsReady(const ArRenderDevice *device);
const ArRenderCapabilities *ArRenderDevice_Capabilities(
    const ArRenderDevice *device);

bool ArRenderDevice_CreateTexture(ArRenderDevice *device,
                                  const ArRenderTextureDesc *desc,
                                  ArRenderTexture *out_texture);
void ArRenderDevice_DestroyTexture(ArRenderDevice *device,
                                   ArRenderTexture texture);
bool ArRenderDevice_UpdateTexture(ArRenderDevice *device,
                                  ArRenderTexture texture,
                                  const ArRenderRectI *destination,
                                  const void *pixels, int pitch_bytes);
/* Owner-thread upload-only scope. A successful Begin must be paired with one
 * End; no draws, target/state changes or resource creation/destruction may
 * intervene. Updates may be deferred until End(true). On any failed update,
 * call End(false) and invalidate every speculative upload mirror in the scope.
 * A failed End(true) likewise invalidates all mirrors; do not draw that frame.
 * End(false) reports whether cancellation completed, not successful uploads.
 * Backends without this optional pair execute normal immediate updates and
 * treat both boundaries as successful no-ops; cancellation does not roll back
 * those updates. Callers must therefore recover by uploading again, never by
 * relying on unchanged old texture contents after a failure. */
bool ArRenderDevice_BeginTextureUploads(ArRenderDevice *device);
bool ArRenderDevice_EndTextureUploads(ArRenderDevice *device, bool commit);
/* Copies run before uploads. Upload-only batches use ordinary texture uploads.
 * Source and destination of a copy must be different textures.
 * Invalidate destination contents on failure. */
bool ArRenderDevice_TransferTextureRegions(ArRenderDevice *device,
    const ArRenderTextureRegionCopy *copies, unsigned copy_count,
    const ArRenderTextureRegionUpload *uploads, unsigned upload_count);
/* An invalid target selects the platform's default output. NULL viewport or
 * clip rectangles restore the complete target extent / disable clipping. */
bool ArRenderDevice_SetRenderTarget(ArRenderDevice *device,
                                    ArRenderTexture target);
/* Establish physical output-pixel coordinates before drawing a viewport.
 * Backends without an implicit logical transform implement this as a
 * successful no-op. Output-size queries are always physical and do not
 * require this call first. */
bool ArRenderDevice_UseOutputCoordinates(ArRenderDevice *device);
bool ArRenderDevice_GetOutputSize(ArRenderDevice *device,
                                  int *width, int *height);
bool ArRenderDevice_SetViewport(ArRenderDevice *device,
                                const ArRenderRectI *viewport);
bool ArRenderDevice_SetClipRect(ArRenderDevice *device,
                                const ArRenderRectI *clip);
/* Scoped target entry is an optional extension. Begin captures the caller's
 * target/viewport/clip, binds `target`, selects its full viewport, and disables
 * clipping. Omitted guarantees that the caller state is intact; StateLost is
 * fatal to the current frame because subsequent draw ownership is unknown.
 * A Ready begin must be paired with EndTarget exactly once. */
/* Save the current target/viewport/clip without changing them. Pair a
 * successful save with EndTarget to isolate a recoverable scene attempt. */
bool ArRenderDevice_CaptureTargetState(ArRenderDevice *device, ArRenderTargetState *state);
ArRenderTargetBeginResult ArRenderDevice_BeginTarget(
    ArRenderDevice *device, ArRenderTexture target,
    ArRenderTargetState *state);
bool ArRenderDevice_EndTarget(ArRenderDevice *device,
                              const ArRenderTargetState *state);
bool ArRenderDevice_Clear(ArRenderDevice *device, ArRenderColorF color);
bool ArRenderDevice_DrawTexture(ArRenderDevice *device,
                                ArRenderTexture texture,
                                const ArRenderRectF *source,
                                const ArRenderRectF *destination);
bool ArRenderDevice_DrawTextureWithState(
    ArRenderDevice *device, ArRenderTexture texture,
    const ArRenderRectF *source, const ArRenderRectF *destination,
    const ArRenderDrawState *state);
bool ArRenderDevice_DrawTextureTinted(ArRenderDevice *device,
                                      ArRenderTexture texture,
                                      const ArRenderRectF *source,
                                      const ArRenderRectF *destination,
                                      ArRenderColorF tint);
/* An invalid geometry texture selects untextured per-vertex colour. */
bool ArRenderDevice_DrawGeometry(ArRenderDevice *device,
                                 ArRenderTexture texture,
                                 const ArRenderVertex2D *vertices,
                                 int vertex_count,
                                 const int32_t *indices,
                                 int index_count);
/* `state` may be NULL; blend and texture-address overrides are scoped to this
 * submission. Geometry tint is rejected because vertex colours own its
 * modulation. Addressing is rejected for untextured geometry. */
bool ArRenderDevice_DrawGeometryWithState(
    ArRenderDevice *device, ArRenderTexture texture,
    const ArRenderVertex2D *vertices, int vertex_count,
    const int32_t *indices, int index_count,
    const ArRenderDrawState *state);
/* Convenience batch for a uniformly coloured, untextured rectangle. The
 * explicit blend keeps this draw independent of backend-global state. */
bool ArRenderDevice_DrawSolidRect(ArRenderDevice *device,
                                  const ArRenderRectF *rectangle,
                                  ArRenderColorF color,
                                  ArRenderBlendMode blend);
/* Convenience geometry for host guides and debug overlays. The segment is a
 * screen-space quad of `thickness` pixels, so every backend gets the same
 * behavior without growing the mandatory operation table with line drawing. */
bool ArRenderDevice_DrawLine(ArRenderDevice *device,
                             ArRenderPointF start,
                             ArRenderPointF end,
                             float thickness,
                             ArRenderColorF color,
                             ArRenderBlendMode blend);
bool ArRenderDevice_Present(ArRenderDevice *device);
/* May wait for the GPU. Call only during boot/device-reset preparation, never
 * per frame. Backends with synchronous preparation can omit the operation. */
bool ArRenderDevice_FinishPreparation(ArRenderDevice *device);
/* Persist warmed pipelines when the backend maintains a driver cache. */
void ArRenderDevice_FlushPipelineCache(ArRenderDevice *device);
const char *ArRenderDevice_LastError(const ArRenderDevice *device);

#endif /* AR_RENDER_DEVICE_H */
