#ifndef AR_TOUCH_CONTROLS_H
#define AR_TOUCH_CONTROLS_H

#include <stdbool.h>
#include <SDL3/SDL.h>

#include "render/render_types.h"

/* On-screen SNES pad for touchscreens. The D-pad, face buttons, shoulders and
 * Select/Start report fixed buttons on an SDL virtual gamepad. Gameplay,
 * settings navigation and rebinding all use the ordinary gamepad bindings.
 * Menu remains a reserved host control so rebinding cannot strand the player.
 *
 * Shown on Android handhelds, and on other platforms after the first direct
 * touch. Hidden while a gamepad is connected. Over the game they fade out
 * after a while untouched or on keyboard/controller input, and return on the
 * next touch; in a portrait split they keep their own strip below the game. */

/* Main-thread session lifetime, around InputMap's lifetime. */
void TouchControls_Init(void);
/* On-screen controls register a virtual pad, but expose a dedicated MENU key. */
bool TouchControls_HasMenuButton(void);
void TouchControls_Shutdown(void);

/* Consumes finger events (returns true for them), publishing gamepad events
 * back onto the SDL queue. Also observes hotplug and focus loss. */
bool TouchControls_HandleEvent(const SDL_Event *event);
/* Identify button events from the on-screen gamepad. */
bool TouchControls_IsButtonEvent(const SDL_Event *event);
/* The originating finger-event timestamp, when available for a virtual edge. */
Uint64 TouchControls_ButtonSourceTime(const SDL_Event *event);
/* Changes when the touch controls enqueue a batch of virtual-pad edges. */
unsigned TouchControls_ButtonGeneration(void);
/* Reserved Menu button events bypass device gating and binding capture. */
bool TouchControls_IsMenuEvent(const SDL_Event *event);

/* Whether a touch at this normalized window point would land on a control
 * (or in their own strip below a portrait game). */
bool TouchControls_HitTest(float x, float y);
/* Let go of every held control, as if all fingers lifted. */
void TouchControls_ReleaseAll(void);

/* Draws in physical output pixels; call from the host UI pass. Hidden while
 * the touch menu owns the screen, unless it asks for the controls. */
void TouchControls_Draw(ArRenderExtentI output_size);

#endif /* AR_TOUCH_CONTROLS_H */
