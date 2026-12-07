// M2 software video: the runtime's PPU renders ARGB8888 into the game's frame buffer; each frame we
// convert the authentic 256x224 area to BGR555 and copy 192 rows of it to VRAM bank A,
// shown by the main engine in framebuffer mode on the top screen.
//
// This is the "software everything" baseline that M3 measures; M4 replaces it with the
// DS 2D engines.
#include <nds.h>
#include <string.h>

#include "video.h"

static const uint8_t *(*s_frame)(size_t *pitch);  // the game's software frame (snesds.h)
static int s_crop_top;  // 224 -> 192: the first SNES line shown

void ArdsVideo_Init(const uint8_t *(*frame)(size_t *pitch), int crop_top)
{
    s_frame = frame;
    s_crop_top = crop_top;
    videoSetMode(MODE_FB0);
    vramSetBankA(VRAM_A_LCD);
    lcdMainOnTop();
    memset(VRAM_A, 0, 256 * 192 * 2);
}

void ArdsVideo_Present(void)
{
    size_t pitch = 0;
    const uint8_t *src = s_frame(&pitch) + (size_t)s_crop_top * pitch;
    uint16_t *dst = VRAM_A;
    for (int y = 0; y < 192; y++, src += pitch, dst += 256) {
        const uint32_t *row = (const uint32_t *)src;
        for (int x = 0; x < 256; x++) {
            const uint32_t p = row[x];  // 0xAARRGGBB
            dst[x] = (uint16_t)(((p >> 3) & 0x1F) << 10 | ((p >> 11) & 0x1F) << 5 |
                                ((p >> 19) & 0x1F));
        }
    }
}
