#ifndef AR_PRESENT_H
#define AR_PRESENT_H

#include <stdbool.h>
#include <stdint.h>
#include "snesrecomp/game/types.h"
#include "constants.h"
#include "replacements/hd_replacements.h"
#include "diorama/diorama.h"
#include "diorama/diorama_trunk_guard.h"
#include "diorama/diorama_voxel_guard.h"
#include "diorama/diorama_terrain_source.h"
#include "sim/sim3d/sim3d.h"
#include "action/action_effects.h"
#include "action/action_bg_plan.h"
#include "action/action_voxel_sprites.h"
#include "present/presentation_frame_generation.h"
#include "render/hud_layout.h"
#include "render/hud_icon_frame.h"
#include "sim/menu/sim_menu_art.h"
#include "sim/church/church_art.h"
#include "render/render_device.h"
#include "render/crt_post.h"
#include "localization/localization_frame.h"
#include "snesrecomp/runner.h"

/* Shared final display treatment for native and imported game sessions. */
CrtPostConfig Present_CaptureCrtConfig(void);

/* FrameSlot is the sole game-state contract for presentation. FrameSlot_Capture
 * populates it immediately after RtlDrawPpuFrame; presentation consumes the
 * captured values instead of reading g_ppu, g_settings, or geometry globals.
 *
 * PPU pixels and SIM atlas/composite pixels travel as borrowed surface views.
 * Synchronous upload consumes them before the next tick. The slot alone is
 * not a cross-thread handoff: HostFramePacket owns the action or enhanced-town
 * pixel copies and, for towns, the source WRAM/VRAM/palette snapshot.
 * The presentation owner builds world/town/voxel resources from that snapshot
 * before upload, then clears every CPU source pointer in retained frames.
 * Retained draws use renderer-owned resources and value-copied metadata; never
 * upload a cleared retained slot or refresh it from the runner during production.
 * Both cameras' controls are filled/refreshed by the main thread. The producer
 * captures only game motion and strength. */

/* Captured overlay identities and flags follow the public runner ABI.
 * frame_slot.c checks their values against SR_PPU_* when it builds the slot. */
enum {
  kFrameSlotOverlay_Bg1 = 0,
  kFrameSlotOverlay_Bg2 = 1,
  kFrameSlotOverlay_Bg3 = 2,
  kFrameSlotOverlay_Bg4 = 3,
  kFrameSlotOverlay_Obj = 4,
  kFrameSlotOverlaySourceCount = 5,  /* SR_PPU_OVERLAY_SOURCE_COUNT */
  /* Mirrors the public runner ABI surface dimensions. Width is the
   * full surface (PPU buffer plus resolve aprons); height is the authentic 224
   * rows plus a shared 128-row vertical budget (normally 64 on each side).
   * Either side can use unused rows from the other. Captures occupy subregions,
   * but normalized UV movement must always divide by these allocation sizes.
   * Cross-checked by FrameSlot_Capture's _Static_asserts against the real
   * constants in frame_slot.c. */
  kFrameSlotLayerTextureWidth = 640,  /* kPpuSurfaceWidth (512 + 64*2) */
  kFrameSlotLayerTextureHeight = 352, /* kPpuBufHeight (224 + 64*2) */
  /* The authentic SNES dimensions come from constants.h. Keeping this value
   * contract free of live WRAM accessors lets presentation read only the slot.
   *
   * This is the width of the AUTHENTIC image inside a possibly-wider framebuffer.
   * The widescreen layout is [extra][256][extra], so `(snes_width - this) / 2` is
   * the left margin and HUD source rects are expressed against this rather than
   * against snes_width -- the HUD is authored for the authentic window and is
   * anchored, not stretched. Do not confuse it with snes_width (the whole
   * framebuffer, which varies) or with the fixed layer-texture allocation
   * dimensions above, which normalize the U/V axes.
   *
   * Both are cross-checked against their actraiser_game.h counterparts by
   * _Static_asserts in frame_slot.c. */
  kFrameSlotAuthenticWidth = kActRaiserAuthenticWidth,
  kFrameSlotAuthenticHeight = kActRaiserAuthenticHeight,
};
enum {
  kFrameSlotOverlayFlag_RemoveFromGame = 1,
  kFrameSlotOverlayFlag_MarkFullAddSubscreen = 16,
};

