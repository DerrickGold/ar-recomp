/**
 * @file ppu.h
 * @brief PPU snapshots, widescreen policy, captures, and scanout contracts.
 * @ingroup sr_runner_ppu
 */
#pragma once

#include "snesrecomp/runner/base.h"
#include "snesrecomp/runner/ppu_bg_packet.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @addtogroup sr_runner_ppu
 *  @{
 */

#define SR_PPU_STATE_FORCED_BLANK UINT32_C(0x00000001)
#define SR_PPU_STATE_BG3_PRIORITY UINT32_C(0x00000002)
#define SR_PPU_STATE_INTERLACE UINT32_C(0x00000004)
#define SR_PPU_STATE_OBJ_INTERLACE UINT32_C(0x00000008)
#define SR_PPU_STATE_OVERSCAN UINT32_C(0x00000010)
#define SR_PPU_STATE_PSEUDO_HIRES UINT32_C(0x00000020)
#define SR_PPU_STATE_MODE7_EXT_BG UINT32_C(0x00000040)

#define SR_PPU_RENDERER_AUTHENTIC_SURFACE_BOUND UINT32_C(0x00000001)

#define SR_PPU_MODE7_X_FLIP UINT8_C(0x01)
#define SR_PPU_MODE7_Y_FLIP UINT8_C(0x02)
#define SR_PPU_MODE7_LARGE_FIELD UINT8_C(0x40)
#define SR_PPU_MODE7_CHARACTER_FILL UINT8_C(0x80)

typedef struct SrPpuBackgroundState {
    uint16_t h_scroll;
    uint16_t v_scroll;
    uint16_t tilemap_base_word;
    uint16_t tile_base_word;
    uint8_t tilemap_width_tiles;
    uint8_t tilemap_height_tiles;
    uint8_t tile_size_pixels;
    uint8_t bits_per_pixel;
} SrPpuBackgroundState;

/* Instantaneous live PPU controls at the call or callback phase that produced
 * the snapshot. These values are not a semantic world camera and do not
 * reconstruct the per-scanline register timeline of a completed frame. A
 * zero scroll value is valid when the game or HDMA has not written it yet. */
typedef struct SrPpuStateSnapshot {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint8_t display_control;
    uint8_t object_select;
    uint8_t bg_mode_control;
    uint8_t mosaic_control;
    uint8_t bg_mode;
    uint8_t brightness;
    uint8_t main_screen;
    uint8_t sub_screen;
    uint8_t main_windowed;
    uint8_t sub_windowed;
    uint8_t object_size_select;
    uint8_t reserved8;
    uint16_t margin_left;
    uint16_t margin_right;
    uint16_t margin_top;
    uint16_t margin_bottom;
    uint32_t object_tile_base_1_word;
    uint32_t object_tile_base_2_word;
    SrPpuBackgroundState backgrounds[4];
    /* V2: raw controls retained for diagnostics and game-agnostic render
     * inspection. Derived fields above remain the preferred normal path. */
    uint8_t window_select;
    uint8_t window_logic;
    uint8_t color_math_control;
    uint8_t color_math_designation;
    uint8_t background_tilemap_control[4];
    uint16_t background_tile_base_control;
    uint8_t mode7_select;
    uint8_t reserved8_2;
    int16_t mode7_matrix[8];
    /* Raw BGR555 fixed colour used when CGWSEL selects fixed-colour math. */
    uint16_t fixed_color;
    uint16_t reserved16;
    /* Resolved dimensions for the two OAM size-bit values under OBSEL. */
    uint8_t object_small_size_pixels;
    uint8_t object_large_size_pixels;
    uint16_t reserved16_2;
    /* Host-renderer availability, separate from emulated PPU flags. */
    uint32_t renderer_flags;
    /* Raw window edges and SETINI are primarily useful to diagnostics and
     * custom composition. Prefer the derived flags above for normal paths. */
    uint8_t window1_left;
    uint8_t window1_right;
    uint8_t window2_left;
    uint8_t window2_right;
    uint8_t setini_control;
    uint8_t layer_clamp_mask;
    uint8_t layer_mirror_mask;
    uint8_t layer_repeat_mask;
    uint8_t layer_normal_scroll_mask;
    uint8_t oam_address_low;
    uint8_t oam_address_high;
    uint8_t object_priority_rotation;
    uint8_t reserved8_3;
} SrPpuStateSnapshot;

#define SR_PPU_STATE_SNAPSHOT_V2_SIZE                                    \
    ((uint32_t)(offsetof(SrPpuStateSnapshot, reserved8_3) +                \
                sizeof(((SrPpuStateSnapshot *)0)->reserved8_3)))

#define SR_DMA_CHANNEL_DMA_ACTIVE UINT32_C(0x00000001)
#define SR_DMA_CHANNEL_HDMA_ACTIVE UINT32_C(0x00000002)
#define SR_DMA_CHANNEL_FIXED_A_BUS UINT32_C(0x00000004)
#define SR_DMA_CHANNEL_DECREMENT_A_BUS UINT32_C(0x00000008)
#define SR_DMA_CHANNEL_INDIRECT UINT32_C(0x00000010)
#define SR_DMA_CHANNEL_FROM_B_BUS UINT32_C(0x00000020)
#define SR_DMA_CHANNEL_TRANSFER_PENDING UINT32_C(0x00000040)
#define SR_DMA_CHANNEL_TERMINATED UINT32_C(0x00000080)

typedef struct SrDmaChannelState {
    uint32_t flags;
    uint16_t a_address;
    uint16_t transfer_size;
    uint16_t table_address;
    uint8_t a_bank;
    uint8_t b_address;
    uint8_t indirect_bank;
    uint8_t mode;
    uint8_t repeat_count;
    uint8_t reserved8[3];
} SrDmaChannelState;

typedef struct SrDmaStateSnapshot {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t timer;
    uint32_t channel_count;
    SrDmaChannelState channels[SR_DMA_CHANNEL_COUNT];
} SrDmaStateSnapshot;

#define SR_DMA_STATE_BUSY UINT32_C(0x00000001)

#define SR_DMA_STATE_SNAPSHOT_V2_SIZE                                    \
    ((uint32_t)(offsetof(SrDmaStateSnapshot, channels) +                  \
                sizeof(((SrDmaStateSnapshot *)0)->channels)))

typedef uint32_t SrPpuTransparentFillMode;
enum {
    SR_PPU_TRANSPARENT_FILL_NONE = 0u,
    SR_PPU_TRANSPARENT_FILL_BLACK = 1u,
    SR_PPU_TRANSPARENT_FILL_CGRAM = 2u
};

typedef struct SrPpuOverlayState {
    int16_t x0;
    int16_t x1;
    int16_t y0;
    int16_t y1;
    uint32_t flags;
    uint32_t content_band_mask;
    uint32_t transparent_fill_argb;
    uint8_t transparent_fill_configured;
    uint8_t transparent_fill_mode;
    uint8_t transparent_fill_cgram;
    uint8_t oam_first;
    uint8_t oam_count;
    uint8_t reserved8[3];
} SrPpuOverlayState;

#define SR_PPU_FRAME_HUD_POLICY_CONFIGURED UINT32_C(0x00000001)
#define SR_PPU_FRAME_SCALED_BG1 UINT32_C(0x00000002)

/* Frame-derived runner policy and capture state. HUD fields echo the policy
 * published by the integration; the runner does not infer HUD geometry from
 * pixels, tilemaps, or hardware registers. */
typedef struct SrPpuFrameSnapshot {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint8_t display_control;
    uint8_t bg_mode;
    uint8_t hud_split_height;
    uint8_t hud_left_end;
    uint8_t hud_right_start;
    uint8_t hud_player_row_y;
    uint8_t hud_left_only_y;
    uint8_t margin_budget;
    uint8_t mode7_override_active;
    uint8_t overlay_count;
    uint8_t reserved8[6];
    SrPpuOverlayState overlays[SR_PPU_OVERLAY_SOURCE_COUNT];
} SrPpuFrameSnapshot;

#define SR_PPU_FRAME_SNAPSHOT_V2_SIZE                                    \
    ((uint32_t)(offsetof(SrPpuFrameSnapshot, overlays) +                  \
                sizeof(((SrPpuFrameSnapshot *)0)->overlays)))

typedef uint32_t SrPpuBackgroundFill;
enum {
    SR_PPU_BACKGROUND_FILL_INHERIT = 0u,
    SR_PPU_BACKGROUND_FILL_TRANSPARENT = 1u,
    SR_PPU_BACKGROUND_FILL_LIVE_WORLD = 2u,
    SR_PPU_BACKGROUND_FILL_CLAMP = 3u,
    SR_PPU_BACKGROUND_FILL_MIRROR = 4u,
    /* Repeat the native 256-pixel span into horizontal margins. On a
     * VRAM-backed 32-tile-wide BG, LIVE_WORLD and REPEAT can render identical
     * pixels because their source coordinates differ by one complete tilemap
     * period. Use resolve_ppu_background_coordinate to verify which policy was
     * selected instead of relying on visual inspection alone. */
    SR_PPU_BACKGROUND_FILL_REPEAT = 5u,
    SR_PPU_BACKGROUND_FILL_RAW_WRAP = 6u
};

typedef uint32_t SrPpuBackgroundMotion;
enum {
    SR_PPU_BACKGROUND_MOTION_FILL_RELATIVE = 0u,
    SR_PPU_BACKGROUND_MOTION_NORMAL_SCROLL = 1u
};

#define SR_PPU_BACKGROUND_COORDINATE_MAPPED UINT32_C(0x00000001)
#define SR_PPU_BACKGROUND_COORDINATE_BAND_OVERRIDE UINT32_C(0x00000002)
#define SR_PPU_BACKGROUND_COORDINATE_MOSAIC UINT32_C(0x00000004)

/* Resolves the source coordinates sampled for a displayed BG point after
 * per-layer mosaic, finite-world extents, vertical clipping, and widescreen
 * fill policy. screen_y is zero-based display space; sample_y follows the
 * PPU's one-based BG/Mode-7 fetch convention. An unmapped point is a normal
 * result with the MAPPED flag clear. */
typedef struct SrPpuBackgroundCoordinateRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t layer;
    int32_t screen_x;
    int32_t screen_y;
    uint32_t reserved;
} SrPpuBackgroundCoordinateRequest;

