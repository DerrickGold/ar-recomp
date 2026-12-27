#ifndef AR_SETTINGS_OVERLAY_H
#define AR_SETTINGS_OVERLAY_H
/* SettingsOverlay: the host-owned settings menu drawn over the game. It takes
 * SDL input before the SNES joypad sees it, owns its fonts and atlases, and
 * reaches game features (save slots, regional rules, the layer editor, the
 * manual) only through hooks the game installs.
 * Phase: host (main thread, between frames).
 * Tests: tests/settings_overlay_test.c */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <SDL3/SDL.h>

#include "render/render_device.h"
#include "localization/text_backend.h"
#include "settings_overlay/settings_overlay_render.h"
#include "settings_overlay/regional/regional_ui.h"
#include "save/save_slot_manager.h"
void SettingsOverlay_SetSaveSlotHooks(const SettingsOverlaySaveSlotHooks *hooks);
bool SettingsOverlay_OpenSaveSlots(bool randomized);

/* Game-owned campaign settings, injected as copied views and guarded edits.
 * Never persisted through the global settings.ini registry. */
void SettingsOverlay_SetRegionalHooks(const SettingsOverlayRegionalHooks *hooks);

/* Host-owned settings overlay. It consumes SDL input before the SNES joypad
 * path and renders through the portable device after the emulated framebuffer
 * has been composited. `window` is retained only for SDL text-input control and
 * may be NULL for headless or non-windowed hosts. */
bool SettingsOverlay_Init(ArRenderDevice *render_device, SDL_Window *window,
                          const uint8_t *rom_data, size_t rom_size);
void SettingsOverlay_Destroy(void);

/* Host-resolved, independent interface font stack. The overlay owns the
 * instance and bounded GPU cache, not the backend operations or render device.
 * Failure retains a working stack (or the existing ROM/ASCII fallback). */
bool SettingsOverlay_SetTextBackend(const ArTextBackend *backend,
                                    const ArTextBackendConfig *fonts,
                                    char *error, size_t error_capacity);

/* Render-target/device-reset recovery: the overlay's static atlases are
 * uploaded once at Init, so a backend reset may empty them. Rebuilds them from
 * the persisted decoded font tiles + the ROM dialog assets; UI/navigation
 * state is untouched. No-op without a ready render device. */
bool SettingsOverlay_ReloadTextures(const uint8_t *rom_data, size_t rom_size);

/* Optional live, read-only text shown below the Inspector controls. The
 * provider is called only while that menu is rendered and may emit newlines. */
typedef void (*SettingsOverlayInspectorInfoProvider)(char *buffer,
                                                     size_t buffer_size);
void SettingsOverlay_SetInspectorInfoProvider(
    SettingsOverlayInspectorInfoProvider provider);

/* Layer-editor hooks (System-adjacent "Layers" section, developer-only).
 *
 * The editor mutates diorama.c's per-room override table and writes the manifest
 * beside settings.ini. Both are injected rather than called directly because
 * this file's test target links five sources and NOT diorama.c -- reaching into
 * it here would drag the PPU and the SDL render path into the test. Same
 * reasoning as the inspector provider above.
 *
 *   table  the override table to edit, or NULL when there is none (the section
 *          then reports that instead of editing a table it does not have).
 *   room   the live room: false when no diorama room is active, so the editor
 *          says so rather than showing stale planes.
 *   save   persist the manifest; called on an edit, not every frame.
 */
struct DioramaLayerOrderTable;
typedef struct DioramaLayerOrderTable *(*SettingsOverlayLayerTableFn)(void);
typedef bool (*SettingsOverlayLayerRoomFn)(uint8_t *out_group,
                                           uint8_t *out_map,
                                           uint8_t *out_section);
typedef bool (*SettingsOverlayLayerSaveFn)(void);
void SettingsOverlay_SetLayerEditorHooks(SettingsOverlayLayerTableFn table,
                                         SettingsOverlayLayerRoomFn room,
                                         SettingsOverlayLayerSaveFn save);
enum { kSettingsOverlayLayerPaletteEntries = 256 };
/* Snapshot the currently loaded SNES CGRAM for the layer-fill picker. The room
 * stores only the selected index; rendering resolves that entry every frame. */
typedef bool (*SettingsOverlayLayerPaletteFn)(
    uint16_t out_cgram[kSettingsOverlayLayerPaletteEntries]);
void SettingsOverlay_SetLayerPaletteProvider(
    SettingsOverlayLayerPaletteFn provider);

