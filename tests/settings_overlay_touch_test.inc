/* The touch menu (Android), driven through its pointer entry point on a
 * phone-sized software surface in both orientations. Included by
 * settings_overlay_test.c. */

#include "settings_overlay/save_slots/save_slot_menu.h"
#include "settings_overlay/touch/touch_menu.h"
#include "settings_overlay/touch/touch_model.h"

static ArRenderRectI s_touch_viewport;

static void TouchFrame(void) {
  SettingsOverlay_Tick();
  SettingsOverlay_Render(s_touch_viewport);
}

static bool TouchTarget(const char *what, int index, float *x, float *y) {
  return TouchMenu_TargetForTest(what, index, x, y);
}

static bool TouchTap(const char *what, int index) {
  float x = 0, y = 0;
  if (!TouchTarget(what, index, &x, &y)) return false;
  SettingsOverlay_TouchPointer(kOverlayPointer_Down, x, y);
  SettingsOverlay_TouchPointer(kOverlayPointer_Up, x, y);
  TouchFrame();
  return true;
}

static int TouchSectionPosition(const char *label_key) {
  const char *label = ArUiCatalog_Text(SettingsOverlay_InterfaceLocale(), label_key, label_key);
  for (int i = 0; i < OverlayTouch_SectionCount(); i++) {
    OverlayTouchSection section;
    if (OverlayTouch_SectionAt(i, &section) && !strcmp(section.label, label)) return i;
  }
  return -1;
}

/* The first visible, available row of `type` in the open tab, or -1. */
static int TouchRowOfType(SettingType type, OverlayTouchRow *out) {
  for (int i = 0; i < OverlayTouch_RowCount(); i++) {
    OverlayTouchRow row;
    if (!OverlayTouch_RowAt(i, &row) || row.kind != kOverlayTouchRow_Setting || !row.desc ||
        row.desc->type != type || !row.available || !TouchTarget("row", i, NULL, NULL))
      continue;
    if (out) *out = row;
    return i;
  }
  return -1;
}

/* Visit each tab of the open section until one shows a row of `type`. */
static int TouchFindRow(SettingType type, OverlayTouchRow *out) {
  for (int tab = 0; tab < OverlayTouch_TabCount(); tab++) {
    if (tab != OverlayTouch_ActiveTab()) {
      if (!TouchTap("tab", tab)) OverlayTouch_SelectTab(tab);
      TouchFrame();
    }
    const int row = TouchRowOfType(type, out);
    if (row >= 0) return row;
  }
  return -1;
}

static bool TouchOpenSection(const char *label_key) {
  if (OverlayTouch_Screen() != kOverlayTouchScreen_Home) {
    while (OverlayTouch_Screen() != kOverlayTouchScreen_Home &&
           OverlayTouch_Screen() != kOverlayTouchScreen_Closed)
      if (!SettingsOverlay_TouchBack()) break;
    if (OverlayTouch_Screen() == kOverlayTouchScreen_Closed) SettingsOverlay_Open();
    TouchFrame();
  }
  const int position = TouchSectionPosition(label_key);
  CHECK(position >= 0);
  if (position < 0) return false;
  if (!TouchTap("section", position)) {
    /* Below the fold: drag the list up until it shows. */
    for (int i = 0; i < 6 && !TouchTarget("section", position, NULL, NULL); i++) {
      SettingsOverlay_TouchPointer(kOverlayPointer_Down, 0.5f, 0.8f);
      SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.5f, 0.6f);
      SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.5f, 0.4f);
      SettingsOverlay_TouchPointer(kOverlayPointer_Up, 0.5f, 0.4f);
      TouchFrame();
    }
    CHECK(TouchTap("section", position));
  }
  return OverlayTouch_Screen() == kOverlayTouchScreen_Section;
}

/* A stand-in reader for the touch manual page: it records what the touch
 * menu forwards. */
