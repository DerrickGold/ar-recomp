#include "dma.h"
#include "snesrecomp/platform_hooks.h"
#include "runner_internal.h"
#include "saveload.h"
#include "snes.h"

#include <stddef.h>
#include <stdlib.h>

DmaStartTraceHook *g_dma_start_trace_hook;

static const uint8_t k_bbus_offsets[8][4] = {
    {0, 0, 0, 0},
    {0, 1, 0, 1},
    {0, 0, 0, 0},
    {0, 0, 1, 1},
    {0, 1, 2, 3},
    {0, 1, 0, 1},
    {0, 0, 0, 0},
    {0, 0, 1, 1},
};

Dma *dma_init(Snes *snes) {
    Dma *dma = (Dma *)malloc(sizeof(*dma));
    if (dma != NULL) {
        dma->snes = snes;
        dma_reset(dma);
    }
    return dma;
}

void dma_free(Dma *dma) {
    free(dma);
}

void dma_reset(Dma *dma) {
    if (dma == NULL) {
        return;
    }
    for (unsigned index = 0; index < kDmaChannelCount; ++index) {
        DmaChannel *channel = &dma->channel[index];
        channel->bAdr = 0xffu;
        channel->aAdr = 0xffffu;
        channel->aBank = 0xffu;
        channel->size = 0xffffu;
        channel->indBank = 0xffu;
        channel->tableAdr = 0xffffu;
        channel->repCount = 0xffu;
        channel->unusedByte = 0xffu;
        channel->dmaActive = false;
        channel->hdmaActive = false;
        channel->mode = 7u;
        channel->fixed = true;
        channel->decrement = true;
        channel->indirect = true;
        channel->fromB = true;
        channel->unusedBit = true;
        channel->doTransfer = false;
        channel->terminated = false;
        channel->offIndex = 0u;
    }
    dma->dmaTimer = 0u;
    dma->dmaBusy = false;
}

void dma_saveload(Dma *dma, SaveLoadInfo *info) {
    if (dma == NULL || info == NULL || info->func == NULL) return;
    if (!info->portable) {
        info->func(info, &dma->channel,
                   sizeof(*dma) - offsetof(Dma, channel));
        return;
    }
    for (unsigned index = 0; index < kDmaChannelCount; ++index) {
        DmaChannel *channel = &dma->channel[index];
        saveload_u8(info, &channel->bAdr);
        saveload_u16(info, &channel->aAdr);
        saveload_u8(info, &channel->aBank);
        saveload_u16(info, &channel->size);
        saveload_u8(info, &channel->indBank);
        saveload_u16(info, &channel->tableAdr);
        saveload_u8(info, &channel->repCount);
        saveload_u8(info, &channel->unusedByte);
        saveload_bool(info, &channel->dmaActive);
        saveload_bool(info, &channel->hdmaActive);
        saveload_u8(info, &channel->mode);
        saveload_bool(info, &channel->fixed);
        saveload_bool(info, &channel->decrement);
        saveload_bool(info, &channel->indirect);
        saveload_bool(info, &channel->fromB);
        saveload_bool(info, &channel->unusedBit);
        saveload_bool(info, &channel->doTransfer);
        saveload_bool(info, &channel->terminated);
        saveload_u8(info, &channel->offIndex);
    }
    saveload_u32(info, &dma->dmaTimer);
    saveload_bool(info, &dma->dmaBusy);
}

static DmaChannel *selected_channel(Dma *dma, uint16_t address) {
    return &dma->channel[(address >> 4) & 7u];
}

