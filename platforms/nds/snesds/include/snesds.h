#pragma once
// snes-ds: runs a snesrecomp-go game on a Nintendo DS (PLAN.md, "snes-ds").
// A game hands SnesDs_Run one descriptor; everything game-specific comes through it.
// This header and the rest of snesds/ name no game.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "snesrecomp/game.h"  // RtlGameModule

typedef struct Apu Apu;

typedef struct SnesDsGame {
    const char *title;            // boot line and stats banner
    const RtlGameModule *module;  // passed to RtlRegisterGame
    // After SnesInit: any reset the game's host does, PPU output binding, power-on WRAM/SRAM
    // fills, saves, game setup. Returns false to halt (it printed why).
    bool (*boot)(void);
    // Software video (ARDS_VIDEO_SW) only: the PPU's ARGB8888 frame at SNES (0, 0), and its
    // pitch in bytes. The game owns the buffer and binds it in boot.
    const uint8_t *(*sw_frame)(size_t *pitch);
    uint8_t crop_top;  // 224 -> 192 lines: the first SNES line shown (0..32)
    // Optional SPC driver policy: answers the CPU's port writes on the ARM9, so the SPC700
    // runs only on the ARM7 and the game never waits for it. NULL (or -DARDS_SPC_HLE=0)
    // runs the SPC700 on the ARM9 instead.
    void (*spc_port_write)(Apu *apu, uint8_t port, uint8_t value);
    // Optional, before each SNES frame: may replace the pad (input replays, test warps).
    // pad uses the SNES serial order (bit 0 = B .. bit 11 = R); frame = SNES frames run.
    uint32_t (*pad)(uint32_t pad, uint32_t frame);
    // Optional, once per SNES frame after it is drawn, before the APU events go to the ARM7.
    void (*frame_end)(void);
    // Optional DLDI fallback when NitroFS has no ROM. SHA-256 identifies the
    // exact headerless ROM expected by this cartridge's generated code.
    const char *external_rom;
    const char *external_rom_sha256;
    // Read the ARM7's real SPC ports. Mutually exclusive with a local port policy.
    bool spc_live_ports;
    // Optional adapter for a verified upload loop in live-port mode. Returning
    // true advances the loop and resumes at its compare. False falls back to
    // the shared poll batching or the original scalar loop.
    bool (*spc_packet_wait)(CpuState *cpu, uint32_t pc, uint16_t address, uint8_t width);
    // Optional, in a build with -DARDS_OBJ_TABLES=2: while the game rewrites OAM part-way
    // down the screen (a split screen), show two 96-line bands instead of the single crop:
    // SNES lines split_top.. on the upper half of the DS screen and split_lower.. on the
    // lower. Both zero keeps crop_top.
    uint8_t split_top, split_lower;
} SnesDsGame;

// Runs the game; never returns on hardware.
int SnesDs_Run(const SnesDsGame *game);

// Game coroutine, for a recompiled main loop that never returns: run it on its own stack and
// switch back to the host at each vblank wait. Prepare returns the stack pointer to load on
// the first switch, which calls entry (entry must never return).
void *SnesDs_CoroutinePrepare(void *stack, size_t size, void (*entry)(void));
void SnesDs_CoroutineSwitch(void **save_sp, void *load_sp);