static bool s_touch_manual_open;
static ArRenderRectI s_touch_manual_viewport;
static int s_touch_manual_downs, s_touch_manual_ups, s_touch_manual_zoom;
static int s_touch_manual_moves, s_touch_pinch_downs, s_touch_pinch_moves, s_touch_pinch_ends;
static int s_touch_pinch_x1;

static bool TouchManualOpen(void) { return s_touch_manual_open; }
static bool TouchManualAvailable(void) { return true; }
static void TouchManualClose(void) { s_touch_manual_open = false; }
static void TouchManualRender(ArRenderRectI viewport) { s_touch_manual_viewport = viewport; }
static bool TouchManualPointer(SettingsOverlayPointerPhase phase, int x, int y) {
  (void)x;
  (void)y;
  if (phase == kOverlayPointer_Down) s_touch_manual_downs++;
  if (phase == kOverlayPointer_Move) s_touch_manual_moves++;
  if (phase == kOverlayPointer_Up) s_touch_manual_ups++;
  return true;
}
static void TouchManualZoom(int direction) { s_touch_manual_zoom += direction; }
static void TouchManualPinch(SettingsOverlayPointerPhase phase, int x0, int y0, int x1, int y1) {
  (void)x0;
  (void)y0;
  (void)y1;
  if (phase == kOverlayPointer_Down) s_touch_pinch_downs++;
  if (phase == kOverlayPointer_Move) s_touch_pinch_moves++;
  if (phase == kOverlayPointer_Up || phase == kOverlayPointer_Cancel) s_touch_pinch_ends++;
  s_touch_pinch_x1 = x1;
}

static const SettingsOverlayManualHooks kTouchManualHooks = {
    .available = TouchManualAvailable,
    .is_open = TouchManualOpen,
    .close = TouchManualClose,
    .render = TouchManualRender,
    .handle_pointer = TouchManualPointer,
    .zoom = TouchManualZoom,
    .pinch = TouchManualPinch,
};

static void CheckTouchManual(int width, int height) {
  SettingsOverlay_SetManualHooks(&kTouchManualHooks);
  s_touch_manual_open = true;
  s_touch_manual_downs = s_touch_manual_ups = s_touch_manual_zoom = 0;
  s_touch_pinch_downs = s_touch_pinch_moves = s_touch_pinch_ends = 0;
  s_touch_manual_viewport = (ArRenderRectI){0};
  TouchFrame();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Manual);
  CHECK(SettingsOverlay_TouchOwnsScreen());
  CHECK(!SettingsOverlay_TouchWantsControls());
  /* Full screen, not the game's output rectangle. */
  CHECK(s_touch_manual_viewport.w == width && s_touch_manual_viewport.h == height);
  /* The page takes the finger; the buttons do not pass it on. */
  CHECK(TouchTap("manual-page", 0));
  CHECK(s_touch_manual_downs == 1 && s_touch_manual_ups == 1);
  CHECK(TouchTap("zoom", 1));
  CHECK(TouchTap("zoom", 1));
  CHECK(TouchTap("zoom", -1));
  CHECK(s_touch_manual_zoom == 1);
  CHECK(s_touch_manual_downs == 1);
  /* A second finger on the page pinches: both fingers' moves go to the pinch,
   * not the one-finger pointer, and lifting either ends it. */
  s_touch_manual_moves = 0;
  TouchFrame();
  SettingsOverlay_TouchPointer(kOverlayPointer_Down, 0.4f, 0.5f);
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Down, 0.6f, 0.5f);
  CHECK(s_touch_pinch_downs == 1);
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Move, 0.8f, 0.5f);
  CHECK(s_touch_pinch_x1 == (int)(0.8f * (float)width));
  SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.2f, 0.5f);
  CHECK(s_touch_pinch_moves == 2 && s_touch_manual_moves == 0);
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Up, 0.8f, 0.5f);
  CHECK(s_touch_pinch_ends == 1);
  /* The first finger carries on alone. */
  SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.25f, 0.5f);
  CHECK(s_touch_manual_moves == 1 && s_touch_pinch_moves == 2);
  SettingsOverlay_TouchPointer(kOverlayPointer_Up, 0.25f, 0.5f);
  CHECK(s_touch_manual_downs == 2 && s_touch_manual_ups == 2);
  /* Lifting the first finger first ends the pinch, and the second is then
   * ignored until it lifts. */
  SettingsOverlay_TouchPointer(kOverlayPointer_Down, 0.4f, 0.5f);
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Down, 0.6f, 0.5f);
  SettingsOverlay_TouchPointer(kOverlayPointer_Up, 0.4f, 0.5f);
  CHECK(s_touch_pinch_downs == 2 && s_touch_pinch_ends == 2);
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Move, 0.7f, 0.5f);
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Up, 0.7f, 0.5f);
  CHECK(s_touch_pinch_moves == 2 && s_touch_pinch_ends == 2);
  /* A second finger with no first on the page pinches nothing. */
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Down, 0.6f, 0.5f);
  SettingsOverlay_TouchSecondPointer(kOverlayPointer_Up, 0.6f, 0.5f);
  CHECK(s_touch_pinch_downs == 2);
  /* Back closes the reader, back to the menu it was opened from. */
  CHECK(SettingsOverlay_TouchBack());
  CHECK(!s_touch_manual_open);
  TouchFrame();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Home);
  /* So does its close button. */
  s_touch_manual_open = true;
  TouchFrame();
  CHECK(TouchTap("manual-close", 0));
  CHECK(!s_touch_manual_open);
  SettingsOverlay_SetManualHooks(NULL);
  TouchFrame();
}

