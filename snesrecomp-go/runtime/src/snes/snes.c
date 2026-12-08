#include "snesrecomp/platform_hooks.h"
#include "snes.h"

#include "snesrecomp/game/apu_sync.h"
#include "runner_internal.h"
#include "snesrecomp/game/runtime_constants.h"
#include "support/audio_audit_internal.h"
#include "apu.h"
#include "cart.h"
#include "cpu.h"
#include "dma.h"
#include "ppu.h"
#include "saveload.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum {
    SNES_SCANLINE_MASTER_CYCLES = 1364,
    SNES_FRAME_SCANLINES = 262,
    SNES_HBLANK_START = 1024,
    SNES_VBLANK_START = 225,
    SNES_OVERSCAN_VBLANK_START = 240,
    SNES_STATUS_READ_STEP = 64,
    SNES_AUTO_JOYPAD_MASTER_CYCLES = 4224,
    SNES_APU_CATCHUP_LIMIT = 10000
};

int snes_frame_counter;
uint64_t g_apu_timer0_total_ticks;

SnesRdnmiReadHook *g_snes_rdnmi_read_hook;
SnesWramWriteHook *g_snes_wram_write_hook;
SnesRegisterWriteHook *g_snes_register_write_hook;
SnesHardwareReadHook *g_snes_hardware_read_hook;
SnesApuPortReadHook *g_snes_apu_port_read_hook;

static uint64_t s_catchup_calls;
static uint64_t s_catchup_cycles;
_Atomic(SrApuCatchupProfileHook *) g_sr_apu_catchup_profile_hook;

void sr_runner_apu_profile_disabled(uint64_t cycles, uint64_t elapsed_ns) {
    (void)cycles;
    (void)elapsed_ns;
}

Snes *snes_init(uint8_t *ram) {
    if (ram == NULL) {
        return NULL;
    }
    Snes *snes = (Snes *)calloc(1u, sizeof(*snes));
    if (snes == NULL) {
        return NULL;
    }
    snes->ram = ram;
    snes->cpu = cpu_init();
    snes->apu = apu_init();
    snes->dma = dma_init(snes);
    snes->ppu = ppu_init();
    snes->cart = cart_init(snes);
    if (snes->cpu == NULL || snes->apu == NULL || snes->dma == NULL ||
        snes->ppu == NULL || snes->cart == NULL) {
        snes_free(snes);
        return NULL;
    }
    sr_runner_bind_ppu_owner(snes, snes->ppu, true);
    return snes;
}

void snes_free(Snes *snes) {
    if (snes == NULL) {
        return;
    }
    sr_runner_clear_mutations(snes);
    sr_runner_bind_ppu_owner(snes, snes->ppu, false);
    cpu_free(snes->cpu);
    apu_free(snes->apu);
    dma_free(snes->dma);
    ppu_free(snes->ppu);
    cart_free(snes->cart);
    free(snes);
}

void snes_saveload(Snes *snes, SaveLoadInfo *info) {
    if (snes == NULL || info == NULL || info->func == NULL) {
        return;
    }
    if (!info->portable) {
        cpu_saveload(snes->cpu, info);
        apu_saveload(snes->apu, info);
        dma_saveload(snes->dma, info);
        ppu_saveload(snes->ppu, info);
        cart_saveload(snes->cart, info);
        info->func(info, &snes->hPos, sizeof(*snes) - offsetof(Snes, hPos));
        info->func(info, snes->ram, kSnesWramSize);
        info->func(info, &snes->ramAdr, sizeof(snes->ramAdr));
        if (!info->saving) {
            snes->cpu->e = false;
            snes_input_reset(snes);
        }
        if (!info->saving && !info->failed) sr_runner_note_load(snes);
        return;
    }
    cpu_saveload(snes->cpu, info);
    apu_saveload(snes->apu, info);
    dma_saveload(snes->dma, info);
    ppu_saveload(snes->ppu, info);
    cart_saveload(snes->cart, info);
    saveload_u16(info, &snes->hPos);
    saveload_u16(info, &snes->vPos);
    saveload_f64(info, &snes->apuCatchupCycles);
    saveload_bool(info, &snes->hIrqEnabled);
    saveload_bool(info, &snes->vIrqEnabled);
    saveload_bool(info, &snes->nmiEnabled);
    saveload_u16(info, &snes->hTimer);
    saveload_u16(info, &snes->vTimer);
    saveload_bool(info, &snes->inNmi);
    saveload_bool(info, &snes->forceNmi);
    saveload_bool(info, &snes->nmiAvail);
    saveload_u32(info, &snes->last4210Block);
    saveload_bool(info, &snes->inIrq);
    saveload_bool(info, &snes->inVblank);
    saveload_bool(info, &snes->autoJoyRead);
    saveload_u16(info, &snes->autoJoyTimer);
    saveload_bool(info, &snes->ppuLatch);
    saveload_u8(info, &snes->multiplyA);
    saveload_u16(info, &snes->multiplyResult);
    saveload_u16(info, &snes->divideA);
    saveload_u16(info, &snes->divideResult);
    saveload_bytes(info, snes->ram, kSnesWramSize);
    saveload_u32(info, &snes->ramAdr);
    if (info->format_version == 0u || info->format_version >= 13u)
        snes_input_saveload(snes, info);
    else if (!info->saving)
        snes_input_reset(snes);
    if (!info->saving) snes->cpu->e = false;
    if (!info->saving && !info->failed) sr_runner_note_load(snes);
}

