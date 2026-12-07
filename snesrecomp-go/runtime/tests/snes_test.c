#include "snes/apu.h"
#include "snes/cart.h"
#include "snes/ppu.h"
#include "snes/snes.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static Snes *active_snes;
static unsigned lock_depth;
static unsigned accumulate_calls;
static unsigned apu_cycles;
static uint16_t last_host_apu_address;
static uint8_t last_host_apu_value;
static uint32_t last_wram_offset;
static uint8_t last_wram_old;
static uint8_t last_wram_new;
static uint16_t last_register_write;
static uint16_t last_hardware_read;

static void check(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "runtime SNES contract failed: %s\n", message);
        ++failures;
    }
}

Apu *apu_init(void) { return (Apu *)calloc(1u, sizeof(Apu)); }
void apu_free(Apu *apu) { free(apu); }
void apu_reset(Apu *apu) { memset(apu, 0, sizeof(*apu)); }
void apu_cycle(Apu *apu) { ++apu->cycles; ++apu_cycles; }
void apu_runCycles(Apu *apu, uint32_t cycles) {
    while (cycles-- != 0u) apu_cycle(apu);
}
uint32_t apu_runCyclesUntilPortZero(Apu *apu, uint32_t cycles, unsigned port) {
    if (apu->outPorts[port] == 0u) return 0u;
    apu_runCycles(apu, cycles);
    return cycles;
}
uint8_t apu_cpuRead(Apu *apu, uint16_t address) { return apu->ram[address]; }
void apu_cpuWrite(Apu *apu, uint16_t address, uint8_t value) { apu->ram[address] = value; }
void apu_saveload(Apu *apu, SaveLoadInfo *info) { (void)apu; (void)info; }

void RtlApuLock(void) { ++lock_depth; }
void RtlApuUnlock(void) { --lock_depth; }
void rtl_accumulate_apu_catchup(void) { ++accumulate_calls; }
void RtlApuWrite(uint16_t address, uint8_t value) {
    last_host_apu_address = address;
    last_host_apu_value = value;
    if (active_snes != NULL) active_snes->apu->inPorts[address & 3u] = value;
}

static void observe_wram(uint32_t offset, uint8_t old_value, uint8_t new_value) {
    last_wram_offset = offset;
    last_wram_old = old_value;
    last_wram_new = new_value;
}
static void observe_register(uint16_t address, uint8_t value) {
    (void)value;
    last_register_write = address;
}
static void observe_read(uint16_t address, uint8_t value) {
    (void)value;
    last_hardware_read = address;
}
static bool rdnmi_context_valid;
static uint32 rdnmi_site = RTL_RDNMI_UNKNOWN_READ_SITE;
static int override_rdnmi(const RtlRdnmiReadContext *context) {
    rdnmi_context_valid = context != NULL &&
        context->struct_size == (rdnmi_site == RTL_RDNMI_UNKNOWN_READ_SITE
            ? RTL_RDNMI_READ_CONTEXT_V2_SIZE : RTL_RDNMI_READ_CONTEXT_V3_SIZE) &&
        (rdnmi_site == RTL_RDNMI_UNKNOWN_READ_SITE || context->read_site_pc24 == rdnmi_site) &&
        context->flags == (RTL_RDNMI_FORCE_NMI | RTL_RDNMI_IN_NMI |
                           RTL_RDNMI_AVAILABLE);
    return 0x91;
}

static void test_reset(Snes *snes, uint8_t *ram) {
    memset(ram, 0xa5, 0x20000u);
    snes->forceNmi = true;
    snes->nmiAvail = true;
    snes_reset(snes, true);
    check(ram[0] == 0u && ram[0x1ffffu] == 0u, "hard reset clears all WRAM");
    check(!snes->forceNmi && !snes->nmiAvail && snes->last4210Block == 0u,
          "reset clears recomp pacing state");
    check(snes->hTimer == 0x1ffu && snes->divideResult == 0x101u,
          "reset initializes CPU I/O registers");
}