static void TouchDrag(float from, float to) {
  SettingsOverlay_TouchPointer(kOverlayPointer_Down, 0.5f, from);
  SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.5f, from + (to - from) * 0.5f);
  SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.5f, to);
  for (int frame = 0; frame < 3; frame++) TouchFrame();
  SettingsOverlay_TouchPointer(kOverlayPointer_Up, 0.5f, to);
  TouchFrame();
}

/* Scroll the open list (to the top, then down) until `what` is on screen. */
static bool TouchScrollTo(const char *what, int index) {
  for (int i = 0; i < 6 && !TouchTarget(what, index, NULL, NULL); i++) TouchDrag(0.35f, 0.8f);
  for (int i = 0; i < 10 && !TouchTarget(what, index, NULL, NULL); i++) TouchDrag(0.8f, 0.35f);
  return TouchTarget(what, index, NULL, NULL);
}

static void CheckMenuLayoutSwitch(void) {
  CHECK(TouchOpenSection("overlay.section.video"));
  OverlayTouch_SelectTab(0);
  TouchFrame();
  int index = -1;
  for (int i = 0; i < OverlayTouch_RowCount(); ++i) {
    OverlayTouchRow row;
    if (OverlayTouch_RowAt(i, &row) && row.desc && !strcmp(row.desc->key, "settings_menu_layout"))
      index = i;
  }
  CHECK(index >= 0 && TouchScrollTo("row", index));
  CHECK(TouchTap("row", index));
  CHECK(TouchTap("option", kSettingsMenuLayout_Classic));
  CHECK(g_settings.settings_menu_layout == kSettingsMenuLayout_Classic);
  CHECK(!SettingsOverlay_TouchOwnsScreen());
  CHECK(SettingsOverlay_TouchWantsControls());
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "settings_menu_layout"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  TouchFrame();
  CHECK(g_settings.settings_menu_layout == kSettingsMenuLayout_Touch);
  CHECK(SettingsOverlay_TouchOwnsScreen() && !SettingsOverlay_TouchWantsControls());
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "settings_menu_layout"));
  CHECK(TouchTap("row", index));
  CHECK(TouchTap("option", kSettingsMenuLayout_Auto));
  CHECK(g_settings.settings_menu_layout == kSettingsMenuLayout_Auto);
  CHECK(SettingsOverlay_TouchOwnsScreen()); /* Android default. */

  SettingsOverlay_SetDefaultTouchMode(false);
  TouchFrame();
  CHECK(!SettingsOverlay_TouchOwnsScreen()); /* Desktop default. */
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  TouchFrame();
  CHECK(g_settings.settings_menu_layout == kSettingsMenuLayout_Touch);
  CHECK(SettingsOverlay_TouchOwnsScreen());
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "settings_menu_layout"));
  CHECK(TouchTap("row", index));
  CHECK(TouchTap("option", kSettingsMenuLayout_Auto));
  CHECK(!SettingsOverlay_TouchOwnsScreen());
  SettingsOverlay_SetDefaultTouchMode(true);
}