#define SR_PPU_BACKGROUND_COORDINATE_REQUEST_V2_SIZE                     \
    ((uint32_t)(offsetof(SrPpuBackgroundCoordinateRequest, reserved) +    \
                sizeof(((SrPpuBackgroundCoordinateRequest *)0)->reserved)))

typedef struct SrPpuBackgroundCoordinateResult {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    int32_t source_x;
    int32_t sample_y;
    SrPpuBackgroundFill fill;
    SrPpuBackgroundMotion motion;
} SrPpuBackgroundCoordinateResult;

#define SR_PPU_BACKGROUND_COORDINATE_RESULT_V2_SIZE                      \
    ((uint32_t)(offsetof(SrPpuBackgroundCoordinateResult, motion) +       \
                sizeof(((SrPpuBackgroundCoordinateResult *)0)->motion)))

/* Caller-owned raster output. Each pixel is a host-native uint32_t whose
 * numeric value is 0xAARRGGBB; transparent source pixels are zero. The
 * request generation must come from a coherent PPU snapshot or borrow. */
#define SR_PPU_PIXEL_FORMAT_ARGB8888_U32 1u
#define SR_PPU_OBJ_PIXEL_FORMAT_ARGB8888_U32 \
    SR_PPU_PIXEL_FORMAT_ARGB8888_U32

/* A resolved SNES OBJ part in screen coordinates. This is a value type: it
 * contains no runner pointer and may be copied or retained by the caller. */
typedef struct SrPpuObjPart {
    int16_t x;
    int16_t y;
    uint16_t tile_attr;
    uint8_t size;
    uint8_t reserved;
} SrPpuObjPart;

/* Finish separated full-add capture guards after the host has rasterized its
 * extra OBJ parts in OAM order. Resolves only the columns outside the ordinary
 * capture rectangle, using the screen enables/windows, priority mode and math
 * mask retained for each scanline. No game pixels or hardware state change.
 * BG and OBJ priority bands must be split, with matching capture geometry.
 * Call before publishing/uploading the surfaces, on the emulation thread.
 * Ordinary (non-full-add) captures are a no-op. */
typedef struct SrPpuCaptureApronResolveRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    /* Optional: the owned packet from this completed scanout, borrowed for
     * this call only. Late OBJ guard pixels participate in GPU BG ownership. */
    SrPpuBgPacket *background_packet;
} SrPpuCaptureApronResolveRequest;

#define SR_PPU_CAPTURE_APRON_RESOLVE_REQUEST_SIZE \
    ((uint32_t)offsetof(SrPpuCaptureApronResolveRequest, background_packet))
#define SR_PPU_CAPTURE_APRON_RESOLVE_PACKET_SIZE \
    ((uint32_t)sizeof(SrPpuCaptureApronResolveRequest))

typedef struct SrPpuObjRasterRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t first_sprite;
    uint32_t sprite_count;
    uint32_t priority;
    uint32_t pixel_format;
    uint32_t *pixels;
    uint64_t pixel_byte_size;
    uint64_t pitch_bytes;
} SrPpuObjRasterRequest;

#define SR_PPU_OBJ_RASTER_REQUEST_V2_SIZE                                \
    ((uint32_t)(offsetof(SrPpuObjRasterRequest, pitch_bytes) +            \
                sizeof(((SrPpuObjRasterRequest *)0)->pitch_bytes)))

typedef struct SrPpuObjRasterResult {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
    uint32_t width;
    uint32_t height;
} SrPpuObjRasterResult;

#define SR_PPU_OBJ_RASTER_RESULT_V2_SIZE                                 \
    ((uint32_t)(offsetof(SrPpuObjRasterResult, height) +                  \
                sizeof(((SrPpuObjRasterResult *)0)->height)))

/* Resolve an OAM range once into caller-owned fixed-width parts. `priority`
 * filters the selected slots; mismatching slots do not invalidate a mixed-
 * priority range. The result preserves the PPU's live rotation, exact-position,
 * size, and priority rules without exposing concrete storage. Camera-relative
 * offsets belong to scanout and are not applied to these returned values.
 * A successful filter with no matching slots returns OK with `part_count == 0`;
 * UNAVAILABLE is reserved for an unavailable provider or PPU service. The
 * returned parts are ordinary values and may be retained by the caller. */
typedef struct SrPpuObjResolveRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t first_sprite;
    uint32_t sprite_count;
    uint32_t priority;
    uint32_t part_capacity;
    SrPpuObjPart *parts;
} SrPpuObjResolveRequest;

#define SR_PPU_OBJ_RESOLVE_REQUEST_V2_SIZE                               \
    ((uint32_t)(offsetof(SrPpuObjResolveRequest, parts) +                 \
                sizeof(((SrPpuObjResolveRequest *)0)->parts)))

typedef struct SrPpuObjResolveResult {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t part_count;
    uint32_t reserved;
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
} SrPpuObjResolveResult;

#define SR_PPU_OBJ_RESOLVE_RESULT_V2_SIZE                                \
    ((uint32_t)(offsetof(SrPpuObjResolveResult, y1) +                     \
                sizeof(((SrPpuObjResolveResult *)0)->y1)))

/* Rasterize caller-owned resolved or synthetic parts into caller-owned
 * storage. The explicit bounds are also the crop rectangle, allowing a
 * consumer to pack or band a composition without an intermediate image copy. */
typedef struct SrPpuObjPartsRasterRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    const SrPpuObjPart *parts;
    uint64_t part_count;
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
    uint32_t pixel_format;
    uint32_t reserved;
    uint32_t *pixels;
    uint64_t pixel_byte_size;
    uint64_t pitch_bytes;
} SrPpuObjPartsRasterRequest;

