/* Touch model: the shell's state and operations for the touch interface
 * (touch/touch_model.h). Included by settings_overlay.c so it shares the
 * shell's private navigation state without exporting it; every action ends in
 * the same operations the keyboard and gamepad paths use. */

#include "settings_overlay/touch/touch_model.h"

static bool s_default_touch_mode;

void SettingsOverlay_SetDefaultTouchMode(bool enabled) { s_default_touch_mode = enabled; }

bool SettingsOverlay_TouchMode(void) {
  switch (g_settings.settings_menu_layout) {
    case kSettingsMenuLayout_Classic: return false;
    case kSettingsMenuLayout_Touch: return true;
    default: return s_default_touch_mode;
  }
}

/* Sections and tabs are addressed by their VISIBLE position, like the rows
 * the classic menu draws. */
static int SectionAtVisiblePosition(int position) {
  for (int section = 0; section < kSectionCount; section++) {
    if (SectionHidden(section)) continue;
    if (position-- == 0) return section;
  }
  return -1;
}

static int TabAtVisiblePosition(int position) {
  for (int tab = 0; tab < ActiveSection()->tab_count; tab++) {
    if (RawTabHidden(s_section, tab)) continue;
    if (position-- == 0) return tab;
  }
  return -1;
}

/* The slot menu's Setup, Options or Regions page: the row calls are its. */
static bool SlotRows(void) {
  if (!SaveSlotMenu_Active()) return false;
  const SaveSlotTouchPage page = SaveSlotMenu_TouchPage();
  return page == kSaveSlotTouch_Setup || page == kSaveSlotTouch_Options ||
         page == kSaveSlotTouch_Regions;
}

bool OverlayTouch_SaveSetupRequired(void) { return s_save_setup_required; }

OverlayTouchScreen OverlayTouch_Screen(void) {
  if (!s_open) return kOverlayTouchScreen_Closed;
  if (ManualIsOpen())
    return s_manual_hooks.handle_pointer && s_manual_hooks.render ? kOverlayTouchScreen_Manual
                                                                  : kOverlayTouchScreen_Classic;
  if (s_decision.result == kOverlayDecision_Pending) return kOverlayTouchScreen_Decision;
  if (RegionalMenu_ConfirmationActive()) return kOverlayTouchScreen_Decision;
  if (SaveSlotMenu_DecisionActive()) return kOverlayTouchScreen_Decision;
  if (s_details.open) return kOverlayTouchScreen_Details;
  if (s_stick_tester) return kOverlayTouchScreen_StickTester;
  if (SettingsOverlayPalette_IsOpen()) return kOverlayTouchScreen_Classic;
  if (SaveSlotMenu_Active()) return kOverlayTouchScreen_Slots;
  if (!s_submenu_open) return kOverlayTouchScreen_Home;
  /* The developer-only layer editor keeps its classic rows. */
  if (ActiveSectionIsCustom()) return kOverlayTouchScreen_Classic;
  return kOverlayTouchScreen_Section;
}

int OverlayTouch_SectionCount(void) { return VisibleSectionCount(); }

int OverlayTouch_ActiveSection(void) { return ActiveVisibleSectionPosition(); }

bool OverlayTouch_SectionAt(int position, OverlayTouchSection *out) {
  const int section = SectionAtVisiblePosition(position);
  if (section < 0 || !out) return false;
  out->label = Ui(kSections[section].label);
  out->blurb = Ui(kSections[section].blurb);
  out->icon = kSections[section].icon;
  return true;
}

/* MoveSection's cleanup, for a section chosen directly. */
static void SelectSection(int section) {
  EndValueHold();
  ClearSectionResetArm();
  StopEditing();
  s_capture_desc = NULL;
  s_section = section;
  s_row = 0;
  s_top_row = 0;
  s_tab_scroll = 0;
  LayerMenu_ResetNavigation();
  SettingsOverlay_Refresh();
  EnsureSelectedNavVisible();
}

void OverlayTouch_OpenSection(int position) {
  const int section = SectionAtVisiblePosition(position);
  if (section < 0) return;
  SelectSection(section);
  EnterSection();
}

