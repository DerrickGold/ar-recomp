#ifndef AR_PRESENTATION_TEXTURES_H
#define AR_PRESENTATION_TEXTURES_H
/* PresentationTextures: the GPU textures each frame's host surfaces are
 * uploaded into and the present stages sample: the base framebuffer, the
 * authentic comparison frame. Diorama, HUD and SIM resources are feature-owned.
 * Created once the render device exists and destroyed just before it; in between the handles
 * only change across a render device reset. They are presentation resources,
 * not live game state, so the D6 boundary does not fence them off.
 * Phase: host (main thread). */

#include <stdbool.h>

#include "render/render_types.h"

extern ArRenderTexture g_texture;
extern ArRenderTexture g_authentic_texture;
/* Creates the main, comparison, HUD and SIM textures for a session. */
void PresentationTextures_Create(void);
/* Discards the zero-filled diorama planes before render preparation restores them. */
void PresentationTextures_HandleDeviceReset(void);
void PresentationTextures_Destroy(void);

#endif  /* AR_PRESENTATION_TEXTURES_H */