uint8_t dma_read(Dma *dma, uint16_t address) {
    uint8_t value = 0u;
    if (dma == NULL) return value;
    const DmaChannel *channel = selected_channel(dma, address);
    switch (address & 0x0fu) {
        case 0x0u:
            value = (uint8_t)(channel->mode |
                              (channel->fixed ? 0x08u : 0u) |
                              (channel->decrement ? 0x10u : 0u) |
                              (channel->unusedBit ? 0x20u : 0u) |
                              (channel->indirect ? 0x40u : 0u) |
                              (channel->fromB ? 0x80u : 0u));
            break;
        case 0x1u: value = channel->bAdr; break;
        case 0x2u: value = (uint8_t)channel->aAdr; break;
        case 0x3u: value = (uint8_t)(channel->aAdr >> 8); break;
        case 0x4u: value = channel->aBank; break;
        case 0x5u: value = (uint8_t)channel->size; break;
        case 0x6u: value = (uint8_t)(channel->size >> 8); break;
        case 0x7u: value = channel->indBank; break;
        case 0x8u: value = (uint8_t)channel->tableAdr; break;
        case 0x9u: value = (uint8_t)(channel->tableAdr >> 8); break;
        case 0xau: value = channel->repCount; break;
        case 0xbu:
        case 0xfu: value = channel->unusedByte; break;
        default: break;
    }
    if (sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS)) {
        sr_runner_emit_register_access(
            dma->snes, false, address, value, 1u);
    }
    return value;
}

void dma_write(Dma *dma, uint16_t address, uint8_t value) {
    if (dma == NULL) {
        return;
    }
    DmaChannel *channel = selected_channel(dma, address);
    switch (address & 0x0fu) {
        case 0x0u:
            channel->mode = (uint8_t)(value & 7u);
            channel->fixed = (value & 0x08u) != 0u;
            channel->decrement = (value & 0x10u) != 0u;
            channel->unusedBit = (value & 0x20u) != 0u;
            channel->indirect = (value & 0x40u) != 0u;
            channel->fromB = (value & 0x80u) != 0u;
            break;
        case 0x1u: channel->bAdr = value; break;
        case 0x2u: channel->aAdr = (uint16_t)((channel->aAdr & 0xff00u) | value); break;
        case 0x3u: channel->aAdr = (uint16_t)((channel->aAdr & 0x00ffu) |
                                              ((uint16_t)value << 8)); break;
        case 0x4u: channel->aBank = value; break;
        case 0x5u: channel->size = (uint16_t)((channel->size & 0xff00u) | value); break;
        case 0x6u: channel->size = (uint16_t)((channel->size & 0x00ffu) |
                                              ((uint16_t)value << 8)); break;
        case 0x7u: channel->indBank = value; break;
        case 0x8u: channel->tableAdr = (uint16_t)((channel->tableAdr & 0xff00u) | value); break;
        case 0x9u: channel->tableAdr = (uint16_t)((channel->tableAdr & 0x00ffu) |
                                                  ((uint16_t)value << 8)); break;
        case 0xau: channel->repCount = value; break;
        case 0xbu:
        case 0xfu: channel->unusedByte = value; break;
        default: break;
    }
    if (sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS)) {
        sr_runner_emit_register_access(
            dma->snes, true, address, value, 1u);
    }
}

#ifdef SNESRECOMP_PPUW_STATS
uint32_t g_sr_ppuw_stats[64], g_sr_ppuw_dma[64];  /* ppu_write calls / of them via DMA fast path */
#endif
#ifdef SNESRECOMP_DMA_STATS
unsigned g_sr_dma_stats[256][8][2];  /* [bAdr][mode][fixed]: bytes via transfer_byte */
#endif
static void transfer_byte(Dma *dma, DmaChannel *channel) {
#ifdef SNESRECOMP_DMA_STATS
    ++g_sr_dma_stats[channel->bAdr][channel->mode & 7u][channel->fixed ? 1 : 0];
#endif
    const uint8_t bbus = (uint8_t)(channel->bAdr +
        k_bbus_offsets[channel->mode][channel->offIndex]);
    const uint32_t abus = ((uint32_t)channel->aBank << 16) | channel->aAdr;
    if (channel->fromB) {
        snes_write(dma->snes, abus, snes_readBBus(dma->snes, bbus));
    } else {
        snes_writeBBus(dma->snes, bbus, snes_read(dma->snes, abus));
    }

    channel->offIndex = (uint8_t)((channel->offIndex + 1u) & 3u);
    if (!channel->fixed) {
        channel->aAdr = (uint16_t)(channel->aAdr +
            (channel->decrement ? UINT16_MAX : 1u));
    }
    --channel->size;
    if (channel->size == 0u) {
        channel->offIndex = 0u;
        channel->dmaActive = false;
        dma->dmaTimer += 8u;
    }
}

