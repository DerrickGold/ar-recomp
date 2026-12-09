#ifndef SNESRECOMP_PLATFORM_HOOKS_H
#define SNESRECOMP_PLATFORM_HOOKS_H
/* Platform seams for ports that replace the runtime's own audio or video output, such as
 * snes-ds (the Nintendo DS): an external APU, a headless PPU with a per-line scanout sink,
 * change tracking for platform renderers, and a bulk DMA path.
 *
 * Only built with SNESRECOMP_PLATFORM_HOOKS. Without it none of this exists and the runtime
 * is unchanged. The platform sets these globals itself, before SnesInit unless noted.
 * Hooks default to off unless documented otherwise. */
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
struct SrApuPacketRequest;
struct SrApuPacketReply;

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
    /* Optional compare polling for a remote SPC. Observe up to 32 consecutive
     * reads, two cycles apart plus one cycle for each set bit in long_polls.
     * Stop at the first matching token and update outPorts for the ports read.
     * Return the number of reads performed, or zero to decline. */
    unsigned (*poll_ports)(Apu *apu, unsigned port, unsigned width,
                           uint16_t token, uint32_t long_polls);
    void (*transfer_packets)(const struct SrApuPacketRequest *, struct SrApuPacketReply *);
} SrApuBackend;
/* An optional adapter hook can handle a verified token-upload loop at its
 * taken compare backedge. Returning true resumes at the same compare. */
struct CpuState;
extern bool (*g_sr_apu_packet_wait)(struct CpuState *, uint32_t pc, uint16_t address, uint8_t width);
extern const SrApuBackend *g_sr_apu_backend;  /* NULL: the SPC700 runs in-process */
bool RtlApuTransferPackets(uint8_t token, const uint16_t *words, unsigned count,
                           struct SrApuPacketReply *reply);

/* Optional APU diagnostics: CPU port writes (kind 0x10|port) and upload headers (0x20-0x24). */
extern void (*g_sr_apu_trace)(unsigned kind, unsigned value);

/* Headless PPU: the platform draws from PPU state with its own hardware. */
extern bool g_sr_ppu_headless;  /* for the whole run: skip render-only bookkeeping */
/* Non-NULL (may change between frames): scanout still runs HDMA and line IRQs, but each
 * visible line calls this instead of rendering pixels, and margin lines render nothing. */
extern void (*g_sr_ppu_scanout_line)(const Ppu *ppu, int line);

/* Change tracking for platform renderers, maintained by ppu_write and the DMA fast path. */
extern uint32_t g_sr_ppu_reg_gen;    /* bumped by writes to the line-state registers: INIDISP,
                                        OBSEL, BGMODE, BGnSC, BGnmNBA, scroll, M7SEL,
                                        TM/TS, CGWSEL/CGADSUB/COLDATA, SETINI. Not by the
                                        Mode 7 matrix ($211B-$2120): HDMA rewrites it on
                                        every line, and a renderer that draws from it reads
                                        it on every line anyway */
extern uint32_t g_sr_ppu_window_gen; /* bumped by writes to the window and mosaic registers:
                                        MOSAIC, W12SEL-WOBJLOG ($2123-$212B, positions
                                        included), TMW/TSW. With g_sr_ppu_reg_gen unchanged
                                        as well, no register a line is drawn from has
                                        changed but the Mode 7 matrix */
extern uint32_t g_sr_ppu_cgram_gen;  /* bumped by every CGRAM data write ($2122) */
extern uint32_t g_sr_ppu_oam_gen;    /* bumped by every OAM data write ($2104), DMA included */
extern uint32_t g_sr_ppu_vram_dirty[128];  /* 1 bit per 16-byte VRAM chunk whose contents
                                              changed; the platform clears it */

/* General DMA fast paths for writes to PPU registers and VRAM low-byte reads to WRAM.
 * Transfers fall back to per-byte bus calls while memory-write or register-access events
 * are on. Default on. */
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