typedef struct FrameSlotOverlayCapture {
  int16_t x0, x1;
  int16_t y0, y1;
  uint8_t flags;
  uint8_t oamFirst, oamCount;
} FrameSlotOverlayCapture;

typedef struct FrameSlotHdEntry {
  bool active;
  int source;
  bool brightness_mod;
  int image_inset_left; /* preserve image placement inside an erasure gutter */
  /* Opaque host texture, valid for a synchronous present. Texture reloads and
   * render-target resets invalidate retained slots, so their handlers must call
   * HostDisplay_InvalidatePresentHistory(). Any new FrameSlot retention site
   * needs the same invalidation. */
  ArRenderTexture texture;
} FrameSlotHdEntry;

typedef struct InspectorPresentationSelection {
  InspectorPresentationKind kind;
  double source_x;
  double source_y;
  int output_x;
  int output_y;
  int output_width;
  int output_height;
} InspectorPresentationSelection;

typedef struct FrameSlot {
  /* Coherent, zero-copy views of the PPU output bindings that produced this
   * frame. The descriptors are copied; their host-owned pixels are not. They
   * remain valid through synchronous upload and retained re-presents between
   * ticks, but never across a runner tick/reset/load or PPU surface rebind. */
  SrPpuSurfaceSnapshot ppu_surfaces;
  const SrPpuBgPacket *background_packet;
  struct OwnedBgPacket *background_owner; /* Borrowed from the queue during upload. */
  /* Application-owned products that coexist with, rather than replace, the
   * PPU's current host bindings during separated SIM capture. */
  Sim3DOutputSurfaceViews sim3d_output_surfaces;
  /* Owned only by HostFramePacket; consumed before release, cleared on retain. */
  const struct SimFrameInputs *sim_inputs;
  /* The independent selected-magic range capture can coexist with a Diorama
   * OBJ plane bound as the PPU source's primary surface. The primary binding
   * snapshot therefore cannot name these pixels; publish their host-owned
   * surface explicitly beside the frame. */
  HudIconFrame hud_icon;
  /* Fixed-width, world-clamped BG view, captured alongside the PPU without
   * rebinding the gameplay plane. Same synchronous-upload lifetime above. */
  SrPpuSurfaceView diorama_skybox_surface;
  /* Optional native BG1 strips from this exact capture, never a newer tick. */
  DioramaTrunkGuardSource diorama_trunk_guard;
  DioramaVoxelGuardSource diorama_voxel_guard;
  const DioramaTerrainSource *diorama_terrain;
  ArRenderRectI diorama_terrain_world;
  int32_t diorama_skybox_world_x;
  /* Sub-texel part of the skybox view's world origin, 0..1. */
  float diorama_skybox_world_x_fraction;
  /* Per authentic row, BG2 raster scroll per playfield camera pixel; valid
   * only while the room's HDMA parallax is live. */
  float bg2_raster_camera_sensitivity[224];
  /* Per row, how far that table was past its last whole pixel, 0..1. */
  float bg2_raster_subtexel[224];
  bool bg2_raster_camera_sensitivity_valid;
  /* Playfield camera the live raster table was built from. */
  int32_t bg2_raster_camera_x;
  bool diorama_skybox_periodic;

  /* Geometry, resolved (D3 — never call Settings_Visible*()/live globals from
   * present-time code; these are the already-resolved results). */
  int snes_width;
  int snes_height;
  int extended_aspect; /* ScreenAspect selection paired with these pixels. */
  int display_mode;
  int pixel_aspect;
  bool ws_active;
  int ws_extra;
  bool ignore_aspect_ratio;
  bool action_auto_pillarbox;
  int visible_x0;
  int visible_width;
  int visible_height; /* Requested canvas, independent of bounded capture. */
  int visible_top;    /* Requested rows above authentic screen y=0. */
  /* Centred 256x224 crop inside the independent native-camera PPU pass. */
  int authentic_x0;
  int authentic_y0;
  /* Nonzero only after a complete native-camera pass for this geometry. */
  uint64_t authentic_frame_serial;
  /* Vertical margin the PPU actually rendered for this frame (the transpose of
   * ws_extra). snes_height stays the AUTHENTIC visible height, so the captured
   * surfaces are snes_height + ws_extra_top + ws_extra_bottom rows tall and
   * authentic scanline 0
   * lives at row ws_extra_top -- just as texture column 0 is screen
   * x = -ws_extra. Auto also captures these rows for flat action stages. */
  int ws_extra_top;
  int ws_extra_bottom;
  /* Capture guard columns per side beyond the ordinary scanout span. These
   * supply filtering headroom and are drawn on OBJ and verified BG planes
   * when perspective exposes them. Screen x = 0 sits at surface column
   * obj_apron + ws_extra. Flat presentation crops to the ordinary span. */
  int obj_apron;
  int hud_scale_percent;
  bool title_prompt_visible;
  bool show_fps;
  int performance_overlay;

  /* Diorama gate (D14 — Diorama_IsActiveThisFrame() result for this frame). */
  bool diorama_active;
  /* Captured mode gate for Voxel-only renderer policy; ordinary Diorama may
   * still use authored enclosures without opting into shared world depth. */
  bool diorama_voxel_mode;
  /* Upload policy and exact producer metadata for this captured frame. The
   * request mask snapshots presentation settings; the content mask comes from
   * PPU scanout and marks destinations that received a nontransparent pixel.
   * PresentUpload intersects them without reading live settings or rescanning
   * the CPU surfaces. */
  SrPpuSurfaceView diorama_obj_attributes[4];
  /* Attribute alpha carries an exact prop-owner tag until present upload
   * restores ordinary receiver coverage. Native OBJ pixels remain intact. */
  bool diorama_obj_owner_tags;
  uint32_t diorama_plane_request_mask;
  uint32_t diorama_plane_content_mask;
  /* Planes containing the resolved TS input to a full SNES colour add. The
   * compositor draws this subset with saturated additive blending after the
   * ordinary main-screen world planes. */
  uint32_t diorama_plane_additive_mask;
  /* Complete independent TS sources, with the same additive membership.
   * A representation transition must not reuse a frame-generation pair. */
  bool diorama_independent_subscreen;
  /* Immutable key for scoped diorama layer overrides. The section is derived
   * from positively identified captured scene art, never from present-time
   * live WRAM. */
  const struct ActionVoxelGeometry *diorama_voxel;
  ActionVoxelSpriteFrame voxel_sprites;
  SrPpuSurfaceView voxel_sprite_atlas;
  uint16_t diorama_voxel_fixed_color;
  uint8_t diorama_voxel_cgwsel, diorama_voxel_cgadsub;
  const struct ActionTrunkAssets *diorama_trunk;
  DioramaTrunkSettings diorama_trunk_settings;
  uint8_t diorama_map_group;
  uint8_t diorama_map_number;
  uint8_t diorama_layer_section;
  /* Frame-resolved backing policy for base BG1/BG2. `configured` preserves
   * explicit Off versus no authored override for ROM backdrop composition;
   * zero ARGB means the configured policy is Off. CGRAM fills are resolved at
   * capture time so retained/generated presents never observe a newer palette
   * than their pixels. */
  bool diorama_bg_transparent_fill_configured[2];
  uint32_t diorama_bg_transparent_fill_argb[2];
  /* True only when flat-mode PPU capture produced current winner masks.
   * Presentation must not reuse stale mask texture content. BG1 uses the
   * source's owning screen because Marahna/Viper wall art is TS-only; BG2's
   * waterfall source is a main-screen plane. */
  bool action_bg1_mask_valid;
  bool action_bg2_mask_valid;

  /* Optional church interior, resolved on the game owner beside native pixels. */
  bool church_enabled;
  uint64_t church_reset_generation, church_load_generation;
  bool church_reference_altar;
  uint8_t church_town;
  ChurchActorMask church_actors;

  uint16_t action_scene_clock;
  bool action_effect_lighting;
  bool action_effect_particles;
  bool action_environmental_effects;

  /* "Cycle magic spell" cheat state, snapshotted rather than read live so
   * present-time code never touches g_settings or WRAM (D6). While armed the composite
   * draws a badge naming the current spell: a spell-swapped session must be
   * self-evidently non-stock in any screenshot, recording, or bug report. */
  bool magic_cycle_armed;
  uint8_t magic_cycle_selected;   /* 0 = none, else 1..4 */

  /* Pair metadata captured with the completed PPU image. Frame generation
   * owns its previous endpoint internally; FrameSlot always describes only
   * this immutable current capture. */
  uint64_t timestamp_ns;
  int source_tick; /* Completed runner tick, independent of the playout clock. */
  /* R17/C3: emulated ticks between the previous capture and this one — the
   * TRUE period of the previous/current image pair, clamped to 1..8 by
   * FrameSlot_Capture, and 0 while paused (a frozen re-capture is not a pair).
   * The delayed pair phase accounts for this: the main loop can drain several
   * ticks in one iteration while the snapshot advances once per present, so
   * the presentation target starts one tick behind curr rather than all the
   * way back at prev. */
  uint8_t capture_ticks;
  int16_t bg1_camera_x, bg1_camera_y;
  int16_t bg2_camera_x, bg2_camera_y;
  /* Native command-3 numerator/denominator, packed into high/low nibbles. */
  uint8_t bg2_vertical_ratio;
  /* Turbo compresses many emulated ticks into one image submission, so the
   * pair no longer describes a normally paced visual interval. */
  bool turbo_active;
  /* kSettingCat_Graphics "Frame interpolation" row, snapshotted here (not
   * read live from present.c per D6) so presentation can reject generation
   * before doing analysis or GPU work. */
  bool interp_setting_enabled;
  /* "Flat HUD" setting, captured with this frame: true enables diorama's
   * PresentHud_DrawComposited call
   * (A7) runs, drawing the anchored flat HUD; false = skip it — BG3 was
   * left in the game-thread capture instead (actraiser_rtl.c), so it
   * renders as diorama.c's ordinary tilted BG3 layer. */
  bool diorama_hud_flat;
  /* Producer motion and main-thread controls have separate lifetimes. The
   * host fills controls before drawing synchronous or retained frames;
   * diorama_camera.c owns response behavior. */
  DioramaCameraFrame diorama_camera;

  /* SIM town response and world inspection orbit share one captured contract.
   * The feature owns motion history; retained presents refresh mode/orbit. */
  Sim3DCameraFrame sim_camera;

  /* Widescreen HUD split + related PPU scalars (§2.8). */
  uint8_t hud_split_height;
  uint8_t hud_left_end;
  uint8_t hud_right_start;
  uint8_t hud_player_row_y;
  uint8_t hud_left_only_y;
  /* Game-owned eligibility; the renderer aligns content without scene knowledge. */
  bool hud_right_align_content;
  uint8_t extra_left_right;
  /* The LIVE per-side margins the frame was
   * rendered with (extra_left_right above is the fixed budget, which does not
   * narrow at a world bound). Latched by ActRaiser_LiveMargins rather than read
   * from g_ppu, which can be zeroed between the draw and this capture.
   *
   * A zeroed slot therefore means "live span = the authentic 256 only", which
   * over-crops safely. Do NOT reinterpret 0 as "unset, use the full budget" —
   * that reintroduces the black wedge at exactly camera_x == 0, the case this
   * exists to fix. */
  uint8_t extra_left_cur;
  uint8_t extra_right_cur;
  /* BH6/extents: exact plan that produced the captured BG1/BG2 planes.
   * Ordinary action frames preserve canonical source, per-side extents, and
   * row bands; explicit global overrides retain source metadata but project
   * their executed edges. Non-action frames carry a native-source projection
   * of the applied policy. `bg_capture_pad_to_budget` is deliberately
   * separate: it is a frame-level capture execution fact, not a map-specific
   * edge decision. */
  ActionBgPlan action_bg_plan;
  bool bg_capture_pad_to_budget;
  /* Presentation-only primary bounds, including authored tiles outside the
   * native map. Zero height falls back to action_bg_plan's native extent. */
  int diorama_world_y0;
  int diorama_world_height;
  /* Zero width disables the horizontal presentation stop. */
  int diorama_world_x0, diorama_world_width;
  int diorama_framing_x, diorama_framing_y;
  uint8_t diorama_bg_apron_mask;
  DioramaBgSourceBounds diorama_bg2_source_bounds;
  /* Developer-only authoring guide gate, captured beside the exact plan so
   * present code never reads the live tuner singleton. */
  bool action_bg_extent_guides;
  uint8_t inidisp;
  uint8_t bg_mode;  /* PPU_mode(g_ppu) == (g_ppu->bgmode & 7) */
  bool bg3_state_valid;
  uint16_t bg3_hscroll, bg3_vscroll;
  uint16_t bg3_tilemap_base_words;
  uint8_t bg3_tilemap_width_tiles, bg3_tilemap_height_tiles;

  FrameSlotOverlayCapture overlay_captures[kFrameSlotOverlaySourceCount];

  /* oam/high_oam are only populated when there is an OBJ overlay or a promoted
   * icon to resolve (§2.8 cost note); oam_valid says whether this frame
   * actually filled them. */
  bool oam_valid;
  uint16_t oam[0x100];
  uint8_t high_oam[0x20];

  /* Mode-7 override presentation. The src-rect is derived at present time
   * from visible_x0/visible_width/snes_height (already resolved above), so
   * only the active flag needs capturing here. */
  bool m7_active;

  /* HD replacements, resolved per-entry policy for this frame (source index
   * matches overlay_captures[] above). */
  FrameSlotHdEntry hd_entries[kHdMaxReplacements];
  int hd_entry_count;

  /* Scene inspector (present.c must not touch g_settings.scene_inspector or
   * the live g_scene_inspector_presentation directly). */
  bool scene_inspector_enabled;
  InspectorPresentationSelection inspector_selection;

  /* These payloads are initialized by their capture owners. Keep fields that
   * rely on the FrameSlot clear above this boundary. */
  SimMenuFrame sim_menu;
  SimFrameData sim;
  ArLocalizationFrame localization;
  ActionEffectFrame action_effects;
  ActionSceneEffectFrame action_scene_effects;
} FrameSlot;

