#include <stddef.h>
// M4 hardware video: show the SNES PPU state with the DS main 2D engine instead of
// rendering it in software.
//
// The game's frame draw still runs its scanout (HDMA, the line IRQ handler, the game's
// own hooks), but with g_sr_ppu_scanout_line set the PPU draws nothing: each visible
// line calls ScanoutLine to record scroll and Mode 7 registers for DS hardware.
// The optional raster compositor instead draws selected Mode 1 frames into VRAM.
// Then ArdsVideoHw_Prepare converts the rest:
//  - tiles: SNES planar 2bpp/4bpp -> DS packed pixels, only for VRAM chunks marked dirty.
//    BG tiles go into VRAM. OBJ tiles are staged and committed with OAM during VBlank.
//    Mode 7's 8bpp tiles and map de-interleave into an affine BG.
//  - tilemaps, palettes, OAM: rebuilt into RAM staging buffers and DMA'd in vblank
//    (DC_FlushRange first: DMA reads RAM, not the data cache).
//  - per-line registers: HBlank DMA from line tables recorded during the scanout,
//    restarted every vblank. ch0: BG0-3 scroll, ch1: BG3 affine, ch2: BG0-3CNT,
//    ch3: DISPCNT (mode and layer enables). So a frame can switch SNES mode mid-screen
//    (the title: mode 7 logo over a mode 1 menu). A Mode 1 band that displays only
//    BG2 can also switch to a separate map/tile base. Other source conflicts are counted
//    in stats.layer_conflicts.
//  - priorities: Mode 1 uses spare DS text backgrounds for low-priority tiles.
//    Both 4bpp layers can be split when SNES BG3 is unused.
//
// DS VRAM layout (engine A in DS mode 1: BG0-2 text, BG3 affine for SNES mode 7):
//   banks A+B = main BG 256 KB. Maps: SNES BG1..BG3 at 0/8/16 KB (screen base 0/4/8),
//     mode 7 at 24 KB (screen base 12). Tiles: BG1 4bpp at 48 KB (char base 3), BG2 4bpp
//     at 80 KB (5), BG3 2bpp as 8bpp at 112 KB (7), mode 7 8bpp at 176 KB (11).
//     A separate BG2 band uses tiles at 208 KB (13) and borrows the Mode 7 map area.
//   bank E = main OBJ, 2D mapping: SNES OBJ table 0 -> tile columns 0-15, table 1 -> 16-31.
//   bank F = BG extended palette slots 2-3: SNES BG3's 4-colour palettes, so the
//     standard BG palette is CGRAM as-is for both the 4bpp layers and mode 7.
//
// Colour math: half-add/add from the subscreen maps to DS alpha blending (ArdsBlend);
// the DS blends at 6 bits, so a half-add can be half a 5-bit step brighter.
// Mode 1 also supports single-interval layer windows, scanline colour windows on a spare BG
// addend, a subscreen BG3 addend, and fixed-colour subtraction on the 4bpp backgrounds. Subtraction uses alternate
// text maps in the Mode 7 map area and the upper half of the standard BG palette.
// Uniform fixed-colour adds use adjusted palettes. An opaque main BG1 can also
// take subscreen BG2 with the DS backdrop supplying the fixed-colour fallback.
// Grayscale HDMA subtraction on the 4bpp backgrounds can stream the palette
// itself through HBlank DMA, leaving BG3 in its separate extended palette.
//
// Two additions are opt-in per game, in ARDS_CFLAGS:
//  -DARDS_VIDEO_MODE0=1: bands in SNES Mode 0 show up to three of its 2bpp layers on DS
//    BG0-2 as 256-colour text layers with extended palettes (a racing game's horizon over
//    a Mode 7 floor). The layers reuse the Mode 1 tile areas, so a frame shows Mode 0
//    layers only when no line shows a Mode 1 layer. One DS priority per layer: BG1/BG2 in
//    front of BG3/BG4, per-tile priority ignored.
//  -DARDS_OBJ_TABLES=2: a game that rewrites OAM part-way down the screen gets both tables:
//    sprites of the first above the line where the rewrite took effect, sprites of the
//    second below it, each with the OBSEL in force for it. The second table's OBJ tiles go
//    in the lower half of the DS OBJ grid when its name base differs from the first's.
//    Such a game can also ask (ArdsVideoHw_SetSplitCrop) for two 96-line bands while it
//    does this, in place of the single 192-line crop: one band from each half of a split
//    screen, so neither half loses its edge of the picture.
//  -DARDS_VIDEO_M7_WINDOW=1: a fixed colour added to the Mode 7 floor inside the colour
//    window (a shape drawn by moving the window every line) becomes a DS brightness
//    increase inside WIN0/WIN1. The window edges ride the Mode 7 table as a fifth word per
//    line: WIN0H and WIN1H follow BG3's affine registers. The DS scales towards white
//    where the SNES adds, so the tint is close, not equal.
#include <nds.h>
#include <string.h>

#include "snes/ppu.h"
#include "snes/snes.h"

#include "snesrecomp/platform_hooks.h"
#include "ards_shared.h"
#include "video.h"

#if ARDS_ARM7_PCM_VRAM && (defined(ARDS_GPU_COMPOSITE) || defined(ARDS_RASTER_COMPOSITE))
#error The composite renderers use VRAM D, which stock-RAM builds give to the ARM7
#endif

// Use a second affine background and window for M7SEL tile-zero fill.
#ifndef ARDS_VIDEO_M7_TILE0
#define ARDS_VIDEO_M7_TILE0 0
#endif

#ifndef ARDS_VIDEO_MODE0
#define ARDS_VIDEO_MODE0 0
#endif
#ifndef ARDS_OBJ_TABLES
#define ARDS_OBJ_TABLES 1
#endif
#ifndef ARDS_VIDEO_M7_WINDOW
#define ARDS_VIDEO_M7_WINDOW 0
#endif

extern Snes *g_snes;

static uint32_t s_line_gen, s_window_gen, s_cgram_gen;
static bool s_cgram_valid, s_pal_dirty;
static uint16_t s_subscreen_fallback, s_subtract_color;
static uint16_t s_bg2_backdrop;  // bit 15 marks an active backdrop override
static uint32_t s_fixed_add;    // 15-bit addend and CGADSUB targets in the upper half
ArdsVideoHwStats g_ards_video_hw_stats;

enum {
    kBgCount = 3, kLines = 192, kRasterPaletteWords = 64,
    kM7TrackWord = ARDS_VIDEO_M7_TILE0 ? 4 : 0,
    kM7WindowWord = kM7TrackWord + 4,
    kAffineWords = ARDS_VIDEO_M7_TILE0 ? 11 : 4 + ARDS_VIDEO_M7_WINDOW
};
static int kCropTop = 16;  // 224 -> 192: the first SNES line shown (the game's descriptor)
#if ARDS_OBJ_TABLES > 1
// Two-band crop: the first SNES line of each 96-line band, and whether this frame uses it
// (the frame before rewrote OAM mid-screen).
enum { kBandLines = kLines / 2 };
static uint8_t s_split_top, s_split_lower;
static bool s_bands, s_bands_next;
#else
enum { s_bands = 0 };
#endif

// SNES rows above DS line k: DS line k shows SNES row k + RowOffset(k).
static inline int RowOffset(int k)
{
#if ARDS_OBJ_TABLES > 1
    if (s_bands) return k < kBandLines ? s_split_top : s_split_lower - kBandLines;
#endif
    (void)k;
    return kCropTop;
}

// The DS line that shows SNES row `row`, or -1.
static inline int DsLine(int row)
{
#if ARDS_OBJ_TABLES > 1
    if (s_bands) {
        if (row >= s_split_top && row < s_split_top + kBandLines) return row - s_split_top;
        if (row >= s_split_lower && row < s_split_lower + kBandLines) return row - s_split_lower + kBandLines;
        return -1;
    }
#endif
    const int k = row - kCropTop;
    return k >= 0 && k < kLines ? k : -1;
}

// The PPU registers that configure a whole frame, sampled on the first DS line. Field
// names match struct Ppu so the PPU_* accessor macros work on it.
typedef struct {
    uint8_t inidisp, obsel, bgmode, m7sel, setini, mosaic;
    uint8_t bgXsc[4];
    uint16_t bgTileAdr;
    uint8_t screenEnabled[2], screenWindowed[2];
    uint8_t cgwsel, cgadsub;  // colour math (see ArdsBlend)
    uint16_t fixedColor;
    uint32_t window_h;  // DS window ranges for the SNES colour window
    uint32_t layer_window_select, layer_window_bounds;
} FrameRegs;

typedef struct {
    uint32_t base_word;  // SNES word address of tile 0
    uint8_t bpp;         // 2 or 4, 0 = not converted yet
    bool opaque_zero;    // BG3 addend uses a palette entry for empty texels
} TileWindow;

// Line tables: entry k is loaded for DS line k; one spare entry for the HBlank of line 191.
typedef struct {
    uint32_t scroll[kLines + 1][4];  // BG0HOFS|BG0VOFS<<16 .. BG3, including split copies
    // BG3PA through BG3Y, plus window edges when enabled. Tile-zero fill
    // extends this transfer from BG2PA through WINOUT.
    uint32_t affine[kLines + 1][kAffineWords];
    uint32_t bgcnt[kLines + 1][2];   // BG0CNT|BG1CNT<<16, BG2CNT|BG3CNT<<16
    uint32_t dispcnt[kLines + 1];
    uint32_t window_dma[kLines + 1]; // window coordinates, or fixed-colour palette entries 240–241
    FrameRegs regs[kLines];          // per-line frame registers, resolved in Prepare
    uint8_t src[kLines];             // line whose regs/scroll line k repeats (k = its own)
    uint16_t changes;                // lines k > 0 with src[k] == k: 0 = uniform frame
    bool use_affine, use_fixed_window, use_raster_subtract;
    bool use_m7_window;
    bool window_moves, window_obj_math, use_layer_window;
    uint8_t layer_window_inside, layer_window_outside;
    uint8_t window_bg;
    uint16_t window_color;
    uint32_t window_h;
} LineTables;

static LineTables s_tables[2] __attribute__((aligned(32)));
static uint32_t s_raster_pal[2][kLines + 1][kRasterPaletteWords] __attribute__((aligned(32)));
static LineTables *volatile s_front;  // read by the vblank handler
static int s_back;

static bool s_regs_valid;
static TileWindow s_bg_win[kBgCount], s_obj_win[4];
static TileWindow s_bg2_band_win;
static uint16_t s_bg2_band_map[64 * 64] __attribute__((aligned(32)));
static uint32_t s_bg2_band_key;
static uint16_t s_bg2_band_bytes;
static uint32_t s_planar_lut[256];  // bit 7..0 -> nibble 0..7 (bit 0 of each nibble)
static uint8_t s_map_hi_lut[256];      // SNES map high byte (vhoppptt) -> DS (pppp vhtt)
static uint32_t s_byte_lut[2][256];     // 8bpp: bits 7..4 / 3..0 -> bytes 0..3 (bit 0 each)

#if ARDS_STOCK_RAM
typedef uint16_t TilemapStage[4][64 * 64];
_Static_assert(sizeof(TilemapStage) * 2 == ARDS_STOCK_VIDEO_STAGE_SIZE,
               "stock tilemap staging must fit its main-RAM region");
#define s_map_stage (*(TilemapStage *)(uintptr_t)ARDS_STOCK_VIDEO_STAGE_ADDR)
#define s_subtract_stage (*(TilemapStage *)(uintptr_t)(ARDS_STOCK_VIDEO_STAGE_ADDR + sizeof(TilemapStage)))
#else
static uint16_t s_map_stage[4][64 * 64] __attribute__((aligned(32)));
static uint16_t s_subtract_stage[4][64 * 64] __attribute__((aligned(32)));
#endif
static struct { uint32_t key; uint16_t base, bytes; } s_subtract_map[4];
static uint16_t s_bg_pal_stage[256] __attribute__((aligned(32)));
static uint16_t s_ext_pal_stage[8][256] __attribute__((aligned(32)));  // slot 2: SNES BG3
static uint16_t s_obj_pal_stage[256] __attribute__((aligned(32)));
static uint16_t s_oam_stage[128 * 4] __attribute__((aligned(32)));
static uint16_t s_map_bytes[4];  // bytes to upload this frame, 0 = unchanged
static uint16_t s_map_off[4];    // byte offset of that upload in the map
static uint16_t s_map_shadow[3][64 * 64];  // SNES map entries ScanLayer last counted
static uint32_t s_map_key[4];     // map address/size/split last converted, 0 = none
static const uint32_t kMapOffset[4] = {0, 8 * 1024, 16 * 1024, 40 * 1024};

// Per-tile priority: per SNES layer, how many visible tiles are high / low priority.
typedef struct {
    uint32_t key;     // map key the counts belong to
    int empty;        // an all-transparent tile in the layer's window, -1 = none found
    uint16_t count[2];  // [0] low, [1] high
} LayerScan;
static LayerScan s_scan[3];
static uint16_t s_layer_cnt[4];  // BGxCNT minus priority, for the layers converted this frame
static bool s_forced_blank;
static uint16_t s_bldcnt, s_bldalpha;  // REG_BLDCNT / REG_BLDALPHA for the next commit
#if ARDS_VIDEO_M7_WINDOW
static uint16_t s_bldy;  // REG_BLDY for a brightened Mode 7 window
#endif
static bool s_m7_valid;  // mode 7 map/tiles converted at least once
static int s_brightness;

#ifdef ARDS_GPU_COMPOSITE
#ifdef ARDS_RASTER_COMPOSITE
#error "GPU textures and the software framebuffer both use VRAM D"
#endif
static bool s_gpu_ready, s_gpu_front, s_gpu_back, s_gpu_texture_valid;
static uint32_t s_gpu_cgram_start, s_gpu_texture_key;
uint32_t g_ards_gpu_frames;
#endif

#ifdef ARDS_RASTER_COMPOSITE
typedef enum { kTiled, kBitmapB, kBitmapD } FrameOutput;
static FrameOutput s_output_front, s_output_back;
static uint32_t s_bitmap_row[256];
#endif

enum {
    kMapM7 = 24 * 1024, kTilesM7 = 176 * 1024, kFixedTile = 192 * 1024,
    kBg2BandTiles = 208 * 1024
};
static const uint32_t kTileBase[3] = {48 * 1024, 80 * 1024, 112 * 1024};
static const uint8_t kCharBase[3] = {3, 5, 7};

static volatile bool s_pending;  // a prepared frame waits for the next vblank
static void VblankHandler(void);

static inline bool ChunkDirty(uint32_t word)
{
    const uint32_t chunk = (word & 0x7fffu) >> 3;
    return (g_sr_ppu_vram_dirty[chunk >> 5] >> (chunk & 31u)) & 1u;
}

// The dirty bits covering the 256 VRAM words of `word`'s block (32 chunks).
static inline uint32_t BlockDirty(uint32_t word)
{
    return g_sr_ppu_vram_dirty[(word & 0x7fffu) >> 8];
}

// ---- Per-line capture (called from ppu_runLine during the game's scanout) ----

static int32_t M7Product(int left, int right)  // ppu.c mode7_rounded_product
{
    return (int32_t)((uint32_t)(left * right) & ~UINT32_C(63));
}
static int M7ClippedScroll(int v) { return (v & 0x2000) ? v | ~1023 : v & 1023; }
static int Sign13(int v) { v &= 0x1fff; return (v & 0x1000) ? v - 0x2000 : v; }

// OBJ snapshot (SnapObj): sprites are taken at the first scanout line that shows them, not
// after the frame, because a raster IRQ later in the scanout may already upload the next
// frame's sprite tiles or OAM.
enum { kObjWindows = 2 * ARDS_OBJ_TABLES };
static uint16_t s_oam_snap[256];
static uint8_t s_high_snap[32];
static FrameRegs s_obj_regs;
static bool s_obj_snapped;
// One 16 KB half of the DS OBJ grid per OAM table: rows 0-15, then rows 16-31.
static uint32_t s_obj_tile_stage[ARDS_OBJ_TABLES][512 * 8] __attribute__((aligned(32)));
static bool s_obj_tiles_dirty[ARDS_OBJ_TABLES];
static uint32_t s_obj_prior[kObjWindows][16];  // dirty bits a snapshot consumed, per OBJ window block
static uint8_t s_obj_live;  // OBJ windows converted for this frame, one bit each
static void SnapObj(const Ppu *ppu, const FrameRegs *r);
#if ARDS_OBJ_TABLES > 1
// The table a mid-screen OAM rewrite left, and the DS line it shows from (0 = none).
static uint16_t s_oam_snap2[256];
static uint8_t s_high_snap2[32];
static FrameRegs s_obj_regs2;
static int s_obj_split;
static uint32_t s_obj_oam_gen;
static uint8_t s_obj_quad2[2];  // DS grid quadrant of the second table's two name tables
static void SnapObjLower(const Ppu *ppu, const FrameRegs *r, int k);
#endif

