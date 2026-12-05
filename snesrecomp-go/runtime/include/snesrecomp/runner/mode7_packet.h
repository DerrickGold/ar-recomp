#ifndef SNESRECOMP_RUNNER_MODE7_PACKET_H
#define SNESRECOMP_RUNNER_MODE7_PACKET_H

#include "base.h"

/* Integer words consumed by hd_mode7.frag.glsl. The CPU supplies affine
 * origins and steps after HDMA, plus the non-Mode-7 winners at native pixel
 * resolution. The shader performs all fractional samples and compositing.
 *
 * Two 16-bit VRAM words fit in each of the first 16,384 words. Each line
 * header then stores flags, fixed color and brightness, affine origin and
 * steps, the default cell's flags and colors, its origin, and the range
 * and packet address of the exception cells. The palette follows the
 * header. Each exception cell packs the source X and flags into one word
 * and the two 15-bit screen colors into the next word. */
enum {
    SR_MODE7_PACKET_VRAM_WORDS = 16384,
    SR_MODE7_PACKET_LINE_HEADER = 16,
    SR_MODE7_PACKET_PALETTE_WORDS = 128,
    SR_MODE7_PACKET_LINE_WORDS = SR_MODE7_PACKET_LINE_HEADER + SR_MODE7_PACKET_PALETTE_WORDS,
    SR_MODE7_PACKET_CELLS = SR_MODE7_PACKET_VRAM_WORDS +
        SR_PPU_SURFACE_MAX_HEIGHT * SR_MODE7_PACKET_LINE_WORDS,
    SR_MODE7_PACKET_CELL_WORDS = 2 * SR_PPU_SURFACE_MAX_WIDTH * SR_PPU_SURFACE_MAX_HEIGHT,
    SR_MODE7_PACKET_WORDS = SR_MODE7_PACKET_CELLS + SR_MODE7_PACKET_CELL_WORDS,
};

enum {
    SR_MODE7_LINE_ACTIVE = 1u,
    SR_MODE7_LINE_FLIP_X = 2u,
    SR_MODE7_LINE_FLIP_Y = 4u,
    SR_MODE7_LINE_LARGE = 8u,
    SR_MODE7_LINE_CHAR_FILL = 16u,
    SR_MODE7_LINE_ADD_SUB = 32u,
    SR_MODE7_LINE_HALF = 64u,
    SR_MODE7_LINE_SUBTRACT = 128u,
    SR_MODE7_LINE_DEFAULT = 256u,
};

enum {
    SR_MODE7_CELL_ACTIVE = 1u << 16,
    SR_MODE7_CELL_MAIN = 1u << 17,
    SR_MODE7_CELL_SUB = 1u << 18,
    SR_MODE7_CELL_CLIP = 1u << 19,
    SR_MODE7_CELL_MAIN_MATH = 1u << 20,
    SR_MODE7_CELL_BG_MATH = 1u << 21,
    SR_MODE7_CELL_SUB_BACKDROP = 1u << 22,
};

typedef struct SrPpuMode7Packet {
    uint32_t words[SR_MODE7_PACKET_WORDS];
    uint32_t width, scale, rows, cpu_rows, cell_words;
    uint32_t enabled; /* Cleared by the host if the renderer becomes unavailable. */
    const uint32_t *art;
    int32_t art_width, art_height;
    int32_t art_x0, art_y0, art_x1, art_y1;
    uint32_t art_wrap;
} SrPpuMode7Packet;

#endif
