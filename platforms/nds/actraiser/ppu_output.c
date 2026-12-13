// ActRaiser's PPU output binding for snes-ds: the host function the core calls after a
// reset, and the software video path's frame (snesds.h, sw_frame).
#include <stddef.h>
#include <stdint.h>

#include "action/action_obj_apron.h"
#include "host/host_frame_surfaces.h"
#include "host/host_ppu_output.h"
#include "snesrecomp/game_runtime.h"

#include "video.h"  // SNESDS_VIDEO_SW

// The desktop defines these in host_display.c, which the DS doesn't build.
int g_snes_width = 256, g_snes_height = 224;

// HostPpuOutput_Rebind (host_ppu_output.c) reduced to the main output: no HUD, mask,
// HD or authentic-compare surfaces. g_pixels is bound apron-wide like the desktop, so
// screen x = 0 sits at column SR_PPU_OBJ_APRON.
void HostPpuOutput_Rebind(void)
{
    SrRunnerHandle *runner = RtlGameRunner();
    if (!runner) return;
    const SnesRunnerApi *api = sr_runner_get_api(SR_RUNNER_ABI_VERSION);
    if (!api || api->struct_size < SNES_RUNNER_API_PPU_OUTPUT_CONTROL_SIZE ||
        (api->capabilities & SR_RUNNER_CAP_PPU_OUTPUT_CONTROL) == 0u)
        return;
    SrGenerationSnapshot generation = {.struct_size = sizeof(generation)};
    if (api->query_generations(runner, &generation) != SR_RESULT_OK) return;
#if SNESDS_VIDEO_SW
    // Only the software path draws: the hardware build binds no main output, so the
    // PPU never touches g_pixels (a 4-byte placeholder there, see stubs.c).
    const SrPpuOutputBindingRequest main_output = {
        .struct_size = sizeof(main_output),
        .lifetime_generation = generation.lifetime_generation,
        .kind = SR_PPU_OUTPUT_MAIN,
        .pixels = g_pixels,
        .pixel_byte_size = kHostFrameSurfaceBytes,
        .pitch_bytes = ActionApron_SurfacePitch(g_snes_width, SR_PPU_OBJ_APRON),
        .height_pixels = kHostDisplayFramebufferHeight,
    };
    (void)api->bind_ppu_output_surface(runner, &main_output);
#endif
    const SrPpuHorizontalMarginRequest margin = {
        .struct_size = sizeof(margin),
        .lifetime_generation = generation.lifetime_generation,
        .mode = SR_PPU_HORIZONTAL_MARGIN_AVAILABLE,
        .budget_pixels = 0u,
    };
    (void)api->configure_ppu_horizontal_margin(runner, &margin);
}

// The software path's frame at screen (0, 0): past the OBJ apron.
const uint8_t *ActRaiser_DsSoftwareFrame(size_t *pitch)
{
    *pitch = ActionApron_SurfacePitch(g_snes_width, SR_PPU_OBJ_APRON);
    return g_pixels + ActionApron_DisplayOffset(SR_PPU_OBJ_APRON);
}
