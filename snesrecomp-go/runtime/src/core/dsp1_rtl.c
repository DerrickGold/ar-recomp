#include "snesrecomp/game/runtime.h"

#include "snes/cart.h"
#include "snes/dsp1.h"
#include "snes/snes.h"

extern Snes *g_snes;

bool RtlAttachDsp1Firmware(const uint8 *firmware, size_t firmware_byte_size) {
    return g_snes != NULL &&
           cart_attach_dsp1(g_snes->cart, firmware, firmware_byte_size);
}

bool RtlAttachDsp1Program(const struct SrDsp1Program *program,
                           const uint8 *check_firmware, size_t firmware_byte_size) {
    return g_snes != NULL &&
           cart_attach_dsp1_program(g_snes->cart, program, check_firmware,
                                    firmware_byte_size);
}

bool RtlDsp1Diverged(void) {
    return g_snes != NULL && g_snes->cart != NULL && dsp1_diverged(g_snes->cart->dsp1);
}

uint64 RtlDsp1CheckedAccesses(void) {
    return g_snes != NULL && g_snes->cart != NULL
        ? dsp1_checked_accesses(g_snes->cart->dsp1) : 0u;
}