#define SR_PPU_OBJ_PARTS_RASTER_REQUEST_V2_SIZE                          \
    ((uint32_t)(offsetof(SrPpuObjPartsRasterRequest, pitch_bytes) +       \
                sizeof(((SrPpuObjPartsRasterRequest *)0)->pitch_bytes)))

/* Read-only views of the output surfaces currently bound to the PPU. The
 * storage remains host-owned. A snapshot is valid only until the next runner
 * lifetime invalidation or successful PPU surface rebind; callers can test
 * both conditions with ppu_surface_snapshot_is_valid. */
#define SR_PPU_SURFACE_BOUND UINT32_C(0x00000001)
#define SR_PPU_SURFACE_HAS_CONTENT UINT32_C(0x00000002)

typedef struct SrPpuSurfaceView {
    uint32_t flags;
    uint32_t pixel_format;
    const uint8_t *data;
    uint64_t byte_size;
    uint64_t pitch_bytes;
    uint32_t width_pixels;
    uint32_t height_pixels;
    int32_t origin_x;
    int32_t origin_y;
    uint32_t scale;
    uint32_t reserved;
} SrPpuSurfaceView;

typedef struct SrPpuSurfaceSnapshot {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint64_t binding_generation;
    uint32_t overlay_count;
    uint32_t band_count;
    SrPpuSurfaceView main;
    SrPpuSurfaceView authentic;
    SrPpuSurfaceView
        overlays[SR_PPU_OVERLAY_SOURCE_COUNT][SR_PPU_SURFACE_BAND_COUNT];
    SrPpuSurfaceView mode7;
} SrPpuSurfaceSnapshot;

#define SR_PPU_SURFACE_SNAPSHOT_V2_SIZE                                  \
    ((uint32_t)(offsetof(SrPpuSurfaceSnapshot, mode7) +                    \
                sizeof(((SrPpuSurfaceSnapshot *)0)->mode7)))

/* Synchronous host-owned output bindings. The caller retains ownership of
 * every supplied buffer and must keep it alive until it is unbound or the
 * runner is destroyed. byte_size and height_pixels describe capacity rather
 * than current PPU content; the runner validates them before retaining a
 * pointer. Binding a null pointer unbinds that surface and requires all
 * capacity fields to be zero. Priority bands inherit the base overlay pitch,
 * so their request pitch must match the already-bound base surface. */
typedef uint32_t SrPpuOutputKind;
enum {
    SR_PPU_OUTPUT_MAIN = 0u,
    SR_PPU_OUTPUT_AUTHENTIC = 1u,
    SR_PPU_OUTPUT_OVERLAY = 2u,
    SR_PPU_OUTPUT_OVERLAY_PRIORITY = 3u,
    SR_PPU_OUTPUT_MODE7 = 4u,
    /* Clears all ordinary BG/OBJ sources, priority bands, and captures.
     * The separately bound Mode-7 surface remains available. */
    SR_PPU_OUTPUT_CLEAR_OVERLAY_SOURCES = 5u,
    /* Optional, synchronous SrPpuMode7Packet storage. Initialize metadata
     * before binding, set pitch and height to zero, and give its allocation
     * size in pixel_byte_size. */
    SR_PPU_OUTPUT_MODE7_PACKET = 6u
};

#define SR_PPU_OUTPUT_REFERENCE_PIXEL_RENDERER UINT32_C(0x00000001)

typedef struct SrPpuOutputBindingRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    SrPpuOutputKind kind;
    uint32_t source;
    uint32_t band;
    uint32_t scale;
    uint8_t *pixels;
    uint64_t pixel_byte_size;
    uint64_t pitch_bytes;
    uint32_t height_pixels;
    uint32_t reserved;
} SrPpuOutputBindingRequest;

#define SR_PPU_OUTPUT_BINDING_REQUEST_V2_SIZE                            \
    ((uint32_t)(offsetof(SrPpuOutputBindingRequest, reserved) +           \
                sizeof(((SrPpuOutputBindingRequest *)0)->reserved)))

typedef uint32_t SrPpuHorizontalMarginMode;
enum {
    /* Make the configured budget immediately rasterizable on both sides. Use
     * this when ordinary PPU scanout should draw into horizontal margins. */
    SR_PPU_HORIZONTAL_MARGIN_AVAILABLE = 0u,
    /* Reserve a wide output allocation while keeping live rasterization at the
     * native 256-pixel width in its centre. A wide bound surface will therefore
     * still show a centred 256-pixel image until later policy makes side pixels
     * available; this is intentional, not missing background streaming. */
    SR_PPU_HORIZONTAL_MARGIN_CENTERED = 1u
};

typedef struct SrPpuHorizontalMarginRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    SrPpuHorizontalMarginMode mode;
    uint32_t budget_pixels;
    uint32_t reserved[2];
} SrPpuHorizontalMarginRequest;

#define SR_PPU_HORIZONTAL_MARGIN_REQUEST_V2_SIZE                         \
    ((uint32_t)(offsetof(SrPpuHorizontalMarginRequest, reserved) +        \
                sizeof(((SrPpuHorizontalMarginRequest *)0)->reserved)))

/* Declarative, frame-scoped presentation policy. Applying a policy replaces
 * horizontal/vertical margin geometry, layer fill modes, row-band overrides,
 * vertical clipping, and HUD split state as one validated transaction. It
 * normally starts a new background-policy frame: retained virtual tilemaps
 * and layer extents are cleared and may be republished afterward. FINALIZE is
 * the optional second phase for policy that depends on publication success;
 * it preserves those resources. The runner retains no request or band
 * pointer. Later bands win when ordered ranges overlap, matching normal
 * raster-policy composition. Per-frame geometry does not change host surface
 * bindings. A policy is rejected atomically if its complete reserved width or
 * rendered height exceeds a bound main/authentic surface's retained capacity.
 * Geometry changes expire borrowed surface snapshots. */
#define SR_PPU_FRAME_POLICY_PAD_CAPTURED_TO_BUDGET UINT32_C(0x00000001)
/* Finalize a policy after frame-scoped virtual providers have been published.
 * The budget must match the active begin transaction. Finalize preserves
 * provider bindings and layer extents while replacing exact margins, fill
 * modes, row bands, vertical clipping, and HUD state. */
#define SR_PPU_FRAME_POLICY_FINALIZE UINT32_C(0x00000002)
/* Optional native BG1 processing into a 4x SR_PPU_OUTPUT_MODE7 surface.
 * An explicit canvas override takes precedence. Main and authentic output
 * remain untouched. Mode 7 uses affine supersampling, Mode 1 uses Scale2x. */
#define SR_PPU_FRAME_POLICY_HD_MODE7 UINT32_C(0x00000004)
#define SR_PPU_FRAME_POLICY_SCALE2X_BG1 UINT32_C(0x00000008)
#define SR_PPU_FRAME_POLICY_LAYER_MASK UINT32_C(0x0000000f)
#define SR_PPU_FRAME_POLICY_BAND_MAX 32u

typedef struct SrPpuFramePolicyBand {
    uint32_t layer;
    uint32_t y0;
    uint32_t y1;
    SrPpuBackgroundFill fill;
    SrPpuBackgroundMotion motion;
} SrPpuFramePolicyBand;

typedef struct SrPpuFramePolicy {
    uint32_t struct_size;
    uint32_t flags;
    SrPpuHorizontalMarginMode horizontal_mode;
    uint32_t margin_budget_pixels;
    uint32_t margin_left_pixels;
    uint32_t margin_right_pixels;
    /* Exact rasterized rows, not a reservation budget. Nonzero values cause
     * run_ppu_scanout to render signed rows above and below the native viewport
     * with the live PPU state at those points in scanout. Ordinary VRAM-backed
     * layers need no additional publication; forced blank, zero brightness,
     * layer masks, finite extents, and optional virtual providers still apply. */
    uint32_t margin_top_pixels;
    uint32_t margin_bottom_pixels;
    uint32_t layer_clamp_mask;
    uint32_t layer_mirror_mask;
    uint32_t layer_repeat_mask;
    uint32_t layer_normal_scroll_mask;
    /* Per-layer limits for the exact extra rows above and below the native
     * viewport. They do not crop native rows or horizontal side margins. */
    uint32_t vertical_clip_layer_mask;
    uint32_t vertical_clip_top_rows[4];
    uint32_t vertical_clip_bottom_rows[4];
    uint32_t hud_split_height;
    uint32_t hud_left_end_x;
    uint32_t hud_right_start_x;
    uint32_t hud_player_row_y;
    uint32_t hud_left_only_y;
    const SrPpuFramePolicyBand *bands;
    uint32_t band_count;
    uint32_t reserved;
} SrPpuFramePolicy;