static uint16_t WindowRange(uint8_t left, uint8_t right)
{
    return left <= right ? (uint16_t)(left << 8 | (uint8_t)(right + 1u)) : 0;
}

static uint32_t ColourWindow(const Ppu *ppu)
{
    const unsigned flags = ppu->windowsel >> 20 & 15u;
    if ((ppu->cgwsel & 0xf2u) != 0x10u || (flags & 5u) ||
        (flags == 10u && (ppu->wbgobjlog >> 10 & 3u)) ||
        (ppu->screenWindowed[0] && (ppu->windowsel & 0xaaaaau)))
        return 0;
    if (((flags & 2u) && ppu->window1left == 0 && ppu->window1right == 255) ||
        ((flags & 8u) && ppu->window2left == 0 && ppu->window2right == 255))
        return 0xff0000ffu;  // [0,255) plus the last pixel
    const uint32_t w0 = (flags & 2u) ? WindowRange(ppu->window1left, ppu->window1right) : 0;
    const uint32_t w1 = (flags & 8u) ? WindowRange(ppu->window2left, ppu->window2right) : 0;
    return w0 | w1 << 16;
}

#ifdef ARDS_RASTER_COMPOSITE
// In these frames the backdrop itself takes a subscreen addend. The DS
// cannot show that subscreen behind multiple independently blended main
// layers. Compose the live SNES scanlines before their next HDMA writes.
static bool NeedsBackdropComposite(const Ppu *ppu)
{
    return PPU_mode(ppu) == 1 && PPU_addSubscreen(ppu) &&
        (PPU_mathEnabled(ppu) & 0x20u) != 0 &&
        (ppu->screenEnabled[1] & ~ppu->screenEnabled[0] & 0x17u) != 0;
}

static void SelectFrameOutput(const Ppu *ppu)
{
    // B is also the upper half of the tiled BG space. If it is on screen,
    // present one more bitmap in D before reclaiming B for tile uploads.
    if (NeedsBackdropComposite(ppu) || s_output_front == kBitmapB) {
        s_output_back = s_output_front == kBitmapD ? kBitmapB : kBitmapD;
        if (s_output_back == kBitmapB) vramSetBankB(VRAM_B_LCD);
        return;
    }
    s_output_back = kTiled;
    if (s_output_front == kTiled) return;

    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
    memset(s_bg_win, 0, sizeof s_bg_win);
    memset(s_map_key, 0, sizeof s_map_key);
    s_bg2_band_key = 0;
    s_bg2_band_win.bpp = 0;
    for (unsigned i = 0; i < 4; ++i) s_subtract_map[i].key = 0;
    s_m7_valid = false;
    s_cgram_valid = false;
}

static void ComposeBitmapLine(Ppu *ppu, int line, int row)
{
    ppu_renderPlatformLine(ppu, line, s_bitmap_row);
    volatile uint16_t *out = (s_output_back == kBitmapB ? VRAM_B : VRAM_D) + row * 256;
    for (unsigned x = 0; x < 256; ++x) {
        const uint32_t p = s_bitmap_row[x];
        out[x] = (uint16_t)(((p >> 19) & 31u) | ((p >> 6) & 0x03e0u) |
                            ((p << 7) & 0x7c00u));
    }
}

#endif

// Line k differs, or may differ, from the line before: work out what it is drawn from and
// record it, or find that it repeats after all. Kept out of ScanoutLine so that the line
// nothing was written for, which is most of them, pays for none of this.
#if defined(ARDS_SCANOUT_ITCM) && ARDS_SCANOUT_ITCM
__attribute__((section(".itcm.CaptureLine"), long_call))
#endif
static __attribute__((noinline)) void CaptureLine(const Ppu *ppu, LineTables *t, int k)
{
    // Capture, and still repeat if the values came out the same (HDMA rewrites).
    if (k == 0) {
        s_regs_valid = true;
        t->changes = 0;
#ifdef ARDS_GPU_COMPOSITE
        s_gpu_cgram_start = g_sr_ppu_cgram_gen;
#endif
    }
    const uint32_t window_h = ColourWindow(ppu);
    const uint32_t layer_window_select = ppu->screenWindowed[0]
        ? ppu->windowsel & 0xfffffu : 0u;
    const uint32_t layer_window_bounds = layer_window_select
        ? ppu->window1left | (uint32_t)ppu->window1right << 8 |
          (uint32_t)ppu->window2left << 16 | (uint32_t)ppu->window2right << 24 : 0u;
    const FrameRegs *prev = &t->regs[k ? t->src[k - 1] : 0];
    if (k == 0 || g_sr_ppu_reg_gen != s_line_gen ||
        prev->window_h != window_h || prev->mosaic != ppu->mosaic ||
        prev->layer_window_select != layer_window_select ||
        prev->layer_window_bounds != layer_window_bounds ||
        prev->screenWindowed[0] != ppu->screenWindowed[0] ||
        prev->screenWindowed[1] != ppu->screenWindowed[1]) {
        s_line_gen = g_sr_ppu_reg_gen;
        t->regs[k] = (FrameRegs){.inidisp = ppu->inidisp, .obsel = ppu->obsel,
                                 .bgmode = ppu->bgmode, .m7sel = ppu->m7sel, .setini = ppu->setini,
                                 .mosaic = ppu->mosaic,
                                 .bgXsc = {ppu->bgXsc[0], ppu->bgXsc[1], ppu->bgXsc[2], ppu->bgXsc[3]},
                                 .bgTileAdr = ppu->bgTileAdr,
                                 .screenEnabled = {ppu->screenEnabled[0], ppu->screenEnabled[1]},
                                 .screenWindowed = {ppu->screenWindowed[0], ppu->screenWindowed[1]},
                                 .cgwsel = ppu->cgwsel, .cgadsub = ppu->cgadsub,
                                 .fixedColor = ppu->fixedColor,
                                 .window_h = window_h, .layer_window_select = layer_window_select,
                                 .layer_window_bounds = layer_window_bounds};
        // A Mode 0 line records all four layers, by SNES number: Prepare moves the ones
        // shown onto DS BG0-2.
        const int scrolls = ARDS_VIDEO_MODE0 && PPU_mode(ppu) == 0 ? 4 : 3;
        for (int l = 0; l < scrolls; l++)
            t->scroll[k][l] = (ppu->hScroll[l] & 0x3ffu) |
                              ((uint32_t)(ppu->vScroll[l] + RowOffset(k) + 1) & 0x3ffu) << 16;
        const int p = k ? t->src[k - 1] : 0;
        // Word compares: a frame with per-line HDMA gets here on every line, and the
        // library's byte-wise memcmp was 4% of such a frame.
        _Static_assert(sizeof t->regs[0] % sizeof(uint32_t) == 0, "FrameRegs compares as words");
        bool same = k != 0;
        for (unsigned i = 0; same && i < sizeof t->regs[0] / sizeof(uint32_t); i++)
            same = ((const uint32_t *)&t->regs[k])[i] == ((const uint32_t *)&t->regs[p])[i];
        for (int l = 0; same && l < scrolls; l++) same = t->scroll[k][l] == t->scroll[p][l];
        if (same) {
            t->src[k] = (uint8_t)p;
        } else {
            t->src[k] = (uint8_t)k;
            t->changes += k != 0;
        }
    } else {
        t->src[k] = t->src[k - 1];
    }
    s_window_gen = g_sr_ppu_window_gen;
}

// -DARDS_SCANOUT_ITCM=1 links the per-line path into ITCM. It runs once a scanline; a port
// with room there (it is about 1 KB) gets it at a cycle an instruction.
#if defined(ARDS_SCANOUT_ITCM) && ARDS_SCANOUT_ITCM
__attribute__((section(".itcm.ScanoutLine"), long_call))
#endif
static void ScanoutLine(const Ppu *ppu, int line)
{
    // Beam line `line` draws screen row line-1 with sample_y = line; DS line 0 = row 16.
    const int k = DsLine(line - 1);
    if (k < 0) return;
#ifdef ARDS_RASTER_COMPOSITE
    if (k == 0) SelectFrameOutput(ppu);
    if (s_output_back != kTiled) {
        ComposeBitmapLine(g_snes->ppu, line, k);
        return;
    }
#endif
    LineTables *t = &s_tables[s_back];
    // Neither counter moved since the line before was looked at: no register a line is
    // drawn from was written, bar the Mode 7 matrix, which is read below on every line.
    // The line before stood for its source's registers, so this one repeats that source.
    if (k != 0 && g_sr_ppu_reg_gen == s_line_gen && g_sr_ppu_window_gen == s_window_gen)
        t->src[k] = t->src[k - 1];
    else
        CaptureLine(ppu, t, k);
    if (!s_obj_snapped) {
        const FrameRegs *r = &t->regs[t->src[k]];
        if (!PPU_forcedBlank(r) && (r->screenEnabled[0] & 0x10)) SnapObj(ppu, r);
    }
#if ARDS_OBJ_TABLES > 1
    else if (!s_obj_split && g_sr_ppu_oam_gen != s_obj_oam_gen) {
        // OAM was rewritten after the first table was taken: the lines from here on
        // show the new one.
        const FrameRegs *r = &t->regs[t->src[k]];
        if (!PPU_forcedBlank(r) && (r->screenEnabled[0] & 0x10)) SnapObjLower(ppu, r, k);
    }
#endif
    if (PPU_mode(ppu) == 7) {
        // ppu.c mode7_line_transform for this line (no flips).
        const int a = ppu->m7matrix[0], b = ppu->m7matrix[1];
        const int c = ppu->m7matrix[2], d = ppu->m7matrix[3];
        const int cx = Sign13(ppu->m7matrix[4]), cy = Sign13(ppu->m7matrix[5]);
        const int h = M7ClippedScroll(Sign13(ppu->m7matrix[6]) - cx);
        const int v = M7ClippedScroll(Sign13(ppu->m7matrix[7]) - cy);
        t->affine[k][kM7TrackWord + 0] = (uint16_t)a | (uint32_t)(uint16_t)b << 16;
        t->affine[k][kM7TrackWord + 1] = (uint16_t)c | (uint32_t)(uint16_t)d << 16;
        t->affine[k][kM7TrackWord + 2] = (uint32_t)(M7Product(a, h) + M7Product(b, line) + M7Product(b, v) + cx * 256);
        t->affine[k][kM7TrackWord + 3] = (uint32_t)(M7Product(c, h) + M7Product(d, line) + M7Product(d, v) + cy * 256);
    }
}

// ---- HBlank DMA ----

static void HblankStop(void)
{
    for (int ch = 0; ch < 4; ch++) DMA_CR(ch) = 0;
}

// Load line 0's values by CPU, then (unless `once`) each HBlank copies the next line's entry.
static void HblankStart(int ch, const uint32_t *line0, uint32_t words, volatile void *reg,
                        bool once)
{
    volatile uint32_t *dst = (volatile uint32_t *)reg;
    for (uint32_t i = 0; i < words; i++) dst[i] = line0[i];
    if (once) return;
    DMA_SRC(ch) = (uint32_t)(line0 + words);
    DMA_DEST(ch) = (uint32_t)reg;
    DMA_CR(ch) = DMA_ENABLE | DMA_REPEAT | DMA_START_HBL | DMA_32_BIT | DMA_DST_RESET | words;
}

static void HblankRestart(void)
{
    const LineTables *t = s_front;
    HblankStop();
    if (!t) return;
    const bool uniform = t->changes == 0;  // every line repeats line 0's registers
    HblankStart(0, t->scroll[0], 4, &REG_BG0HOFS, uniform);
#if ARDS_VIDEO_M7_TILE0
    if (t->use_affine) HblankStart(1, t->affine[0], kAffineWords, &REG_BG2PA, false);
#else
    if (t->use_affine) HblankStart(1, t->affine[0], kAffineWords, &REG_BG3PA, false);
#endif
    else if (t->use_raster_subtract)
        HblankStart(1, s_raster_pal[t == &s_tables[1]][0], kRasterPaletteWords, BG_PALETTE, uniform);
    else if (t->use_fixed_window) {
        if (t->window_moves) HblankStart(1, t->window_dma, 1, &REG_WIN0H, uniform);
        else HblankStart(1, t->window_dma, 1, BG_PALETTE + 240, uniform);
    } else if (t->use_layer_window) {
        HblankStart(1, t->window_dma, 1, &REG_WIN0H, uniform);
    }
    HblankStart(2, t->bgcnt[0], 2, &REG_BG0CNT, uniform);
    HblankStart(3, &t->dispcnt[0], 1, &REG_DISPCNT, uniform);
}

// ---- Tiles ----

// SNES tile at word address `w` -> 8 DS rows (one uint32 each, nibble 0 = left pixel).
static void ConvertTile(volatile uint32_t *dst, const uint16_t *vram, uint32_t w, int bpp)
{
    const uint32_t *L = s_planar_lut;
    for (int r = 0; r < 8; r++) {
        const uint16_t a = vram[(w + r) & 0x7fffu];
        uint32_t row = L[a & 0xff] | L[a >> 8] << 1;
        if (bpp == 4) {
            const uint16_t b = vram[(w + 8 + r) & 0x7fffu];
            row |= L[b & 0xff] << 2 | L[b >> 8] << 3;
        }
        dst[r] = row;
    }
}

// SNES 2bpp tile -> DS 8bpp (16 uint32, byte = pixel), for the extended-palette layer.
static void ConvertTile2To8(volatile uint32_t *dst, const uint16_t *vram, uint32_t w,
                            bool opaque_zero)
{
    for (int r = 0; r < 8; r++) {
        const uint16_t a = vram[(w + r) & 0x7fffu];
        const uint8_t p0 = a & 0xff, p1 = a >> 8;
        uint32_t lo = s_byte_lut[0][p0] | s_byte_lut[0][p1] << 1;
        uint32_t hi = s_byte_lut[1][p0] | s_byte_lut[1][p1] << 1;
        if (opaque_zero) {
            // Index 4 is the fixed-colour fallback where the SNES addend is transparent.
            lo |= (~(lo | lo >> 1) & 0x01010101u) << 2;
            hi |= (~(hi | hi >> 1) & 0x01010101u) << 2;
        }
        dst[r * 2] = lo;
        dst[r * 2 + 1] = hi;
    }
}

// Convert the `count` tiles of a window whose VRAM changed (all of them if it moved).
// bpp 2 converts to 8bpp tiles; bpp 4 to 4bpp.
#if defined(ARDS_SCANOUT_ITCM) && ARDS_SCANOUT_ITCM
__attribute__((section(".itcm.SyncWindow"), long_call))
#endif
static void SyncWindow(TileWindow *win, uint32_t base_word, int bpp, int count,
                       volatile uint32_t *ds_tiles, bool obj_layout, bool opaque_zero)
{
#ifdef ARDS_FULL_SYNC  // debugging: reconvert every tile every frame
    const bool full = true;
#else
    const bool full = win->bpp != bpp || win->base_word != base_word || win->opaque_zero != opaque_zero;
#endif
    win->bpp = (uint8_t)bpp;
    win->base_word = base_word;
    win->opaque_zero = opaque_zero;
    const uint32_t words_per_tile = bpp * 4u;
    const unsigned tile_shift = (unsigned)__builtin_ctz(words_per_tile);  // bpp is 2, 4 or 8
    const uint16_t *vram = g_snes->ppu->vram;
    for (int n = 0; n < count; n++) {
        const uint32_t w = base_word + n * words_per_tile;
        if (!full && !BlockDirty(w)) {
            // Nothing in this 256-word block changed: jump to the first tile past it.
            const uint32_t next = (w | 255u) + 1u;
            n = (int)((next - base_word + words_per_tile - 1u) >> tile_shift) - 1;
            continue;
        }
        if (!full && !ChunkDirty(w) && !(bpp == 4 && ChunkDirty(w + 8))) continue;
        // OBJ: SNES name n is row n>>4, column n&15 of a 16x16 grid -> DS 32-wide grid.
        const int slot = obj_layout ? ((n >> 4) * 32 + (n & 15)) : n;
        if (bpp == 2) ConvertTile2To8(ds_tiles + slot * 16, vram, w, opaque_zero);
        else ConvertTile(ds_tiles + slot * 8, vram, w, bpp);
        g_ards_video_hw_stats.tiles_converted++;
    }
}

static void BuildLuts(void)
{
    for (int b = 0; b < 256; b++) {
        uint32_t v = 0;
        for (int x = 0; x < 8; x++)
            v |= ((b >> (7 - x)) & 1u) << (4 * x);
        s_planar_lut[b] = v;
        s_map_hi_lut[b] = (uint8_t)((b & 3) | ((b >> 6) & 1) << 2 | ((b >> 7) & 1) << 3 |
                                    ((b >> 2) & 7) << 4);
        uint32_t lo = 0, hi = 0;
        for (int x = 0; x < 4; x++) {
            lo |= ((b >> (7 - x)) & 1u) << (8 * x);
            hi |= ((b >> (3 - x)) & 1u) << (8 * x);
        }
        s_byte_lut[0][b] = lo;
        s_byte_lut[1][b] = hi;
    }
}

