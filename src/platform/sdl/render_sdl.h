#ifndef AR_RENDER_SDL_H
#define AR_RENDER_SDL_H
/* ArSdlRenderBackend: creates the production SDL GPU renderer behind the
 * portable render device, choosing the GPU driver (D3D12, Vulkan, Metal) and
 * falling back to SDL's own order.
 * Phase: host (video boot and shutdown).
 * Tests: tests/render_sdl_present_test.c */

#include "render/render_device.h"

typedef struct SDL_Window SDL_Window;

/* Create the production SDL GPU renderer and bind it to the portable device.
 * Platform builds select one backend implementation; it is created once at
 * video boot and owns the native renderer until shutdown-time Destroy.
 * `gpu_driver` names an SDL GPU driver ("direct3d12", "vulkan", "metal") or is
 * NULL for SDL's own order; a named driver that cannot create a working
 * output is logged and retried with SDL's order. */
bool ArSdlRenderBackend_CreateForWindow(ArRenderDevice *device,
                                        SDL_Window *window,
                                        const char *gpu_driver);
void ArSdlRenderBackend_Destroy(ArRenderDevice *device);
/* Whether this SDL build contains the named GPU driver. Compiled in is not the
 * same as usable on this machine; creation still falls back. */
bool ArSdlRenderBackend_HasGpuDriver(const char *name);
/* SDL driver name of the running device, or NULL before creation. */
const char *ArSdlRenderBackend_GpuDriver(const ArRenderDevice *device);
const char *ArSdlRenderBackend_GpuName(const ArRenderDevice *device);

/* Submit preceding offscreen commands without presenting the window or
 * waiting for a fence/readback. Legacy adapters retain their Flush behavior. */
bool ArSdlRenderBackend_SubmitPending(const ArRenderDevice *device);
/* Drop the native staging buffer after a graphics resource reset. */
void ArSdlRenderBackend_ResetTextureTransfers(const ArRenderDevice *device);

/* Opt-in owner-thread CPU scopes, not GPU timestamps or scanout timings. */
typedef struct ArSdlPresentTrace {
  uint64_t flush_ns, acquire_ns, submit_ns;
  /* Nested breakdowns: command setup + swapchain = acquire;
   * blit recording + queue submit/present API = submit. All are CPU scopes.
   * The prototype may acquire its image before entering the present call. */
  uint64_t command_ns, swapchain_ns, blit_ns, queue_submit_ns;
} ArSdlPresentTrace;
void ArSdlRenderBackend_EnablePresentTrace(const ArRenderDevice *device, bool enabled);
ArSdlPresentTrace ArSdlRenderBackend_LastPresentTrace(const ArRenderDevice *device);
/* Diagnostic for the render owner. A busy slot can defer a draw before any
 * further GPU work is queued. Drawable acquisition may still block. */
void ArSdlRenderBackend_EnablePresentFencePolling(const ArRenderDevice *device, bool enabled);
bool ArSdlRenderBackend_PresentFenceReady(const ArRenderDevice *device);

/* Requires an SDL Vulkan build that supports trying image acquisition without
 * waiting. A successful call can report that an image is still unavailable.
 * If acquired, the image is consumed by Present or FinishUnusedWindowImage. */
bool ArSdlRenderBackend_SupportsNonblockingAcquire(const ArRenderDevice *device);
bool ArSdlRenderBackend_TryAcquireWindowImage(const ArRenderDevice *device, bool *ready);
bool ArSdlRenderBackend_FinishUnusedWindowImage(const ArRenderDevice *device);

/* Platform display policy expressed without exporting the native renderer to
 * host callers. `active` reports the state observed after the request. */
bool ArSdlRenderBackend_SetVSync(ArRenderDevice *device, int requested,
                                 bool *active);
bool ArSdlRenderBackend_SetAllowedFramesInFlight(ArRenderDevice *device,
                                                 uint32_t requested,
                                                 bool *changed);

/* Portrait split for touch devices: while the window is taller than wide the
 * game output covers its top half and a chrome strip the bottom half. Output
 * size queries then describe only the game area. */
void ArSdlRenderBackend_SetPortraitSplit(ArRenderDevice *device, bool enabled);
/* The chrome strip in window pixels; false when no split is in effect. */
bool ArSdlRenderBackend_ChromeRect(const ArRenderDevice *device, ArRenderRectI *rect);
/* Bind the chrome strip, cleared black, in its own pixel coordinates; End
 * restores the previous target. Each presented frame redraws the strip. */
bool ArSdlRenderBackend_BeginChrome(ArRenderDevice *device, ArRenderExtentI *size);
bool ArSdlRenderBackend_EndChrome(ArRenderDevice *device);
/* Bind an opaque window-sized layer, cleared black, in window pixels; End
 * restores the previous target. A frame that drew it presents only this
 * layer, over the game and the chrome strip alike. False without a window. */
bool ArSdlRenderBackend_BeginWindowOverlay(ArRenderDevice *device, ArRenderExtentI *size);
bool ArSdlRenderBackend_EndWindowOverlay(ArRenderDevice *device);

#endif /* AR_RENDER_SDL_H */