#define SR_PPU_FRAME_POLICY_V2_SIZE                                     \
    ((uint32_t)(offsetof(SrPpuFramePolicy, reserved) +                   \
                sizeof(((SrPpuFramePolicy *)0)->reserved)))

typedef struct SrPpuFramePolicyRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    SrPpuFramePolicy policy;
} SrPpuFramePolicyRequest;

#define SR_PPU_FRAME_POLICY_REQUEST_V2_SIZE                             \
    ((uint32_t)(offsetof(SrPpuFramePolicyRequest, policy) +              \
                sizeof(((SrPpuFramePolicyRequest *)0)->policy)))

/* Atomic, synchronous claims for frame-scoped enhancement capture. Claims
 * return SR_RESULT_BUSY when an earlier game/host policy already owns the
 * source for this frame. They run on the emulation thread and retain no
 * overlay-request pointer. A successful Mode-7 claim borrows pixels until
 * captures are cleared; callers must keep that image alive for the frame. */
typedef struct SrPpuOverlayCaptureRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t source;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    uint32_t reserved[2];
} SrPpuOverlayCaptureRequest;

#define SR_PPU_OVERLAY_CAPTURE_REQUEST_V2_SIZE                           \
    ((uint32_t)(offsetof(SrPpuOverlayCaptureRequest, reserved) +          \
                sizeof(((SrPpuOverlayCaptureRequest *)0)->reserved)))

/* Exact capture-policy value. Unlike SrPpuOverlayState this excludes derived
 * content and resolved-colour fields, so it can be compared and restored
 * without depending on pixels produced during scanout. */
typedef struct SrPpuOverlayCaptureState {
    int16_t x0;
    int16_t x1;
    int16_t y0;
    int16_t y1;
    uint32_t flags;
    uint8_t transparent_fill_configured;
    uint8_t transparent_fill_mode;
    uint8_t transparent_fill_cgram;
    uint8_t oam_first;
    uint8_t oam_count;
    uint8_t reserved8[3];
} SrPpuOverlayCaptureState;

/* Atomically replaces any selected capture policies only if every selected
 * source still exactly matches the caller's expected value. No source is
 * changed when a comparison or validation fails. This is intended for a
 * frame-scoped enhancement which temporarily supersedes a known producer and
 * restores it after scanout. */
typedef struct SrPpuOverlayCaptureExchangeRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t source_mask;
    uint32_t reserved;
    SrPpuOverlayCaptureState expected[SR_PPU_OVERLAY_SOURCE_COUNT];
    SrPpuOverlayCaptureState replacement[SR_PPU_OVERLAY_SOURCE_COUNT];
} SrPpuOverlayCaptureExchangeRequest;

#define SR_PPU_OVERLAY_CAPTURE_EXCHANGE_REQUEST_V2_SIZE                  \
    ((uint32_t)(offsetof(SrPpuOverlayCaptureExchangeRequest, replacement) + \
                sizeof(((SrPpuOverlayCaptureExchangeRequest *)0)          \
                           ->replacement)))

/* Mutable access to a host-owned output surface. The runner never transfers
 * ownership. Writes must stay within byte_size. The runner's binding/view
 * guarantee ends when the callback returns; the host buffer's owner may keep
 * using its own storage afterward and is responsible for its lifetime. */
typedef struct SrPpuWritableSurfaceView {
    uint32_t flags;
    uint32_t pixel_format;
    uint8_t *data;
    uint64_t byte_size;
    uint64_t pitch_bytes;
    uint32_t width_pixels;
    uint32_t height_pixels;
    int32_t origin_x;
    int32_t origin_y;
    uint32_t scale;
    uint32_t reserved;
} SrPpuWritableSurfaceView;

/* One coherent callback-lifetime view for frame-critical enhancement policy.
 * It deliberately exposes values and bounded borrows rather than a concrete
 * PPU layout. Nested synchronous PPU services may use lifetime_generation.
 * Borrowed emulated-memory pointers may not be retained after the callback.
 * A writable surface pointer may be retained only by the owner of that host
 * buffer; it carries no runner validity or ownership after return. */
typedef struct SrPpuFrameTransactionContext {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    SrPpuStateSnapshot state;
    SrPpuFrameSnapshot frame;
    SrBorrowedU16Span vram;
    SrBorrowedU16Span cgram;
    SrBorrowedU16Span oam;
    SrBorrowedSpan high_oam;
    SrPpuWritableSurfaceView main;
    SrPpuWritableSurfaceView authentic;
    SrPpuWritableSurfaceView
        overlays[SR_PPU_OVERLAY_SOURCE_COUNT];
} SrPpuFrameTransactionContext;

#define SR_PPU_FRAME_TRANSACTION_CONTEXT_V2_SIZE                         \
    ((uint32_t)(offsetof(SrPpuFrameTransactionContext, overlays) +        \
                sizeof(((SrPpuFrameTransactionContext *)0)->overlays)))

typedef SrResult (*SrPpuFrameTransactionCallback)(
    void *user_data, SrRunnerHandle *runner,
    const SrPpuFrameTransactionContext *context);

typedef struct SrPpuFrameTransactionRequest {
    uint32_t struct_size;
    uint32_t flags;
    SrPpuFrameTransactionCallback callback;
    void *user_data;
} SrPpuFrameTransactionRequest;

#define SR_PPU_FRAME_TRANSACTION_REQUEST_V2_SIZE                         \
    ((uint32_t)(offsetof(SrPpuFrameTransactionRequest, user_data) +       \
                sizeof(((SrPpuFrameTransactionRequest *)0)->user_data)))

/* Clears runner-derived enhancement capture policy at the beginning of a
 * frame without disturbing persistent output bindings. This resets overlay
 * rectangles, OBJ relocation/range capture, and the active Mode-7 override.
 * Game-authored OBJ position metadata has an independent lifetime contract. */
typedef struct SrPpuFrameResetRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
} SrPpuFrameResetRequest;

#define SR_PPU_FRAME_RESET_REQUEST_V2_SIZE                              \
    ((uint32_t)(offsetof(SrPpuFrameResetRequest, lifetime_generation) +   \
                sizeof(((SrPpuFrameResetRequest *)0)->lifetime_generation)))

/* Optional OBJ capture facets. RANGE asks the live sprite evaluator to copy a
 * selected OAM range into a caller-owned surface during scanout. RELOCATED
 * excludes a selected subset from a full-add OBJ plane after it has been
 * moved to an independent presentation layer. A zero count clears that facet.
 * The range surface remains caller-owned and must stay alive through scanout. */
#define SR_PPU_OBJ_CAPTURE_RANGE UINT32_C(0x00000001)
/* With RANGE, transfer the selected slots inside the capture rectangle to the
 * independent surface. Enhanced main/sub composition and scene OBJ exports
 * exclude those pixels and resolve their underlay during the same scanout.
 * Authentic output and WINNERS remain native. Clearing/replacing RANGE clears
 * the transfer too. Scene overlay policies cannot overwrite this ownership. */
#define SR_PPU_OBJ_CAPTURE_HANDOFF UINT32_C(0x00000010)
/* Independent surface containing only full-OAM winners belonging to the
 * requested range. Uses range_* fields; cannot combine with RANGE in one
 * request. Neither capture changes native OBJ composition. */
#define SR_PPU_OBJ_CAPTURE_WINNERS UINT32_C(0x00000004)
#define SR_PPU_OBJ_CAPTURE_RELOCATED UINT32_C(0x00000002)