/* The in-game manual, injected for the same reason the layer editor is: the
 * reader owns textures and an image decoder, and calling it directly from here
 * would drag both into every target that links this file -- including the
 * focused overlay test, which supplies only a minimal render-device adapter.
 *
 * The reader is a MODE THIS OVERLAY IS IN, not a peer of it. While it is open
 * SettingsOverlay_IsOpen() stays true, so nothing else in the host has to learn
 * about a third state: the ~18 places that ask whether the menu has the game
 * suspended keep getting one answer. Unhooked, every call below is inert and the
 * overlay behaves exactly as it did before the manual existed. */
/* A touch pointer's phase: the touch menu's, and the manual reader's. */
typedef enum SettingsOverlayPointerPhase {
  kOverlayPointer_Down,
  kOverlayPointer_Move,
  kOverlayPointer_Up,
  kOverlayPointer_Cancel,
} SettingsOverlayPointerPhase;

typedef struct SettingsOverlayManualHooks {
  /* Whether this build has a readable manual input. The entire Manual section
   * is omitted when false; a dead action row is not a useful fallback. */
  bool (*available)(void);
  bool (*is_open)(void);
  void (*close)(void);
  void (*render)(ArRenderRectI viewport);
  /* Return true to consume. The reader MUST decline the keys that close the
   * menu outright, so a reader that fails to draw can never trap the player. */
  bool (*handle_key)(SDL_Keycode key, bool pressed, bool repeat);
  bool (*handle_pad)(const SDL_Event *event);
  /* Touch (the touch menu): one finger in the pixels of the viewport last
   * given to render, and the zoom buttons (+1 in, -1 out). */
  bool (*handle_pointer)(SettingsOverlayPointerPhase phase, int x, int y);
  void (*zoom)(int direction);
  /* A second finger joined the first (pinch to zoom): both positions, Down when
   * it lands, Move as either moves, Up or Cancel when either lifts. */
  void (*pinch)(SettingsOverlayPointerPhase phase, int x0, int y0, int x1, int y1);
} SettingsOverlayManualHooks;
void SettingsOverlay_SetManualHooks(const SettingsOverlayManualHooks *hooks);

/* ── Touch interface ─────────────────────────────────────────────────────
 * Auto uses the host's preferred layout. Screens without a touch
 * version (the developer editors) keep the classic menu and the on-screen
 * controls. */
void SettingsOverlay_SetDefaultTouchMode(bool enabled);
bool SettingsOverlay_TouchMode(void);

/* An opaque window-sized layer drawn over everything, game and controls
 * included. Without one (tests, headless) the menu draws into the output. */
typedef struct SettingsOverlayWindowLayer {
  bool (*begin)(ArRenderExtentI *size);
  void (*end)(void);
} SettingsOverlayWindowLayer;
void SettingsOverlay_SetWindowLayer(const SettingsOverlayWindowLayer *layer);

/* One pointer, in coordinates normalized to the window (0..1). */
void SettingsOverlay_TouchPointer(SettingsOverlayPointerPhase phase, float x, float y);
/* A second finger down with the first. Only the manual uses one (pinch to
 * zoom); elsewhere it is ignored. */
void SettingsOverlay_TouchSecondPointer(SettingsOverlayPointerPhase phase, float x, float y);
/* The open touch menu takes touches. While it wants the on-screen controls
 * (a gamepad rebind, or a classic screen) a touch on a control goes to them. */
bool SettingsOverlay_TouchOwnsScreen(void);
bool SettingsOverlay_TouchWantsControls(void);
/* Android Back: steps out of a sheet, page or the menu. False when the
 * classic menu should handle it as Escape. */
bool SettingsOverlay_TouchBack(void);
/* Test seam: window pixels per density-independent pixel (0 = from SDL). */
void SettingsOverlay_SetTouchDensityForTest(float pixels_per_dp);

bool SettingsOverlay_IsOpen(void);
/* Escape can dismiss the tester even when a deflected stick owns menu input. */
bool SettingsOverlay_TryDismissStickTester(void);
void SettingsOverlay_ReportSaveFailure(void);
void SettingsOverlay_ReportVoxelUnavailable(void);
void SettingsOverlay_Open(void);
/* Distinguish player input from automatic save setup and system dialogs. */
void SettingsOverlay_OpenFromInput(void);
bool SettingsOverlay_BeginSaveSetup(void);
void SettingsOverlay_ArmTitleHint(void);
void SettingsOverlay_CloseForLifecycle(void);
void SettingsOverlay_Close(void);
/* Imported sessions share host preferences while their campaign/save/editor
 * adapters are not yet installed. Restoring false restores normal navigation. */
