/* SDL renderer resources for the optional HD Mode 7 sampling pass. */
#ifndef AR_HD_MODE7_SDL_H
#define AR_HD_MODE7_SDL_H

#include "render/render_types.h"
#include "snesrecomp/runner/mode7_packet.h"

struct ArRenderDevice;

bool ArSdlHdMode7_Prepare(struct ArRenderDevice *device);
bool ArSdlHdMode7_PreloadArt(const uint32_t *pixels, int width, int height);
bool ArSdlHdMode7_Resolve(struct ArRenderDevice *device, const SrPpuMode7Packet *packet,
                         int capture_height, ArRenderTexture *overlay, int *output_scale);
void ArSdlHdMode7_Reset(void);

#endif