void snes_reset(Snes *snes, bool hard) {
    if (snes == NULL) {
        return;
    }
    cart_reset(snes->cart);
    cpu_reset(snes->cpu);
    apu_reset(snes->apu);
    dma_reset(snes->dma);
    ppu_reset(snes->ppu);
    if (hard) {
        memset(snes->ram, 0, kSnesWramSize);
    }
    snes->ramAdr = 0u;
    snes->hPos = 0u;
    snes->vPos = 0u;
    snes->apuCatchupCycles = 0.0;
    snes->hIrqEnabled = false;
    snes->vIrqEnabled = false;
    snes->nmiEnabled = false;
    snes->hTimer = 0x01ffu;
    snes->vTimer = 0x01ffu;
    snes->inNmi = false;
    snes->forceNmi = false;
    snes->nmiAvail = false;
    snes->last4210Block = 0u;
    snes->inIrq = false;
    snes->inVblank = false;
    snes->autoJoyRead = false;
    snes->autoJoyTimer = 0u;
    snes_input_reset(snes);
    snes->ppuLatch = false;
    snes->multiplyA = 0xffu;
    snes->multiplyResult = 0xfe01u;
    snes->divideA = 0xffffu;
    snes->divideResult = 0x0101u;
    snes->abiFrameCounter = 0u;
    snes->abiAudioFrameCounter = 0u;
    sr_runner_note_reset(snes);
}

void snes_catchupApu(Snes *snes) {
    if (snes == NULL || snes->apu == NULL) {
        return;
    }
    if (snes->apuCatchupCycles > SNES_APU_CATCHUP_LIMIT) {
        snes->apuCatchupCycles = SNES_APU_CATCHUP_LIMIT;
    }
    int cycles = (int)snes->apuCatchupCycles;
    if (cycles < 0) {
        cycles = 0;
    }
    SrApuCatchupProfileHook *hook = atomic_load_explicit(
        &g_sr_apu_catchup_profile_hook, memory_order_relaxed);
    const bool profile = hook != NULL && hook != sr_runner_apu_profile_disabled;
    const uint64_t profile_start = profile ? audio_trace_wall_ns() : 0u;
    apu_runCycles(snes->apu, (uint32_t)cycles);
    snes->apuCatchupCycles -= cycles;
    if (snes->apuCatchupCycles < 0.0) {
        snes->apuCatchupCycles = 0.0;
    }
    ++s_catchup_calls;
    s_catchup_cycles += (uint64_t)cycles;
    if (profile) {
        hook((uint64_t)cycles, profile_start != 0u
            ? audio_trace_wall_ns() - profile_start : 0u);
    }
}

void snes_catchup_stats(uint64_t *calls, uint64_t *cycles) {
    if (calls != NULL) *calls = s_catchup_calls;
    if (cycles != NULL) *cycles = s_catchup_cycles;
}