/* Presentation-only per-OAM-owner transform. Multiply spans 0..1024 (0..4x),
 * with 256 as identity; addition is
 * an 8-bit channel amount, scaled by the current display brightness. */
#define SR_PPU_OBJ_CAPTURE_COLOR_TRANSFORMS UINT32_C(0x00000008)
#define SR_PPU_OBJ_COLOR_MULTIPLY_MAX UINT16_C(1024)
typedef struct SrPpuObjColorTransform { uint16_t multiply[3], add[3]; } SrPpuObjColorTransform;
/* Optional presentation attributes copied from the exact winning OAM owner.
 * ARGB words are opaque application data, not palette colors. Four companion
 * surfaces follow the ordinary OBJ capture rectangle, pitch and priority
 * routing. They do not alter authentic pixels. Buffers must remain alive until
 * frame reset/reconfiguration; the 128 owner values are copied immediately. */
#define SR_PPU_OBJ_CAPTURE_ATTRIBUTES UINT32_C(0x00000020)
typedef struct SrPpuObjAttributeCapture {
    uint32_t values[128];
    uint8_t *pixels[4];
    uint64_t pixel_byte_size[4];
} SrPpuObjAttributeCapture;
typedef struct SrPpuObjCaptureRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t range_first;
    uint32_t range_count;
    int32_t range_x;
    int32_t range_y;
    uint32_t range_width;
    uint32_t range_height;
    uint8_t *range_pixels;
    uint64_t range_pixel_byte_size;
    uint64_t range_pitch_bytes;
    uint32_t relocated_first;
    uint32_t relocated_count;
    uint32_t reserved[2];
    /* Optional v3 facet: copied synchronously. count=0 clears it. */
    const SrPpuObjColorTransform *color_transforms;
    uint32_t color_transform_count;
    uint32_t color_reserved;
    /* Optional v4 facet. NULL clears the attribute export. */
    const SrPpuObjAttributeCapture *attributes;
} SrPpuObjCaptureRequest;

#define SR_PPU_OBJ_CAPTURE_REQUEST_V2_SIZE                              \
    ((uint32_t)(offsetof(SrPpuObjCaptureRequest, reserved) +             \
                sizeof(((SrPpuObjCaptureRequest *)0)->reserved)))

#define SR_PPU_OBJ_CAPTURE_REQUEST_V3_SIZE \
    ((uint32_t)(offsetof(SrPpuObjCaptureRequest, color_reserved) + sizeof(uint32_t)))
#define SR_PPU_OBJ_CAPTURE_REQUEST_V4_SIZE ((uint32_t)sizeof(SrPpuObjCaptureRequest))

/* One sparse, host-native VRAM word replacement. Transactions compare every
 * expected value before applying any replacement, so a game-side producer
 * cannot be partially overwritten. Word addresses use the SNES VRAM word
 * convention (0..$7fff), not byte addresses. */
typedef struct SrPpuVramWordPatch {
    uint16_t word_address;
    uint16_t expected;
    uint16_t replacement;
    uint16_t reserved;
} SrPpuVramWordPatch;

#define SR_PPU_VRAM_PATCH_MAX_WORDS 4096u
/* Promise that word_address values are strictly increasing. The runner still
 * validates the order, but can prove uniqueness without scratch initialization. */
#define SR_PPU_VRAM_PATCH_ADDRESSES_SORTED UINT32_C(0x00000001)

typedef struct SrPpuVramPatchRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    const SrPpuVramWordPatch *patches;
    uint32_t patch_count;
    uint32_t reserved;
} SrPpuVramPatchRequest;

#define SR_PPU_VRAM_PATCH_REQUEST_V2_SIZE                               \
    ((uint32_t)(offsetof(SrPpuVramPatchRequest, reserved) +               \
                sizeof(((SrPpuVramPatchRequest *)0)->reserved)))

/* Exact screen coordinates supplement the lossy 9-bit/8-bit OAM encoding for
 * renderers that expose pixels beyond the native viewport. Updates are
 * synchronous derived-renderer metadata: they do not mutate emulated memory
 * or advance the runner lifetime generation. Each request is validated in
 * full before any clear or update is applied. */
#define SR_PPU_OBJ_POSITION_CAMERA_RELATIVE UINT8_C(0x01)

typedef struct SrPpuObjPositionUpdate {
    int16_t x;
    int16_t y;
    uint8_t slot;
    uint8_t flags;
    uint16_t reserved;
} SrPpuObjPositionUpdate;

#define SR_PPU_OBJ_POSITION_UPDATE_MAX 128u
#define SR_PPU_OBJ_METADATA_CLEAR_POSITIONS UINT32_C(0x00000001)
#define SR_PPU_OBJ_METADATA_CLEAR_CAMERA_RELATIVE UINT32_C(0x00000002)

typedef struct SrPpuObjMetadataRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    const SrPpuObjPositionUpdate *updates;
    uint32_t update_count;
    uint32_t reserved;
} SrPpuObjMetadataRequest;

#define SR_PPU_OBJ_METADATA_REQUEST_V2_SIZE                              \
    ((uint32_t)(offsetof(SrPpuObjMetadataRequest, reserved) +             \
                sizeof(((SrPpuObjMetadataRequest *)0)->reserved)))

/* Frame-scoped background limits. DEFAULT replaces a layer's four default
 * extents and seeds every visible row's horizontal values. HORIZONTAL_BAND
 * replaces only [y0,y1) for that layer. The runner validates the complete
 * ordered update list before applying any entry. */
#define SR_PPU_LAYER_EXTENT_AVAILABLE UINT32_C(0x0000ffff)

typedef uint32_t SrPpuLayerExtentKind;
enum {
    SR_PPU_LAYER_EXTENT_DEFAULT = 1u,
    SR_PPU_LAYER_EXTENT_HORIZONTAL_BAND = 2u
};

typedef struct SrPpuLayerExtentUpdate {
    SrPpuLayerExtentKind kind;
    uint32_t layer;
    uint32_t y0;
    uint32_t y1;
    uint32_t left;
    uint32_t right;
    uint32_t top;
    uint32_t bottom;
} SrPpuLayerExtentUpdate;

#define SR_PPU_LAYER_EXTENT_UPDATE_MAX 32u

typedef struct SrPpuLayerExtentRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    const SrPpuLayerExtentUpdate *updates;
    uint32_t update_count;
    uint32_t reserved;
} SrPpuLayerExtentRequest;

#define SR_PPU_LAYER_EXTENT_REQUEST_V2_SIZE                              \
    ((uint32_t)(offsetof(SrPpuLayerExtentRequest, reserved) +             \
                sizeof(((SrPpuLayerExtentRequest *)0)->reserved)))

/* Scalar provider result. Existing boolean providers remain compatible:
 * zero is an intentional transparent gap and one supplies *entry. Authentic
 * fallback samples the resident VRAM tilemap for the same displayed point;
 * it is distinct from a transparent finite-world boundary. Other values are
 * reserved and currently fail closed as transparent. */
typedef uint32_t SrPpuVirtualTileLookupResult;
enum {
    SR_PPU_VIRTUAL_TILE_TRANSPARENT = 0u,
    SR_PPU_VIRTUAL_TILE_FOUND = 1u,
    SR_PPU_VIRTUAL_TILE_FALLBACK_AUTHENTIC = 2u
};

/* Finite-world tile providers are retained until the next replacement,
 * runner reset, or lifetime invalidation. Scalar lookup is the mandatory
 * correctness path. Span and priority-band lookup are optional fast paths.
 * Span output pointers remain valid only until the provider's next span call.
 * A nonzero span with a null entries pointer is an intentional transparent
 * gap. Return zero at a mixed-coverage boundary to request scalar lookup,
 * including when that coordinate needs authentic fallback. */
typedef SrPpuVirtualTileLookupResult (*SrPpuVirtualTileLookup)(
    void *user_data, int32_t tile_x, int32_t tile_y, uint16_t *entry);