void dma_doDma(Dma *dma) {
    if (dma == NULL || !dma->dmaBusy) {
        return;
    }
    if (dma->dmaTimer != 0u) {
        dma->dmaTimer -= 2u;
        return;
    }

    for (unsigned index = 0; index < kDmaChannelCount; ++index) {
        if (dma->channel[index].dmaActive) {
            transfer_byte(dma, &dma->channel[index]);
            dma->dmaTimer += 6u;
            return;
        }
    }
    dma->dmaBusy = false;
}

bool dma_cycle(Dma *dma) {
    if (dma == NULL || !dma->dmaBusy) {
        return false;
    }
    dma_doDma(dma);
    return true;
}

#if defined(SNESRECOMP_PLATFORM_HOOKS)
#include "cart.h"
#include "cart_map_internal.h"
#include "ppu.h"

static SrCartAddress dma_rom_span(const Cart *cart, uint8_t bank, uint16_t offset,
                                  uint32_t len) {
    const SrCartAddress invalid = {SR_CART_REGION_UNMAPPED, 0u};
    if (!cart || !len || (uint32_t)offset + len > 0x10000u) return invalid;
    const SrCartAddress first = sr_cart_map_read_inline(
        (SrCartMapping)cart->type, bank, offset, cart->romSize, 0u);
    const SrCartAddress last = sr_cart_map_read_inline(
        (SrCartMapping)cart->type, bank, (uint16_t)(offset + len - 1u),
        cart->romSize, 0u);
    if (first.region != SR_CART_REGION_ROM || last.region != SR_CART_REGION_ROM ||
        last.offset - first.offset != len - 1u) return invalid;
    return first;
}

static uint8_t *dma_wram_span(Snes *snes, uint8_t bank, uint16_t offset, uint32_t len) {
    const uint32_t end = (uint32_t)offset + len;
    if (!snes->ram || !len || end > 0x10000u) return NULL;
    if (bank == 0x7eu || bank == 0x7fu)
        return snes->ram + ((uint32_t)(bank & 1u) << 16) + offset;
    if ((bank & 0x7fu) < 0x40u && end <= 0x2000u)
        return snes->ram + offset;
    return NULL;
}

/* Host pointer for `len` contiguous A-bus bytes from bank:offset, or NULL. */
static const uint8_t *dma_fast_source(Snes *snes, uint8_t bank, uint16_t offset, uint32_t len) {
    if (len == 0u || (uint32_t)offset + len > 0x10000u) return NULL;
    const bool system = (bank & 0x7fu) < 0x40u;
    if (bank == 0x7eu || bank == 0x7fu || (system && offset < 0x8000u))
        return dma_wram_span(snes, bank, offset, len);
    if (snes->cart == NULL || snes->cart->rom == NULL) return NULL;
    const SrCartAddress first = dma_rom_span(snes->cart, bank, offset, len);
    if (first.region != SR_CART_REGION_ROM) return NULL;
#if SNESRECOMP_ROM_SHADOW
    sr_platform_rom_shadow_check_span(first.offset, len);
#endif
    return snes->cart->rom + first.offset;
}