/* The setup row whose label starts the catalog text of `key` (touch rows
 * drop a trailing "..."), or -1. */
static int TouchSlotRow(const char *key) {
  const char *text = ArUiCatalog_Text(SettingsOverlay_InterfaceLocale(), key, key);
  for (int i = 0; i < OverlayTouch_RowCount(); i++) {
    OverlayTouchRow row;
    if (OverlayTouch_RowAt(i, &row) && row.label[0] &&
        !strncmp(row.label, text, strlen(row.label)))
      return i;
  }
  return -1;
}

static bool TouchTapSlotRow(const char *key) {
  const int row = TouchSlotRow(key);
  return row >= 0 && TouchScrollTo("row", row) && TouchTap("row", row);
}

/* The save slots: the list, a slot's page and its tabs, Advanced, and a new
 * game's setup, seed pad, options, regions and start, all by touch. */
static void CheckTouchSlots(void) {
  const SettingsOverlaySaveSlotHooks hooks = {
      .scan = FakeSlotsScan, .draft = FakeSlotDraft, .view = FakeSlotView, .start = FakeSlotStart};
  const bool debug = g_settings.show_debug_settings;
  g_settings.show_debug_settings = true;
  slot_start_calls = 0;
  slot_start_succeeds = false;
  slot_empty_fingerprint = 222;
  SettingsOverlay_SetSaveSlotHooks(&hooks);
  TouchFrame();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Home);
  const int save = TouchSectionPosition("overlay.section.save");
  CHECK(TouchScrollTo("section", save) && TouchTap("section", save));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Slots);
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_List);
  CHECK(SettingsOverlay_TouchOwnsScreen() && !SettingsOverlay_TouchWantsControls());
  SaveSlotTouchCard card;
  CHECK(SaveSlotMenu_TouchCard(0, &card) && card.active && !strcmp(card.name, "ASTRA"));
  CHECK(SaveSlotMenu_TouchCard(2, &card) && !card.active && !strcmp(card.name, "LUNA"));

  /* Another campaign: details by tab, and switching asks first. */
  CHECK(TouchScrollTo("slot", 2) && TouchTap("slot", 2));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Slot);
  SaveSlotTouchLine lines[96];
  CHECK(SaveSlotMenu_TouchLines(lines, 96) > 3);
  CHECK(TouchTap("tab", 1));
  CHECK(SaveSlotMenu_TouchActiveTab() == 1 && SaveSlotMenu_TouchNote());
  CHECK(TouchTap("slot-primary", 0));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Decision);
  CHECK(TouchTap("cancel", 0));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Slot && slot_start_calls == 0);
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_List);

  /* Back from the list is Home, and Home's rows are live again. */
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Home && !SaveSlotMenu_Active());
  CHECK(!TouchTarget("slot", 0, NULL, NULL));
  CHECK(TouchOpenSection("overlay.section.system"));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Section && !SaveSlotMenu_Active());
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(TouchScrollTo("section", save) && TouchTap("section", save));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_List);

  /* The active campaign has nothing to switch to. */
  CHECK(TouchScrollTo("slot", 0) && TouchTap("slot", 0));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Slot);
  CHECK(!TouchTarget("slot-primary", 0, NULL, NULL));
  CHECK(TouchTap("back", 0));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_List);

  /* Advanced is the settings page for the active save; Back returns here. */
  CHECK(TouchScrollTo("slot-advanced", 0) && TouchTap("slot-advanced", 0));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Section);
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Slots &&
        SaveSlotMenu_TouchPage() == kSaveSlotTouch_List);

  /* An empty slot opens a new game's setup. */
  CHECK(TouchScrollTo("slot", 1) && TouchTap("slot", 1));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Setup);
  if (TouchSlotRow("slots.seed") < 0) CHECK(TouchTapSlotRow("slots.type"));
  CHECK(TouchTapSlotRow("slots.seed"));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Seed);
  CHECK(TouchTap("seed-key", 10));  /* clear */
  CHECK(TouchTap("seed-key", 0));   /* no leading zero */
  CHECK(TouchTap("seed-key", 1));
  CHECK(TouchTap("seed-key", 2));
  CHECK(TouchTap("seed-key", 3));
  CHECK(TouchTap("seed-key", 4));
  CHECK(TouchTap("seed-key", 11)); /* erase the 4 */
  CHECK(TouchTap("seed-done", 0));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Setup && SaveSlotMenu_TouchSeed() == 123);
  /* Back on the pad keeps the old seed. */
  CHECK(TouchTapSlotRow("slots.seed"));
  CHECK(TouchTap("seed-key", 9));
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Setup && SaveSlotMenu_TouchSeed() == 123);

  /* Options and regions are picked from sheets. */
  CHECK(TouchTapSlotRow("slots.options"));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Options);
  OverlayTouchRow row;
  CHECK(OverlayTouch_RowAt(0, &row) && row.kind == kOverlayTouchRow_Regional);
  char before[192];
  snprintf(before, sizeof(before), "%s", row.value);
  CHECK(TouchTap("row", 0));
  CHECK(TouchTarget("option", 1, NULL, NULL));
  int values[64], current = -1;
  const char *labels[64];
  CHECK(SaveSlotMenu_TouchOptions(0, values, labels, 64, &current) >= 2);
  const int pick = values[0] == current ? 1 : 0;
  CHECK(TouchTap("option", pick));
  CHECK(OverlayTouch_RowAt(0, &row) && strcmp(row.value, before));
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(TouchTapSlotRow("slots.starting_regions"));
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Regions);
  CHECK(OverlayTouch_TabCount() == kOverlayRegionPage_Count);
  CHECK(TouchTap("row", 0));
  CHECK(TouchTarget("option", 0, NULL, NULL) && TouchTarget("more", 0, NULL, NULL));
  CHECK(TouchTap("done", 0));
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(SaveSlotMenu_TouchPage() == kSaveSlotTouch_Setup);

  /* Start asks, a failure is reported in place, and a retry restarts. */
  CHECK(TouchTapSlotRow("slots.start"));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Decision);
  CHECK(TouchTap("accept", 0));
  CHECK(slot_start_calls == 1 && slot_started_draft.randomizer.seed == 123);
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Slots && SaveSlotMenu_TouchError());
  slot_start_succeeds = true;
  CHECK(TouchTapSlotRow("slots.start"));
  CHECK(TouchTap("accept", 0));
  CHECK(slot_start_calls == 2 && !SettingsOverlay_IsOpen());

  slot_start_succeeds = false;
  slot_empty_fingerprint = 222;
  g_settings.show_debug_settings = debug;
  SettingsOverlay_SetSaveSlotHooks(NULL);
  SettingsOverlay_Open();
  TouchFrame();
}