static void test_internal_registers(Snes *snes) {
    snes_writeReg(snes, 0x4202u, 13u);
    snes_writeReg(snes, 0x4203u, 7u);
    check(snes_readReg(snes, 0x4216u) == 91u, "multiplication registers");
    snes_writeReg(snes, 0x4204u, 0x34u);
    snes_writeReg(snes, 0x4205u, 0x12u);
    snes_writeReg(snes, 0x4206u, 0x10u);
    check(snes_readReg(snes, 0x4214u) == 0x23u &&
          snes_readReg(snes, 0x4216u) == 4u, "division quotient and remainder");
    snes_writeReg(snes, 0x4206u, 0u);
    check(snes->divideResult == 0xffffu && snes->multiplyResult == 0x1234u,
          "division by zero behavior");
    snes->inNmi = true;
    check(snes_readReg(snes, 0x4210u) == 0x82u && !snes->inNmi,
          "RDNMI reports and acknowledges NMI");
    snes->forceNmi = true;
    snes->inNmi = true;
    snes->nmiAvail = true;
    g_snes_rdnmi_read_hook = override_rdnmi;
    check(snes_readReg(snes, 0x4210u) == 0x91u && rdnmi_context_valid,
          "game pacing RDNMI fixed-width context");
    rdnmi_site = 0x019293u;
    check(snes_readReg_at(snes, 0x4210u, rdnmi_site) == 0x91u && rdnmi_context_valid,
          "RDNMI read-site context retains the original V2 flags");
    rdnmi_site = RTL_RDNMI_UNKNOWN_READ_SITE;
    g_snes_rdnmi_read_hook = NULL;
    snes->input1_currentState = 0x0001u;
    check(SwapInputBits(0x0001u) == 0x8000u && snes_readReg(snes, 0x4219u) == 0x80u,
          "joypad bit order");
}

static void test_synthetic_beam(Snes *snes) {
    uint16_t latched_v;
    snes_writeReg(snes, 0x4200u, 1u);
    snes_beginVblank(snes);
    check(snes->hPos == 0u && snes->vPos == 225u && snes->inVblank,
          "frame timing enters deterministic vblank");
    check((snes_readReg(snes, 0x4212u) & 1u) != 0u,
          "auto joypad read becomes busy in vblank without NMI");
    unsigned polls = 0u;
    while ((snes_readReg(snes, 0x4212u) & 1u) && ++polls < 100u) {}
    check(polls > 0u && polls < 100u, "auto joypad read finishes while polling");
    snes_writeReg(snes, 0x4200u, 0u);
    snes_beginVblank(snes);
    check(!(snes_readReg(snes, 0x4212u) & 1u), "disabled auto joypad never becomes busy");
    snes_beginVblank(snes);

    (void)snes_readBBus(snes, 0x37u);
    latched_v = (uint16_t)snes_readBBus(snes, 0x3du);
    latched_v |= (uint16_t)snes_readBBus(snes, 0x3du) << 8;
    check(latched_v == 226u, "SLHV latches the shared beam position");
    for (unsigned read = 0u; read < 15u; ++read) {
        (void)snes_readBBus(snes, 0x37u);
        latched_v = (uint16_t)snes_readBBus(snes, 0x3du);
    }
    check(latched_v == 241u,
          "repeated SLHV latches advance out of a vblank polling range");

    snes_setBeamPosition(snes, 1340u, 224u);
    check((snes_readReg(snes, 0x4212u) & 0x80u) != 0u &&
              snes->vPos == 225u,
          "$4212 observes the same beam entering vblank");
    snes_setBeamPosition(snes, 1340u, 261u);
    check((snes_readReg(snes, 0x4212u) & 0x80u) == 0u &&
              snes->vPos == 0u,
          "$4212 advances the shared beam into the next frame");
}