const char *OverlayTouch_SectionTitle(void) {
  if (SaveSlotMenu_Active()) return SaveSlotMenu_TouchTitle();
  return SaveSlotMenu_EditorTitle() ? SaveSlotMenu_EditorTitle() : Ui(ActiveSection()->label);
}

SettingsOverlayIcon OverlayTouch_SectionIcon(void) {
  return SaveSlotMenu_Active() ? kOverlayIcon_Save : ActiveSection()->icon;
}

int OverlayTouch_TabCount(void) {
  if (SaveSlotMenu_Active()) return SaveSlotMenu_TouchTabCount();
  return VisibleTabCount(s_section);
}

const char *OverlayTouch_TabLabel(int position) {
  if (SaveSlotMenu_Active()) return SaveSlotMenu_TouchTabLabel(position);
  const int tab = TabAtVisiblePosition(position);
  return tab < 0 ? "" : TabCaption(tab);
}

int OverlayTouch_ActiveTab(void) {
  return SaveSlotMenu_Active() ? SaveSlotMenu_TouchActiveTab() : ActiveVisibleTabPosition();
}

/* MoveTab's cleanup, for a tab chosen directly. */
void OverlayTouch_SelectTab(int position) {
  if (SaveSlotMenu_Active()) {
    SaveSlotMenu_TouchSelectTab(position);
    return;
  }
  const int tab = TabAtVisiblePosition(position);
  if (tab < 0 || tab == ActiveTabIndex()) return;
  EndValueHold();
  ClearSectionResetArm();
  StopEditing();
  s_capture_desc = NULL;
  s_tab[s_section] = tab;
  s_row = 0;
  s_top_row = 0;
  LayerMenu_ResetNavigation();
  SettingsOverlay_Refresh();
  SkipUnselectableRow();
  EnsureSelectedRowVisible();
}

int OverlayTouch_RowCount(void) {
  if (SaveSlotMenu_Active()) return SlotRows() ? SaveSlotMenu_TouchRowCount() : 0;
  return TabRowCount();
}

static bool SlotRowAt(int index, OverlayTouchRow *out) {
  SaveSlotTouchRow row;
  if (!SaveSlotMenu_TouchRow(index, &row)) return false;
  memset(out, 0, sizeof(*out));
  out->index = index;
  out->focused = row.focused;
  out->available = true;
  out->kind = row.kind == kSaveSlotTouchRow_Choice ? kOverlayTouchRow_Regional
                                                   : kOverlayTouchRow_Slot;
  out->chevron = row.kind == kSaveSlotTouchRow_Link;
  out->primary = row.kind == kSaveSlotTouchRow_Start;
  snprintf(out->label, sizeof(out->label), "%s", row.label);
  snprintf(out->value, sizeof(out->value), "%s", row.value);
  snprintf(out->help, sizeof(out->help), "%s", row.help);
  return true;
}

bool OverlayTouch_RowAt(int index, OverlayTouchRow *out) {
  if (SaveSlotMenu_Active()) return out && SlotRows() && SlotRowAt(index, out);
  if (!out || index < 0 || index >= TabRowCount()) return false;
  memset(out, 0, sizeof(*out));
  out->index = index;
  out->focused = index == s_row;
  out->available = true;
  if (ActiveTabIsRegional()) {
    out->kind = kOverlayTouchRow_Regional;
    out->available = RegionalMenu_RowText(ActiveTab()->regional_page, index,
                                          out->label, sizeof(out->label),
                                          out->value, sizeof(out->value),
                                          out->help, sizeof(out->help));
    return true;
  }
  if (index == TabSettingRowCount()) {
    out->kind = kOverlayTouchRow_SectionReset;
    FormatSectionMessage(out->label, sizeof(out->label), "overlay.reset_section",
                         ActiveSection()->label);
    FormatSectionMessage(out->help, sizeof(out->help), "overlay.touch.reset_section",
                         ActiveSection()->label);
    return true;
  }
  const SettingMenuRow entry = RegistryMenuRowAt(index);
  if (!entry.desc) {
    out->kind = kOverlayTouchRow_Heading;
    snprintf(out->label, sizeof(out->label), "%s",
             SettingsOverlay_LocalizedGameChangeHeading(SettingsOverlay_InterfaceLocale(),
                                                        entry.heading));
    return true;
  }
  const SettingDesc *desc = entry.desc;
  out->kind = kOverlayTouchRow_Setting;
  out->desc = desc;
  snprintf(out->label, sizeof(out->label), "%s",
           SettingsOverlay_LocalizedLabel(SettingsOverlay_InterfaceLocale(), desc));
  if (desc->type != kSettingType_Action)
    FormatRowValue(desc, out->focused && s_submenu_open, out->value, sizeof(out->value));
  /* Help that names keys or buttons can carry a touch wording,
   * "setting.<key>.help.touch". */
  char touch_key[192];
  const int touch_bytes =
      snprintf(touch_key, sizeof(touch_key), "setting.%s.help.touch", desc->key);
  const char *touch_help = touch_bytes > 0 && (size_t)touch_bytes < sizeof(touch_key)
      ? ArUiCatalog_Text(SettingsOverlay_InterfaceLocale(), touch_key, NULL) : NULL;
  snprintf(out->help, sizeof(out->help), "%s", RowHelp(desc, touch_help ? touch_help : ""));
  out->available = Settings_IsAvailable(desc);
  out->preset_match = Settings_MatchesGraphicsPreset(desc);
  out->divider_before = entry.divider_before;
  out->restart = desc->apply == kApply_Restart;
  return true;
}