// ---- Layers ----

// SNES mode 7 -> DS affine BG3. The SNES map (low bytes of VRAM words 0..0x3fff,
// 128x128) and 256 8bpp tiles (high bytes) match the DS 128x128 rotation BG layout
// byte for byte, so conversion de-interleaves 16-byte chunks.
static void PrepareMode7(const FrameRegs *r, bool full)
{
    const uint16_t *vram = g_snes->ppu->vram;
    volatile uint32_t *map = (volatile uint32_t *)((uint8_t *)BG_GFX + kMapM7);
    volatile uint32_t *tiles = (volatile uint32_t *)((uint8_t *)BG_GFX + kTilesM7);
    for (uint32_t chunk = 0; chunk < 2048; chunk++) {
        if (!full) {
            // A clean word is 32 clean chunks: most frames change none of the 2048.
            const uint32_t dirty = g_sr_ppu_vram_dirty[chunk >> 5];
            if (!(chunk & 31u) && dirty == 0u) { chunk += 31u; continue; }
            if (!((dirty >> (chunk & 31u)) & 1u)) continue;
        }
        const uint16_t *v = &vram[chunk * 8];
        for (int k = 0; k < 2; k++, v += 4) {
            map[chunk * 2 + k] = (uint32_t)(v[0] & 0xff) | (v[1] & 0xff) << 8 |
                                 (uint32_t)(v[2] & 0xff) << 16 | (uint32_t)(v[3] & 0xff) << 24;
            tiles[chunk * 2 + k] = (uint32_t)(v[0] >> 8) | (v[1] & 0xff00) |
                                   (uint32_t)(v[2] >> 8) << 16 | (uint32_t)(v[3] & 0xff00) << 16;
        }
        g_ards_video_hw_stats.tiles_converted++;
    }
    s_layer_cnt[3] = (uint16_t)(BG_RS_128x128 | BG_MAP_BASE(kMapM7 / 2048) |
                                BG_TILE_BASE(kTilesM7 / 16384) | BG_PRIORITY(3) |
                                (PPU_m7largeField(r) ? 0 : BG_WRAP_ON));
}

#if ARDS_VIDEO_M7_TILE0
enum { kFillMap = 40 * 1024, kM7Limit = 1024 * 256 };
static bool s_fill_map_ready;

// Intersect [left, right) with the screen pixels that sample this map axis.
static bool ClipMode7Axis(int start, int step, int *left, int *right)
{
    if (step < 0) {
        start = kM7Limit - 1 - start;
        step = -step;
    }
    const int end = start + 255 * step;
    if (end < 0 || start >= kM7Limit) return false;
    if (start < 0) {
        const int first = (step - 1 - start) / step;
        if (first > *left) *left = first;
    }
    if (end >= kM7Limit) {
        const int last = (kM7Limit - start + step - 1) / step;
        if (last < *right) *right = last;
    }
    return *left < *right;
}

// The track's inside span and the existing tint can share the two rectangular
// windows if the tint is wholly on one side of the track mask.
static bool Mode7FillWindows(uint32_t *windows, uint32_t *masks, int left, int right)
{
    const uint32_t grass_bit = 1u << 2;
    const uint16_t tint = (uint16_t)*windows;
    if (*windows >> 16) return false;
    if (tint) {
        const int tint_left = tint >> 8;
        const int tint_right = (tint & 255) ? tint & 255 : 256;
        if (tint_left >= left && tint_right <= right)
            *masks &= ~grass_bit;
        else if (tint_right > left && tint_left < right)
            return false;
    }
    const uint16_t inside = WindowRange((uint8_t)left, (uint8_t)(right - 1));
    *windows = tint | (uint32_t)inside << 16;
    *masks = (*masks & ~0xff00u) | ((0x1fu & ~grass_bit) << 8);
    return true;
}

#if defined(ARDS_SCANOUT_ITCM) && ARDS_SCANOUT_ITCM
__attribute__((section(".itcm.PrepareMode7Fill"), long_call, noinline))
#endif
static void PrepareMode7Fill(LineTables *t)
{
    const uint16_t grass = BG_RS_16x16 | BG_MAP_BASE(kFillMap / 2048) |
                           BG_TILE_BASE(kTilesM7 / 16384) | BG_PRIORITY(3) | BG_WRAP_ON;
    bool filled = false;

    for (int k = 0; k < kLines; ++k) {
        uint32_t *out = t->affine[k];
#if !ARDS_VIDEO_M7_WINDOW
        out[kM7WindowWord] = 0;
#endif
        out[9] = kLines | kLines << 16;
        out[10] = 0x001f3f3fu;
        const FrameRegs *r = &t->regs[t->src[k]];
        if (!(t->dispcnt[k] & DISPLAY_BG3_ACTIVE) || PPU_mode(r) != 7) continue;

        if (!PPU_m7largeField(r) || !PPU_m7charFill(r)) continue;
        const uint32_t *track = out + kM7TrackWord;
        const int x = (int32_t)track[2], y = (int32_t)track[3];
        const int dx = (int16_t)track[0], dy = (int16_t)track[1];
        if ((uint32_t)(x | y | (x + 255 * dx) | (y + 255 * dy)) < kM7Limit) continue;

        int left = 0, right = 256;
        const bool interior = ClipMode7Axis(x, dx, &left, &right) &&
                              ClipMode7Axis(y, dy, &left, &right);
        if (interior && !Mode7FillWindows(&out[kM7WindowWord], &out[10], left, right))
            continue;
        memcpy(out, track, 4 * sizeof *track);
        t->dispcnt[k] = (t->dispcnt[k] & ~7u) | 2u | DISPLAY_BG2_ACTIVE;
        if (interior) t->dispcnt[k] |= DISPLAY_WIN1_ON;
        t->bgcnt[k][1] = (t->bgcnt[k][1] & ~(0xffffu | (BG_WRAP_ON << 16))) | grass;
        filled = true;
    }

    if (filled && !s_fill_map_ready) {
        volatile uint32_t *map = (volatile uint32_t *)((uint8_t *)BG_GFX + kFillMap);
        for (int i = 0; i < 64; ++i) map[i] = 0;
        s_fill_map_ready = true;
    }
#if ARDS_VIDEO_M7_WINDOW
    if (filled && t->use_m7_window) s_bldcnt |= BLEND_SRC_BG2;
#endif
}
#endif

typedef struct {
    uint32_t map_word;
    int blocks, size;
} MapGeom;

static MapGeom LayerGeom(const FrameRegs *r, int layer)
{
    MapGeom g = {PPU_bgTilemapAdr(r, layer) & 0x7fffu, 1, 0};
    g.size = (PPU_bgTilemapWider(r, layer) ? 1 : 0) | (PPU_bgTilemapHigher(r, layer) ? 2 : 0);
    g.blocks = g.size == 3 ? 4 : (g.size ? 2 : 1);
    return g;
}

static bool MapDirty(const MapGeom *g)
{
    for (uint32_t w = 0; w < (uint32_t)g->blocks * 1024; w += 256)  // maps are 1K-word aligned
        if (BlockDirty(g->map_word + w)) return true;
    return false;
}

static bool Opaque4bppTile(const uint16_t *vram, unsigned addr)
{
    for (unsigned y = 0; y < 8; ++y) {
        const unsigned planes = vram[(addr + y) & 0x7fffu] | vram[(addr + y + 8u) & 0x7fffu];
        if (((planes | (planes >> 8)) & 255u) != 255u) return false;
    }
    return true;
}

// Subscreen BG2 and the fixed-colour backdrop are visible on the DS main engine.
// They can act purely as blend operands when the main BG1 covers the viewport.
static bool OpaqueMainBg(const FrameRegs *r, const MapGeom *g, uint32_t scroll)
{
    const uint16_t *vram = g_snes->ppu->vram;
    const unsigned tile_base = PPU_bgTileAdr(r, 0);
    const unsigned x = scroll & 0x3ffu, y = scroll >> 16;
    const unsigned last_x = (x + 255) >> 3, last_y = (y + kLines - 1) >> 3;
    uint32_t checked[32] = {0};
    for (unsigned ty = y >> 3; ty <= last_y; ty++) {
        const unsigned bottom = (g->size & 2) && (ty & 32u)
            ? (g->size & 1 ? 2048u : 1024u) : 0;
        const unsigned row = g->map_word + bottom + (ty & 31u) * 32u;
        for (unsigned tx = x >> 3; tx <= last_x; tx++) {
            const unsigned right = (g->size & 1) && (tx & 32u) ? 1024u : 0;
            const unsigned tile = vram[(row + right + (tx & 31u)) & 0x7fffu] & 0x3ffu;
            const unsigned bit = 1u << (tile & 31u);
            if (checked[tile >> 5] & bit) continue;
            checked[tile >> 5] |= bit;
            if (!Opaque4bppTile(vram, tile_base + tile * 16u)) return false;
        }
    }
    return true;
}

#ifdef ARDS_GPU_COMPOSITE
// The GPU produces the subscreen BG1 as an opaque DS BG0. DS BG2 (SNES BG3)
// supplies the main operand, using CGRAM[0] for its ordinarily transparent
// texels. BG2 and OBJ use their normal 2D priorities above the blend pair.
static bool GpuCompositeEligible(const LineTables *t, const MapGeom *g)
{
    if (g->size == 3 || s_gpu_cgram_start != g_sr_ppu_cgram_gen)
        return false;
    const FrameRegs *first = &t->regs[0];
    for (int y = 0; y < kLines; ++y) {
        if (t->src[y] != y) continue;
        const FrameRegs *r = &t->regs[y];
        if (r->bgmode != 1 || r->inidisp != 15 || r->mosaic || (r->setini & 9u) ||
            r->screenEnabled[0] != 0x16 || r->screenEnabled[1] != 1 ||
            r->screenWindowed[0] || r->screenWindowed[1] ||
            r->cgadsub != 0x24 || r->cgwsel != 2 ||
            r->bgTileAdr != first->bgTileAdr ||
            memcmp(r->bgXsc, first->bgXsc, sizeof r->bgXsc))
            return false;
    }
    return true;
}

static bool PrepareGpuTexture(const FrameRegs *r, const MapGeom *g, const Ppu *ppu)
{
    const uint32_t tile_base = PPU_bgTileAdr(r, 0);
    const uint32_t key = (tile_base >> 12) | (g->map_word >> 2) | ((uint32_t)g->size << 16);
    bool dirty = !s_gpu_texture_valid || s_gpu_texture_key != key || MapDirty(g);
    for (unsigned w = 0; !dirty && w < 16 * 1024; w += 256)
        dirty = BlockDirty(tile_base + w) != 0;
    if (!dirty) return true;

    s_gpu_texture_valid = false;
    // Retire the previous GPU frame before mapping its texture for CPU writes.
    if (s_gpu_front) return false;
    if (!s_gpu_ready) {
        if (!glInit()) return false;
        glViewport(0, 0, 255, 191);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glClearColor(0, 0, 0, 0);
        glClearDepth(0x7fff);
        glEnable(GL_TEXTURE_2D);
        s_gpu_ready = true;
    }

    vramSetBankD(VRAM_D_LCD);
    volatile uint32_t *dst = (volatile uint32_t *)VRAM_D;
    const unsigned width = 32u << (g->size & 1);
    const unsigned height = 32u << (g->size >> 1);
    for (unsigned ty = 0; ty < height; ++ty) {
        const unsigned bottom = ty >= 32 ? width * 32 : 0;
        for (unsigned tx = 0; tx < width; ++tx) {
            const unsigned map = g->map_word + bottom + ((ty & 31u) * 32) +
                                 (tx >= 32 ? 1024 : 0) + (tx & 31u);
            const uint16_t e = ppu->vram[map & 0x7fffu];
            uint32_t tile[8];
            ConvertTile(tile, ppu->vram, tile_base + (e & 1023u) * 16u, 4);
            const unsigned palette = (e >> 6) & 0x70u;
            volatile uint32_t *out = dst + ty * width * 16 + tx * 2;
            for (unsigned y = 0; y < 8; ++y, out += width * 2) {
                const uint32_t packed = tile[y ^ (e & 0x8000u ? 7u : 0u)];
                uint32_t words[2] = {0, 0};
                for (unsigned x = 0; x < 8; ++x) {
                    const unsigned n = (packed >> ((x ^ (e & 0x4000u ? 7u : 0u)) * 4)) & 15u;
                    words[x >> 2] |= (n ? palette | n : 0u) << ((x & 3u) * 8);
                }
                out[0] = words[0];
                out[1] = words[1];
            }
        }
    }
    vramSetBankD(VRAM_D_TEXTURE_SLOT0);
    s_gpu_texture_valid = true;
    s_gpu_texture_key = key;
    return true;
}

static void GpuQuad(int top, int bottom, int z, int u, int v)
{
    const int y0 = 4096 - (top * 8192 + 96) / 192;
    const int y1 = 4096 - (bottom * 8192 + 96) / 192;
    glTexCoord2t16(u * 16, v * 16);
    glVertex3v16(-4096, y0, z);
    glTexCoord2t16((u + 256) * 16, v * 16);
    glVertex3v16(4096, y0, z);
    glTexCoord2t16((u + 256) * 16, (v + bottom - top) * 16);
    glVertex3v16(4096, y1, z);
    glTexCoord2t16(u * 16, (v + bottom - top) * 16);
    glVertex3v16(-4096, y1, z);
}

static void BuildGpuPlane(const LineTables *t, const MapGeom *g)
{
    // The 3D tile texture and its 128-entry palette use the base of D and G.
    // Prepare can run while the previous texture is being read; palette changes
    // are committed in VBlank with the other 2D palettes.
    glPolyFmt(POLY_CULL_NONE | POLY_ALPHA(31));
    GFX_TEX_FORMAT = 0;
    glBegin(GL_QUADS);
    for (int y = 0, end; y < kLines; y = end) {
        const uint16_t fixed = t->regs[t->src[y]].fixedColor;
        for (end = y + 1; end < kLines && t->regs[t->src[end]].fixedColor == fixed; ++end) {}
        glColor(fixed);
        GpuQuad(y, end, 2048, 0, 0);
    }
    glEnd();

    const unsigned us = 5u + (g->size & 1), vs = 5u + (g->size >> 1);
    const unsigned umask = (8u << us) - 1, vmask = (8u << vs) - 1;
    GFX_PAL_FORMAT = 0;
    GFX_TEX_FORMAT = (us << 20) | (vs << 23) | ((unsigned)GL_RGB256 << 26) |
                     GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T | GL_TEXTURE_COLOR0_TRANSPARENT;
    glColor(RGB15(31, 31, 31));
    glBegin(GL_QUADS);
    for (int y = 0, end; y < kLines; y = end) {
        const uint32_t scroll = t->scroll[t->src[y]][0];
        for (end = y + 1; end < kLines && t->scroll[t->src[end]][0] == scroll; ++end) {}
        GpuQuad(y, end, 0, scroll & umask, ((scroll >> 16) + y) & vmask);
    }
    glEnd();
}
#endif

static bool TileEmpty(uint32_t base_word, int bpp, int n)
{
    const uint16_t *vram = g_snes->ppu->vram;
    const uint32_t w = base_word + (uint32_t)n * bpp * 4u;
    for (int i = 0; i < bpp * 4; i++)
        if (vram[(w + i) & 0x7fffu]) return false;
    return true;
}

// Count high/low-priority tiles in a layer's map, skipping its empty tile. Cached until
// the map or the empty tile changes.
static void ScanLayer(const FrameRegs *r, int layer, int bpp, const MapGeom *g, bool map_changed)
{
    LayerScan *sc = &s_scan[layer];
    const uint32_t base = PPU_bgTileAdr(r, layer);
    const uint32_t key = g->map_word | (uint32_t)g->blocks << 16 | 1u << 31;
    bool full = sc->key != key;
    if (sc->empty < 0 || !TileEmpty(base, bpp, sc->empty)) {
        int empty = -1;
        for (int n = 0; n < 1024 && empty < 0; n++)
            if (TileEmpty(base, bpp, n)) empty = n;
        full |= empty != sc->empty;
        sc->empty = empty;
    }
    const uint16_t *vram = g_snes->ppu->vram;
    uint16_t *shadow = s_map_shadow[layer];
    const int n = g->blocks * 1024;
    if (full) {
        sc->key = key;
        sc->count[0] = sc->count[1] = 0;
        for (int i = 0; i < n; i++) {
            const uint16_t e = vram[(g->map_word + i) & 0x7fffu];
            shadow[i] = e;
            if ((int)(e & 0x3ff) != sc->empty) sc->count[(e >> 13) & 1]++;
        }
        return;
    }
    if (!map_changed) return;
    // Same map and empty tile: adjust the counts for the entries that changed.
    for (int i = 0; i < n; i += 8) {
        if (!(i & 255) && !BlockDirty(g->map_word + i)) { i += 248; continue; }
        if (!ChunkDirty(g->map_word + i)) continue;
        for (int j = i; j < i + 8; j++) {
            const uint16_t e = vram[(g->map_word + j) & 0x7fffu], o = shadow[j];
            if (e == o) continue;
            shadow[j] = e;
            if ((int)(o & 0x3ff) != sc->empty) sc->count[(o >> 13) & 1]--;
            if ((int)(e & 0x3ff) != sc->empty) sc->count[(e >> 13) & 1]++;
        }
    }
}