#if SNESRECOMP_ROM_PAGING
static bool dma_fast_paged(Snes *snes, const DmaChannel *channel,
                           uint32_t bytes, bool vram) {
    if (!snes->cart || snes->cart->rom != NULL ||
        (!vram && channel->bAdr != 0x04u)) return false;
    const uint8_t bank = channel->aBank;
    const bool system = bank < 0x40u || (bank >= 0x80u && bank < 0xc0u);
    if (bank == 0x7eu || bank == 0x7fu || (system && channel->aAdr < 0x8000u))
        return false;
    const SrCartAddress rom = dma_rom_span(snes->cart, bank, channel->aAdr,
                                            channel->fixed ? 1u : bytes);
    if (rom.region != SR_CART_REGION_ROM) return false;
    void (*write)(Ppu *, const uint8_t *, uint32_t, uint32_t) =
        vram ? ppu_dmaVramFast : ppu_dmaOamFast;
    if (channel->fixed) {
        const uint8_t value = sr_platform_rom_read8(rom.offset);
        write(snes->ppu, &value, bytes, 0u);
    } else {
        /* Use even chunks so a mode 1 VRAM upload resumes on its low port.
         * The copy can cross a cache page at any offset. */
        uint8_t buffer[512];
        for (uint32_t pos = 0; pos < bytes;) {
            const uint32_t chunk = bytes - pos < sizeof(buffer) ? bytes - pos : sizeof(buffer);
            sr_platform_rom_copy(rom.offset + pos, buffer, chunk);
            write(snes->ppu, buffer, chunk, 1u);
            pos += chunk;
        }
    }
    return true;
}
#endif

/* DS port: transfer a whole supported general-DMA channel in one call.
 * Returns false to fall back to the byte path. */
bool g_sr_dma_fast = true;  /* snesrecomp/platform_hooks.h */
static bool dma_fast_readback(Dma *dma, const DmaChannel *channel, uint32_t bytes) {
    if (channel->bAdr != 0x39u || channel->mode != 0u || channel->fixed ||
        g_snes_wram_write_hook != NULL || dma->snes->ppu == NULL)
        return false;
    uint8_t *dst = dma_wram_span(dma->snes, channel->aBank, channel->aAdr, bytes);
    if (!dst) return false;

    ppu_dmaVramLowReadFast(dma->snes->ppu, dst, bytes);
    return true;
}

static bool dma_fast_write(Dma *dma, const DmaChannel *channel, uint32_t bytes) {
    const bool vram = channel->bAdr == 0x18u && channel->mode == 1u;
    /* Mode 0 into one PPU register (OAM $2104, CGRAM $2122, ...): the byte path is
     * snes_read (side-effect free for WRAM/ROM) then snes_writeBBus, whose only effect
     * below $2140 with no runner events is ppu_write. Do exactly that, minus the decode. */
    const bool ppu_single = channel->mode == 0u && channel->bAdr < 0x40u;
    if (!vram && !ppu_single) return false;
    const uint8_t *src = dma_fast_source(dma->snes, channel->aBank, channel->aAdr,
                                         channel->fixed ? 1u : bytes);
    if (src == NULL) {
#if SNESRECOMP_ROM_PAGING
        if (!dma_fast_paged(dma->snes, channel, bytes, vram)) return false;
#else
        return false;
#endif
    }
#ifdef SNESRECOMP_PPUW_STATS
    { extern uint32_t g_sr_ppuw_dma[64]; if (ppu_single) g_sr_ppuw_dma[channel->bAdr & 63u] += bytes; }
#endif
    if (src != NULL && ppu_single) {
        Ppu *ppu = dma->snes->ppu;
        const uint8_t reg = channel->bAdr;
        if (reg == 0x04u) ppu_dmaOamFast(ppu, src, bytes, channel->fixed ? 0u : 1u);
        else if (channel->fixed)
            for (uint32_t i = 0; i < bytes; ++i) ppu_write(ppu, reg, src[0]);
        else
            for (uint32_t i = 0; i < bytes; ++i) ppu_write(ppu, reg, src[i]);
    } else if (src != NULL) {
        ppu_dmaVramFast(dma->snes->ppu, src, bytes, channel->fixed ? 0u : 1u);
    }
    return true;
}