static void test_bus(Snes *snes, uint8_t *ram) {
    g_snes_wram_write_hook = observe_wram;
    g_snes_register_write_hook = observe_register;
    g_snes_hardware_read_hook = observe_read;
    snes_write(snes, 0x7f2345u, 0x66u);
    check(ram[0x12345u] == 0x66u && last_wram_offset == 0x12345u &&
          last_wram_old == 0u && last_wram_new == 0x66u, "WRAM bank and observer");
    check(snes_read(snes, 0x002345u) == 0u, "unmapped system-bank read");
    snes_write(snes, 0x000123u, 0x77u);
    check(snes_read(snes, 0x800123u) == 0x77u, "low WRAM bank mirror");

    snes_write(snes, 0x002100u, 0x04u);
    (void)snes_read(snes, 0x00213eu);
    check(snes->ppu->inidisp == 0x04u && last_register_write == 0x2100u &&
          last_hardware_read == 0x213eu, "PPU B-bus routing and observers");

    snes_writeBBus(snes, 0x81u, 0x34u);
    snes_writeBBus(snes, 0x82u, 0x12u);
    snes_writeBBus(snes, 0x83u, 1u);
    snes_writeBBus(snes, 0x80u, 0x9au);
    check(ram[0x11234u] == 0x9au && snes->ramAdr == 0x11235u,
          "WRAM data port address and increment");
}

static void test_apu_bus(Snes *snes) {
    snes->apu->outPorts[2] = 0x5au;
    snes->apuCatchupCycles = 3.75;
    check(snes_readBBus(snes, 0x42u) == 0x5au, "APU output-port read");
    check(lock_depth == 0u && accumulate_calls == 1u && apu_cycles == 3u,
          "APU read synchronization and bounded catchup");
    check(snes->apuCatchupCycles > 0.7 && snes->apuCatchupCycles < 0.8,
          "fractional APU catchup retained");
    snes_writeBBus(snes, 0x43u, 0xa6u);
    check(last_host_apu_address == 0x2143u && last_host_apu_value == 0xa6u &&
          snes->apu->inPorts[3] == 0xa6u, "APU write scheduler routing");
}

static void test_synchronous_dma_register(Snes *snes, uint8_t *ram) {
    ram[0x1000u] = 0x5au;
    ram[0x1001u] = 0xa5u;
    snes_writeBBus(snes, 0x15u, 0x80u);
    dma_write(snes->dma, 0x4300u, 0x01u);
    dma_write(snes->dma, 0x4301u, 0x18u);
    dma_write(snes->dma, 0x4302u, 0x00u);
    dma_write(snes->dma, 0x4303u, 0x10u);
    dma_write(snes->dma, 0x4304u, 0x7eu);
    dma_write(snes->dma, 0x4305u, 2u);
    dma_write(snes->dma, 0x4306u, 0u);
    snes_writeReg(snes, 0x420bu, 1u);
    check(snes->ppu->vram[0] == 0xa55au,
          "$420B drains PPU DMA synchronously");
    check(!snes->dma->dmaBusy && snes->dma->dmaTimer == 0u &&
          snes->dma->channel[0].aAdr == 0x1002u,
          "$420B leaves completed DMA state");

    ram[0x1010u] = 0x6cu;
    dma_write(snes->dma, 0x4300u, 0x00u);
    dma_write(snes->dma, 0x4301u, 0x40u);
    dma_write(snes->dma, 0x4302u, 0x10u);
    dma_write(snes->dma, 0x4303u, 0x10u);
    dma_write(snes->dma, 0x4305u, 1u);
    snes_writeReg(snes, 0x420bu, 1u);
    check(last_host_apu_address == 0x2140u &&
          last_host_apu_value == 0x6cu && snes->apu->inPorts[0] == 0x6cu,
          "$420B retains DMA-to-APU-port routing");
}

