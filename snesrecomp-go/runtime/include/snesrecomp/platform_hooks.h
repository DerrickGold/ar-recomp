#ifndef SNESRECOMP_PLATFORM_HOOKS_H
#define SNESRECOMP_PLATFORM_HOOKS_H
/* Platform seams for ports that replace the runtime's own audio or video output, such as
 * snes-ds (the Nintendo DS): an external APU, a headless PPU with a per-line scanout sink,
 * change tracking for platform renderers, and a bulk DMA path.
 *
 * Only built with SNESRECOMP_PLATFORM_HOOKS. Without it none of this exists and the runtime
 * is unchanged. The platform sets these globals itself, before SnesInit unless noted; every
 * hook defaults to off. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(SNESRECOMP_PLATFORM_HOOKS)

typedef struct Apu Apu;
typedef struct Ppu Ppu;
struct SrSpcUploadContext;

/* External APU: the SPC700 runs elsewhere (another CPU). The runtime still advances the APU
 * clocks and keeps the CPU-side ports on schedule, but never runs the SPC700; it reports what
 * the real APU would see. With no live read callback, port_write can answer
 * the CPU in its place. */
typedef struct SrApuBackend {
    void (*run)(uint32_t cycles);                              /* SPC cycles elapsed */
    void (*port_write)(Apu *apu, uint8_t port, uint8_t value); /* answer a CPU port write
                                                                  (the sound driver's policy) */
    void (*port_deliver)(uint8_t port, uint8_t value,
                         uint64_t target_sample);              /* the write, as the SPC sees it */
    void (*reset)(void);                                       /* APU reset: IPL ready */
    void (*upload)(Apu *apu, const struct SrSpcUploadContext *upload);  /* before an upload runs */
    void (*pc_swap)(uint16_t low, uint16_t high, uint16_t replacement,
                    uint16_t aram_address, const uint8_t *aram,
                    uint32_t count);                           /* the runner's SPC PC swap */
    /* Optional live replies from a remote SPC. A read observes one or more
     * output latches at the current cycle. The following write may bypass
     * dwell only when the remote side confirms consumption. */
    void (*read_ports)(Apu *apu, uint8_t mask);
    bool (*port_acknowledged)(uint8_t port);
} SrApuBackend;
extern const SrApuBackend *g_sr_apu_backend;  /* NULL: the SPC700 runs in-process */

/* Optional APU diagnostics: CPU port writes (kind 0x10|port) and upload headers (0x20-0x24). */
extern void (*g_sr_apu_trace)(unsigned kind, unsigned value);

/* Headless PPU: the platform draws from PPU state with its own hardware. */
extern bool g_sr_ppu_headless;  /* for the whole run: skip render-only bookkeeping */
/* Non-NULL (may change between frames): scanout still runs HDMA and line IRQs, but each
 * visible line calls this instead of rendering pixels, and margin lines render nothing. */
extern void (*g_sr_ppu_scanout_line)(const Ppu *ppu, int line);

/* Change tracking for platform renderers, maintained by ppu_write and the DMA fast path. */
extern uint32_t g_sr_ppu_reg_gen;    /* bumped by writes to the line-state registers: INIDISP,
                                        OBSEL, BGMODE, BGnSC, BGnmNBA, scroll, M7SEL + matrix,
                                        TM/TS, CGWSEL/CGADSUB/COLDATA, SETINI */
extern uint32_t g_sr_ppu_cgram_gen;  /* bumped by every CGRAM data write ($2122) */
extern uint32_t g_sr_ppu_vram_dirty[128];  /* 1 bit per 16-byte VRAM chunk whose contents
                                              changed; the platform clears it */

/* General DMA to VRAM, OAM and other PPU registers as one loop instead of per-byte bus
 * calls (skipped while memory-write or register-access events are on). Default on. */
extern bool g_sr_dma_fast;

#if SNESRECOMP_ROM_SHADOW
/* Test builds check physical ROM reads against an independently paged image. */
uint8_t sr_platform_rom_shadow_read8(uint32_t offset, uint8_t resident);
void sr_platform_rom_shadow_check_span(uint32_t offset, uint32_t length);
#endif
#if SNESRECOMP_ROM_PAGING
/* Main-thread access to a normalized physical ROM span. The copy owns its
 * result and remains valid when subsequent reads evict the backing page. */
uint8_t sr_platform_rom_read8(uint32_t offset);
void sr_platform_rom_copy(uint32_t offset, void *dest, size_t size);
bool sr_platform_rom_patch(uint32_t offset, const void *bytes, size_t size);
#endif

#endif
#endif