unsigned snes_pollApuPortZero(Snes *snes, unsigned port, double cycles_per_poll) {
    /* Keep each lock hold within the audio producer's 256-cycle budget.
     * 112 polls at the runner's 16/7 cycles per poll fit in that budget. */
    enum { polls_per_batch = 112 };
    uint16_t ends[polls_per_batch];
    double remainders[polls_per_batch];
    double fraction = snes->apuCatchupCycles;
    unsigned budget = 0;
    for (unsigned i = 0; i < polls_per_batch; ++i) {
        /* Preserve the repeated add/truncate/subtract rounding of real reads. */
        fraction += cycles_per_poll;
        const unsigned whole = (unsigned)fraction;
        fraction -= whole;
        budget += whole;
        ends[i] = (uint16_t)budget;
        remainders[i] = fraction;
    }
    Apu *apu = snes->apu;
    const unsigned advanced = apu_runCyclesUntilPortZero(apu, budget, port);
    unsigned polls = polls_per_batch;
    if (advanced < budget) {
        /* Round a latch change up to the next real poll. A transient zero
         * that is gone by then must be invisible to the 65816. */
        polls = 1;
        while (ends[polls - 1u] < advanced) ++polls;
        budget = ends[polls - 1u];
        apu_runCycles(apu, budget - advanced);
    }
    snes->apuCatchupCycles = remainders[polls - 1u];
    s_catchup_calls += polls;
    s_catchup_cycles += budget;
    return polls;
}

static void write_wram(Snes *snes, uint32_t offset, uint8_t value) {
    bool observe;
    offset &= kSnesWramMask;
    observe = sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE);
    if (observe || g_snes_wram_write_hook != NULL) {
        const uint8_t old_value = snes->ram[offset];
        snes->ram[offset] = value;
        if (observe) {
            sr_runner_emit_memory_write(
                snes, SR_MEMORY_WRAM, offset, old_value, value, 1u);
        }
        if (g_snes_wram_write_hook != NULL) {
            g_snes_wram_write_hook(offset, old_value, value);
        }
    } else {
        snes->ram[offset] = value;
    }
}

static uint16_t snes_vblank_start(const Snes *snes) {
    return snes != NULL && snes->ppu != NULL && snes->ppu->frameOverscan
        ? SNES_OVERSCAN_VBLANK_START : SNES_VBLANK_START;
}

void snes_setBeamPosition(
        Snes *snes, uint16_t h_master_cycles, uint16_t v_line) {
    bool was_vblank;
    if (snes == NULL) return;
    was_vblank = snes->inVblank;
    /* Callers almost always pass in-range values; the ARM9 has no divider, so take
     * the remainder only when needed (same result). */
    snes->hPos = (uint16_t)(h_master_cycles < SNES_SCANLINE_MASTER_CYCLES
        ? h_master_cycles : h_master_cycles % SNES_SCANLINE_MASTER_CYCLES);
    snes->vPos = (uint16_t)(v_line < SNES_FRAME_SCANLINES
        ? v_line : v_line % SNES_FRAME_SCANLINES);
    snes->inVblank = snes->vPos >= snes_vblank_start(snes);
    /* Frame-sliced execution samples input once at the game boundary. The
     * busy flag still follows the shared beam: native code may wait for both
     * edges of $4212 bit 0 (including with NMI disabled). Polling must not
     * resample input or consume another relative-device packet. */
    const uint32_t joy_elapsed = snes->inVblank
        ? (uint32_t)(snes->vPos - snes_vblank_start(snes)) *
            SNES_SCANLINE_MASTER_CYCLES + snes->hPos
        : SNES_AUTO_JOYPAD_MASTER_CYCLES;
    snes->autoJoyTimer = snes->autoJoyRead &&
            joy_elapsed < SNES_AUTO_JOYPAD_MASTER_CYCLES
        ? (uint16_t)(SNES_AUTO_JOYPAD_MASTER_CYCLES - joy_elapsed) : 0u;
    /* The PPU reloads its OAM address at the visible-to-vblank edge unless
     * forced blank is active. Scanout, polling and game-slice positioning
     * share this transition; repeated positioning within vblank must not
     * restart a partially completed OAM transfer. */
    if (!was_vblank && snes->inVblank) ppu_handleVblank(snes->ppu);
}