// The high-priority tiles stay on the layer's DS BG. When low_bg names a second DS
// BG, it holds the low-priority tiles and both maps use the empty tile for gaps.
static void PrepareBg(const FrameRegs *r, int layer, int bpp, const MapGeom *g, bool map_changed,
                      int low_bg, bool opaque_zero)
{
    const bool split = low_bg >= 0;
    const int empty = s_scan[layer].empty;
    // Reconvert (and re-upload) the map only if it moved, resized, split, or changed.
    // Keep geometry, split state, empty tile and split-layer owner in distinct
    // fields. Losing a split must rebuild the primary map with its low tiles.
    const uint32_t key = g->map_word | (uint32_t)g->size << 15 | (uint32_t)split << 17 |
                         (uint32_t)(empty + 1) << 18 | 1u << 31;
    const uint32_t low_key = key | (uint32_t)(layer + 1) << 29;
    const bool rebuild = s_map_key[layer] != key || (split && s_map_key[low_bg] != low_key);
    if (rebuild || map_changed) {
        // A rebuild converts the whole map; otherwise only the 8-entry chunks whose VRAM
        // changed, and only the span between the first and last of them is uploaded.
        const uint8_t *hi = s_map_hi_lut;
        const uint16_t *vram = g_snes->ppu->vram;
        uint16_t *dst = s_map_stage[layer], *low = split ? s_map_stage[low_bg] : NULL;
        const uint16_t blank = (uint16_t)(empty < 0 ? 0 : empty);
        const int n = g->blocks * 1024;
        int first = n, last = 0;
        for (int i = 0; i < n; i += 8) {
            if (!rebuild) {
                if (!(i & 255) && !BlockDirty(g->map_word + i)) { i += 248; continue; }
                if (!ChunkDirty(g->map_word + i)) continue;
            }
            if (i < first) first = i;
            last = i + 8;
            for (int j = i; j < i + 8; j++) {
                const uint16_t e = vram[(g->map_word + j) & 0x7fffu];
                const uint16_t ds = (uint16_t)((e & 0xff) | hi[e >> 8] << 8);
                if (!split) { dst[j] = ds; continue; }
                const bool high = e & 0x2000;
                dst[j] = high ? ds : blank;
                low[j] = high ? blank : ds;
            }
        }
        if (last > first) {
            s_map_off[layer] = (uint16_t)(first * 2);
            s_map_bytes[layer] = (uint16_t)((last - first) * 2);
        }
        s_map_key[layer] = key;
        if (split) {
            s_map_off[low_bg] = s_map_off[layer];
            s_map_bytes[low_bg] = s_map_bytes[layer];
            s_map_key[low_bg] = low_key;
        }
        g_ards_video_hw_stats.maps_converted++;
    }
    SyncWindow(&s_bg_win[layer], PPU_bgTileAdr(r, layer), bpp, 1024,
               (volatile uint32_t *)((uint8_t *)BG_GFX + kTileBase[layer]), false, opaque_zero);
    static const uint16_t kSize[4] = {BG_32x32, BG_64x32, BG_32x64, BG_64x64};
    const uint16_t common = (uint16_t)(kSize[g->size] | BG_TILE_BASE(kCharBase[layer]) |
                                       (bpp == 2 ? BG_COLOR_256 : BG_COLOR_16));
    s_layer_cnt[layer] = (uint16_t)(common | BG_MAP_BASE(kMapOffset[layer] / 2048));
    if (split) s_layer_cnt[low_bg] = (uint16_t)(common | BG_MAP_BASE(kMapOffset[low_bg] / 2048));
}

#if ARDS_VIDEO_MODE0
// ---- Mode 0 ----
// Up to three of Mode 0's 2bpp layers, on DS BG0-2 as 256-colour text layers. Layers with
// the same SNES tile address share one converted set. Colours come from extended
// palettes: DS BG0 and BG2 both read slot 2 (BG0 through its alternate-slot bit), so BG2
// takes palettes 8-15 there, and BG1 reads slot 3.
enum { kM0Layers = 3 };
static const uint32_t kM0TileBase[kM0Layers] = {112 * 1024, 48 * 1024, 208 * 1024};
static const uint8_t kM0CharBase[kM0Layers] = {7, 3, 13};
static const uint16_t kM0Tiles[kM0Layers] = {1024, 1024, 768};  // 8bpp tiles each area holds
static TileWindow s_m0_win[kM0Layers];
static uint16_t s_m0_ext_stage[16][4] __attribute__((aligned(32)));  // [0-7] DS BG1, [8-15] DS BG2
static uint32_t s_m0_pal_key;  // which SNES layers the staged palettes belong to, 0 = none

// Converts the layers `r` shows and returns how many: bg[slot] is the SNES layer on DS BG `slot`.
static int PrepareMode0(const FrameRegs *r, uint8_t bg[kM0Layers])
{
    int count = 0;
    for (int l = 0; l < 4; l++) {
        if (!(r->screenEnabled[0] & (1u << l))) continue;
        if (count == kM0Layers) { g_ards_video_hw_stats.layer_conflicts++; break; }
        bg[count++] = (uint8_t)l;
    }
    // One tile area per distinct tile address.
    uint32_t area_base[kM0Layers];
    int areas = 0, area_of[kM0Layers];
    for (int slot = 0; slot < count; slot++) {
        const uint32_t base = PPU_bgTileAdr(r, bg[slot]);
        int a = 0;
        while (a < areas && area_base[a] != base) a++;
        if (a == areas) area_base[areas++] = base;
        area_of[slot] = a;
    }
    for (int a = 0; a < areas; a++)
        SyncWindow(&s_m0_win[a], area_base[a], 2, kM0Tiles[a],
                   (volatile uint32_t *)((uint8_t *)BG_GFX + kM0TileBase[a]), false, false);
    for (int a = areas; a < kM0Layers; a++) s_m0_win[a].bpp = 0;
    // These areas are the Mode 1 layers' too: those convert afresh when they return.
    for (int l = 0; l < kBgCount; l++) s_bg_win[l].bpp = 0;
    if (areas == kM0Layers) s_bg2_band_win.bpp = 0;

    const uint8_t *hi = s_map_hi_lut;
    const uint16_t *vram = g_snes->ppu->vram;
    static const uint16_t kSize[4] = {BG_32x32, BG_64x32, BG_32x64, BG_64x64};
    for (int slot = 0; slot < count; slot++) {
        const MapGeom g = LayerGeom(r, bg[slot]);
        const bool map_changed = MapDirty(&g);
        const uint16_t palette = slot == 2 ? 0x8000u : 0u;
        const uint32_t key = g.map_word | (uint32_t)g.size << 15 | (uint32_t)bg[slot] << 17 | 3u << 30;
        const bool rebuild = s_map_key[slot] != key;
        if (rebuild || map_changed) {
            uint16_t *dst = s_map_stage[slot];
            const int n = g.blocks * 1024;
            int first = n, last = 0;
            for (int i = 0; i < n; i += 8) {
                if (!rebuild) {
                    if (!(i & 255) && !BlockDirty(g.map_word + i)) { i += 248; continue; }
                    if (!ChunkDirty(g.map_word + i)) continue;
                }
                if (i < first) first = i;
                last = i + 8;
                for (int j = i; j < i + 8; j++) {
                    const uint16_t e = vram[(g.map_word + j) & 0x7fffu];
                    dst[j] = (uint16_t)((e & 0xff) | hi[e >> 8] << 8 | palette);
                }
            }
            if (last > first) {
                s_map_off[slot] = (uint16_t)(first * 2);
                s_map_bytes[slot] = (uint16_t)((last - first) * 2);
            }
            s_map_key[slot] = key;
            g_ards_video_hw_stats.maps_converted++;
        }
        s_scan[slot].key = 0;  // the Mode 1 priority counts for this DS layer are gone
        s_layer_cnt[slot] = (uint16_t)(kSize[g.size] | BG_TILE_BASE(kM0CharBase[area_of[slot]]) |
                                       BG_COLOR_256 | BG_MAP_BASE(kMapOffset[slot] / 2048) |
                                       (slot < 2 ? BIT(13) : 0));
    }
    return count;
}
#endif

// SNES mode 1 layering, front to back:
//   [BG3 high if BGMODE bit 3] OBJ3 BG1h BG2h OBJ2 BG1l BG2l OBJ1 [BG3 high] OBJ0 BG3l
// The DS draws, per pixel, the BG with the lowest priority value (lowest BG number on a
// tie) and puts an OBJ in front of BGs whose priority value is >= its own. Walk the SNES
// order, opening a new DS level whenever the next item would otherwise draw in front of
// something already placed. Only present items count: a layer half with no visible tiles,
// an OBJ priority no sprite uses.
typedef struct {
    uint8_t bg[3][2];   // DS priority per SNES layer, [layer][high]
    uint8_t obj[4];     // DS priority per SNES OBJ priority
    int8_t low_layer[2];  // SNES layers with low halves on DS BG2 and BG3, -1 = unused
} Layering;

static Layering s_layering;

static int LowBg(const Layering *layers, int layer)
{
    if (layers->low_layer[0] == layer) return 2;
    if (layers->low_layer[1] == layer) return 3;
    return -1;
}

static Layering AssignLayering(bool bg3prio, const bool present[3][2], const bool obj_present[4],
                               bool allow_split, bool allow_two_splits, bool record_stats)
{
    enum { kObj = 4 };
    typedef struct { int8_t layer, high; } Slot;  // layer kObj+p = OBJ priority p
    Slot order[11];
    int n = 0;
    if (bg3prio) order[n++] = (Slot){2, 1};
    order[n++] = (Slot){kObj + 3, 0};
    order[n++] = (Slot){0, 1}; order[n++] = (Slot){1, 1};
    order[n++] = (Slot){kObj + 2, 0};
    order[n++] = (Slot){0, 0}; order[n++] = (Slot){1, 0};
    order[n++] = (Slot){kObj + 1, 0};
    if (!bg3prio) order[n++] = (Slot){2, 1};
    order[n++] = (Slot){kObj + 0, 0};
    order[n++] = (Slot){2, 0};

    bool on[11];
    int pos[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
    for (int i = 0; i < n; i++) {
        const Slot o = order[i];
        on[i] = o.layer >= kObj ? obj_present[o.layer - kObj] : present[o.layer][o.high];
        if (o.layer < kObj) pos[o.layer][o.high] = i;
    }
    // A layer needs splitting if something present sits between its two halves.
    Layering L = {.low_layer = {-1, -1}};
    int merge_drop[3] = {-1, -1, -1};  // for unsplit two-half layers: the half not placed
    for (int l = 0; l < 3; l++) {
        if (!present[l][0] || !present[l][1]) continue;
        const int a = pos[l][1], b = pos[l][0];
        bool between = false;
        for (int i = a + 1; i < b; i++) between |= on[i];
        if (!between) { merge_drop[l] = 0; continue; }  // place once, at the high slot
        if (allow_split && L.low_layer[1] < 0) { L.low_layer[1] = l; continue; }
        if (allow_two_splits && L.low_layer[1] == 0 && l == 1) {
            // BG2 is free. Preserve the SNES order of the low halves on DS BG2 and BG3.
            L.low_layer[0] = 0;
            L.low_layer[1] = 1;
            continue;
        }
        if (record_stats) g_ards_video_hw_stats.unsplit_layers++;
        merge_drop[l] = 0;  // keep the high half's position: it usually carries the shapes
    }
    int level = 0, max_index = -1;
    bool bg_here = false;
    for (int i = 0; i < n; i++) {
        if (!on[i]) continue;
        const Slot o = order[i];
        if (o.layer >= kObj) {
            if (bg_here) { level++; max_index = -1; bg_here = false; }
            L.obj[o.layer - kObj] = (uint8_t)(level > 3 ? 3 : level);
            continue;
        }
        if (merge_drop[o.layer] == o.high) continue;
        const int low = LowBg(&L, o.layer);
        const int index = !o.high && low >= 0 ? low : o.layer;
        if (index < max_index) { level++; max_index = -1; }
        if (record_stats && level > 3) g_ards_video_hw_stats.priority_clamps++;
        const uint8_t ds = (uint8_t)(level > 3 ? 3 : level);
        L.bg[o.layer][o.high] = ds;
        if (merge_drop[o.layer] == 0) L.bg[o.layer][0] = ds;  // the merged low half
        if (index > max_index) max_index = index;
        bg_here = true;
    }
    // OBJ priorities nobody uses still need a value: the next one up the order.
    for (int p = 3; p >= 0; p--)
        if (!obj_present[p]) L.obj[p] = p == 3 ? 0 : L.obj[p + 1];
    return L;
}

// Converts the OBJ windows' changed tiles and copies OAM, then takes those windows' dirty
// bits (kept in s_obj_prior) so writes later in this frame stay dirty for the next one.
static void SnapObj(const Ppu *ppu, const FrameRegs *r)
{
    const uint32_t before = g_ards_video_hw_stats.tiles_converted;
    SyncWindow(&s_obj_win[0], PPU_objTileAdr1(r), 4, 256, s_obj_tile_stage[0], true, false);
    SyncWindow(&s_obj_win[1], PPU_objTileAdr2(r), 4, 256, s_obj_tile_stage[0] + 16 * 8, true, false);
    s_obj_tiles_dirty[0] = g_ards_video_hw_stats.tiles_converted != before;
    for (int w = 0; w < 2; w++) {
        uint32_t *bits = &g_sr_ppu_vram_dirty[(s_obj_win[w].base_word & 0x7fffu) >> 8];
        memcpy(s_obj_prior[w], bits, sizeof s_obj_prior[w]);
        memset(bits, 0, sizeof s_obj_prior[w]);
    }
    s_obj_live = 3;
    memcpy(s_oam_snap, ppu->oam, sizeof s_oam_snap);
    memcpy(s_high_snap, ppu->highOam, sizeof s_high_snap);
    s_obj_regs = *r;
    s_obj_snapped = true;
#if ARDS_OBJ_TABLES > 1
    s_obj_split = 0;
    s_obj_oam_gen = g_sr_ppu_oam_gen;
    s_obj_tiles_dirty[1] = false;
#endif
}

#if ARDS_OBJ_TABLES > 1
// The table in OAM from DS line k on. A name table at an address the first snapshot
// already converted shares its tiles; another one gets a quadrant of the grid's lower half.
static void SnapObjLower(const Ppu *ppu, const FrameRegs *r, int k)
{
    const uint32_t before = g_ards_video_hw_stats.tiles_converted;
    for (int n = 0; n < 2; n++) {
        const uint32_t base = n ? PPU_objTileAdr2(r) : PPU_objTileAdr1(r);
        if (base == s_obj_win[0].base_word) { s_obj_quad2[n] = 0; continue; }
        if (base == s_obj_win[1].base_word) { s_obj_quad2[n] = 1; continue; }
        const int w = 2 + n;
        s_obj_quad2[n] = (uint8_t)w;
        SyncWindow(&s_obj_win[w], base, 4, 256, s_obj_tile_stage[1] + n * 16 * 8, true, false);
        uint32_t *bits = &g_sr_ppu_vram_dirty[(base & 0x7fffu) >> 8];
        memcpy(s_obj_prior[w], bits, sizeof s_obj_prior[w]);
        memset(bits, 0, sizeof s_obj_prior[w]);
        s_obj_live |= (uint8_t)(1u << w);
    }
    s_obj_tiles_dirty[1] = g_ards_video_hw_stats.tiles_converted != before;
    memcpy(s_oam_snap2, ppu->oam, sizeof s_oam_snap2);
    memcpy(s_high_snap2, ppu->highOam, sizeof s_high_snap2);
    s_obj_regs2 = *r;
    s_obj_split = k;
}

// Adds to the DS OAM, from entry `out` on, one table's sprites that reach DS lines
// [top, bottom). Returns the next free entry.
#if defined(ARDS_SCANOUT_ITCM) && ARDS_SCANOUT_ITCM
__attribute__((section(".itcm.EmitObj"), long_call))
#endif
static int EmitObj(const uint16_t *oam, const uint8_t *high, const FrameRegs *r,
                   const uint8_t quad[2], int top, int bottom, int out)
{
    static const uint16_t kDsSize[65] = {[8] = ATTR1_SIZE_8, [16] = ATTR1_SIZE_16,
                                         [32] = ATTR1_SIZE_32, [64] = ATTR1_SIZE_64};
    const uint8_t *ds_prio = s_layering.obj;  // from AssignLayering
    const int obj_size = PPU_objSize(r);
    for (int i = 0; i < 128 && out < 128; i++) {
        const uint16_t w0 = oam[i * 2], w1 = oam[i * 2 + 1];
        const uint8_t hi = (uint8_t)(high[i >> 2] >> ((i & 3) * 2));
        const int size = kPpuSpriteSizes[obj_size][hi & 2 ? 1 : 0];
        int x = (w0 & 0xff) | (hi & 1) << 8;
        if (x >= 256) x -= 512;
        int y = w0 >> 8;
        if (y + size > 256) y -= 256;
        y -= RowOffset(top);
        if ((size != 8 && size != 16 && size != 32 && size != 64) || y >= bottom || y + size <= top || x + size <= 0)
            continue;
        const int attr = w1 >> 8, name = (w1 & 0xff) | (attr & 1) << 8;
        const int q = quad[name >> 8];
        const int slot = (q >> 1) * 512 + ((name & 0xff) >> 4 << 5 | (q & 1) << 4 | (name & 15));
        uint16_t *o = &s_oam_stage[out++ * 4];
        o[0] = (uint16_t)(ATTR0_SQUARE | ATTR0_COLOR_16 | (y & 0xff));
        o[1] = (uint16_t)(kDsSize[size] | (x & 0x1ff) | (attr & 0x40 ? ATTR1_FLIP_X : 0) |
                          (attr & 0x80 ? ATTR1_FLIP_Y : 0));
        o[2] = (uint16_t)(slot | ATTR2_PRIORITY(ds_prio[(attr >> 4) & 3]) |
                          ATTR2_PALETTE((attr >> 1) & 7));
        o[3] = 0;
    }
    return out;
}
#endif

// Builds the DS OAM from the snapshot, with this frame's layering.
static void PrepareObj(const FrameRegs *r)
{
#if ARDS_OBJ_TABLES > 1
    if (s_obj_split) {
        // The first table's sprites that start above the split, then the second's that
        // reach below it. A sprite the split cuts through shows whole.
        static const uint8_t kFirst[2] = {0, 1};
        int out = EmitObj(s_oam_snap, s_high_snap, r, kFirst, 0, s_obj_split, 0);
        out = EmitObj(s_oam_snap2, s_high_snap2, &s_obj_regs2, s_obj_quad2, s_obj_split, kLines, out);
        for (; out < 128; out++) {
            uint16_t *o = &s_oam_stage[out * 4];
            o[0] = ATTR0_DISABLED; o[1] = 0; o[2] = 0; o[3] = 0;
        }
        return;
    }
#endif
    static const uint16_t kDsSize[65] = {[8] = ATTR1_SIZE_8, [16] = ATTR1_SIZE_16,
                                         [32] = ATTR1_SIZE_32, [64] = ATTR1_SIZE_64};
    const uint8_t *ds_prio = s_layering.obj;  // from AssignLayering
    const int obj_size = PPU_objSize(r);
    for (int i = 0; i < 128; i++) {
        const uint16_t w0 = s_oam_snap[i * 2], w1 = s_oam_snap[i * 2 + 1];
        const uint8_t hi = (uint8_t)(s_high_snap[i >> 2] >> ((i & 3) * 2));
        const int size = kPpuSpriteSizes[obj_size][hi & 2 ? 1 : 0];
        int x = (w0 & 0xff) | (hi & 1) << 8;
        if (x >= 256) x -= 512;
        int y = w0 >> 8;
        if (y + size > 256) y -= 256;
        y -= kCropTop;
        uint16_t *o = &s_oam_stage[i * 4];
        o[3] = 0;
        // ATTR1_SIZE_8 is 0, so test the size itself: every SNES size up to 64 is square.
        if ((size != 8 && size != 16 && size != 32 && size != 64) || y >= kLines || y + size <= 0 || x + size <= 0) {
            o[0] = ATTR0_DISABLED; o[1] = 0; o[2] = 0;
            continue;
        }
        const int attr = w1 >> 8, name = (w1 & 0xff) | (attr & 1) << 8;
        const int slot = (name & 0xff) >> 4 << 5 | (name >> 8) << 4 | (name & 15);
        o[0] = (uint16_t)(ATTR0_SQUARE | ATTR0_COLOR_16 | (y & 0xff));
        o[1] = (uint16_t)(kDsSize[size] | (x & 0x1ff) | (attr & 0x40 ? ATTR1_FLIP_X : 0) |
                          (attr & 0x80 ? ATTR1_FLIP_Y : 0));
        o[2] = (uint16_t)(slot | ATTR2_PRIORITY(ds_prio[(attr >> 4) & 3]) |
                          ATTR2_PALETTE((attr >> 1) & 7));
    }
}

// ---- Frame ----

void ArdsVideoHw_Init(int crop_top)
{
    kCropTop = crop_top;
#if ARDS_STOCK_RAM
    memset(s_map_stage, 0, sizeof s_map_stage);
    memset(s_subtract_stage, 0, sizeof s_subtract_stage);
#endif
    g_sr_ppu_headless = true;
    BuildLuts();
    videoSetMode(MODE_1_2D);
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);
    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
#ifdef ARDS_RASTER_COMPOSITE
    vramSetBankD(VRAM_D_LCD);
#endif
    vramSetBankE(VRAM_E_MAIN_SPRITE);
    vramSetBankF(VRAM_F_BG_EXT_PALETTE_SLOT23);
    lcdMainOnTop();
    memset((void *)BG_GFX, 0, 256 * 1024);
    memset((void *)SPRITE_GFX, 0, 32 * 1024);
    volatile uint32_t *fixed_tile = (volatile uint32_t *)((uint8_t *)BG_GFX + kFixedTile);
    for (int row = 0; row < 8; row++) fixed_tile[row] = 0x11111111u;
    for (int i = 0; i < 128; i++) OAM[i * 4] = ATTR0_DISABLED;
    memset(g_sr_ppu_vram_dirty, 0xff, sizeof g_sr_ppu_vram_dirty);
    s_cgram_valid = false;
    s_front = NULL;
    s_back = 0;
#ifdef ARDS_GPU_COMPOSITE
    s_gpu_ready = s_gpu_front = s_gpu_back = s_gpu_texture_valid = false;
#endif
#ifdef ARDS_RASTER_COMPOSITE
    s_output_front = s_output_back = kTiled;
#endif
    irqSet(IRQ_VBLANK, VblankHandler);
    irqEnable(IRQ_VBLANK);
}

