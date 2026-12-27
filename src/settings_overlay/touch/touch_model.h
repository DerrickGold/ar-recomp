#ifndef AR_TOUCH_MODEL_H
#define AR_TOUCH_MODEL_H
/* The settings shell as the touch interface sees it: read-only views of the
 * sections, tabs and rows, and thin actions that end in the shell's own
 * operations, so setting rules, confirmations and saving live in one place.
 * Rows are addressed by descriptor: a list that changes under an open sheet
 * never redirects an edit to a neighbouring row.
 * Phase: host (main thread). Implemented in settings_overlay.c. */

#include <stdbool.h>
#include <stddef.h>

#include "app/settings.h"
#include "render/render_types.h"
#include "settings_overlay/settings_overlay.h"
#include "settings_overlay/settings_overlay_artwork.h"

/* What the open overlay is showing, derived from the shell's state. */
typedef enum OverlayTouchScreen {
  kOverlayTouchScreen_Closed,
  kOverlayTouchScreen_Home,      /* the section list */
  kOverlayTouchScreen_Section,   /* one section's tabs and rows */
  kOverlayTouchScreen_Decision,  /* a yes/no question or a notice */
  kOverlayTouchScreen_Details,   /* read-only long text */
  kOverlayTouchScreen_StickTester,
  kOverlayTouchScreen_Manual,    /* the manual reader, full screen */
  kOverlayTouchScreen_Slots,     /* the save slots: SaveSlotMenu_Touch* */
  kOverlayTouchScreen_Classic,   /* no touch version: the classic menu */
} OverlayTouchScreen;

typedef struct OverlayTouchSection {
  const char *label;  /* localized */
  const char *blurb;  /* localized */
  SettingsOverlayIcon icon;
} OverlayTouchSection;

typedef enum OverlayTouchRowKind {
  kOverlayTouchRow_Heading,       /* presentation only */
  kOverlayTouchRow_Setting,       /* a registry descriptor */
  kOverlayTouchRow_Regional,      /* a campaign rule; see the regional calls */
  kOverlayTouchRow_SectionReset,  /* resets every tab of the section */
  kOverlayTouchRow_Slot,          /* a new game's setup row: OverlayTouch_SlotActivate */
} OverlayTouchRowKind;

typedef struct OverlayTouchRow {
  OverlayTouchRowKind kind;
  const SettingDesc *desc;  /* Setting rows only */
  int index;                /* position in the current tab */
  char label[192];
  char value[192];          /* formatted current value; may be empty */
  char help[1024];
  bool available;
  bool preset_match;        /* Muted appearance only, still interactive. */
  bool divider_before;
  bool restart;             /* takes effect after a restart */
  bool focused;             /* the shell's selected row */
  bool chevron;             /* Slot rows: opens a page */
  bool primary;             /* Slot rows: the page's main button */
} OverlayTouchRow;

bool OverlayTouch_SaveSetupRequired(void);
OverlayTouchScreen OverlayTouch_Screen(void);

int OverlayTouch_SectionCount(void);
int OverlayTouch_ActiveSection(void);
bool OverlayTouch_SectionAt(int position, OverlayTouchSection *out);
void OverlayTouch_OpenSection(int position);
const char *OverlayTouch_SectionTitle(void);
SettingsOverlayIcon OverlayTouch_SectionIcon(void);

int OverlayTouch_TabCount(void);
const char *OverlayTouch_TabLabel(int position);
int OverlayTouch_ActiveTab(void);
void OverlayTouch_SelectTab(int position);

int OverlayTouch_RowCount(void);
bool OverlayTouch_RowAt(int index, OverlayTouchRow *out);
/* Move the shell's selection; false when the row is gone or unselectable. */
bool OverlayTouch_FocusDesc(const SettingDesc *desc);
bool OverlayTouch_FocusRow(int index);

/* These act on the focused row. Step on an Int row starts the shell's
 * hold-to-accelerate; EndStep releases it and saves. */
void OverlayTouch_Activate(void);
void OverlayTouch_Step(int direction);
void OverlayTouch_EndStep(void);
void OverlayTouch_Reset(void);
/* Pick a value directly (enum picker, int slider). Applies and saves. */
void OverlayTouch_SetValue(const SettingDesc *desc, long value);
/* A slider drag: applies live, saves once at EndDrag. */
void OverlayTouch_DragValue(const SettingDesc *desc, long value);
void OverlayTouch_EndDrag(void);
/* The value a row shows for `value`, localized. */
void OverlayTouch_FormatValue(const SettingDesc *desc, long value, char *out, size_t capacity);
/* Values an enum row offers on this platform, in order; returns the count. */
int OverlayTouch_EnumValues(const SettingDesc *desc, long *values, int capacity);
/* The section reset, without the keyboard path's press-twice arm: the touch
 * interface asks first with its own dialog. */
void OverlayTouch_ResetSection(void);

/* Campaign-rule rows: the values a row offers, choosing one (which may raise
 * the rule advisory as a decision), and its long explanation. */
int OverlayTouch_RegionalOptions(int index, int *values, const char **labels, int capacity,
                                 int *current);
void OverlayTouch_RegionalChoose(int index, int value);
void OverlayTouch_RegionalDetails(int index);

void OverlayTouch_Back(void);
void OverlayTouch_Close(void);

/* Transient feedback (applied, restart required, unavailable...). */
const char *OverlayTouch_Status(void);
void OverlayTouch_SetStatus(const char *text);

bool OverlayTouch_Decision(const char **title, const char **body, const char **accept,
                           bool *notice, bool *accept_selected);
void OverlayTouch_AnswerDecision(bool accept);

bool OverlayTouch_Details(const char **title, const char **body);
void OverlayTouch_CloseDetails(void);

/* Text entry for Mask/Custom rows (the soft keyboard is the shell's). */
bool OverlayTouch_Editing(const SettingDesc **desc, const char **buffer);
void OverlayTouch_CommitEdit(void);
void OverlayTouch_CancelEdit(void);
/* (Re)open the soft keyboard with the field at `field` (window pixels). */
void OverlayTouch_ShowKeyboard(int x, int y, int w, int h);

/* An armed binding row waiting for a key or button. */
const SettingDesc *OverlayTouch_CaptureDesc(void);
bool OverlayTouch_CaptureIsGamepad(void);
void OverlayTouch_CancelCapture(void);

/* The manual reader (kOverlayTouchScreen_Manual): drawn over `viewport`,
 * driven in its pixels, zoomed by the corner buttons, closed back to the
 * menu. */
void OverlayTouch_ManualRender(ArRenderRectI viewport);
void OverlayTouch_ManualPointer(SettingsOverlayPointerPhase phase, int x, int y);
void OverlayTouch_ManualPinch(SettingsOverlayPointerPhase phase, int x0, int y0, int x1, int y1);
void OverlayTouch_ManualZoom(int direction);
void OverlayTouch_ManualClose(void);

/* The save slots (kOverlayTouchScreen_Slots). Their pages and actions are
 * save_slot_menu.h's SaveSlotMenu_Touch* calls; on the Setup, Options and
 * Regions pages the tab, row and Regional* calls above address the slot
 * menu's rows (Options and Regions rows are Regional rows). These two need
 * the shell: a setup row's action, and the hand-off to the Advanced tools. */
void OverlayTouch_SlotActivate(int index);
void OverlayTouch_SlotAdvanced(void);

/* Localized interface text by catalog key. */
const char *OverlayTouch_Text(const char *key);
const char *OverlayTouch_PresetDescription(int preset);

#endif /* AR_TOUCH_MODEL_H */