void snes_beginVblank(Snes *snes) {
    if (snes == NULL) return;
    snes_setBeamPosition(snes, 0u, snes_vblank_start(snes));
}

static void snes_advanceBeam(Snes *snes, uint32_t master_cycles) {
    uint32_t total;
    uint32_t lines;
    if (snes == NULL) return;
    total = (uint32_t)snes->hPos + master_cycles;
    lines = total / SNES_SCANLINE_MASTER_CYCLES;
    snes_setBeamPosition(
        snes, (uint16_t)(total % SNES_SCANLINE_MASTER_CYCLES),
        (uint16_t)(((uint32_t)snes->vPos + lines) % SNES_FRAME_SCANLINES));
}

void snes_latchPpuCounters(Snes *snes) {
    if (snes == NULL || snes->ppu == NULL) return;
    /* Recompiled instructions do not consume a cycle-exact clock. Advancing
     * one scanline per explicit latch keeps polling live and deterministic,
     * while sharing the same beam state used by $4212 and scanout. */
    snes_advanceBeam(snes, SNES_SCANLINE_MASTER_CYCLES);
    ppu_latchCounters(snes->ppu, (uint16_t)(snes->hPos / 4u), snes->vPos);
}

uint8_t snes_readBBus(Snes *snes, uint8_t address) {
    uint8_t value = 0u;
    if (snes == NULL) return value;
    if (address < 0x40u) {
        if (address == 0x37u) snes_latchPpuCounters(snes);
        value = ppu_read(snes->ppu, address);
    } else if (address < 0x80u) {
        RtlApuLock();
        rtl_accumulate_apu_catchup();
        snes_catchupApu(snes);
        const uint8_t port = (uint8_t)(address & 3u);
#if defined(SNESRECOMP_PLATFORM_HOOKS)
        if (g_sr_apu_backend && g_sr_apu_backend->read_ports)
            g_sr_apu_backend->read_ports(snes->apu, (uint8_t)(1u << port));
#endif
        value = snes->apu->outPorts[port];
        if (g_snes_apu_port_read_hook != NULL) {
            g_snes_apu_port_read_hook(snes, port, value);
        }
        RtlApuUnlock();
    } else if (address == 0x80u) {
        value = snes->ram[snes->ramAdr & kSnesWramMask];
        snes->ramAdr = (snes->ramAdr + 1u) & kSnesWramMask;
    }
    if (sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS)) {
        sr_runner_emit_register_access(
            snes, false, UINT32_C(0x2100) + address, value, 1u);
    }
    return value;
}

void snes_writeBBus(Snes *snes, uint8_t address, uint8_t value) {
    if (snes == NULL) return;
    if (address < 0x40u) {
        ppu_write(snes->ppu, address, value);
    } else if (address < 0x80u) {
        RtlApuWrite((uint16_t)(0x2100u + address), value);
    } else {
        switch (address) {
            case 0x80u:
                write_wram(snes, snes->ramAdr, value);
                snes->ramAdr = (snes->ramAdr + 1u) & kSnesWramMask;
                break;
            case 0x81u:
                snes->ramAdr = (snes->ramAdr & 0x1ff00u) | value;
                break;
            case 0x82u:
                snes->ramAdr = (snes->ramAdr & 0x100ffu) |
                               ((uint32_t)value << 8);
                break;
            case 0x83u:
                snes->ramAdr = (snes->ramAdr & 0x0ffffu) |
                               ((uint32_t)(value & 1u) << 16);
                break;
            default: break;
        }
    }
    if (sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS)) {
        sr_runner_emit_register_access(
            snes, true, UINT32_C(0x2100) + address, value, 1u);
    }
}

uint16_t SwapInputBits(uint16_t value) {
    value = (uint16_t)(((value & 0x5555u) << 1) | ((value >> 1) & 0x5555u));
    value = (uint16_t)(((value & 0x3333u) << 2) | ((value >> 2) & 0x3333u));
    value = (uint16_t)(((value & 0x0f0fu) << 4) | ((value >> 4) & 0x0f0fu));
    return (uint16_t)((value << 8) | (value >> 8));
}

uint8_t snes_readReg(Snes *snes, uint16_t address) {
    return snes_readReg_at(snes, address, RTL_RDNMI_UNKNOWN_READ_SITE);
}