bool OverlayTouch_FocusRow(int index) {
  if (SaveSlotMenu_Active()) return SlotRows() && SaveSlotMenu_TouchFocusRow(index);
  if (!s_submenu_open || index < 0 || index >= TabRowCount() || RowIsUnselectable(index))
    return false;
  if (index != s_row) {
    EndValueHold();
    ClearSectionResetArm();
    s_row = index;
  }
  EnsureSelectedRowVisible();
  return true;
}

bool OverlayTouch_FocusDesc(const SettingDesc *desc) {
  if (!desc) return false;
  SettingsOverlay_Refresh();
  for (int i = 0; i < RegistryMenuRowCount(); i++)
    if (RegistryMenuRowAt(i).desc == desc) return OverlayTouch_FocusRow(i);
  return false;
}

void OverlayTouch_Activate(void) { ActivateSelectedRow(); }

void OverlayTouch_Step(int direction) {
  /* Pointer-sourced: the hold ends with EndStep, not with a key coming up. */
  s_input_key = 0;
  ChangeSelectedValue(direction < 0 ? -1 : 1);
}

void OverlayTouch_EndStep(void) { EndValueHold(); }

void OverlayTouch_Reset(void) {
  if (SelectedRowIsSectionReset()) return;
  ResetSelectedValue();
}

void OverlayTouch_ResetSection(void) {
  /* Arm, then confirm: the dialog that asked replaces the second press. */
  ClearSectionResetArm();
  ConfirmOrResetActiveSection();
  ConfirmOrResetActiveSection();
}

void OverlayTouch_SetValue(const SettingDesc *desc, long value) {
  if (!desc || !Settings_IsAvailable(desc)) {
    const char *reason = Settings_UnavailableHelpKey(desc);
    SetStatus(Ui(reason ? reason : "overlay.status.unavailable"));
    return;
  }
  if (desc->type == kSettingType_Enum && !Settings_ValueAvailable(desc, value)) return;
  EndValueHold();
  SaveAcceptedChange(Settings_SetLong(desc, value));
}

static const SettingDesc *s_drag_desc;
static SettingChangeResult s_drag_result;

void OverlayTouch_DragValue(const SettingDesc *desc, long value) {
  if (!desc || !Settings_IsAvailable(desc)) return;
  EndValueHold();
  if (s_drag_desc && s_drag_desc != desc) OverlayTouch_EndDrag();
  s_drag_desc = desc;
  const SettingChangeResult result = Settings_SetLong(desc, value);
  if (result > s_drag_result) s_drag_result = result;
}

void OverlayTouch_EndDrag(void) {
  const SettingChangeResult result = s_drag_result;
  s_drag_desc = NULL;
  s_drag_result = kSettingChange_Unchanged;
  if (result > kSettingChange_Unchanged) PersistChange(result);
}