typedef uint32_t (*SrPpuVirtualTileSpanLookup)(
    void *user_data, int32_t tile_x, int32_t tile_y, int32_t tile_step,
    uint32_t capacity, const uint16_t **entries, int64_t *word_stride);
typedef uint32_t (*SrPpuVirtualTileBandLookup)(
    void *user_data, int32_t tile_x, int32_t tile_y, uint16_t entry,
    uint8_t *band);

/* Consult the provider inside the native viewport as well as synthetic
 * margins. Without this flag the resident VRAM path retains authentic pixels. */
#define SR_PPU_VIRTUAL_TILEMAP_INCLUDE_AUTHENTIC UINT32_C(0x00000001)

typedef struct SrPpuVirtualTilemapBinding {
    SrPpuVirtualTileLookup lookup;
    SrPpuVirtualTileSpanLookup lookup_span;
    SrPpuVirtualTileBandLookup band_lookup;
    void *user_data;
    int32_t camera_x;
    int32_t camera_y;
    uint32_t hscroll_anchor;
    uint32_t vscroll_anchor;
    uint32_t flags;
    uint32_t reserved;
} SrPpuVirtualTilemapBinding;

typedef struct SrPpuVirtualTilemapRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t layer_mask;
    uint32_t reserved;
    SrPpuVirtualTilemapBinding bindings[2];
} SrPpuVirtualTilemapRequest;

#define SR_PPU_VIRTUAL_TILEMAP_REQUEST_V2_SIZE                           \
    ((uint32_t)(offsetof(SrPpuVirtualTilemapRequest, bindings) +          \
                sizeof(((SrPpuVirtualTilemapRequest *)0)->bindings)))

/* Presentation-only 8x8 edits. Coordinates use the corresponding virtual
 * tilemap's camera and live raster scroll. A zero lookup result keeps the
 * ordinary tile. REPLACE supplies a tile (or BLANK) at its actual world
 * position, taking precedence over mirror/repeat/clamp edge filling;
 * unpainted positions retain their configured fallback. Otherwise only black
 * mask bits change. Transparent bits suppress artwork in all captured bands,
 * including replacement/black pixels. Masks are in displayed tile coordinates, MSB at left,
 * before character flips. Bands are 0=far, 1=ordinary, 2=high.
 * Callbacks and context are borrowed until replacement or frame reset. */
#define SR_PPU_CAPTURE_TILE_REPLACE UINT32_C(1)
#define SR_PPU_CAPTURE_TILE_BLANK UINT32_C(2)
/* With REPLACE, resample existing artwork/bands after edge mapping and native
 * extent clipping. Unlike an explicit scenery stamp this cannot extend the
 * visible source. Requires SR_RUNNER_CAP_PPU_CAPTURE_TILE_POLICY. */
#define SR_PPU_CAPTURE_TILE_FOLLOW_POLICY UINT32_C(4)
/* With REPLACE, use the supplied 4bpp character instead of live VRAM. Only
 * capture artwork changes; authentic output, VRAM and gameplay are untouched.
 * Requires SR_RUNNER_CAP_PPU_CAPTURE_CHARACTER. */
#define SR_PPU_CAPTURE_TILE_CHARACTER UINT32_C(8)
typedef struct SrPpuCaptureTile {
    uint16_t entry;
    uint8_t band;
    uint8_t flags;
    uint8_t black_rows[8];
    /* Requires SR_RUNNER_CAP_PPU_CAPTURE_TRANSPARENCY before a callback may
     * write this extension. Older callbacks retain the original black edits. */
    uint8_t transparent_rows[8];
    /* Native SNES 4bpp bytes, before entry H/V flips. Callbacks may write this
     * extension only after checking SR_RUNNER_CAP_PPU_CAPTURE_CHARACTER.
     * It is copied with the tile, including by the stable per-frame cache. */
    uint8_t character[32];
} SrPpuCaptureTile;
#define SR_PPU_CAPTURE_TILE_MASKS_SIZE ((uint32_t)offsetof(SrPpuCaptureTile, character))
typedef uint32_t (*SrPpuCaptureTileLookup)(
    void *user_data, int32_t tile_x, int32_t tile_y, SrPpuCaptureTile *tile);
typedef struct SrPpuCaptureTileBinding {
    SrPpuCaptureTileLookup lookup;
    void *user_data;
    /* Continue verified virtual terrain outside the overlay rectangle.
     * Storage must include this many guard pixels on each side. */
    uint32_t apron;
    uint32_t reserved;
} SrPpuCaptureTileBinding;
typedef struct SrPpuCaptureTileRequest {
    uint32_t struct_size;
    uint32_t layer_mask;
    uint64_t lifetime_generation;
    SrPpuCaptureTileBinding bindings[2];
    /* Optional V2 contract, gated by SR_RUNNER_CAP_PPU_CAPTURE_TILE_CACHE.
     * For selected layers, lookup results (including misses) depend only on
     * tile coordinates until the next scanout frame or binding replacement.
     * Replacing this request invalidates cached results, even with identical
     * callbacks. Zero preserves live per-line lookup. VRAM, palettes, scrolling
     * and the virtual terrain provider remain live regardless of this mask. */
    uint32_t stable_layer_mask;
} SrPpuCaptureTileRequest;
#define SR_PPU_CAPTURE_TILE_REQUEST_SIZE                                 \
    ((uint32_t)(offsetof(SrPpuCaptureTileRequest, bindings) +             \
                sizeof(((SrPpuCaptureTileRequest *)0)->bindings)))
#define SR_PPU_CAPTURE_TILE_REQUEST_V2_SIZE                              \
    ((uint32_t)(offsetof(SrPpuCaptureTileRequest, stable_layer_mask) +     \
                sizeof(((SrPpuCaptureTileRequest *)0)->stable_layer_mask)))

#define SR_PPU_AUTHENTIC_CAMERA_CLEAR UINT32_C(0x00000001)
#define SR_PPU_AUTHENTIC_CAMERA_BG1 UINT32_C(0x00000001)
#define SR_PPU_AUTHENTIC_CAMERA_BG2 UINT32_C(0x00000002)
#define SR_PPU_AUTHENTIC_CAMERA_ALL                                     \
    (SR_PPU_AUTHENTIC_CAMERA_BG1 | SR_PPU_AUTHENTIC_CAMERA_BG2)

/* Selected horizontal-scroll arrays are copied synchronously. A clear-only
 * request has layer_mask zero and null arrays. */
typedef struct SrPpuAuthenticCameraRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t layer_mask;
    uint32_t row_count;
    const uint16_t *bg1_hscroll;
    const uint16_t *bg2_hscroll;
    int32_t object_offset_x;
    uint32_t reserved;
} SrPpuAuthenticCameraRequest;

#define SR_PPU_AUTHENTIC_CAMERA_REQUEST_V2_SIZE                          \
    ((uint32_t)(offsetof(SrPpuAuthenticCameraRequest, reserved) +         \
                sizeof(((SrPpuAuthenticCameraRequest *)0)->reserved)))

/* Synchronous native scanout. The runner owns PPU line execution, HDMA
 * advancement, margin hold-first/hold-last rendering, and vertical IRQ
 * scheduling. HDMA starts from the runner-owned $420C state; a request may
 * suppress channels for enhancement policy, but it cannot arm one. The
 * zero-initialized request therefore preserves normal hardware behavior.
 * Scanout consumes the live PPU/DMA state present when it is called; it does
 * not decide which body or NMI phase prepared that state. irq_callback is
 * required and owns only the recompiled CPU's IRQ handler.
 * Optional line callbacks are for diagnostics and receive callback-lifetime,
 * zero-copy surface views; normal frames should leave them null. */
