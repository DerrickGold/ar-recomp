#ifndef AR_SAVE_SLOT_MENU_H
#define AR_SAVE_SLOT_MENU_H
/* Save-slot UI owns reviewed slot copies, the new-game draft and confirmation
 * state. Navigation requests leave the containing overlay in charge of its
 * section/row/tab history. Tests: settings_overlay_test.c. */
#include <stdbool.h>
#include "settings_overlay/menu_input.h"

struct MenuLayout;
struct SettingDesc;
struct SettingsOverlaySaveSlotHooks;

typedef enum SaveSlotMenuNavResult {
  kSaveSlotMenuNav_Unhandled,
  kSaveSlotMenuNav_Handled,
  kSaveSlotMenuNav_OpenEditor,
  kSaveSlotMenuNav_ReturnToParent,
  kSaveSlotMenuNav_CloseOverlay,
} SaveSlotMenuNavResult;

void SaveSlotMenu_SetHooks(const struct SettingsOverlaySaveSlotHooks *hooks);
bool SaveSlotMenu_Available(void);
bool SaveSlotMenu_Open(bool randomized);
void SaveSlotMenu_Close(void);
void SaveSlotMenu_Refresh(void);
bool SaveSlotMenu_Active(void);
bool SaveSlotMenu_DecisionActive(void);
SaveSlotMenuNavResult SaveSlotMenu_HandleNav(MenuNav nav, bool repeat);
void SaveSlotMenu_Draw(const struct MenuLayout *layout);
const char *SaveSlotMenu_SelectedKey(void);
void SaveSlotMenu_TabState(int *active_tab, int *tab_count);

/* Advanced uses the overlay's settings rows, with the same reviewed active
 * slot. Returning rescans storage; confirming rejects stale slot fingerprints. */
bool SaveSlotMenu_ReturnFromEditor(void);
const char *SaveSlotMenu_EditorTitle(void);
/* Reuse the manager's slot column while the shell renders Advanced's rows. */
bool SaveSlotMenu_DrawEditorSidebar(const struct MenuLayout *layout, int width, int height);
bool SaveSlotMenu_EditorRowVisible(const struct SettingDesc *desc);
bool SaveSlotMenu_ConfirmEditorAction(const struct SettingDesc *desc);

/* ── Touch interface ─────────────────────────────────────────────────────
 * The touch menu's view of these screens (settings_overlay/touch). Reads are
 * copies; every action ends in the same operations the keyboard path uses. */
typedef enum SaveSlotTouchPage {
  kSaveSlotTouch_None,
  kSaveSlotTouch_List,     /* every slot */
  kSaveSlotTouch_Slot,     /* one slot's details and its action */
  kSaveSlotTouch_Setup,    /* a new game's settings */
  kSaveSlotTouch_Seed,     /* typing the randomizer seed */
  kSaveSlotTouch_Options,  /* the new game's randomizer recipe */
  kSaveSlotTouch_Regions,  /* the new game's starting regional rules */
} SaveSlotTouchPage;

typedef struct SaveSlotTouchCard {
  char name[128];
  char note[64];   /* when it was saved, or why it is empty */
  bool active;     /* the campaign being played */
  bool selected;   /* the keyboard's selection */
} SaveSlotTouchCard;

typedef struct SaveSlotTouchLine {
  char label[160];
  char value[256];
} SaveSlotTouchLine;

typedef enum SaveSlotTouchRowKind {
  kSaveSlotTouchRow_Action,  /* a tap does it (game type, new seed) */
  kSaveSlotTouchRow_Link,    /* a tap opens a page */
  kSaveSlotTouchRow_Choice,  /* a tap offers SaveSlotMenu_TouchOptions */
  kSaveSlotTouchRow_Start,   /* the new game's start button */
} SaveSlotTouchRowKind;

typedef struct SaveSlotTouchRow {
  SaveSlotTouchRowKind kind;
  char label[192];
  char value[192];
  char help[1024];
  bool focused;
} SaveSlotTouchRow;

SaveSlotTouchPage SaveSlotMenu_TouchPage(void);
const char *SaveSlotMenu_TouchTitle(void);
int SaveSlotMenu_TouchTabCount(void);
const char *SaveSlotMenu_TouchTabLabel(int tab);
int SaveSlotMenu_TouchActiveTab(void);
void SaveSlotMenu_TouchSelectTab(int tab);
/* The list. Choosing an empty slot opens its new-game setup; any other opens
 * its page. */
bool SaveSlotMenu_TouchCard(int slot, SaveSlotTouchCard *out);
void SaveSlotMenu_TouchChooseSlot(int slot);
SaveSlotMenuNavResult SaveSlotMenu_TouchAdvanced(void);
/* The slot page: its detail lines for the current tab, or a message in their
 * place; a note above them; the action button and pressing it. */
int SaveSlotMenu_TouchLines(SaveSlotTouchLine *lines, int capacity);
const char *SaveSlotMenu_TouchMessage(void);
const char *SaveSlotMenu_TouchNote(void);
const char *SaveSlotMenu_TouchAction(bool *enabled);
void SaveSlotMenu_TouchPrimary(void);
/* The last failure (reading, drafting, starting), or NULL. */
const char *SaveSlotMenu_TouchError(void);
/* Setup, Options and Regions rows. */
int SaveSlotMenu_TouchRowCount(void);
bool SaveSlotMenu_TouchRow(int index, SaveSlotTouchRow *out);
bool SaveSlotMenu_TouchFocusRow(int index);
void SaveSlotMenu_TouchActivateRow(int index);
/* A Choice row's values and their labels (valid until the next call), and
 * `current`, the value in force. */
int SaveSlotMenu_TouchOptions(int index, int *values, const char **labels, int capacity,
                              int *current);
void SaveSlotMenu_TouchChoose(int index, int value);
void SaveSlotMenu_TouchRowDetails(int index);
/* The seed page: the draft's seed, and keeping a typed one (back to setup). */
unsigned SaveSlotMenu_TouchSeed(void);
void SaveSlotMenu_TouchSetSeed(unsigned seed);
/* A pending question: its text, and which answer Confirm gives. */
bool SaveSlotMenu_TouchDecision(const char **title, const char **body, const char **accept,
                                bool *notice, bool *accept_selected);
void SaveSlotMenu_TouchSelectAnswer(bool accept);
#endif