static bool dma_fast_path(Dma *dma, DmaChannel *channel) {
    if (!g_sr_dma_fast || channel->decrement || channel->offIndex != 0u ||
        sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE | SR_EVENT_MASK_REGISTER_ACCESS))
        return false;

    const uint32_t bytes = channel->size ? channel->size : 0x10000u;
    const bool ok = channel->fromB ? dma_fast_readback(dma, channel, bytes)
                                   : dma_fast_write(dma, channel, bytes);
    if (!ok) return false;

    if (!channel->fixed) channel->aAdr = (uint16_t)(channel->aAdr + bytes);
    channel->size = 0u;
    channel->offIndex = 0u;  /* transfer_byte resets it when size reaches 0 too */
    channel->dmaActive = false;
    dma->dmaTimer += 8u;
    return true;
}
#endif

void dma_run_to_idle(Dma *dma) {
    if (dma == NULL || !dma->dmaBusy) {
        return;
    }

    /*
     * General DMA is currently synchronous: the CPU waits for the complete
     * transfer, and dma_cycle() does not advance any other emulated hardware.
     * Preserve dma_cycle() as the timer-stepped reference path, but avoid its
     * host-only countdown and repeated channel scan for synchronous callers.
     */
    for (unsigned index = 0; index < kDmaChannelCount && dma->dmaBusy; ++index) {
        DmaChannel *channel = &dma->channel[index];
#if defined(SNESRECOMP_PLATFORM_HOOKS)
        if (channel->dmaActive && dma_fast_path(dma, channel)) continue;
#endif
        while (dma->dmaBusy && channel->dmaActive) {
            transfer_byte(dma, channel);
        }
    }

    /* The stepped path consumes all startup, byte, and channel timers before
     * reporting idle. No other runtime component observes those timer ticks. */
    dma->dmaTimer = 0u;
    dma->dmaBusy = false;
}

static void emit_dma_begin(Dma *dma, unsigned index, bool hdma) {
    const DmaChannel *channel;
    SrRunnerEvent event = {0};
    if (!sr_runner_event_enabled(SR_EVENT_MASK_DMA)) return;
    channel = &dma->channel[index];
    event.type = SR_EVENT_DMA_BEGIN;
    event.frame_counter = dma->snes != NULL
        ? dma->snes->abiFrameCounter : 0u;
    event.flags = (hdma ? SR_EVENT_DMA_HDMA : 0u) |
                  (channel->fromB ? SR_EVENT_DMA_FROM_B_BUS : 0u) |
                  (channel->fixed ? SR_EVENT_DMA_FIXED_A_BUS : 0u) |
                  (channel->decrement
                       ? SR_EVENT_DMA_DECREMENT_A_BUS : 0u) |
                  (channel->indirect ? SR_EVENT_DMA_INDIRECT : 0u);
    event.address = ((uint32_t)channel->aBank << 16) | channel->aAdr;
    event.dma_a_address24 = event.address;
    event.dma_transfer_bytes = hdma ? 0u
        : (channel->size == 0u ? UINT32_C(0x10000) : channel->size);
    event.dma_table_address = hdma ? channel->aAdr : 0u;
    event.dma_channel = (uint8_t)index;
    event.dma_mode = channel->mode;
    event.dma_b_address = channel->bAdr;
    event.dma_indirect_bank = channel->indBank;
    event.label = hdma ? "hdma" : "dma";
    sr_runner_emit_event(dma->snes, SR_EVENT_MASK_DMA, &event);
}

void dma_startDma(Dma *dma, uint8_t channels, bool hdma) {
    if (dma == NULL) {
        return;
    }
    for (unsigned index = 0; index < kDmaChannelCount; ++index) {
        const bool selected = (channels & (uint8_t)(1u << index)) != 0u;
        if (hdma) {
            dma->channel[index].hdmaActive = selected;
        } else {
            dma->channel[index].dmaActive = selected;
            if (selected && g_dma_start_trace_hook != NULL) {
                g_dma_start_trace_hook(index, &dma->channel[index]);
            }
        }
        if (selected) emit_dma_begin(dma, index, hdma);
    }
    if (!hdma) {
        dma->dmaBusy = channels != 0u;
        if (dma->dmaBusy) {
            dma->dmaTimer += 16u;
        }
    }
}