uint8_t snes_readReg_at(Snes *snes, uint16_t address, uint32_t read_site_pc24) {
    uint8_t value = 0u;
    if (snes == NULL) return value;
    switch (address) {
        case 0x4210u:
            if (g_snes_rdnmi_read_hook != NULL) {
                const RtlRdnmiReadContext context = {
                    read_site_pc24 == RTL_RDNMI_UNKNOWN_READ_SITE
                        ? RTL_RDNMI_READ_CONTEXT_V2_SIZE : RTL_RDNMI_READ_CONTEXT_V3_SIZE,
                    (snes->forceNmi ? RTL_RDNMI_FORCE_NMI : 0u) |
                        (snes->inNmi ? RTL_RDNMI_IN_NMI : 0u) |
                        (snes->nmiAvail ? RTL_RDNMI_AVAILABLE : 0u),
                    read_site_pc24,
                };
                const int overridden = g_snes_rdnmi_read_hook(&context);
                if (overridden >= 0) {
                    value = (uint8_t)overridden;
                    break;
                }
            }
            value = (uint8_t)(0x02u |
                ((snes->inNmi || snes->forceNmi) ? 0x80u : 0u));
            snes->inNmi = false;
            break;
        case 0x4211u:
            value = snes->inIrq ? 0x80u : 0u;
            snes->inIrq = false;
            break;
        case 0x4212u:
            snes_advanceBeam(snes, SNES_STATUS_READ_STEP);
            value = (uint8_t)((snes->autoJoyTimer != 0u ? 1u : 0u) |
                              (snes->hPos >= SNES_HBLANK_START ? 0x40u : 0u) |
                              (snes->inVblank ? 0x80u : 0u));
            break;
        case 0x4213u: value = snes->ppuLatch ? 0x80u : 0u; break;
        case 0x4214u: value = (uint8_t)snes->divideResult; break;
        case 0x4215u: value = (uint8_t)(snes->divideResult >> 8); break;
        case 0x4216u: value = (uint8_t)snes->multiplyResult; break;
        case 0x4217u: value = (uint8_t)(snes->multiplyResult >> 8); break;
        case 0x4016u:
        case 0x4017u: value = snes_input_read(snes, address & 1u); break;
        case 0x4218u:
            value = (uint8_t)snes_input_auto_result(snes, 0u); break;
        case 0x4219u:
            value = (uint8_t)(snes_input_auto_result(snes, 0u) >> 8);
            break;
        case 0x421au:
            value = (uint8_t)snes_input_auto_result(snes, 1u); break;
        case 0x421bu:
            value = (uint8_t)(snes_input_auto_result(snes, 1u) >> 8);
            break;
        default: break;
    }
    if (sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS)) {
        sr_runner_emit_register_access(snes, false, address, value, 1u);
    }
    return value;
}

void snes_writeReg(Snes *snes, uint16_t address, uint8_t value) {
    if (snes == NULL) return;
    switch (address) {
        case 0x4016u: snes_input_latch(snes, (value & 1u) != 0u); break;
        case 0x4200u:
            snes->autoJoyRead = (value & 1u) != 0u;
            if (!snes->autoJoyRead) snes->autoJoyTimer = 0u;
            snes->hIrqEnabled = (value & 0x10u) != 0u;
            snes->vIrqEnabled = (value & 0x20u) != 0u;
            snes->nmiEnabled = (value & 0x80u) != 0u;
            if (!snes->hIrqEnabled && !snes->vIrqEnabled) snes->inIrq = false;
            break;
        case 0x4201u:
            if ((value & 0x80u) == 0u && snes->ppuLatch) {
                snes_latchPpuCounters(snes);
            }
            snes->ppuLatch = (value & 0x80u) != 0u;
            break;
        case 0x4202u: snes->multiplyA = value; break;
        case 0x4203u: snes->multiplyResult = (uint16_t)(snes->multiplyA * value); break;
        case 0x4204u: snes->divideA = (uint16_t)((snes->divideA & 0xff00u) | value); break;
        case 0x4205u: snes->divideA = (uint16_t)((snes->divideA & 0x00ffu) |
                                                 ((uint16_t)value << 8)); break;
        case 0x4206u:
            if (value == 0u) {
                snes->divideResult = 0xffffu;
                snes->multiplyResult = snes->divideA;
            } else {
                snes->divideResult = (uint16_t)(snes->divideA / value);
                snes->multiplyResult = (uint16_t)(snes->divideA % value);
            }
            break;
        case 0x4207u: snes->hTimer = (uint16_t)((snes->hTimer & 0x100u) | value); break;
        case 0x4208u: snes->hTimer = (uint16_t)((snes->hTimer & 0x0ffu) |
                                                ((uint16_t)(value & 1u) << 8)); break;
        case 0x4209u: snes->vTimer = (uint16_t)((snes->vTimer & 0x100u) | value); break;
        case 0x420au: snes->vTimer = (uint16_t)((snes->vTimer & 0x0ffu) |
                                                ((uint16_t)(value & 1u) << 8)); break;
        case 0x420bu:
            dma_startDma(snes->dma, value, false);
            dma_run_to_idle(snes->dma);
            break;
        case 0x420cu: dma_startDma(snes->dma, value, true); break;
        default: break;
    }
    if (sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS)) {
        sr_runner_emit_register_access(snes, true, address, value, 1u);
    }
}