void OverlayTouch_FormatValue(const SettingDesc *desc, long value, char *out,
                              size_t capacity) {
  if (!out || !capacity) return;
  out[0] = 0;
  if (!desc || !desc->field) return;
  /* The localizer reads the live field. Show `value` by formatting it in
   * place on this thread and restoring the stored value before returning;
   * no change callback runs and nothing is saved. */
  if (desc->type == kSettingType_Bool) {
    bool *field = desc->field;
    const bool saved = *field;
    *field = value != 0;
    SettingsOverlay_LocalizedValue(SettingsOverlay_InterfaceLocale(), desc, out, (int)capacity);
    *field = saved;
  } else if (desc->type == kSettingType_Int || desc->type == kSettingType_Enum) {
    int *field = desc->field;
    const int saved = *field;
    *field = (int)value;
    SettingsOverlay_LocalizedValue(SettingsOverlay_InterfaceLocale(), desc, out, (int)capacity);
    *field = saved;
  }
}

int OverlayTouch_EnumValues(const SettingDesc *desc, long *values, int capacity) {
  if (!desc || desc->type != kSettingType_Enum || !values) return 0;
  const long step = desc->step > 0 ? desc->step : 1;
  int count = 0;
  for (long position = desc->minval; position <= Settings_Maximum(desc) && count < capacity;
       position += step) {
    const long value = Settings_EnumValueAt(desc, position);
    if (Settings_ValueAvailable(desc, value)) values[count++] = value;
  }
  return count;
}

int OverlayTouch_RegionalOptions(int index, int *values, const char **labels, int capacity,
                                 int *current) {
  if (SaveSlotMenu_Active())
    return SlotRows() ? SaveSlotMenu_TouchOptions(index, values, labels, capacity, current) : 0;
  if (!ActiveTabIsRegional()) return 0;
  return RegionalMenu_Options(ActiveTab()->regional_page, index, values, labels, capacity,
                              current);
}

void OverlayTouch_RegionalChoose(int index, int value) {
  if (SaveSlotMenu_Active()) {
    if (SlotRows()) SaveSlotMenu_TouchChoose(index, value);
    return;
  }
  if (!ActiveTabIsRegional() || !OverlayTouch_FocusRow(index)) return;
  RegionalMenu_Choose(ActiveTab()->regional_page, index, value);
}

void OverlayTouch_RegionalDetails(int index) {
  if (SaveSlotMenu_Active()) {
    if (SlotRows()) SaveSlotMenu_TouchRowDetails(index);
    return;
  }
  if (!ActiveTabIsRegional() || !OverlayTouch_FocusRow(index)) return;
  RegionalMenu_OpenDetails(ActiveTab()->regional_page, index);
}

void OverlayTouch_Back(void) { ApplyMenuNav(kMenuNav_Back, false); }

void OverlayTouch_SlotActivate(int index) {
  if (SlotRows()) SaveSlotMenu_TouchActivateRow(index);
}

void OverlayTouch_SlotAdvanced(void) {
  if (SaveSlotMenu_Active()) (void)ApplySaveSlotNavResult(SaveSlotMenu_TouchAdvanced());
}
void OverlayTouch_Close(void) { SettingsOverlay_Close(); }

const char *OverlayTouch_Status(void) {
  if (s_status[0] && HostClock_Milliseconds() >= s_status_until) s_status[0] = 0;
  return s_status;
}

void OverlayTouch_SetStatus(const char *text) { SetStatus(text); }

bool OverlayTouch_Decision(const char **title, const char **body, const char **accept,
                           bool *notice, bool *accept_selected) {
  if (SaveSlotMenu_TouchDecision(title, body, accept, notice, accept_selected)) return true;
  const OverlayDecision *decision =
      s_decision.result == kOverlayDecision_Pending ? &s_decision : RegionalMenu_Confirmation();
  if (!decision || decision->result != kOverlayDecision_Pending) return false;
  /* Same reading as DrawDecision: catalog keys (or ready text, which the
   * catalog returns unchanged), and a body that may be preformatted. */
  if (title) *title = Ui(decision->title);
  if (body) *body = decision->body_text ? decision->body : Ui(decision->body);
  if (accept) *accept = Ui(decision->accept);
  if (notice) *notice = decision->notice;
  if (accept_selected) *accept_selected = decision->notice || decision->accept_selected;
  return true;
}