/* Zero-initialized native/test slots retain the authentic-height default. */
static inline int FrameSlot_VisibleHeight(const FrameSlot *slot) {
  return slot->visible_height > 0 ? slot->visible_height : slot->snes_height;
}
/* Use exact widescreen ratios when the capture can supply the wide view.
 * Authentic fallbacks retain the aspect of their captured image. */
static inline ArRenderExtentI FrameSlot_FixedAspect(const FrameSlot *slot) {
  if (slot->action_auto_pillarbox) return (ArRenderExtentI){16, 9};
  if (slot->visible_width > kFrameSlotAuthenticWidth) {
    if (slot->extended_aspect == kScreenAspect_169) return (ArRenderExtentI){16, 9};
    if (slot->extended_aspect == kScreenAspect_1610) return (ArRenderExtentI){16, 10};
  }
  return (ArRenderExtentI){0};
}
static inline ArRenderExtentI FrameSlot_Aspect(const FrameSlot *slot) {
  const ArRenderExtentI fixed = FrameSlot_FixedAspect(slot);
  if (fixed.width) return fixed;
  const bool crt = slot->pixel_aspect == kPixelAspect_Crt43;
  return (ArRenderExtentI){slot->visible_width * (crt ? 7 : 1),
                          FrameSlot_VisibleHeight(slot) * (crt ? 6 : 1)};
}
static inline int FrameSlot_CaptureHeight(const FrameSlot *slot) {
  return slot->snes_height + slot->ws_extra_top + slot->ws_extra_bottom;
}

