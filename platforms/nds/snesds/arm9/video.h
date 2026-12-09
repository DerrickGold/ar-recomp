#pragma once
#include <stddef.h>
#include <stdint.h>
// Build with ARDS_CFLAGS=-DARDS_VIDEO_SW=1 for the M2 software path (video.c);
// the default is the M4 hardware path (video_hw.c).
#ifndef ARDS_VIDEO_SW
#define ARDS_VIDEO_SW 0
#endif

void ArdsVideo_Init(const uint8_t *(*frame)(size_t *pitch), int crop_top);
void ArdsVideo_Present(void);

typedef struct {
    uint32_t frames, tiles_converted, layer_conflicts;
    uint32_t mode_frames[8];
    uint8_t last_bgmode, last_main, last_sub;
    uint32_t commits, maps_converted, unsplit_layers, priority_clamps;
} ArdsVideoHwStats;
extern ArdsVideoHwStats g_ards_video_hw_stats;

void ArdsVideoHw_Init(int crop_top);
// With -DARDS_OBJ_TABLES=2: the first SNES line of each 96-line band shown while the game
// rewrites OAM mid-screen. Both zero (the default) keeps the single crop.
void ArdsVideoHw_SetSplitCrop(int top, int lower);
void ArdsVideoHw_BeginScanout(void);  // before RtlGameDrawPpuFrame: skip pixel work
void ArdsVideoHw_Prepare(void);  // read the SNES PPU, convert into staging + VRAM tiles
void ArdsVideoHw_Commit(void);   // no-op: the vblank IRQ uploads prepared frames