void OverlayTouch_AnswerDecision(bool accept) {
  if (SaveSlotMenu_DecisionActive()) {
    /* A notice has one answer; a question's cancel is Back. */
    bool notice = false;
    (void)SaveSlotMenu_TouchDecision(NULL, NULL, NULL, &notice, NULL);
    if (accept || notice) {
      SaveSlotMenu_TouchSelectAnswer(accept);
      ApplyMenuNav(kMenuNav_Confirm, false);
    } else {
      ApplyMenuNav(kMenuNav_Back, false);
    }
    return;
  }
  if (s_decision.result == kOverlayDecision_Pending) {
    s_decision.accept_selected = accept && !s_decision.notice;
    ApplyMenuNav(kMenuNav_Confirm, false);
    return;
  }
  RegionalMenu_AnswerConfirmation(accept);
}

bool OverlayTouch_Details(const char **title, const char **body) {
  if (!s_details.open) return false;
  if (title) *title = s_details.title;
  if (body) *body = s_details.body;
  return true;
}

void OverlayTouch_CloseDetails(void) { s_details.open = false; }

bool OverlayTouch_Editing(const SettingDesc **desc, const char **buffer) {
  if (!s_editing) return false;
  if (desc) *desc = SelectedDesc();
  if (buffer) *buffer = s_edit_buffer;
  return true;
}

void OverlayTouch_CommitEdit(void) { CommitEditing(); }

void OverlayTouch_CancelEdit(void) {
  if (!s_editing) return;
  StopEditing();
  SetStatus(Ui("overlay.status.edit_cancelled"));
}

void OverlayTouch_ShowKeyboard(int x, int y, int w, int h) {
  SDL_Window *window = OverlayWindow();
  if (!s_editing || !window) return;
  /* The field is in window pixels; SDL wants window coordinates. */
  const float density = SDL_GetWindowPixelDensity(window);
  const float scale = density > 0.0f ? 1.0f / density : 1.0f;
  const SDL_Rect area = {(int)(x * scale), (int)(y * scale), (int)(w * scale), (int)(h * scale)};
  SDL_SetTextInputArea(window, &area, 0);
  /* Back hides Android's keyboard without ending text input; restart it. */
  if (SDL_TextInputActive(window)) SDL_StopTextInput(window);
  SDL_StartTextInput(window);
}

const SettingDesc *OverlayTouch_CaptureDesc(void) { return s_open ? s_capture_desc : NULL; }

bool OverlayTouch_CaptureIsGamepad(void) {
  InputClass klass;
  return s_capture_desc && InputMap_DescribeRow(s_capture_desc, NULL, &klass) &&
         klass == kInputClass_Gamepad;
}

void OverlayTouch_CancelCapture(void) { CancelCapture(); }

const char *OverlayTouch_Text(const char *key) { return Ui(key); }
const char *OverlayTouch_PresetDescription(int preset) {
  return SettingsOverlay_PresetDescription(SettingsOverlay_InterfaceLocale(), preset);
}

void OverlayTouch_ManualRender(ArRenderRectI viewport) {
  if (ManualIsOpen() && s_manual_hooks.render) s_manual_hooks.render(viewport);
}

void OverlayTouch_ManualPinch(SettingsOverlayPointerPhase phase, int x0, int y0, int x1, int y1) {
  if (ManualIsOpen() && s_manual_hooks.pinch) s_manual_hooks.pinch(phase, x0, y0, x1, y1);
}

void OverlayTouch_ManualPointer(SettingsOverlayPointerPhase phase, int x, int y) {
  if (ManualIsOpen() && s_manual_hooks.handle_pointer)
    (void)s_manual_hooks.handle_pointer(phase, x, y);
}

void OverlayTouch_ManualZoom(int direction) {
  if (ManualIsOpen() && s_manual_hooks.zoom) s_manual_hooks.zoom(direction);
}

void OverlayTouch_ManualClose(void) {
  if (ManualIsOpen() && s_manual_hooks.close) s_manual_hooks.close();
}