static void test_vblank_oam_reload(Snes *snes, uint8_t *ram) {
    Ppu *ppu = snes->ppu;
    ppu->frameOverscan = false;
    ppu_write(ppu, 0x00u, 0x0fu);
    ppu_write(ppu, 0x02u, 0u);
    ppu_write(ppu, 0x03u, 0u);
    dma_write(snes->dma, 0x4300u, 0u);
    dma_write(snes->dma, 0x4301u, 4u);
    dma_write(snes->dma, 0x4304u, 0x7eu);
    /* A game can rely on the hardware reload instead of rewriting OAMADD
     * before each frame's 512-byte low + 32-byte high table transfer. */
    for (unsigned frame = 0u; frame < 3u; ++frame) {
        for (unsigned i = 0u; i < 544u; ++i)
            ram[0x1000u + i] = (uint8_t)(i * 37u + frame * 11u);
        snes_setBeamPosition(snes, 0u, 224u);
        snes_beginVblank(snes);
        dma_write(snes->dma, 0x4302u, 0u);
        dma_write(snes->dma, 0x4303u, 0x10u);
        dma_write(snes->dma, 0x4305u, 0x20u);
        dma_write(snes->dma, 0x4306u, 2u);
        snes_writeReg(snes, 0x420bu, 1u);
        for (unsigned i = 0u; i < 256u; ++i) {
            uint16_t expected = (uint16_t)(ram[0x1000u + i * 2u] |
                (uint16_t)ram[0x1001u + i * 2u] << 8);
            if (ppu->oam[i] != expected) {
                check(0, "successive vblank DMA starts at the latched OAM address");
                break;
            }
        }
        check(memcmp(ppu->highOam, ram + 0x1200u, 32u) == 0,
              "successive vblank DMA preserves the packed high OAM table");
        snes_beginVblank(snes);
        check(ppu->oamAdr == 16u && ppu->oamInHigh && !ppu->oamSecondWrite,
              "repeated vblank positioning does not restart an OAM transfer");
    }

    ppu_write(ppu, 0x02u, 0x23u);
    ppu_write(ppu, 0x03u, 0x81u);
    ppu_write(ppu, 0x04u, 0xaau);
    ppu_write(ppu, 0x04u, 0xbbu);
    ppu_write(ppu, 0x04u, 0xccu);
    snes_setBeamPosition(snes, 0u, 224u);
    snes_beginVblank(snes);
    check(ppu->oamAdr == 0x23u && ppu->oamInHigh && !ppu->oamSecondWrite &&
              ppu->oamaddl == 0x23u && ppu->oamaddh == 0x81u,
          "vblank restores the full programmed address and byte phase, not zero");

    ppu_write(ppu, 0x04u, 0x99u);
    snes_setBeamPosition(snes, 1340u, 224u);
    (void)snes_readReg(snes, 0x4212u);
    check(ppu->oamAdr == 0x23u && ppu->oamInHigh && !ppu->oamSecondWrite,
          "status polling and explicit scanout share the vblank OAM reload");

    ppu_write(ppu, 0x02u, 0x23u);
    ppu_write(ppu, 0x03u, 0x81u);
    ppu_write(ppu, 0x04u, 0xddu);
    ppu_write(ppu, 0x00u, 0x80u);
    snes_setBeamPosition(snes, 0u, 224u);
    snes_beginVblank(snes);
    check(ppu->oamAdr == 0x23u && ppu->oamInHigh && ppu->oamSecondWrite,
          "forced blank suppresses the OAM address reload");

    ppu_write(ppu, 0x00u, 0x0fu);
    ppu->frameOverscan = true;
    snes_setBeamPosition(snes, 0u, 239u);
    check(ppu->oamSecondWrite, "overscan does not reload OAM before line 240");
    snes_beginVblank(snes);
    check(snes->vPos == 240u && ppu->oamAdr == 0x23u && !ppu->oamSecondWrite,
          "overscan reloads OAM at its own vblank boundary");
    ppu->frameOverscan = false;
}

static void test_cartridge(Snes *snes) {
    uint8_t rom[0x8000u];
    memset(rom, 0, sizeof(rom));
    rom[0] = 0xabu;
    cart_load(snes->cart, 1, rom, (int)sizeof(rom), 0x800u);
    check(snes_read(snes, 0x008000u) == 0xabu, "cartridge read fallback");
    snes_write(snes, 0x700010u, 0x55u);
    check(snes_read(snes, 0x700010u) == 0x55u, "cartridge SRAM write fallback");
}

int main(void) {
    uint8_t *ram = (uint8_t *)malloc(0x20000u);
    check(ram != NULL, "WRAM fixture allocation");
    if (ram == NULL) return 1;
    Snes *snes = snes_init(ram);
    check(snes != NULL, "SNES allocation");
    if (snes == NULL) { free(ram); return 1; }
    active_snes = snes;
    test_reset(snes, ram);
    test_internal_registers(snes);
    test_synthetic_beam(snes);
    test_bus(snes, ram);
    test_apu_bus(snes);
    test_synchronous_dma_register(snes, ram);
    test_vblank_oam_reload(snes, ram);
    test_cartridge(snes);
    active_snes = NULL;
    snes_free(snes);
    free(ram);
    return failures == 0 ? 0 : 1;
}