void SettingsOverlay_SetHostSettingsOnly(bool enabled);

/* One host-owned decision at a time. Keys are copied from the interface
 * catalogue; no game state or callback is retained. Cancel is selected first.
 * The open overlay pauses gameplay through the existing host contract. */
typedef enum SettingsOverlayDecisionResult {
  kOverlayDecision_None,
  kOverlayDecision_Pending,
  kOverlayDecision_Accepted,
  kOverlayDecision_Cancelled,
} SettingsOverlayDecisionResult;
bool SettingsOverlay_BeginDecision(const char *title_key, const char *body_key,
                                   const char *accept_key);
/* Already localized/formatted body, copied immediately. Title/accept remain
 * catalog keys. No game pointers, callbacks or formatting arguments retained. */
bool SettingsOverlay_BeginDecisionText(const char *title_key,const char *body,
                                       const char *accept_key);
/* One dismiss action; never offers to cancel an already completed operation. */
bool SettingsOverlay_BeginNotice(const char *title_key,const char *body_key,
                                 const char *dismiss_key);
/* Consumes terminal results only. Closing the overlay means cancellation. */
SettingsOverlayDecisionResult SettingsOverlay_TakeDecisionResult(void);

/* Refresh navigation/page selection and the visible registry rows after an
 * external settings or availability change. Input, tick, open and render call
 * this automatically. Diagnostic queries only read the resulting selection. */
void SettingsOverlay_Refresh(void);

/* Read-only layout diagnostics used by preview/regression tests. Ordinals
 * count populated primary-navigation rows, including Restart and Exit. */
/* Key of the currently selected row, or "" when the overlay is closed. Lets a
 * test navigate to a row by name instead of counting keypresses, which breaks
 * every time a row is inserted above it. */
const char *SettingsOverlay_SelectedKey(void);

bool SettingsOverlay_GetNavigationState(int *selected_ordinal,
                                        int *top_ordinal,
                                        int *visible_rows,
                                        int *total_rows);

/* Which tab of the selected section is active, and how many that section has.
 * Tests step tabs with the normal key path and use this to know when they have
 * arrived, rather than assuming a section's tab count. */
bool SettingsOverlay_GetTabState(int *active_tab, int *tab_count);

/* Advances hold-to-accelerate value stepping. game_loop.c calls this once per paused iteration
 * before rendering while the overlay is open, so the render pass sees a stable
 * navigation state. */
void SettingsOverlay_Tick(void);

/* Test seam: the pure hold-acceleration curve — base steps to move for a row
 * that has been held `held_ms`. Exposed so the ramp can be checked without
 * driving real wall-clock time. */
struct SettingDesc;
long SettingsOverlay_HoldStepForTest(const struct SettingDesc *desc,
                                     uint64_t held_ms);

/* Returns true when the event belongs to the overlay and must not reach the
 * host hotkey/SNES input paths. With debug settings enabled, F2 passes
 * through so snapshots can include the menu. */
bool SettingsOverlay_HandleKey(SDL_Keycode key, bool pressed, bool repeat);

/* Gamepad path. Navigation follows the player's OWN gamepad bindings (menu
 * confirm is whatever they bound to SNES B, and so on), so a Steam Deck can
 * drive the whole menu — including rebinding — with no keyboard attached.
 * Returns true when the overlay owned the event. */
bool SettingsOverlay_HandleGamepadEvent(const SDL_Event *event);

/* True while a row's text-entry field is active. Numeric rows never enter this
 * state (they step); it is reached only by the Mask/Custom string holdouts. */
bool SettingsOverlay_IsEditing(void);
/* A binding row is armed and waiting for the next physical input. While true,
 * HostInput_HandleEvent offers raw events here before its own hotkey chain,
 * so a key like F9 is bound instead of running its hotkey. */
bool SettingsOverlay_IsCapturing(void);
bool SettingsOverlay_HandleCaptureEvent(const SDL_Event *event);
/* Text events are accepted only while a descriptor is in direct-edit mode. */
bool SettingsOverlay_HandleText(const char *text);
/* These drag functions handle both title movement and corner rescaling. */
bool SettingsOverlay_BeginDebugPanelDrag(int output_x, int output_y);
void SettingsOverlay_DragDebugPanel(int output_x, int output_y);
void SettingsOverlay_EndDebugPanelDrag(void);
bool SettingsOverlay_IsDebugPanelDragging(void);
bool SettingsOverlay_GetDebugPanelRect(ArRenderRectI *rect);

#endif  /* AR_SETTINGS_OVERLAY_H */