void ArdsVideoHw_SetSplitCrop(int top, int lower)
{
#if ARDS_OBJ_TABLES > 1
    s_split_top = (uint8_t)top;
    s_split_lower = (uint8_t)lower;
#else
    (void)top;
    (void)lower;
#endif
}

void ArdsVideoHw_BeginScanout(void)
{
#if ARDS_OBJ_TABLES > 1
    s_bands = s_bands_next;
#endif
    // The staging buffers and back line table belong to the vblank handler until the
    // previous frame is shown; only a game running faster than 60 Hz ever waits here.
    if (s_pending) {
        extern u32 g_ards_idle_ticks;
        u32 ArdsClock(void);
        const u32 t0 = ArdsClock();
        while (s_pending) swiWaitForVBlank();
        g_ards_idle_ticks += ArdsClock() - t0;
    }
    s_regs_valid = false;
#ifdef ARDS_RASTER_COMPOSITE
    s_output_back = kTiled;
#endif
    g_sr_ppu_scanout_line = ScanoutLine;
}

static bool SameLayerSource(const FrameRegs *a, const FrameRegs *b, int layer)
{
    return a->bgXsc[layer] == b->bgXsc[layer] &&
           PPU_bgTileAdr(a, layer) == PPU_bgTileAdr(b, layer);
}

// Some Mode 1 raster bands draw only BG2, with their own map and graphics.
// That band can reuse the same DS BG slot with a different BGxCNT.
static const FrameRegs *FindBg2Band(const LineTables *t, const FrameRegs *main)
{
    const FrameRegs *band = NULL;
    for (int k = 0; k < kLines; k++) {
        if (t->src[k] != k) continue;
        const FrameRegs *r = &t->regs[k];
        const uint8_t on = r->screenEnabled[0] & 0x17u;
        if (PPU_mode(r) != 1 || PPU_forcedBlank(r) || !(on & 2u) ||
            SameLayerSource(r, main, 1))
            continue;
        if (on != 2u || (r->bgmode & 0x20u) || (band && !SameLayerSource(band, r, 1)))
            return NULL;
        band = r;
    }
    return band;
}

static uint16_t PrepareBg2Band(const FrameRegs *band)
{
    s_bg2_band_bytes = 0;
    if (!band) {
        s_bg2_band_key = 0;
        s_bg2_band_win.bpp = 0;
        return 0;
    }
    const MapGeom geom = LayerGeom(band, 1);
    const uint32_t key = geom.map_word | (uint32_t)geom.size << 15 | 1u << 31;
    if (s_bg2_band_key != key || MapDirty(&geom)) {
        const uint16_t *vram = g_snes->ppu->vram;
        const int entries = geom.blocks * 1024;
        for (int i = 0; i < entries; i++) {
            const uint16_t e = vram[(geom.map_word + i) & 0x7fffu];
            s_bg2_band_map[i] = (uint16_t)((e & 255u) | s_map_hi_lut[e >> 8] << 8);
        }
        s_bg2_band_bytes = (uint16_t)(entries * sizeof(uint16_t));
        DC_FlushRange(s_bg2_band_map, s_bg2_band_bytes);
        s_bg2_band_key = key;
        g_ards_video_hw_stats.maps_converted++;
    }
    SyncWindow(&s_bg2_band_win, PPU_bgTileAdr(band, 1), 4, 1024,
               (volatile uint32_t *)((uint8_t *)BG_GFX + kBg2BandTiles), false, false);
    static const uint16_t kSize[4] = {BG_32x32, BG_64x32, BG_32x64, BG_64x64};
    s_m7_valid = false;
    return (uint16_t)(kSize[geom.size] | BG_MAP_BASE(kMapM7 / 2048) |
                      BG_TILE_BASE(kBg2BandTiles / 16384));
}

// If BG2 could not be split, it normally keeps the high priority. Recover
// the low priority on rows without any visible high tiles, independently of
// which priorities appear elsewhere in the map.
static bool PrepareBg2PriorityBands(const LineTables *t, const FrameRegs *bg2,
                                    const MapGeom *map, bool low_rows[kLines])
{
    const uint16_t *vram = g_snes->ppu->vram;
    const unsigned tile_base = PPU_bgTileAdr(bg2, 1);
    unsigned prior_first = UINT32_MAX, prior_last = UINT32_MAX, prior_y = UINT32_MAX;
    bool prior_low = false, any_low = false;
    for (int k = 0; k < kLines; ++k) {
        const int row = t->src[k];
        const FrameRegs *r = &t->regs[row];
        if (PPU_forcedBlank(r) || PPU_mode(r) != 1 || !(r->screenEnabled[0] & 2u) ||
            !SameLayerSource(bg2, r, 1) || (r->bgmode & 0x20u) || (r->mosaic & 2u))
            continue;

        const uint32_t scroll = t->scroll[row][1];
        const unsigned x = scroll & 0x3ffu;
        const unsigned ty = ((scroll >> 16) + (unsigned)k) >> 3;
        const unsigned first = x >> 3, last = (x + 255u) >> 3;
        if (first != prior_first || last != prior_last || ty != prior_y) {
            prior_first = first;
            prior_last = last;
            prior_y = ty;
            const unsigned bottom = (map->size & 2) && (ty & 32u)
                ? (map->size & 1 ? 2048u : 1024u) : 0;
            const unsigned map_row = map->map_word + bottom + (ty & 31u) * 32u;
            prior_low = true;
            for (unsigned tx = first; tx <= last; ++tx) {
                const unsigned right = (map->size & 1) && (tx & 32u) ? 1024u : 0;
                const uint16_t entry = vram[(map_row + right + (tx & 31u)) & 0x7fffu];
                if ((entry & 0x2000u) && !TileEmpty(tile_base, 4, entry & 0x3ff)) {
                    prior_low = false;
                    break;
                }
            }
        }
        low_rows[k] = prior_low;
        any_low |= prior_low;
    }
    return any_low;
}

static bool SubscreenBg2Frame(const FrameRegs *r)
{
    return (r->bgmode & 0x37u) == 1u && !PPU_interlace(r) &&
           (r->screenEnabled[0] & 7u) == 1u && r->screenEnabled[1] == 2u &&
           !r->screenWindowed[0] && !r->screenWindowed[1] &&
           (r->cgwsel & 0xf2u) == 2u && r->cgadsub == 1u;
}

// BG3 supplies an opaque addend, with its empty texels holding the fixed colour.
// Either both main backgrounds or only BG2 take the addend.
static bool SubscreenBg3Line(const FrameRegs *r)
{
    return !PPU_forcedBlank(r) && PPU_mode(r) == 1 &&
           (r->screenEnabled[0] & 7u) == 3u && r->screenEnabled[1] == 4u &&
           !r->screenWindowed[0] && !r->screenWindowed[1] &&
           (r->cgwsel & 0xf2u) == 2u && (r->cgadsub == 3u || r->cgadsub == 2u);
}

static bool OpaqueBg2Map(const FrameRegs *r, const MapGeom *g)
{
    const uint16_t *vram = g_snes->ppu->vram;
    const unsigned base = PPU_bgTileAdr(r, 1);
    uint32_t checked[32] = {0};
    for (unsigned i = 0; i < (unsigned)g->blocks * 1024u; ++i) {
        const unsigned tile = vram[(g->map_word + i) & 0x7fffu] & 0x3ffu;
        const uint32_t bit = 1u << (tile & 31u);
        if (checked[tile >> 5] & bit) continue;
        checked[tile >> 5] |= bit;
        if (!Opaque4bppTile(vram, base + tile * 16u)) return false;
    }
    return true;
}

typedef struct {
    const FrameRegs *source;
    unsigned priority;
    uint16_t in_front, behind;
    bool bg2_only;
} SubscreenPlan;

static SubscreenPlan PlanSubscreenBg3(const LineTables *t, const bool present[3][2],
                                     const bool obj_present[4], const FrameRegs *bg2,
                                     const MapGeom *bg2_map)
{
    SubscreenPlan plan = {0};
    for (int k = 0; k < kLines; k++) {
        if (t->src[k] != k) continue;
        const FrameRegs *r = &t->regs[k];
        if (!SubscreenBg3Line(r)) continue;
        if (plan.source && (!SameLayerSource(plan.source, r, 2) ||
                            plan.source->fixedColor != r->fixedColor ||
                            plan.source->cgadsub != r->cgadsub))
            return (SubscreenPlan){0};
        if (r->cgadsub == 2u && (!bg2 || !SameLayerSource(bg2, r, 1) ||
                               (r->bgmode & 0x20u) || (r->mosaic & 2u)))
            return (SubscreenPlan){0};
        plan.source = r;
    }
    if (!plan.source) return plan;
    if (plan.source->cgadsub == 2u) {
        // DS BG1 (SNES BG2) and DS BG2 (the addend) are adjacent at a tied
        // priority. Opaque BG2 hides the addend wherever a higher plane wins.
        if (LowBg(&s_layering, 1) >= 0 || !OpaqueBg2Map(bg2, bg2_map))
            return (SubscreenPlan){0};
        plan.bg2_only = true;
        plan.priority = s_layering.bg[1][present[1][1]];
        return plan;
    }

    // Leave foreground BG and sprite priorities intact. Insert the addend just
    // behind OBJ, then give the lower main BGs one additional priority level.
    for (int p = 0; p < 4; p++)
        if (obj_present[p] && s_layering.obj[p] > plan.priority) plan.priority = s_layering.obj[p];
    for (int ds = 0; ds < 4; ds++) {
        if (ds == 2) continue;
        const int layer = ds == 3 ? s_layering.low_layer[1] : ds;
        if (layer < 0) continue;
        const unsigned p = s_layering.bg[layer][ds < 2 && present[layer][1]];
        if (p < plan.priority) plan.in_front |= 1u << ds;
        else if (p < 3) plan.behind |= 1u << ds;
        else return (SubscreenPlan){0};
    }
    // The DS blends two adjacent pixels. Two foreground BGs could hide the
    // addend from the first one, so leave that arrangement to the regular path.
    if (plan.in_front & (plan.in_front - 1)) return (SubscreenPlan){0};
    return plan;
}

static bool FixedSubtractLine(const FrameRegs *r)
{
    return !PPU_forcedBlank(r) && PPU_mode(r) == 1 &&
           (r->screenEnabled[0] & 7u) == 3u && !r->screenWindowed[0] &&
           !(r->cgwsel & 0xf2u) && r->cgadsub == 0x83u && r->fixedColor != 0;
}