static bool is_system_bank(uint8_t bank) {
    return bank < 0x40u || (bank >= 0x80u && bank < 0xc0u);
}

uint8_t snes_read(Snes *snes, uint32_t address) {
    if (snes == NULL) return 0u;
    const uint8_t bank = (uint8_t)(address >> 16);
    const uint16_t offset = (uint16_t)address;
    if (bank == 0x7eu || bank == 0x7fu) {
        return snes->ram[((uint32_t)(bank & 1u) << 16) | offset];
    }
    if (is_system_bank(bank)) {
        uint8_t value;
        if (offset < 0x2000u) return snes->ram[offset];
        if (offset >= 0x2100u && offset < 0x2200u) {
            value = snes_readBBus(snes, (uint8_t)offset);
            if (g_snes_hardware_read_hook != NULL) g_snes_hardware_read_hook(offset, value);
            return value;
        }
        if (offset == 0x4016u || offset == 0x4017u) {
            value = snes_readReg(snes, offset);
            if (g_snes_hardware_read_hook != NULL) g_snes_hardware_read_hook(offset, value);
            return value;
        }
        if (offset >= 0x4200u && offset < 0x4220u) {
            value = snes_readReg(snes, offset);
            if (g_snes_hardware_read_hook != NULL) g_snes_hardware_read_hook(offset, value);
            return value;
        }
        if (offset >= 0x4300u && offset < 0x4380u) return dma_read(snes->dma, offset);
    }
    return cart_read(snes->cart, bank, offset);
}

void snes_write(Snes *snes, uint32_t address, uint8_t value) {
    if (snes == NULL) return;
    const uint8_t bank = (uint8_t)(address >> 16);
    const uint16_t offset = (uint16_t)address;
    if (bank == 0x7eu || bank == 0x7fu) {
        write_wram(snes, ((uint32_t)(bank & 1u) << 16) | offset, value);
        return;
    }
    if (is_system_bank(bank)) {
        if (offset < 0x2000u) {
            write_wram(snes, offset, value);
            return;
        }
        if (offset == 0x4016u) {
            snes_writeReg(snes, offset, value);
            if (g_snes_register_write_hook != NULL) g_snes_register_write_hook(offset, value);
            return;
        }
        if (offset >= 0x2100u && offset < 0x2200u) {
            snes_writeBBus(snes, (uint8_t)offset, value);
            if (g_snes_register_write_hook != NULL) g_snes_register_write_hook(offset, value);
            return;
        }
        if (offset >= 0x4200u && offset < 0x4220u) {
            snes_writeReg(snes, offset, value);
            if (g_snes_register_write_hook != NULL) g_snes_register_write_hook(offset, value);
            return;
        }
        if (offset >= 0x4300u && offset < 0x4380u) {
            dma_write(snes->dma, offset, value);
            if (g_snes_register_write_hook != NULL) g_snes_register_write_hook(offset, value);
            return;
        }
    }
    cart_write(snes->cart, bank, offset, value);
}