/* Project original game coordinates into the visible scene. Unlike anchored
 * status HUD groups, dialogue and world-map labels stay in the native band.
 * Use the captured crop so asymmetric source rectangles also remain aligned. */
static inline ArRenderRectF FrameSlot_ProjectNativeRect(
    const FrameSlot *slot, ArRenderRectI viewport, ArRenderRectF native) {
  const double sx = (double)viewport.w / slot->visible_width;
  const double sy = (double)viewport.h / FrameSlot_VisibleHeight(slot);
  const double native_x0 = (slot->snes_width - kFrameSlotAuthenticWidth) * 0.5;
  return (ArRenderRectF){
    viewport.x + (native_x0 - slot->visible_x0 + native.x) * sx,
    viewport.y + (slot->visible_top + native.y) * sy,
    native.w * sx, native.h * sy,
  };
}

/* Sole writer, implemented in frame_slot.c. Call on the game thread after
 * RtlDrawPpuFrame. Pass that frame's annotated simulation data when available;
 * NULL captures current metadata for a screenshot or paused redraw. The input
 * is borrowed only for this call; the slot receives its own value copy. */
void FrameSlot_Capture(FrameSlot *dst, const SimFrameData *annotated_sim);

/* Resolve the captured frame's aspect policy against the current output. */
bool Present_ResolveOutputViewport(ArRenderDevice *device, const FrameSlot *slot,
                                   ArRenderRectI *viewport);