#define SR_PPU_SCANOUT_LINE_BEFORE UINT32_C(0x00000001)
#define SR_PPU_SCANOUT_LINE_AFTER_HDMA UINT32_C(0x00000002)
#define SR_PPU_SCANOUT_HDMA_ACTIVE UINT32_C(0x00000001)
#define SR_PPU_SCANOUT_HDMA_INDIRECT UINT32_C(0x00000002)
/** Capture the completed logical main canvas into the scanout result. */
#define SR_PPU_SCANOUT_CAPTURE_PRESENTATION_DIGEST UINT32_C(0x00000001)
/* Optional full-frame ownership of OBJ color/attribute outputs. The runner
 * may clear their upcoming rows together before rendering the first row.
 * These buffers must not alias other outputs, and callbacks must not inspect
 * or write them during scanout. Completed pixels are identical to row clears.
 * Requires SR_RUNNER_CAP_PPU_BULK_OBJ_CLEAR; zero preserves per-line clearing. */
#define SR_PPU_SCANOUT_BULK_OBJ_CLEAR UINT32_C(0x00000002)
#define SR_PPU_PRESENTATION_SHA256_SIZE 32u
#define SR_PPU_PRESENTATION_SCHEMA_VERSION 1u

typedef uint32_t SrPpuPresentationPixelFormat;
enum {
    /** Canonical byte stream is one little-endian 0x00RRGGBB word per pixel. */
    SR_PPU_PRESENTATION_PIXEL_XRGB8888_LE = 1u
};

typedef struct SrPpuScanoutHdmaState {
    uint32_t flags;
    uint8_t repeat_count;
    uint8_t mode;
    uint8_t b_address;
    uint8_t indirect_bank;
} SrPpuScanoutHdmaState;

typedef struct SrPpuScanoutLineContext {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    uint32_t line;
    uint32_t channel_count;
    SrPpuStateSnapshot state;
    SrPpuSurfaceView main_surface;
    SrPpuSurfaceView authentic_surface;
    SrPpuScanoutHdmaState channels[SR_DMA_CHANNEL_COUNT];
} SrPpuScanoutLineContext;

#define SR_PPU_SCANOUT_LINE_CONTEXT_V2_SIZE                              \
    ((uint32_t)(offsetof(SrPpuScanoutLineContext, channels) +             \
                sizeof(((SrPpuScanoutLineContext *)0)->channels)))

typedef void (*SrPpuScanoutLineCallback)(
    void *user_data, const SrPpuScanoutLineContext *context);
typedef void (*SrPpuScanoutIrqCallback)(void *user_data, uint32_t line);

/** Optional finite native BG source beyond the primary vertical capture.
 * At most two nonoverlapping strips, each no larger than 640x64. A strip is
 * wholly above or below the primary margin rectangle and extends it by at
 * most 64 rows. It observes the held first/last scanout state, without extra
 * line callbacks, HDMA, IRQs or native output rows. Pixels include all native
 * BG priority bands and presentation-only capture edits, merged high/low/far.
 * Main/authentic surfaces and the primary BG packet remain unchanged.
 * Caller-owned outputs must not alias any bound output or each other. */
typedef struct SrPpuBackgroundGuardRequest {
    uint32_t struct_size;
    uint32_t layer;
    int32_t screen_x0, screen_y0;
    uint32_t width, height;
    int32_t source_x0, source_y0;
    uint32_t source_width, source_height;
    void *pixels;
    uint64_t pitch_bytes, pixel_byte_size;
} SrPpuBackgroundGuardRequest;

/** Optional independent native lanes for one existing guard request.
 * These are capture sources, not resolved 3D planes: Low, High, Far. They
 * preserve real overlapping capture edits before the legacy union reduction.
 * All three outputs are required and must be disjoint from the union output,
 * every other guard output and every bound scanout surface. When supplied,
 * the request's union pixels may be NULL (with zero pitch/capacity). */
typedef struct SrPpuBackgroundGuardBandOutput {
    void *pixels;
    uint64_t pitch_bytes, pixel_byte_size;
} SrPpuBackgroundGuardBandOutput;

typedef struct SrPpuBackgroundGuardBands {
    uint32_t struct_size;
    uint32_t flags;
    SrPpuBackgroundGuardBandOutput bands[3];
} SrPpuBackgroundGuardBands;

/* Geometry consumers may require the held boundary scroll to match the
 * virtual provider's camera anchor. Otherwise capture remains valid native
 * source but is offset from the declared world rectangle. A mismatch makes
 * this guard unavailable, without changing ordinary scanout. */
#define SR_PPU_BACKGROUND_GUARD_BANDS_REQUIRE_ANCHOR_SCROLL UINT32_C(0x00000001)
/* Scene-sized independent sampling, only through the world-terrain request. */
#define SR_PPU_BACKGROUND_GUARD_BANDS_WORLD_TERRAIN UINT32_C(0x00000002)
#define SR_PPU_WORLD_TERRAIN_MAXIMUM 1024u

#define SR_PPU_BACKGROUND_GUARD_BANDS_V1_SIZE                             \
    ((uint32_t)(offsetof(SrPpuBackgroundGuardBands, bands) +             \
                sizeof(((SrPpuBackgroundGuardBands *)0)->bands)))

typedef struct SrPpuScanoutRequest {
    uint32_t struct_size;
    /* Set SR_PPU_SCANOUT_CAPTURE_PRESENTATION_DIGEST only on frames that need
     * a canonical checkpoint; ordinary scanout pays no hashing cost. */
    uint32_t flags;
    uint64_t lifetime_generation;
    /* Bits set here suppress the corresponding channel after applying the
     * game's $420C enable state. Zero preserves every hardware-armed channel. */
    uint32_t hdma_suppress_mask;
    uint32_t reserved;
    SrPpuScanoutLineCallback line_callback;
    SrPpuScanoutIrqCallback irq_callback;
    void *user_data;
    /* Optional BG export, filled only during this call. V2 callers retain
     * CPU outputs. Explicit tile ownership may omit supported CPU captures;
     * validation preserves them. See SrPpuBgPacket.request_flags. */
    SrPpuBgPacket *background_packet;
    /* Optional tail, gated by struct_size and BACKGROUND_GUARDS capability.
     * READY is all-or-nothing; unavailable guards never publish partial art.
     * The ordinary scanout and independent BG2 view still complete. */
    const SrPpuBackgroundGuardRequest *background_guards;
    uint32_t background_guard_count;
    uint32_t background_guard_reserved;
    /* Optional tail, gated by BACKGROUND_GUARD_BANDS capability. A pointer
     * corresponds to guard[i]; unused pointers must be NULL. Keeping this
     * outside the guard array preserves its original element stride. READY
     * covers every requested union and band output together. */
    const SrPpuBackgroundGuardBands *background_guard_bands[2];
    /* Independent end-of-scanout sample of a finite world rectangle.
     * Offsets are relative to the virtual provider's camera anchors.
     * All three lanes are required. Failure clears WORLD_TERRAIN_READY
     * without affecting the main scanout or ordinary guards. */
    const SrPpuBackgroundGuardRequest *world_terrain;
    const SrPpuBackgroundGuardBands *world_terrain_bands;
} SrPpuScanoutRequest;

#define SR_PPU_SCANOUT_REQUEST_WORLD_TERRAIN_SIZE \
    ((uint32_t)(offsetof(SrPpuScanoutRequest, world_terrain_bands) + \
                sizeof(((SrPpuScanoutRequest *)0)->world_terrain_bands)))

#define SR_PPU_SCANOUT_REQUEST_BACKGROUND_GUARDS_SIZE                     \
    ((uint32_t)(offsetof(SrPpuScanoutRequest, background_guard_reserved) + \
                sizeof(((SrPpuScanoutRequest *)0)->background_guard_reserved)))
#define SR_PPU_SCANOUT_REQUEST_BACKGROUND_GUARD_BANDS_SIZE                \
    ((uint32_t)(offsetof(SrPpuScanoutRequest, background_guard_bands) +    \
                sizeof(((SrPpuScanoutRequest *)0)->background_guard_bands)))
#define SR_PPU_SCANOUT_REQUEST_BG_PACKET_SIZE                             \
    ((uint32_t)(offsetof(SrPpuScanoutRequest, background_packet) +       \
                sizeof(((SrPpuScanoutRequest *)0)->background_packet)))