static uint16_t FindFixedSubtract(const LineTables *t)
{
    uint16_t color = 0;
    for (int k = 0; k < kLines; k++) {
        if (t->src[k] != k) continue;
        const FrameRegs *r = &t->regs[k];
        if (!FixedSubtractLine(r)) continue;
        if (color && color != r->fixedColor) return 0;
        color = r->fixedColor;
    }
    return color;
}

static uint16_t SubtractColor(uint16_t a, uint16_t b)
{
    uint16_t result = 0;
    for (unsigned shift = 0; shift < 15; shift += 5) {
        const int d = ((a >> shift) & 31) - ((b >> shift) & 31);
        if (d > 0) result |= (uint16_t)(d << shift);
    }
    return result;
}

// Stream only the first eight BG palettes, keeping the HBlank transfer short
// and preserving the separate BG3 palette. Leave frames with visible OBJ
// colour math to the existing path.
static void PrepareRasterSubtract(LineTables *t, int lines, bool enable)
{
    t->use_raster_subtract = false;
    if (!enable) return;
    bool applies = false, obj_math = false;
    for (int k = 0; k < lines; k++) {
        if (t->src[k] != k) continue;
        const FrameRegs *r = &t->regs[k];
        const uint16_t color = r->fixedColor;
        const unsigned shade = color & 31u;
        if (PPU_mode(r) != 1 || (r->cgadsub & 0xe7u) != 0xa3u ||
            (r->cgwsel & 0xf2u) || r->screenWindowed[0] ||
            color != shade * 0x421u)
            return;
        applies |= color != 0;
        obj_math |= (r->cgadsub & r->screenEnabled[0] & 0x10u) != 0;
    }
    if (!applies) return;
    if (obj_math)
        for (int i = 0; i < 128; i++)
            if (!(s_oam_stage[i * 4] & ATTR0_DISABLED) && (s_oam_stage[i * 4 + 2] & 0x4000u))
                return;

    uint32_t (*rows)[kRasterPaletteWords] = s_raster_pal[s_back];
    uint8_t shade_row[32];
    memset(shade_row, 0xff, sizeof shade_row);
    for (int k = 0; k < lines; k++) {
        const uint16_t color = t->regs[t->src[k]].fixedColor;
        const unsigned shade = color & 31u;
        if (shade_row[shade] != 255u) {
            memcpy(rows[k], rows[shade_row[shade]], sizeof rows[k]);
            continue;
        }
        shade_row[shade] = (uint8_t)k;
        for (int i = 0; i < kRasterPaletteWords; i++) {
            const uint16_t low = SubtractColor(s_bg_pal_stage[i * 2], color);
            const uint16_t high = SubtractColor(s_bg_pal_stage[i * 2 + 1], color);
            rows[k][i] = low | (uint32_t)high << 16;
        }
    }
    if (lines == kLines) memcpy(rows[kLines], rows[kLines - 1], sizeof rows[kLines]);
    DC_FlushRange(rows, (lines == kLines ? kLines + 1u : 1u) * sizeof rows[0]);
    t->use_raster_subtract = true;
}

static uint16_t AddColor(uint16_t a, uint16_t b)
{
    uint16_t result = 0;
    for (unsigned shift = 0; shift < 15; shift += 5) {
        const unsigned sum = ((a >> shift) & 31u) + ((b >> shift) & 31u);
        result |= (uint16_t)((sum > 31 ? 31 : sum) << shift);
    }
    return result;
}

// The 4bpp main backgrounds share CGRAM entries. A uniform palette adjustment
// works when all active BGs take the addend. OBJ palettes 0–3 stay unmodified.
static uint32_t FixedAddFrame(const FrameRegs *r)
{
    const uint8_t bg = r->screenEnabled[0] & 7u;
    if (PPU_forcedBlank(r) || PPU_mode(r) != 1 || !r->fixedColor ||
        (r->cgwsel & 0xf2u) || (r->cgadsub & 0xc0u) ||
        r->screenWindowed[0] || (r->cgadsub & bg) != bg)
        return 0;
    const unsigned targets = r->cgadsub & ((r->screenEnabled[0] & 0x17u) | 0x20u);
    return targets ? r->fixedColor | targets << 16 : 0;
}

// Alternate text maps select palettes 8–15 only on the subtracting scanlines.
// The Mode 7 map space is unused during these all-text effects.
static bool PrepareSubtractMaps(const MapGeom geom[3], const Layering *layers, bool enable)
{
    const int owners[4] = {0, 1, layers->low_layer[0], layers->low_layer[1]};
    unsigned pages = 0;
    if (enable)
        for (int bg = 0; bg < 4; bg++)
            if (owners[bg] >= 0) pages += geom[owners[bg]].blocks;
    if (!pages || pages > (kMapOffset[3] - kMapM7) / 2048) {
        memset(s_subtract_map, 0, sizeof s_subtract_map);
        return false;
    }

    unsigned base = kMapM7 / 2048;
    for (int bg = 0; bg < 4; bg++) {
        s_subtract_map[bg].bytes = 0;
        if (owners[bg] < 0) {
            s_subtract_map[bg].key = 0;
            continue;
        }
        const unsigned blocks = geom[owners[bg]].blocks;
        if (s_map_bytes[bg] || s_subtract_map[bg].key != s_map_key[bg] || s_subtract_map[bg].base != base) {
            for (unsigned j = 0; j < blocks * 1024; j++)
                s_subtract_stage[bg][j] = s_map_stage[bg][j] | 0x8000u;
            s_subtract_map[bg].base = (uint16_t)base;
            s_subtract_map[bg].key = s_map_key[bg];
            s_subtract_map[bg].bytes = (uint16_t)(blocks * 2048);
            DC_FlushRange(s_subtract_stage[bg], s_subtract_map[bg].bytes);
        }
        base += blocks;
    }
    s_m7_valid = false;
    return true;
}

// SNES colour math -> DS alpha blending (one setting per frame, from the frame's mode 1
// registers). The SNES adds the subscreen pixel to an eligible main-screen pixel,
// halved if CGADSUB bit 6 (ppu.c final_color); the DS blends a first-target pixel with
// the second-target pixel directly behind it, (a*EVA + b*EVB)/16. So:
//  - first targets: CGADSUB-enabled BGs on the main screen but not the subscreen. A
//    layer on both half-adds with itself, which is the identity.
//  - second targets: the subscreen's BGs and OBJ. Where nothing behind is a second
//    target the DS leaves the pixel alone, as the SNES does with a zero fixed colour.
//  - half-add: EVA = EVB = 8; add: 16/16 (the DS clamps at 31 like the SNES).
// Not mapped (blending stays off): subtract, fixed-colour addend, a non-zero fixed colour
// (the empty-subscreen case), clip/prevent windows, OBJ math, mode 7.
static void ArdsBlend(const FrameRegs *r, const Layering *layering, bool mode7)
{
    s_bldcnt = 0;
    s_bldalpha = 0;
    const uint8_t math = r->cgadsub & 0x3f, main_on = r->screenEnabled[0],
                  sub_on = r->screenEnabled[1];
    if (mode7 || !(r->cgwsel & 2) || (r->cgadsub & 0x80) || (r->cgwsel & 0xf0) ||
        r->fixedColor != 0)
        return;
    uint16_t first = 0, second = 0;
    for (int l = 0; l < 3; l++) {
        const int low = LowBg(layering, l);
        const uint16_t ds = (uint16_t)(1u << l | (low >= 0 ? 1u << low : 0u));
        if ((math & 1u << l) && (main_on & 1u << l) && !(sub_on & 1u << l)) first |= ds;
        if (sub_on & 1u << l) second |= ds;
    }
    if (sub_on & 0x10) second |= 1u << 4;  // OBJ
    if (!first || !second) return;
    const uint16_t w = (r->cgadsub & 0x40) ? 8 : 16;
    s_bldcnt = (uint16_t)(first | BLEND_ALPHA | second << 8);
    s_bldalpha = (uint16_t)(w | w << 8);
}

// A fixed addend can act as the DS first target when all visible backgrounds and
// the backdrop take the same additive math. The DS windows clip the constant plane.
static bool FixedWindowLine(const FrameRegs *r)
{
    const uint8_t bg = r->screenEnabled[0] & 7u;
    return !PPU_forcedBlank(r) && PPU_mode(r) == 1 && r->window_h &&
           (r->cgadsub & 0xe0u) == 0x20u && (r->cgadsub & bg) == bg;
}

typedef struct {
    int x, y, size;
} ObjBounds;

static ObjBounds WindowObjBounds(const uint16_t *o)
{
    int x = o[1] & 0x1ffu;
    int y = o[0] & 0xffu;
    if (x >= 256) x -= 512;
    if (y >= kLines) y -= 256;
    return (ObjBounds){x, y, 8 << (o[1] >> 14)};  // PrepareObj emits square sprites
}

static bool WindowHitsObj(const LineTables *t, int lines, ObjBounds obj)
{
    for (int k = obj.y < 0 ? 0 : obj.y; k < lines && k < obj.y + obj.size; k++) {
        const FrameRegs *r = &t->regs[t->src[k]];
        if (!FixedWindowLine(r)) continue;
        for (uint32_t windows = r->window_h; windows; windows >>= 16) {
            const uint16_t range = (uint16_t)windows;
            if (!range) continue;
            const int start = range >> 8;
            int end = range & 255u;
            if (!end) end = 256;
            if (start < obj.x + obj.size && end > obj.x) return true;
        }
    }
    return false;
}

// Keep excluded sprites that overlap the beam above the addend. Sprites
// outside the windows can move with the backgrounds and keep their priority.
static bool PlaceWindowObj(const LineTables *t, int lines)
{
    ObjBounds bounds[128];
    bool behind[128] = {false};
    for (int i = 0; i < 128; i++) {
        const uint16_t *o = &s_oam_stage[i * 4];
        bounds[i] = (o[0] & ATTR0_DISABLED) ? (ObjBounds){0} : WindowObjBounds(o);
        behind[i] = bounds[i].size && ((o[2] & ATTR2_PALETTE(4)) || !WindowHitsObj(t, lines, bounds[i]));
    }
    // Preserve overlapping OBJ order from back to front. An excluded
    // sprite that originally covered a front sprite must also stay in front.
    for (int priority = 1; priority >= 0; priority--) {
        for (int i = 127; i >= 0; i--) {
            const uint16_t attr = s_oam_stage[i * 4 + 2];
            if (!bounds[i].size || behind[i] || (attr >> 10 & 3u) != (unsigned)priority) continue;
            const ObjBounds a = bounds[i];
            const int order = priority * 128 + i;
            for (int j = 0; j < 128; j++) {
                const uint16_t other = s_oam_stage[j * 4 + 2];
                if (!behind[j] || (other >> 10 & 3u) * 128 + j >= (unsigned)order) continue;
                const ObjBounds b = bounds[j];
                if (a.x >= b.x + b.size || b.x >= a.x + a.size ||
                    a.y >= b.y + b.size || b.y >= a.y + a.size)
                    continue;
                if (other & ATTR2_PALETTE(4)) return false;
                behind[j] = false;
            }
        }
    }
    for (int i = 0; i < 128; i++)
        if (behind[i]) s_oam_stage[i * 4 + 2] += ATTR2_PRIORITY(2);
    return true;
}

static void PrepareFixedWindow(LineTables *t, int lines, int bg)
{
    t->use_fixed_window = false;
    t->window_moves = false;
    t->window_obj_math = false;
    if (bg < 0) return;
    const FrameRegs *first = NULL;
    bool moves = false, changes_colour = false;
    for (int k = 0; k < lines; k++) {
        if (t->src[k] != k) continue;
        const FrameRegs *r = &t->regs[t->src[k]];
        if (!FixedWindowLine(r)) continue;
        if (!first) first = r;
        if ((first->cgadsub ^ r->cgadsub) & 0x10u) return;
        moves |= first->window_h != r->window_h;
        changes_colour |= first->fixedColor != r->fixedColor;
    }
    // Channel 1 can move the windows or update the palette during HBlank.
    if (!first || (moves && changes_colour)) return;
    for (int p = 0; p < 4; p++)
        if (s_layering.obj[p] > 1) return;
    for (int l = 0; l < 3; l++)
        for (int p = 0; p < 2; p++)
            if (s_layering.bg[l][p] > 1) return;
    const bool obj_math = (first->cgadsub & 0x10u) != 0;
    if (obj_math && !PlaceWindowObj(t, lines)) return;
    t->use_fixed_window = true;
    t->window_moves = moves;
    t->window_obj_math = obj_math;
    t->window_bg = (uint8_t)bg;
    t->window_h = first->window_h;
    t->window_color = first->fixedColor;
    for (int i = 0; i < 1024; i++) s_map_stage[bg][i] = 0xf000;
    s_map_off[bg] = 0;
    s_map_bytes[bg] = 2048;
    s_map_key[bg] = 0;  // the addend owns this map until the next conversion
    const unsigned plane = 1u << bg;
    const unsigned second = (0x2fu & ~plane) | (obj_math ? 0x10u : 0);
    s_bldcnt = BLEND_ALPHA | plane | (second << 8);
    s_bldalpha = 0x1010;
}

typedef struct {
    uint8_t inside, outside;
    uint8_t left, right;
} MainLayerWindow;

static bool DecodeMainLayerWindow(const FrameRegs *r, const Layering *layers,
                                  MainLayerWindow *out)
{
    *out = (MainLayerWindow){.inside = 0x3f, .outside = 0x3f, .left = 1, .right = 0};
    if (PPU_forcedBlank(r) || PPU_mode(r) != 1) return true;
    const unsigned selected = r->screenWindowed[0] & r->screenEnabled[0] & 0x17u;
    int window = -1;
    for (int layer = 0; layer < 5; ++layer) {
        if (!(selected & (1u << layer))) continue;
        const unsigned flags = r->layer_window_select >> (4 * layer) & 15u;
        const unsigned enables = flags & 10u;
        if (!enables) continue;
        if (enables == 10u) return false;
        const int selected_window = enables == 2u ? 0 : 1;
        if (window >= 0 && window != selected_window) return false;
        window = selected_window;
        const bool inverted = (flags & (1u << (2 * window))) != 0;
        unsigned planes = 1u << layer;
        const int low = layer < 3 ? LowBg(layers, layer) : -1;
        if (low >= 0) planes |= 1u << low;
        if (inverted) out->outside &= (uint8_t)~planes;
        else out->inside &= (uint8_t)~planes;
    }
    if (window >= 0) {
        out->left = (uint8_t)(r->layer_window_bounds >> (16 * window));
        out->right = (uint8_t)(r->layer_window_bounds >> (16 * window + 8));
    }
    return true;
}

static void PrepareMainLayerWindow(LineTables *t, const Layering *layers, bool available)
{
    t->use_layer_window = false;
    t->layer_window_inside = t->layer_window_outside = 0x3f;
    if (!available) return;

    // HBlank DMA moves the boundary. DS inside/outside masks are set at VBlank.
    // Empty and full intervals can instead enable or suppress planes directly.
    MainLayerWindow active = {.inside = 0x3f, .outside = 0x3f};
    bool seen = false, partial = false;
    for (int k = 0; k < kLines; ++k) {
        if (t->src[k] != k) continue;
        const FrameRegs *r = &t->regs[k];
        MainLayerWindow window;
        if ((r->screenWindowed[1] & r->screenEnabled[1]) ||
            !DecodeMainLayerWindow(r, layers, &window))
            return;
        if (window.inside == window.outside) continue;
        seen = true;
        if (window.left > window.right || (window.left == 0 && window.right == 255)) continue;
        if (partial && (window.inside != active.inside || window.outside != active.outside))
            return;
        active = window;
        partial = true;
    }
    t->use_layer_window = seen;
    t->layer_window_inside = active.inside;
    t->layer_window_outside = active.outside;
}