ArRenderRectI ComputePresentationViewport(
    ArRenderDevice *device, bool ignore_aspect_ratio,
    int pixel_aspect, int visible_width, int snes_height);
ArRenderRectI ComputePresentationViewportWithOutput(
    ArRenderDevice *device, bool ignore_aspect_ratio,
    int pixel_aspect, int visible_width, int snes_height,
    ArRenderExtentI *output_size);

/* Present-time entry points, called synchronously on the render/main thread.
 * Upload remains separate from composite so texture updates stay grouped ahead
 * of the potentially vsync-blocking present. */
void PresentUpload(const FrameSlot *slot);
/* Last native-pass serial successfully synchronized to the GPU texture. */
uint64_t PresentAuthenticUploadedFrameSerial(void);
/* alpha: the sub-tick phase this present sits at — the main loop's
 * accumulator remainder over kFrameNs, in [0,1) — or
 * kPresentationFrameGenerationPhaseNone
 * for a present that has no meaningful phase. Passed in
 * rather than read from a clock here, so present-time code cannot disagree with
 * the loop that owns the tick schedule. It is host timing, not game state, so
 * it is a parameter rather than a FrameSlot field: the slot stays immutable
 * after capture, and one retained slot can be re-composited at several
 * different phases (which is the whole point of the re-present). */
/* Owns the complete draw order: scene target begin, mode-specific scene,
 * post-process resolve, then full-output host UI. The returned viewport is the
 * exact image rectangle selected by the post-process resolve. Backend present
 * remains caller-owned. */
ArRenderRectI PresentFrame(const FrameSlot *slot, float alpha,
                           double presentation_fps);

/* Drops renderer-owned present caches (HUD composite, sim shadow/rim targets,
 * town/world-navigation canvases, underlays and cloud fields) so the next
 * present rebuilds them.
 *
 * MUST be called from the platform render-target/device-reset handler.
 * Each of those textures is (re)written only when a GAME-side serial changes, or
 * once at creation — never in response to device state — so after a reset the
 * caches would short-circuit forever and keep presenting textures whose
 * contents the driver discarded. See the comment on the definition. */
void PresentRendererResources_Reset(void);

/* Draw the authentic comparison and native help into the caller's current
 * output target. The caller owns its clear, frame and letterboxing. */
bool PresentAuthenticComparisonImage(const FrameSlot *slot,
                                     ArRenderRectI viewport);

#endif
