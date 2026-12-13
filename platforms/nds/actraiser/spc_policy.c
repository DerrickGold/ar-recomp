// ActRaiser's SPC driver policy: the SPC700 doesn't run on the ARM9; this answers the
// CPU's port-0 commands the way ActRaiser's driver does, so the game's handshakes pass.
// Commands (names from the decomp, src/actraiser/actraiser_spc_upload.c):
//   F1 handshake       -> echo F1
//   01 after F1        -> "continue": clear port 0 to 00
//   F0 prepare upload  -> 00
//   FF begin upload    -> AA BB on ports 0/1 (the uploader's ready word, 0xBBAA)
//   01 otherwise       -> "start song": echo 01
//   anything else      -> echo it (counted in g_ards_spc_hle_unknown)
// Ports 1-3 otherwise read 0 (the scene code waits for port 3 = 0). Uploads are already
// HLE'd by the runtime (common_rtl.c upload_spc_image), which leaves the ports at 0.
// The game's descriptor hands this to snes-ds (snesds.h, spc_port_write); the ARM7 still
// plays the real driver. Build with SNESDS_CFLAGS=-DSNESDS_SPC_HLE=0 to run the SPC700 on the
// ARM9 instead.
#include <stdbool.h>
#include <stdint.h>

#include "snes/apu.h"

uint32_t g_ards_spc_hle_unknown;
uint8_t g_ards_spc_hle_last_unknown;

static bool s_after_handshake;

static void Out(Apu *apu, uint8_t port, uint8_t value)
{
    if (apu->outPorts[port] == value) return;
    apu->outPorts[port] = value;
    if (g_apu_spc_port_write_trace_hook) g_apu_spc_port_write_trace_hook(apu, port, value);
}

void ActRaiser_DsSpcPortWrite(Apu *apu, uint8_t port, uint8_t value)
{
    if (port != 0) return;  // ports 1-3: SFX/event words, never answered
    switch (value) {
    case 0xf1: Out(apu, 0, 0xf1); s_after_handshake = true; return;
    case 0xf0: Out(apu, 0, 0x00); break;
    case 0xff: Out(apu, 0, 0xaa); Out(apu, 1, 0xbb); break;
    case 0x01: Out(apu, 0, s_after_handshake ? 0x00 : 0x01); break;
    case 0x00: break;
    default:
        g_ards_spc_hle_unknown++;
        g_ards_spc_hle_last_unknown = value;
        Out(apu, 0, value);
        break;
    }
    s_after_handshake = false;
}