#define SR_PPU_SCANOUT_REQUEST_V2_SIZE                                   \
    ((uint32_t)(offsetof(SrPpuScanoutRequest, user_data) +                \
                sizeof(((SrPpuScanoutRequest *)0)->user_data)))

#define SR_PPU_SCANOUT_AUTHENTIC_SURFACE_READY UINT32_C(0x00000001)
#define SR_PPU_SCANOUT_AUTHENTIC_CAMERA_BG1 UINT32_C(0x00000002)
#define SR_PPU_SCANOUT_AUTHENTIC_CAMERA_BG2 UINT32_C(0x00000004)
#define SR_PPU_SCANOUT_PRESENTATION_DIGEST_VALID UINT32_C(0x00000008)
#define SR_PPU_SCANOUT_BACKGROUND_VIEW_READY UINT32_C(0x00000010)
#define SR_PPU_SCANOUT_BACKGROUND_GUARDS_READY UINT32_C(0x00000020)
#define SR_PPU_SCANOUT_WORLD_TERRAIN_READY UINT32_C(0x00000040)

/** Optional independent Mode-1 background view. By default this is a
 * horizontally bounded virtual BG view; the NATIVE_PAGE flag instead requests
 * the unscrolled native snapshot described below.
 * The default fixed-width window follows the provider camera plus live raster
 * scroll,
 * clamped to [0, world_width - width]. This does not move the hardware camera,
 * alter gameplay output, or apply the gameplay canvas's horizontal clipping.
 * Output matches the source's primary overlay (including priority separation
 * and transparent fill), not the final main/subscreen composition.
 *
 * The default view supports only non-mosaic, unclassified virtual BGs with
 * ordinary capture policies and horizontally uniform windows. Unsupported rows omit READY;
 * normal scanout still completes. Each row observes the same live palette,
 * characters and HDMA state as normal scanout. Caller-owned storage is borrowed
 * only during the call, must not alias any bound PPU output, and is publishable
 * only when READY is returned. No new fields are added to V2 scanout records.
 *
 * screen_x0 places the view's left edge relative to the live camera and may
 * be anywhere within +/-world_width: columns the primary capture does not
 * cover are decoded from the virtual tilemap, so a view need not overlap the
 * screen (a slower-scrolling skybox, for example). */
typedef struct SrPpuBackgroundViewRequest {
    uint32_t struct_size;
    uint32_t layer;
    uint32_t world_width;
    uint32_t world_height;
    int32_t screen_x0;
    int32_t screen_y0;
    uint32_t width;
    uint32_t height;
    void *pixels;
    uint64_t pitch_bytes;
    uint64_t pixel_byte_size;
    /* Optional extension, gated by struct_size and NATIVE_BACKGROUND_VIEW.
     * A native page is a canonical 256x256, unscrolled Mode-1 4bpp tilemap
     * snapshot. It uses the completed frame's palette/characters, not raster
     * effects. Only 32x32 native maps without virtual replacements qualify. */
    uint32_t flags;
    uint32_t reserved;
} SrPpuBackgroundViewRequest;

#define SR_PPU_BACKGROUND_VIEW_NATIVE_PAGE UINT32_C(1)
#define SR_PPU_BACKGROUND_VIEW_NATIVE_REQUEST_SIZE ((uint32_t)sizeof(SrPpuBackgroundViewRequest))

static inline uint32_t SrPpuBackgroundView_Flags(const SrPpuBackgroundViewRequest *view) {
    return view && view->struct_size >= SR_PPU_BACKGROUND_VIEW_NATIVE_REQUEST_SIZE
        ? view->flags : 0u;
}

/** Shared finite-view mapping for scanout and capture metadata. The scanout
 * supplies its live raster-adjusted camera; hosts may publish the canonical
 * camera origin alongside the completed surface. Invalid/overwide views map to
 * zero. Comparisons precede addition so extreme signed inputs cannot overflow.
 * Header-only policy helper: no ABI records or function-table entries change. */
static inline int64_t SrPpuBackgroundView_WorldLeft(
        const SrPpuBackgroundViewRequest *view, int64_t camera_x) {
    if (!view || !view->width || view->width >= view->world_width) return 0;
    const int64_t maximum = (int64_t)view->world_width - view->width;
    if (camera_x <= -(int64_t)view->screen_x0) return 0;
    if (camera_x >= maximum - view->screen_x0) return maximum;
    return camera_x + view->screen_x0;
}

#define SR_PPU_BACKGROUND_VIEW_REQUEST_SIZE                              \
    ((uint32_t)(offsetof(SrPpuBackgroundViewRequest, pixel_byte_size) +   \
                sizeof(((SrPpuBackgroundViewRequest *)0)->pixel_byte_size)))

/** Digest produced by the scanout transaction that returned it. It has no
 * lifetime beyond the copied result and never refers to a cached prior frame. */
typedef struct SrPpuPresentationDigest {
    uint32_t struct_size;
    uint32_t schema_version;
    uint64_t frame_counter;
    uint32_t width_pixels;
    uint32_t height_pixels;
    uint16_t margin_left_pixels;
    uint16_t margin_right_pixels;
    uint16_t margin_top_pixels;
    uint16_t margin_bottom_pixels;
    SrPpuPresentationPixelFormat pixel_format;
    uint32_t reserved;
    uint8_t sha256[SR_PPU_PRESENTATION_SHA256_SIZE];
} SrPpuPresentationDigest;

#define SR_PPU_PRESENTATION_DIGEST_V2_SIZE                              \
    ((uint32_t)(offsetof(SrPpuPresentationDigest, sha256) +              \
                sizeof(((SrPpuPresentationDigest *)0)->sha256)))

typedef struct SrPpuScanoutResult {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    SrPpuStateSnapshot final_state;
    SrPpuPresentationDigest presentation;
} SrPpuScanoutResult;

#define SR_PPU_SCANOUT_RESULT_V2_SIZE                                    \
    ((uint32_t)(offsetof(SrPpuScanoutResult, presentation) +              \
                sizeof(((SrPpuScanoutResult *)0)->presentation)))

/** Frame-scoped BG1 canvas replacement, in 0xAARRGGBB straight-alpha pixels.
 *
 * Bind SR_PPU_OUTPUT_MODE7 before claiming. The caller retains immutable
 * source pixels through scanout. Bounds are half-open in the 1024x1024 canvas;
 * wrap=0 replaces only the primary instance, wrap=1 also replaces repetitions.
 * Scanout uses each line's live Mode-7 matrix/scroll/flips, including HDMA,
 * with nearest sampling at the output binding's 1x..4x scale. Mosaic, BG1
 * screen/window visibility, OBJ/EXTBG priority and colour-window policy apply.
 * HD colour math keeps 8-bit precision and follows INIDISP brightness/blanking.
 *
 * Native main/authentic output remains unchanged. The Mode-7 surface contains
 * opaque, fully composited replacement pixels (texture alpha reveals the
 * underlying scene without native BG1), including cleanup of coarse native
 * edge pixels. Other texels are transparent. Composite it over main output
 * once, without applying another brightness or colour-math pass. Its actual
 * pitch, origin and bounded height come from query_ppu_surfaces. It must not
 * alias the borrowed source image. reset_ppu_frame_state releases the claim;
 * persistent surface bindings remain valid and old rows are cleared on scanout.
 */
typedef struct SrPpuMode7OverrideRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t lifetime_generation;
    const uint32_t *pixels;
    uint64_t pixel_byte_size;
    uint32_t width_pixels;
    uint32_t height_pixels;
    int32_t canvas_x0;
    int32_t canvas_y0;
    int32_t canvas_x1;
    int32_t canvas_y1;
    uint32_t wrap;
    uint32_t reserved;
} SrPpuMode7OverrideRequest;

#define SR_PPU_MODE7_OVERRIDE_REQUEST_V2_SIZE                            \
    ((uint32_t)(offsetof(SrPpuMode7OverrideRequest, reserved) +           \
                sizeof(((SrPpuMode7OverrideRequest *)0)->reserved)))

/** @} */

#ifdef __cplusplus
}
#endif
