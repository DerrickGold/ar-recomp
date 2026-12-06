#ifndef AR_TOUCH_MENU_H
#define AR_TOUCH_MENU_H
/* The touch interface's pages, sheets and gestures, drawn in window pixels
 * over the settings shell's own state (touch_model.h). The public switches
 * and pointer entry points are in settings_overlay.h.
 * Phase: host (main thread). */

#include <stdbool.h>
#include <SDL3/SDL.h>

/* Draws the current touch screen. False when that screen has no touch
 * version, so the classic menu draws instead. The full output must be the
 * current target; `window` may be NULL (tests). */
bool TouchMenu_Render(SDL_Window *window, int output_width, int output_height);
/* Forget sheets, scrolling and the pointer: the overlay opened or closed. */
void TouchMenu_Reset(bool focus_selection);
/* Show controller or keyboard focus. Returns true when the input dismisses
 * a pointer-operated sheet. */
bool TouchMenu_BeginNavInput(void);

/* Test seam: the centre of a target drawn last frame, normalized to the
 * window. `what` names its kind ("row", "option", "back", ...); `index`
 * picks a row, tab or section, the nth option, or a step's direction. */
bool TouchMenu_TargetForTest(const char *what, int index, float *x, float *y);

#endif /* AR_TOUCH_MENU_H */
