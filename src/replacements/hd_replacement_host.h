#ifndef AR_HD_REPLACEMENT_HOST_H
#define AR_HD_REPLACEMENT_HOST_H
/* HdReplacementHost: host resources for HD replacements. Loads and reloads
 * the replacement textures, owns the Mode-7 overlay surface,
 * and binds only the capture surfaces needed by replacement art.
 * Phase: host (main thread, between frames). */

#include <stdbool.h>
#include <stdint.h>

#include "render/render_types.h"

enum { kHdMode7Scale = 4 };

/* Present-time Mode-7 resources. They are host-created and synchronously
 * consumed by present_hd_replacements.c; emulated state never owns these allocations. */
typedef struct HdMode7Texture {
  ArRenderTexture handle;
  ArRenderRectI uploaded; /* Empty after a resize or failed upload. */
  ArRenderTexture gpu_overlay;
  ArRenderRectI gpu_uploaded;
} HdMode7Texture;

HdMode7Texture *HdReplacementHost_Mode7Texture(void);
struct FrameSlot;
uint64_t HdReplacementHost_UploadMode7(const struct FrameSlot *slot);

void HdReplacementHost_LoadTextures(void);
void HdReplacementHost_BindSurfaces(void);
void HdReplacementHost_ReloadTextures(void);
void HdReplacementHost_Shutdown(void);

/* Rebind existing art surfaces after the common PPU outputs are configured. */
struct HostPpuOutputControl;
void HdReplacementHost_RebindSurfaces(const struct HostPpuOutputControl *output);

#endif /* AR_HD_REPLACEMENT_HOST_H */