static void CheckTouchMenuAt(const uint8_t *rom, size_t rom_size, int width, int height) {
  SDL_Surface *surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_ARGB8888);
  SDL_Renderer *renderer = surface ? SDL_CreateSoftwareRenderer(surface) : NULL;
  CHECK(renderer != NULL);
  if (!renderer) {
    SDL_DestroySurface(surface);
    return;
  }
  ArRenderDevice device = {0};
  ArSdlRenderBackend backend = {0};
  CHECK(ArSdlRenderBackend_Bind(&device, &backend, renderer));
  CHECK(SettingsOverlay_Init(&device, NULL, rom, rom_size));
  s_touch_viewport = (ArRenderRectI){0, 0, width, height};
  SettingsOverlay_SetDefaultTouchMode(true);
  SettingsOverlay_SetTouchDensityForTest(2.75f);

  SettingsOverlay_Open();
  TouchFrame();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Home);
  CHECK(SettingsOverlay_TouchOwnsScreen());
  CHECK(!SettingsOverlay_TouchWantsControls());
  {
    /* The page is drawn: the touch background, not the classic panels. */
    Uint8 r = 0, g = 0, b = 0, a = 0;
    CHECK(SDL_FlushRenderer(renderer));
    CHECK(SDL_ReadSurfacePixel(surface, width - 2, height - 2, &r, &g, &b, &a));
    CHECK(r == 12 && g == 16 && b == 24);
  }

  CHECK(TouchOpenSection("overlay.section.controls"));
  OverlayTouch_SelectTab(0);
  TouchFrame();
  int tester = -1;
  for (int i = 0; i < OverlayTouch_RowCount(); ++i) {
    OverlayTouchRow row;
    if (OverlayTouch_RowAt(i, &row) && row.desc && !strcmp(row.desc->key, "input_test_sticks"))
      tester = i;
  }
  CHECK(tester >= 0 && TouchScrollTo("row", tester) && TouchTap("row", tester));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_StickTester);
  CHECK(!TouchTarget("row", tester, NULL, NULL));
  CHECK(TouchTap("stick-done", 0));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Section);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "input_test_sticks"));
  CHECK(TouchTap("row", tester));
  CHECK(SettingsOverlay_TouchBack());
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Section);
  SettingsOverlay_Close();
  SettingsOverlay_Open();
  TouchFrame();

  /* A bool row toggles on tap, and back. */
  CHECK(TouchOpenSection("overlay.section.audio"));
  OverlayTouchRow row;
  int index = TouchFindRow(kSettingType_Bool, &row);
  CHECK(index >= 0);
  if (index >= 0) {
    long before = 0, after = 0;
    CHECK(Settings_GetLong(row.desc, &before));
    CHECK(TouchTap("row", index));
    CHECK(Settings_GetLong(row.desc, &after) && after == !before);
    CHECK(TouchTap("row", index));
    CHECK(Settings_GetLong(row.desc, &after) && after == before);
  }

  /* An enum row opens a picker; choosing applies and closes it. */
  CHECK(TouchOpenSection("overlay.section.video"));
  index = TouchFindRow(kSettingType_Enum, &row);
  CHECK(index >= 0);
  if (index >= 0) {
    long before = 0, after = 0;
    CHECK(Settings_GetLong(row.desc, &before));
    CHECK(TouchTap("row", index));
    CHECK(TouchTarget("option", 0, NULL, NULL));
    long values[64];
    const int count = OverlayTouch_EnumValues(row.desc, values, 64);
    CHECK(count >= 2);
    int choice = 0;
    while (choice < count - 1 && values[choice] == before) choice++;
    if (TouchTarget("option", choice, NULL, NULL)) {
      CHECK(TouchTap("option", choice));
      CHECK(Settings_GetLong(row.desc, &after) && after == values[choice]);
      CHECK(!TouchTarget("option", 0, NULL, NULL));
    }
    /* Back closes a sheet before it leaves the page. */
    CHECK(TouchTap("row", index));
    CHECK(TouchTarget("option", 0, NULL, NULL));
    CHECK(SettingsOverlay_TouchBack());
    TouchFrame();
    CHECK(!TouchTarget("option", 0, NULL, NULL));
    CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Section);
    Settings_SetLong(row.desc, before);
  }

  /* An int row: steps, the slider's left stop, then Done. */
  index = TouchFindRow(kSettingType_Int, &row);
  if (index < 0 && TouchOpenSection("overlay.section.audio"))
    index = TouchFindRow(kSettingType_Int, &row);
  CHECK(index >= 0);
  if (index >= 0) {
    long before = 0, after = 0;
    CHECK(Settings_GetLong(row.desc, &before));
    CHECK(TouchTap("row", index));
    float x = 0, y = 0;
    CHECK(TouchTarget("slider", 0, &x, &y));
    /* Dragged past the track's left end, it holds the lowest stop. */
    SettingsOverlay_TouchPointer(kOverlayPointer_Down, x, y);
    SettingsOverlay_TouchPointer(kOverlayPointer_Move, x * 0.5f, y);
    SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.0f, y);
    SettingsOverlay_TouchPointer(kOverlayPointer_Up, 0.0f, y);
    TouchFrame();
    CHECK(Settings_GetLong(row.desc, &after) && after == row.desc->minval);
    CHECK(TouchTap("step", 1));
    const long step = row.desc->step > 0 ? row.desc->step : 1;
    /* A scale's 0 stop steps from the value it stands for. */
    CHECK(Settings_GetLong(row.desc, &after) && after >= row.desc->minval + step);
    CHECK(TouchTap("done", 0));
    CHECK(!TouchTarget("slider", 0, NULL, NULL));
    Settings_SetLong(row.desc, before);
  }

  /* Dragging the list scrolls it: the first row moves up. */
  {
    TouchFrame();
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    const int first = OverlayTouch_RowCount() > 0 ? 0 : -1;
    int probe = first;
    while (probe >= 0 && probe < OverlayTouch_RowCount() && !TouchTarget("row", probe, &x0, &y0))
      probe++;
    if (probe >= 0 && probe < OverlayTouch_RowCount() && OverlayTouch_RowCount() > 12) {
      SettingsOverlay_TouchPointer(kOverlayPointer_Down, 0.5f, 0.85f);
      SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.5f, 0.80f);
      SettingsOverlay_TouchPointer(kOverlayPointer_Move, 0.5f, 0.75f);
      SettingsOverlay_TouchPointer(kOverlayPointer_Up, 0.5f, 0.75f);
      TouchFrame();
      CHECK(!TouchTarget("row", probe, &x1, &y1) || y1 < y0);
    }
  }

  /* A gamepad rebind brings the on-screen controls back; Back cancels it. */
  CHECK(TouchOpenSection("overlay.section.controls"));
  bool found_pad = false;
  for (int tab = 0; tab < OverlayTouch_TabCount() && !found_pad; tab++) {
    OverlayTouch_SelectTab(tab);
    TouchFrame();
    index = TouchRowOfType(kSettingType_Binding, &row);
    if (index < 0) continue;
    CHECK(TouchTap("row", index));
    CHECK(OverlayTouch_CaptureDesc() == row.desc);
    if (OverlayTouch_CaptureIsGamepad()) {
      found_pad = true;
      CHECK(SettingsOverlay_TouchWantsControls());
      CHECK(TouchTarget("capture-cancel", 0, NULL, NULL));
    }
    CHECK(SettingsOverlay_TouchBack());
    CHECK(OverlayTouch_CaptureDesc() == NULL);
    TouchFrame();
  }
  CHECK(found_pad);

  /* Back walks out: page, home, closed. */
  CHECK(SettingsOverlay_TouchBack());
  TouchFrame();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Home);
  CheckTouchManual(width, height);
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Home);
  CheckTouchSlots();
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Home);
  CHECK(TouchTap("close", 0));
  CHECK(!SettingsOverlay_IsOpen());
  CHECK(!SettingsOverlay_TouchOwnsScreen());

  SettingsOverlay_Open();
  TouchFrame();
  CheckMenuLayoutSwitch();
  SettingsOverlay_Close();
  SettingsOverlay_SetDefaultTouchMode(false);
  SettingsOverlay_SetTouchDensityForTest(0.0f);
  SettingsOverlay_Destroy();
  ArRenderDevice_Reset(&device);
  SDL_DestroyRenderer(renderer);
  SDL_DestroySurface(surface);
}

static void CheckTouchMenu(void) {
  size_t rom_size = 0;
  uint8_t *rom = ReadOptionalRom(&rom_size);
  CheckTouchMenuAt(rom, rom_size, 1080, 2400);
  CheckTouchMenuAt(rom, rom_size, 2400, 1080);
  free(rom);
}