#ifdef ARDS_FRAMETIME  // test builds: per-SNES-frame Prepare ticks + what it rebuilt
uint32_t g_ards_prep_ticks;  // accumulated this SNES frame; main.c logs + clears
uint8_t g_ards_prep_flags;   // b0-2 map_changed, b3 vram dirty, b4 split, b5 not uniform, b6 cgram
#endif
void ArdsVideoHw_Prepare(void)
{
#ifdef ARDS_FRAMETIME
    extern u32 ArdsClock(void);
    const u32 ft0 = ArdsClock();
    uint8_t ff = 0;
#endif
    g_sr_ppu_scanout_line = NULL;
#ifdef ARDS_RASTER_COMPOSITE
    if (s_output_back != kTiled) {
        g_ards_video_hw_stats.frames++;
        s_pending = true;
        return;
    }
#endif
    const Ppu *ppu = g_snes ? g_snes->ppu : NULL;
    if (!ppu || !s_regs_valid) return;  // no scanout this frame: keep the last picture
    LineTables *t = &s_tables[s_back];
    ArdsVideoHwStats *st = &g_ards_video_hw_stats;
    st->frames++;

    // Pick, per SNES layer, the first line that shows it; convert it from those registers.
    const FrameRegs *src[3] = {NULL, NULL, NULL}, *m7 = NULL, *obj = NULL;
    uint8_t modes_seen = 0;
    bool subscreen_bg3 = false;
    unsigned bg2_conflicts = 0;
    for (int k = 0; k < kLines; k++) {
        if (t->src[k] != k) continue;  // repeats an earlier line
        const FrameRegs *r = &t->regs[k];
        const int mode = PPU_mode(r);
        modes_seen |= 1u << mode;
        if (PPU_forcedBlank(r)) continue;
        if (!obj && (r->screenEnabled[0] & 0x10)) obj = r;
        if (mode == 7 && !m7 && (r->screenEnabled[0] & 1)) m7 = r;
        if (mode != 1) continue;
        subscreen_bg3 |= (r->screenEnabled[1] & 4u) != 0;
        for (int l = 0; l < 3; l++) {
            if (!(r->screenEnabled[0] & (1 << l))) continue;
            if (!src[l]) src[l] = r;
            else if (!SameLayerSource(src[l], r, l)) {
                if (l == 1) bg2_conflicts++;
                else st->layer_conflicts++;
            }
        }
    }
    for (int m = 0; m < 8; m++)
        if (modes_seen & (1u << m)) st->mode_frames[m]++;
#if ARDS_VIDEO_MODE0
    // Mode 0 layers show only in a frame with no Mode 1 layer: they use the same tile areas.
    const FrameRegs *m0 = NULL;
    if ((modes_seen & 1u) && !src[0] && !src[1] && !src[2])
        for (int k = 0; k < kLines && !m0; k++) {
            const FrameRegs *r = &t->regs[k];
            if (t->src[k] == k && PPU_mode(r) == 0 && !PPU_forcedBlank(r) && (r->screenEnabled[0] & 0xfu)) m0 = r;
        }
    uint8_t m0_bg[kM0Layers] = {0, 0, 0};
    int m0_count = 0;
#endif
    st->last_bgmode = t->regs[0].bgmode;
    st->last_main = t->regs[0].screenEnabled[0];
    st->last_sub = t->regs[0].screenEnabled[1];

    memset(s_map_bytes, 0, sizeof s_map_bytes);
    memset(s_layer_cnt, 0, sizeof s_layer_cnt);
    MapGeom geom[3];
    if (!s_obj_snapped) SnapObj(ppu, obj ? obj : &t->regs[0]);

    // BG tiles, tilemaps and Mode 7 can share VRAM with OBJ. Give them the complete
    // set of writes, while retaining only post-snapshot writes for next frame's OBJ.
    uint32_t obj_late[kObjWindows][16];
    for (int w = 0; w < kObjWindows; w++) {
        if (!(s_obj_live >> w & 1)) continue;
        const unsigned block = (s_obj_win[w].base_word & 0x7fffu) >> 8;
        memcpy(obj_late[w], &g_sr_ppu_vram_dirty[block], sizeof obj_late[w]);
    }
    for (int w = 0; w < kObjWindows; w++) {
        if (!(s_obj_live >> w & 1)) continue;
        const unsigned block = (s_obj_win[w].base_word & 0x7fffu) >> 8;
        for (int b = 0; b < 16; b++) g_sr_ppu_vram_dirty[block + b] |= s_obj_prior[w][b];
    }
    bool map_changed[3] = {false, false, false}, present[3][2] = {{0}}, obj_present[4] = {0};
    for (int l = 0; l < 3; l++) {
        if (!src[l]) continue;
        geom[l] = LayerGeom(src[l], l);
        map_changed[l] = MapDirty(&geom[l]);
        ScanLayer(src[l], l, l == 2 ? 2 : 4, &geom[l], map_changed[l]);
        present[l][0] = s_scan[l].count[0] != 0;
        present[l][1] = s_scan[l].count[1] != 0;
    }
    if (obj) {
        for (int i = 0; i < 128; i++) {
            const int y = s_oam_snap[i * 2] >> 8;
            if (y >= 0xe0 && y < 0xf0) continue;  // parked off-screen
            obj_present[(s_oam_snap[i * 2 + 1] >> 12) & 3] = true;
        }
    }
    const FrameRegs *mode1 = src[0] ? src[0] : src[1] ? src[1] : src[2] ? src[2] : &t->regs[0];
    s_layering = AssignLayering(PPU_bg3priority(mode1), present, obj_present, !m7,
                                !m7 && !src[2] && !subscreen_bg3, true);
    const Layering *L = &s_layering;
    const int split = L->low_layer[1];
    const bool sub_bg2 = !t->changes && !m7 && src[0] && split < 0 &&
        !(ppu->mosaic & 3u) && SubscreenBg2Frame(mode1) &&
        OpaqueMainBg(mode1, &geom[0], t->scroll[0][0]);
    if (sub_bg2) {
        src[1] = mode1;
        geom[1] = LayerGeom(mode1, 1);
        map_changed[1] = MapDirty(&geom[1]);
        s_scan[1].key = 0;  // BG2's main-screen priority scan resumes when it returns
    }
    bool gpu = false;
#ifdef ARDS_GPU_COMPOSITE
    // BG0 wins ties, so reserve priority 3 for the GPU underlay. BG3's
    // transparent texels can represent the backdrop only on its low half.
    if (!src[0] && src[1] && src[2] && !m7 && !present[2][1] &&
        L->bg[1][0] < 3 && L->bg[1][1] < 3 && L->bg[2][0] < 3) {
        const MapGeom gpu_geom = LayerGeom(&t->regs[0], 0);
        if (GpuCompositeEligible(t, &gpu_geom) &&
            PrepareGpuTexture(&t->regs[0], &gpu_geom, ppu)) {
            BuildGpuPlane(t, &gpu_geom);
            gpu = true;
        }
    }
    // The 2D path clears the shared dirty bits, including writes that
    // could have affected a texture we skipped this frame.
    if (!gpu) s_gpu_texture_valid = false;
#endif
    const SubscreenPlan addend = !m7 && !src[2] && subscreen_bg3
        ? PlanSubscreenBg3(t, present, obj_present, src[1], &geom[1]) : (SubscreenPlan){0};
    const FrameRegs *sub = addend.source;
    if (sub) {
        src[2] = sub;
        geom[2] = LayerGeom(sub, 2);
        map_changed[2] = MapDirty(&geom[2]);
        s_scan[2].key = 0;  // main-screen priority counts must be rebuilt after using the addend
    }
    for (int l = 0; l < 3; l++)
        if (src[l]) PrepareBg(src[l], l, l == 2 ? 2 : 4, &geom[l], map_changed[l],
                              LowBg(L, l), (sub || gpu) && l == 2);
#if ARDS_VIDEO_MODE0
    if (m0) {
        m0_count = PrepareMode0(m0, m0_bg);
        // Sprites against the layer groups: OBJ3 in front of everything, OBJ2 in front of
        // BG1/BG2, OBJ1 and OBJ0 in front of BG3/BG4 only.
        static const uint8_t kObjLevel[4] = {2, 2, 1, 0};
        memcpy(s_layering.obj, kObjLevel, sizeof s_layering.obj);
    } else if (src[0] || src[1] || src[2]) {
        for (int a = 0; a < kM0Layers; a++) s_m0_win[a].bpp = 0;
    }
    const uint32_t m0_pal_key = m0 ? 1u | (uint32_t)m0_bg[0] << 4 | (uint32_t)m0_bg[1] << 8 |
                                         (uint32_t)m0_bg[2] << 12 | (uint32_t)m0_count << 16 : 0u;
#endif
    uint16_t subtract = !m7 && !sub && !sub_bg2 && src[0] && src[1] && split != 2
        ? FindFixedSubtract(t) : 0;
    if (!PrepareSubtractMaps(geom, L, subtract != 0)) subtract = 0;
    const FrameRegs *bg2_band = bg2_conflicts && !m7 && !sub_bg2 && !subtract && src[0] && src[1]
        ? FindBg2Band(t, src[1]) : NULL;
    if (!bg2_band) st->layer_conflicts += bg2_conflicts;
    const uint16_t bg2_band_cnt = PrepareBg2Band(bg2_band);
    // The standard BG palette starts from CGRAM. SNES BG3's 4-colour palettes go to
    // extended palette slot 2. Rebuild and upload when CGRAM or the colour math changes.
    const uint16_t fallback = gpu ? ppu->cgram[0] & 0x7fffu : sub ? sub->fixedColor : 0;
    const uint16_t bg2_backdrop = sub_bg2 ? (mode1->fixedColor | 0x8000u) : 0;
    const uint32_t fixed_add = !t->changes && !m7 && !sub_bg2 && !sub ? FixedAddFrame(mode1) : 0;
#if ARDS_VIDEO_MODE0
    if (s_m0_pal_key != m0_pal_key) s_cgram_valid = false;
    s_m0_pal_key = m0_pal_key;
#endif
    if (!s_cgram_valid || g_sr_ppu_cgram_gen != s_cgram_gen ||
        s_subscreen_fallback != fallback || s_subtract_color != subtract ||
        s_bg2_backdrop != bg2_backdrop || s_fixed_add != fixed_add) {
        s_subtract_color = subtract;
        s_subscreen_fallback = fallback;
        s_bg2_backdrop = bg2_backdrop;
        s_fixed_add = fixed_add;
        s_cgram_gen = g_sr_ppu_cgram_gen;
        s_cgram_valid = s_pal_dirty = true;
#ifdef ARDS_FRAMETIME
        ff |= 0x40;
#endif
        for (int i = 0; i < 256; i++) s_bg_pal_stage[i] = ppu->cgram[i] & 0x7fff;
        if (subtract)
            for (int i = 0; i < 128; i++)
                s_bg_pal_stage[128 + i] = SubtractColor(s_bg_pal_stage[i], subtract);
        const unsigned targets = fixed_add >> 16;
        const uint16_t add = (uint16_t)fixed_add;
        if (targets & 3u)
            for (int i = 1; i < 128; i++)
                s_bg_pal_stage[i] = AddColor(s_bg_pal_stage[i], add);
        if (targets & 0x20u) s_bg_pal_stage[0] = AddColor(s_bg_pal_stage[0], add);
        if (sub_bg2) s_bg_pal_stage[0] = bg2_backdrop & 0x7fffu;
        for (int p = 0; p < 8; p++) {
            for (int c = 0; c < 4; c++) s_ext_pal_stage[p][c] = ppu->cgram[p * 4 + c] & 0x7fff;
            if (targets & 4u)
                for (int c = 1; c < 4; c++)
                    s_ext_pal_stage[p][c] = AddColor(s_ext_pal_stage[p][c], add);
            s_ext_pal_stage[p][4] = fallback;
        }
#if ARDS_VIDEO_MODE0
        // Mode 0 gives each layer its own 32 colours: eight palettes of four.
        for (int slot = 0; slot < m0_count; slot++)
            for (int p = 0; p < 8; p++)
                for (int c = 0; c < 4; c++) {
                    const uint16_t colour = ppu->cgram[m0_bg[slot] * 32 + p * 4 + c] & 0x7fff;
                    if (slot == 0) s_ext_pal_stage[p][c] = colour;
                    else s_m0_ext_stage[(slot - 1) * 8 + p][c] = colour;
                }
        DC_FlushRange(s_m0_ext_stage, sizeof s_m0_ext_stage);
#endif
        for (int i = 0; i < 128; i++) s_obj_pal_stage[i] = ppu->cgram[128 + i] & 0x7fff;
        if (targets & 0x10u)
            for (int i = 64; i < 128; i++)
                s_obj_pal_stage[i] = AddColor(s_obj_pal_stage[i], add);
        DC_FlushRange(s_bg_pal_stage, sizeof s_bg_pal_stage);
        DC_FlushRange(s_ext_pal_stage, sizeof s_ext_pal_stage);
        DC_FlushRange(s_obj_pal_stage, sizeof s_obj_pal_stage);
    }

    // A uniform frame loads line 0 once and runs no HBlank DMA for these tables (see
    // HblankRestart), so only line 0 is filled. Otherwise repeated lines copy the line
    // before them.
    bool bg2_low_rows[kLines] = {false};
    bool bg2_priority_bands = false;
    unsigned bg2_low_priority = L->bg[1][1];
    if (!m7 && src[2] && !sub && !sub_bg2 && !subtract && !bg2_band &&
        present[1][0] && present[1][1] && LowBg(L, 1) < 0) {
        bool low_present[3][2];
        memcpy(low_present, present, sizeof low_present);
        low_present[1][1] = false;
        const Layering low = AssignLayering(PPU_bg3priority(mode1), low_present,
                                            obj_present, true, false, false);
        if (memcmp(low.low_layer, L->low_layer, sizeof L->low_layer) == 0 &&
            memcmp(low.obj, L->obj, sizeof L->obj) == 0 &&
            memcmp(low.bg[0], L->bg[0], sizeof L->bg[0]) == 0 &&
            memcmp(low.bg[2], L->bg[2], sizeof L->bg[2]) == 0 &&
            low.bg[1][0] != L->bg[1][1]) {
            bg2_low_priority = low.bg[1][0];
            bg2_priority_bands = PrepareBg2PriorityBands(t, src[1], &geom[1], bg2_low_rows);
            if (bg2_priority_bands && !t->changes) t->changes = 1;
        }
    }
#if ARDS_VIDEO_M7_TILE0
    if (m7 && !t->changes) t->changes = 1;
#endif
    const bool uniform = t->changes == 0;
    const int lines = uniform ? 1 : kLines;
#if ARDS_VIDEO_MODE0
    if (m0)
        for (int k = 0; k < lines; k++) {
            if (t->src[k] != k || PPU_mode(&t->regs[k]) != 0) continue;
            const uint32_t by_layer[4] = {t->scroll[k][0], t->scroll[k][1], t->scroll[k][2], t->scroll[k][3]};
            for (int slot = 0; slot < m0_count; slot++) t->scroll[k][slot] = by_layer[m0_bg[slot]];
        }
#endif
    for (int k = 1; k < lines; k++)
        if (t->src[k] != k) memcpy(t->scroll[k], t->scroll[k - 1], 3 * sizeof t->scroll[0][0]);
    for (int bg = 2; bg < 4; bg++) {
        const int layer = L->low_layer[bg - 2];
        if (layer >= 0)
            for (int k = 0; k < lines; k++) t->scroll[k][bg] = t->scroll[k][layer];
    }
    if (m7) PrepareMode7(m7, !s_m7_valid);
    ArdsBlend(mode1, L, m7 != NULL);
#if ARDS_VIDEO_M7_WINDOW
    // A fixed colour added to the floor inside the colour window, on some Mode 7 line.
    const FrameRegs *m7_window = NULL;
    for (int k = 0; m7 && k < kLines && !m7_window; k++) {
        const FrameRegs *r = &t->regs[k];
        if (t->src[k] == k && PPU_mode(r) == 7 && !PPU_forcedBlank(r) && r->window_h &&
            (r->cgadsub & 0xc1u) == 0x01u) m7_window = r;
    }
    t->use_m7_window = m7_window != NULL;
    for (int k = 0; k < kLines; k++) {
        const FrameRegs *r = &t->regs[t->src[k]];
        t->affine[k][kM7WindowWord] = m7_window && (r->cgadsub & 0xc1u) == 0x01u ? r->window_h : 0;
    }
    if (m7_window) {
        // The fixed colour's mean level as the DS coefficient, in sixteenths towards white.
        const unsigned c = m7_window->fixedColor;
        const unsigned level = (c & 31u) + (c >> 5 & 31u) + (c >> 10 & 31u);
        s_bldy = (uint16_t)((level * 16u + 46u) / 93u);
        s_bldcnt = BLEND_FADE_WHITE | BLEND_SRC_BG3 | (m7_window->cgadsub & 0x20u ? BLEND_SRC_BACKDROP : 0);
    }
#endif
    PrepareObj(&s_obj_regs);
#if ARDS_OBJ_TABLES > 1
    // A frame that swapped sprite tables part-way down is a split screen: the next one
    // shows a band of each half, if the game gave the bands.
    s_bands_next = s_obj_split && (s_split_top || s_split_lower);
#endif
    int window_bg = -1;
    if (!m7 && !sub && !sub_bg2 && !subtract) {
        if (split < 0) window_bg = 3;
        else if (!src[2] && L->low_layer[0] < 0) window_bg = 2;
    }
    PrepareFixedWindow(t, lines, window_bg);
    if (gpu) {
        s_bldcnt = BLEND_ALPHA | BLEND_SRC_BG2 | BLEND_DST_BG0;
        s_bldalpha = 0x1010;
    }
    if (sub_bg2) {
        s_bldcnt = BLEND_ALPHA | 1u | ((2u | 0x20u) << 8);
        s_bldalpha = 0x1010;
    }
    if (sub) {
        s_bldcnt = addend.bg2_only ? BLEND_ALPHA | 2u | (4u << 8)
                                   : BLEND_ALPHA | 4u | addend.in_front | ((4u | addend.behind) << 8);
        s_bldalpha = 0x1010;
    }
    PrepareRasterSubtract(t, lines, !m7 && !sub && !sub_bg2 && !subtract && !t->use_fixed_window);
    PrepareMainLayerWindow(t, L, !m7 && !sub && !sub_bg2 && !t->use_fixed_window &&
                                 !t->use_raster_subtract);
    s_obj_snapped = false;
    // Dirty bits are cleared once per frame, so anything not converted this frame may
    // now be stale: reconvert it in full the next time it is shown.
    uint32_t any_dirty = 0;
    for (int i = 0; i < 128; i++) any_dirty |= g_sr_ppu_vram_dirty[i];
#ifdef ARDS_FRAMETIME
    ff |= (uint8_t)(map_changed[0] | map_changed[1] << 1 | map_changed[2] << 2 | (any_dirty != 0) << 3 |
                    (split >= 0) << 4 | !uniform << 5);
#endif
    if (any_dirty) {
        for (int l = 0; l < 3; l++) {
            if (src[l]) continue;
#if ARDS_VIDEO_MODE0
            if (l < m0_count) continue;  // a Mode 0 layer converted this frame
#endif
            s_bg_win[l].bpp = 0;
            s_scan[l].key = 0;
            if (l != 2 || L->low_layer[0] < 0) s_map_key[l] = 0;
        }
        if (split < 0) s_map_key[3] = 0;
        if (!m7) s_m7_valid = false;
        memset(g_sr_ppu_vram_dirty, 0, sizeof g_sr_ppu_vram_dirty);
        for (int w = 0; w < kObjWindows; w++) {
            // A window no snapshot converted this frame may be stale: convert it whole next time.
            if (!(s_obj_live >> w & 1)) { s_obj_win[w].bpp = 0; continue; }
            uint32_t *bits = &g_sr_ppu_vram_dirty[(s_obj_win[w].base_word & 0x7fffu) >> 8];
            for (int b = 0; b < 16; b++) bits[b] |= obj_late[w][b];
        }
    }
    if (m7) s_m7_valid = true;

    // Per-line DISPCNT and BGxCNT.
    t->use_affine = m7 != NULL;
    for (int k = 0; k < lines; k++) {
        if (t->src[k] != k) {  // same registers as the line before
            t->dispcnt[k] = t->dispcnt[k - 1];
            if (gpu) t->scroll[k][0] = 0;
            t->window_dma[k] = t->window_dma[k - 1];
            t->bgcnt[k][0] = t->bgcnt[k - 1][0];
            t->bgcnt[k][1] = t->bgcnt[k - 1][1];
            if (bg2_priority_bands && !t->use_fixed_window) {
                const unsigned priority = bg2_low_rows[k] ? bg2_low_priority : L->bg[1][1];
                t->bgcnt[k][0] = (t->bgcnt[k][0] & ~(3u << 16)) | (priority << 16);
            }
            continue;
        }
        const FrameRegs *r = &t->regs[k];
        const int mode = PPU_mode(r);
        const uint8_t on = PPU_forcedBlank(r) ? 0 : r->screenEnabled[0];
        uint32_t dispcnt = MODE_1_2D | DISPLAY_SPR_2D | DISPLAY_BG_EXT_PALETTE;
        uint16_t cnt[4] = {s_layer_cnt[0], s_layer_cnt[1], s_layer_cnt[2], s_layer_cnt[3]};
        if (mode == 7) {
            if (on & 1) dispcnt |= DISPLAY_BG3_ACTIVE;
#if ARDS_VIDEO_MODE0
        } else if (mode == 0 && m0) {
            for (int slot = 0; slot < m0_count; slot++) {
                if (on & (1u << m0_bg[slot])) dispcnt |= DISPLAY_BG0_ACTIVE << slot;
                cnt[slot] |= BG_PRIORITY(m0_bg[slot] < 2 ? 1 : 2);
            }
#endif
        } else if (mode == 1) {
            // Priorities from AssignLayering. A layer drawn only by its low half uses the
            // low half's level.
            for (int l = 0; l < 3; l++) {
                if ((on & (1 << l)) && src[l]) dispcnt |= DISPLAY_BG0_ACTIVE << l;
                const bool high = present[l][1] || !present[l][0];
                cnt[l] |= BG_PRIORITY(L->bg[l][high]);
            }
            for (int bg = 2; bg < 4; bg++) {
                const int layer = L->low_layer[bg - 2];
                if (layer < 0 || !(on & (1 << layer))) continue;
                dispcnt |= DISPLAY_BG0_ACTIVE << bg;
                cnt[bg] |= BG_PRIORITY(L->bg[layer][0]);
                if (bg == 3) dispcnt = (dispcnt & ~(uint32_t)7) | MODE_0_2D;
            }
            if (bg2_band && (on & 0x17u) == 2u && SameLayerSource(r, bg2_band, 1)) {
                cnt[1] = bg2_band_cnt;
                if (split == 1) dispcnt &= ~DISPLAY_BG3_ACTIVE;
            }
        }
#if ARDS_VIDEO_M7_WINDOW
        // Both windows on every line, empty where the SNES window is: with no window
        // enabled the DS applies the brightening to the whole line.
        if (t->use_m7_window) dispcnt |= DISPLAY_WIN0_ON | DISPLAY_WIN1_ON;
#endif
        if (gpu) {
            dispcnt |= DISPLAY_BG0_ACTIVE | ENABLE_3D;
            cnt[0] = BG_PRIORITY(3);
            t->scroll[k][0] = 0;
        }
        if (subtract && FixedSubtractLine(r)) {
            for (int bg = 0; bg < 4; bg++)
                if (bg < 2 || L->low_layer[bg - 2] >= 0)
                    cnt[bg] = (cnt[bg] & ~BG_MAP_BASE(31)) | BG_MAP_BASE(s_subtract_map[bg].base);
        }
        if (sub && SubscreenBg3Line(r)) {
            dispcnt |= DISPLAY_BG2_ACTIVE;
            for (int l = 0; l < 4; l++) cnt[l] += (addend.behind >> l) & 1u;
            cnt[2] = s_layer_cnt[2] | BG_PRIORITY(addend.priority);
        }
        if (sub_bg2) {
            dispcnt |= DISPLAY_BG1_ACTIVE;
            // On a tie BG0 stays in front of BG1, and OBJ stays above both.
            // Lower-priority sprites cannot come between the blend operands.
            cnt[1] = s_layer_cnt[1] | (cnt[0] & 3u);
        }
        const bool window_on = t->use_fixed_window && FixedWindowLine(r);
        if (window_on || (t->window_obj_math && mode == 1)) {
            for (int bg = 0; bg < 4; bg++) cnt[bg] += 2;
        }
        if (window_on) {
            const int bg = t->window_bg;
            if (bg == 3) dispcnt = (dispcnt & ~(uint32_t)7) | MODE_0_2D;
            dispcnt |= DISPLAY_BG0_ACTIVE << bg;
            if ((uint16_t)r->window_h) dispcnt |= DISPLAY_WIN0_ON;
            if (r->window_h >> 16) dispcnt |= DISPLAY_WIN1_ON;
            cnt[bg] = BG_TILE_BASE(kFixedTile / 16384) | BG_MAP_BASE(kMapOffset[bg] / 2048) | BG_PRIORITY(1);
        }
        t->window_dma[k] = t->window_moves ? r->window_h : (uint32_t)r->fixedColor << 16;
        if (on & 0x10) dispcnt |= DISPLAY_SPR_ACTIVE;
        if (t->use_layer_window) {
            MainLayerWindow window;
            (void)DecodeMainLayerWindow(r, L, &window);
            t->window_dma[k] = 0;
            if (window.inside != window.outside) {
                if (window.left > window.right)
                    dispcnt &= ~((uint32_t)(~window.outside & 0x1fu) << 8);
                else if (window.left == 0 && window.right == 255)
                    dispcnt &= ~((uint32_t)(~window.inside & 0x1fu) << 8);
                else {
                    dispcnt |= DISPLAY_WIN0_ON;
                    t->window_dma[k] = WindowRange(window.left, window.right);
                }
            }
        }
#ifdef ARDS_LAYER_MASK  // test builds: show only these DISPCNT layer bits (0x1f00)
        dispcnt &= ~(uint32_t)0x1f00 | (ARDS_LAYER_MASK);
#endif
        if (bg2_priority_bands && bg2_low_rows[k] && !t->use_fixed_window)
            cnt[1] = (cnt[1] & ~3u) | BG_PRIORITY(bg2_low_priority);
        t->dispcnt[k] = dispcnt;
        t->bgcnt[k][0] = cnt[0] | (uint32_t)cnt[1] << 16;
        t->bgcnt[k][1] = cnt[2] | (uint32_t)cnt[3] << 16;
    }
#if ARDS_VIDEO_M7_TILE0
    if (m7) PrepareMode7Fill(t);
    else s_fill_map_ready = false;
#endif
    t->dispcnt[kLines] = t->dispcnt[kLines - 1];
    t->window_dma[kLines] = t->window_dma[kLines - 1];
    memcpy(t->bgcnt[kLines], t->bgcnt[kLines - 1], sizeof t->bgcnt[0]);
    memcpy(t->scroll[kLines], t->scroll[kLines - 1], sizeof t->scroll[0]);
    memcpy(t->affine[kLines], t->affine[kLines - 1], sizeof t->affine[0]);

    // Brightness from the first line (no per-line fades yet). Forced blank on that line
    // blacks the whole screen: a DS line with no layers would show the backdrop colour.
    s_forced_blank = PPU_forcedBlank(&t->regs[0]);
    s_brightness = s_forced_blank ? -16 : PPU_brightness(&t->regs[0]) * 16 / 15 - 16;
    // The remaining fields are read by the ARM9. HBlank DMA only sees the line tables.
    DC_FlushRange(t, offsetof(LineTables, window_dma));
    if (t->use_fixed_window || t->use_layer_window)
        DC_FlushRange(t->window_dma, sizeof t->window_dma);
    for (int l = 0; l < 4; l++)
        if (s_map_bytes[l]) DC_FlushRange((uint8_t *)s_map_stage[l] + s_map_off[l], s_map_bytes[l]);
    for (int half = 0; half < ARDS_OBJ_TABLES; half++)
        if (s_obj_tiles_dirty[half]) DC_FlushRange(s_obj_tile_stage[half], sizeof s_obj_tile_stage[half]);
    DC_FlushRange(s_oam_stage, sizeof s_oam_stage);
    s_regs_valid = false;
#ifdef ARDS_GPU_COMPOSITE
    const int irq = enterCriticalSection();
    s_gpu_back = gpu;
    if (gpu) glFlush(0);
#endif
    s_pending = true;
#ifdef ARDS_GPU_COMPOSITE
    leaveCriticalSection(irq);
#endif
#ifdef ARDS_FRAMETIME
    g_ards_prep_ticks += ArdsClock() - ft0;
    g_ards_prep_flags |= ff;
#endif
}

