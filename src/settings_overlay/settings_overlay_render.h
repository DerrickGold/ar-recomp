#ifndef AR_SETTINGS_OVERLAY_RENDER_H
#define AR_SETTINGS_OVERLAY_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include "render/render_types.h"
#include "localization/button_prompt.h"
#include "localization/ui_catalog.h"
#include "render/ui_text_renderer.h"

/* Portable drawing surface shared by terminal host UI, comparison views, and
 * the manual. Window ownership and input events remain in settings_overlay.h.
 *
 * The overlay owns font atlases built from the ROM's dialog glyphs and an
 * optional independent, cached Unicode font stack supplied by the host. All
 * coordinates and sizes below are physical renderer-output pixels, independent
 * of the menu's own scaled logical layout. */
enum { kSettingsOverlayGlyphSize = 8 };

/* Effective interface locale: English when the Unicode backend is unavailable,
 * without changing the persisted preference. Shared by nested host UI views. */
ArUiLocale SettingsOverlay_InterfaceLocale(void);

/* Output-pixel width for centering or framing a text run. Unicode runs use
 * the exact same cached shaping/bounds as DrawGameText when available. */
int SettingsOverlay_GameTextWidth(const char *text, int scale);
/* No-op before the atlas/backend exists. `scale` multiplies the 8x8 cell
 * envelope and `alpha` fades the complete run. */
void SettingsOverlay_DrawGameText(int x, int y, int scale, uint8_t alpha,
                                  const char *text);
/* Fitted and centered in both axes using the host's enhanced interface font,
 * including English ASCII. Returns false when that font cannot draw, so the
 * caller can use its native fallback. Measurement and drawing share a run. */
bool SettingsOverlay_DrawEnhancedLabel(ArRenderRectI bounds, uint8_t alpha,
                                        const char *text);
/* Same run with an explicit horizontal alignment, still vertically centered.
 * Lets a host row sit beside game-localized menu labels. */
bool SettingsOverlay_DrawEnhancedLabelAligned(ArRenderRectI bounds, uint8_t alpha,
                                               const char *text,
                                               ArUiTextAlignment alignment);
/* Draw the ROM dialog frame. Dimensions must be divisible by 8*scale. */
bool SettingsOverlay_DrawGameFrame(ArRenderRectI rect, int scale);

/* Borrow the game's presentation resources for this draw only. Native text
 * remains usable without a game font or any translated text on screen. */
struct ArLocalizationFrame;
typedef struct SettingsOverlayHintAssets {
  bool touch_menu;
  const struct ArLocalizationFrame *frame;
  bool (*label)(ArRenderDevice *, const struct ArLocalizationFrame *, const ArUiTextRun *,
                ArTextSurface *);
  bool (*button)(ArRenderDevice *, ArButtonGlyph, ArRenderTexture *);
} SettingsOverlayHintAssets;
void SettingsOverlay_RenderTitleHint(bool prompt_visible, ArRenderExtentI output,
                                     const SettingsOverlayHintAssets *assets);

/* `game_viewport` is used only to resolve the HUD's "Match game" scale. The
 * menu itself covers the complete render output. */
void SettingsOverlay_Render(ArRenderRectI game_viewport);
void SettingsOverlay_RenderVoxelPreparation(ArRenderRectI game_viewport,
                                             ArRenderExtentI output);

/* Compact report panel for host debug tools. `text` may contain newlines; the
 * initial placement chooses the output half opposite `avoid_point`. */
void SettingsOverlay_RenderDebugPanel(const char *title, const char *text,
                                      ArRenderPointI avoid_point);
void SettingsOverlay_HideDebugPanel(void);

#endif /* AR_SETTINGS_OVERLAY_RENDER_H */