static void Commit(void)
{
    HblankStop();  // channel 3 is both an HBlank channel and libnds' dmaCopy channel
#ifdef ARDS_GPU_COMPOSITE
    if (s_gpu_back) {
        if (!s_gpu_front || s_pal_dirty) {
            vramSetBankG(VRAM_G_LCD);
            dmaCopyWords(3, s_bg_pal_stage, VRAM_G, 128 * sizeof(uint16_t));
            vramSetBankG(VRAM_G_TEX_PALETTE_SLOT0);
        }
        g_ards_gpu_frames++;
    }
    s_gpu_front = s_gpu_back;
#endif
#ifdef ARDS_RASTER_COMPOSITE
    s_output_front = s_output_back;
    if (s_output_front != kTiled) {
        videoSetMode(s_output_front == kBitmapB ? MODE_FB1 : MODE_FB3);
        setBrightness(1, 0);
        return;
    }
#endif
    for (int l = 0; l < 4; l++)
        if (s_map_bytes[l])
            dmaCopyWords(3, (uint8_t *)s_map_stage[l] + s_map_off[l],
                         (uint8_t *)BG_GFX + kMapOffset[l] + s_map_off[l], s_map_bytes[l]);
    for (int i = 0; i < 4; i++)
        if (s_subtract_map[i].bytes)
            dmaCopyWords(3, s_subtract_stage[i], (uint8_t *)BG_GFX + s_subtract_map[i].base * 2048,
                         s_subtract_map[i].bytes);
    for (int half = 0; half < ARDS_OBJ_TABLES; half++)
        if (s_obj_tiles_dirty[half])
            dmaCopyWords(3, s_obj_tile_stage[half], (uint8_t *)SPRITE_GFX + half * sizeof s_obj_tile_stage[0],
                         sizeof s_obj_tile_stage[half]);
    if (s_bg2_band_bytes)
        dmaCopyWords(3, s_bg2_band_map, (uint8_t *)BG_GFX + kMapM7, s_bg2_band_bytes);
    dmaCopyWords(3, s_oam_stage, OAM, sizeof s_oam_stage);  // word 3 (affine) stays 0
    LineTables *next = &s_tables[s_back];
    if (!s_pal_dirty && s_front && s_front->use_raster_subtract && !next->use_raster_subtract)
        dmaCopyWords(3, s_bg_pal_stage, BG_PALETTE, kRasterPaletteWords * sizeof(uint32_t));
    if (!s_pal_dirty && s_front && s_front->use_fixed_window && !next->use_fixed_window) {
        // Mode 7 can use these palette entries after the constant plane goes away.
        BG_PALETTE[240] = s_bg_pal_stage[240];
        BG_PALETTE[241] = s_bg_pal_stage[241];
    }
    if (s_pal_dirty) {
        s_pal_dirty = false;
        dmaCopyWords(3, s_bg_pal_stage, BG_PALETTE, sizeof s_bg_pal_stage);
        dmaCopyWords(3, s_obj_pal_stage, SPRITE_PALETTE, sizeof s_obj_pal_stage);
        // Extended palettes are only CPU/DMA-visible while the bank is mapped to LCDC.
        vramSetBankF(VRAM_F_LCD);
        dmaCopyWords(3, s_ext_pal_stage, VRAM_F, sizeof s_ext_pal_stage);  // slot 2 = first 8 KB
#if ARDS_VIDEO_MODE0
        if (s_m0_pal_key) {
            // Slot 3's palettes 0-7 (DS BG1), then slot 2's palettes 8-15 (DS BG2).
            for (int p = 0; p < 8; p++)
                for (int c = 0; c < 4; c++) {
                    VRAM_F[(16 + p) * 256 + c] = s_m0_ext_stage[p][c];
                    VRAM_F[(8 + p) * 256 + c] = s_m0_ext_stage[8 + p][c];
                }
        }
#endif
        vramSetBankF(VRAM_F_BG_EXT_PALETTE_SLOT23);
    }
    setBrightness(1, s_brightness);
    REG_BLDCNT = s_bldcnt;
    REG_BLDALPHA = s_bldalpha;
    if (next->use_fixed_window) {
        REG_WIN0H = (uint16_t)next->window_h;
        REG_WIN1H = (uint16_t)(next->window_h >> 16);
        REG_WIN0V = kLines;
        REG_WIN1V = kLines;
        REG_WININ = 0x3f3f;  // all layers and colour math inside either window
        REG_WINOUT = 0x1fu & ~(1u << next->window_bg);
        if (next->window_moves) BG_PALETTE[241] = next->window_color;
    } else if (next->use_layer_window) {
        REG_WIN0V = kLines;
        REG_WININ = next->layer_window_inside;
        REG_WINOUT = next->layer_window_outside;
    }
#if ARDS_VIDEO_M7_WINDOW
    else if (next->use_m7_window) {
        REG_WIN0V = kLines;
        REG_WIN1V = kLines;
        REG_WININ = 0x3f3f;  // every layer, and the brightening, inside either window
        REG_WINOUT = 0x1f;   // every layer and no effect outside
        REG_BLDY = s_bldy;
    }
#endif
    s_front = next;
    s_back ^= 1;
    HblankRestart();
}

// Every vblank: upload a prepared frame if there is one, else just restart the HBlank
// tables. The game loop never waits for vblank unless it is ahead of the display.
static void VblankHandler(void)
{
    extern u32 g_ards_vblanks;
    g_ards_vblanks++;
    if (s_pending) {
        Commit();
        s_pending = false;
        g_ards_video_hw_stats.commits++;
    } else {
#ifdef ARDS_RASTER_COMPOSITE
        if (s_output_front != kTiled) return;
#endif
        HblankRestart();
    }
}

void ArdsVideoHw_Commit(void) {}  // kept for the call site; commits happen in vblank
